// SceneController typed text: the root text of a notebook page (cursor, selection, typing, paragraph styles).
//
// The page's .rm bytes stay the single source of truth. Every text edit reads the root text block into a
// per-character model (rm::TextModel), changes it, writes the block back (the other blocks stay byte-identical)
// and goes through applyEdit, so undo/redo, saving and sync work as for strokes.
// Cursor and selection are indexes into the live text (paragraphs separated by one "\n").
#include "sceneview.h"
#include "clipboard.h"
#include "scenerender.h"

#include <QClipboard>
#include <QGuiApplication>
#include <QLoggingCategory>

#include <algorithm>

Q_LOGGING_CATEGORY(lcText, "rm.scenetext")

using rm::CrdtId;

namespace {
// SceneController::MoveOperation values used below
enum Op {
    NoMove = 0, Start = 1, Up = 2, StartOfLine = 3, StartOfBlock = 4, StartOfWord = 5, PreviousBlock = 6,
    PreviousCharacter = 7, PreviousWord = 8, Left = 9, WordLeft = 10, End = 11, Down = 12, EndOfLine = 13,
    EndOfWord = 14, EndOfBlock = 15, NextBlock = 16, NextCharacter = 17, NextWord = 18, Right = 19, WordRight = 20,
};

QString fullText(const rm::RootText &t)
{
    QStringList parts;
    for (const rm::Paragraph &p : t.paragraphs)
        parts.append(p.text);
    return parts.join(QLatin1Char('\n'));
}

bool isWordChar(QChar c) { return c.isLetterOrNumber() || c == QLatin1Char('_'); }

int wordStart(const QString &s, int i)
{
    while (i > 0 && !isWordChar(s[i - 1]) && s[i - 1] != QLatin1Char('\n'))
        --i;
    while (i > 0 && isWordChar(s[i - 1]))
        --i;
    return i;
}
int wordEnd(const QString &s, int i)
{
    while (i < s.size() && !isWordChar(s[i]) && s[i] != QLatin1Char('\n'))
        ++i;
    while (i < s.size() && isWordChar(s[i]))
        ++i;
    return i;
}
int blockStart(const QString &s, int i)
{
    const int p = s.lastIndexOf(QLatin1Char('\n'), i - 1);
    return i <= 0 ? 0 : p + 1;
}
int blockEnd(const QString &s, int i)
{
    const int p = s.indexOf(QLatin1Char('\n'), i);
    return p < 0 ? int(s.size()) : p;
}
} // namespace

bool SceneController::canEditText() const
{
    if (!m_source.valid || !m_source.isNotePage())
        return false;
    return m_bytes.isEmpty() || m_bytes.startsWith("reMarkable .lines file, version=6");
}

bool SceneController::editText(const std::function<void(rm::TextModel &)> &fn, const QString &what, bool coalesce)
{
    if (!canEditText())
        return false;
    rm::TextModel m;
    rm::readTextModel(m_bytes, m);
    if (!m.present) {
        m.present = true;
        rm::TextStyleEntry e;
        e.code = 1;
        m.styles.insert(CrdtId{0, 0}, e);
    }
    fn(m);
    const QByteArray out = rm::writeTextModel(m_bytes, m);
    if (out == m_bytes)
        return false;
    applyEdit(out, what, coalesce);
    return true;
}

void SceneController::updateTextState()
{
    const rm::RootText &t = m_scene.text;
    const int len = render::textLength(t);
    m_cursor = qBound(0, m_cursor, len);
    m_anchor = qBound(0, m_anchor, len);
    const render::TextLayoutInfo layout = render::layoutRootText(t);
    const QRectF paper = m_source.paperRect();
    QRectF bounds = paper;
    if (m_source.valid && m_source.isNotePage()) {
        bounds |= m_scene.contentBounds();
        if (layout.bounds.isValid())
            bounds |= layout.bounds;
    }
    setProp("boundingRect", bounds);
    setProp("hasRootDocument", t.present);
    setProp("textDocumentId", t.present ? QVariant(1) : QVariant());
    setProp("rootDocumentBoundingRect", layout.bounds);
    setProp("rootDocumentTextWidth", t.width);
    setProp("rootDocumentHeight", layout.bounds.height());
    setProp("rootDocumentLength", len);
    const render::TextCursorInfo ci = render::textCursorInfo(t, m_cursor);
    const render::TextCursorInfo ai = render::textCursorInfo(t, m_anchor);
    setProp("textCursorIndex", m_cursor);
    setProp("textCursorAnchorIndex", m_anchor);
    setProp("textCursorPosition", QPointF(ci.pos.x(), ci.pos.y() + ci.height / 2));
    setProp("textCursorAnchorPosition", QPointF(ai.pos.x(), ai.pos.y() + ai.height / 2));
    setProp("isTextCursorOnLastLine", ci.onLastLine);
    setProp("isTextCursorNewline", ci.atNewline);
    setProp("textLineHeight", int(ci.height));
    setProp("textAnchorLineHeight", int(ai.height));
    setProp("textParagraphBounds", ci.paragraphRect);
    setProp("hasTextSelection", m_cursor != m_anchor);
    {
        // styles that apply to every selected character (or to the character before the caret)
        const int sa = std::min(m_cursor, m_anchor), sb = std::max(m_cursor, m_anchor);
        int common = 3, idx = 0, seen = 0;
        for (const rm::Paragraph &p : t.paragraphs) {
            for (int c = 0; c < p.text.size(); ++c, ++idx) {
                const bool inSel = sa == sb ? idx == sa - 1 : (idx >= sa && idx < sb);
                if (!inSel)
                    continue;
                common &= c < p.charFlags.size() ? int(p.charFlags[c]) : 0;
                ++seen;
            }
            ++idx;
        }
        setProp("textSelectionStyles", seen ? common : 0);
        setProp("textStyles", sa == sb && m_typingStyle >= 0 ? m_typingStyle : seen ? common : 0);
    }
    QRectF sel;
    for (const QRectF &r : render::textSelectionRects(t, m_anchor, m_cursor))
        sel |= r;
    setProp("textSelectionBounds", sel);
    int style = 1;
    {
        int start = 0;
        for (int i = 0; i < t.paragraphs.size(); ++i) {
            const int plen = int(t.paragraphs[i].text.size());
            if (m_cursor >= start && m_cursor <= start + plen) {
                style = t.paragraphs[i].style;
                break;
            }
            start += plen + 1;
        }
    }
    setProp("textParagraphStyle", QVariant::fromValue(scene::ParagraphStyle(scene::ParagraphStyle::fromFileCode(style))));
    setProp("isTextCursorVisible", m_cursorVisible);
    Q_EMIT textCursorStateChanged();
    Q_EMIT caretChanged();
}

int SceneController::styleBeforeCaret(int index) const
{
    int idx = 0;
    for (const rm::Paragraph &p : m_scene.text.paragraphs) {
        for (int ch = 0; ch < p.text.size(); ++ch, ++idx)
            if (idx == index - 1)
                return ch < p.charFlags.size() ? int(p.charFlags[ch]) & 3 : 0;
        ++idx; // the newline
    }
    return 0;
}

void SceneController::setTextCursor(int cursor, int anchor, bool keepWantedX)
{
    if (cursor != m_cursor || anchor != m_anchor)
        m_typingStyle = -1;
    if (composing()) { // the caret moved under the composition (click, arrow): give it up
        m_preedit.clear();
        QGuiApplication::inputMethod()->reset();
    }
    m_cursor = cursor;
    m_anchor = anchor;
    if (!keepWantedX)
        m_wantedX = -1;
    m_textActive = true;
    m_cursorVisible = true;
    updateTextState();
}

int SceneController::moveIndex(int index, int op) const
{
    const QString s = fullText(m_scene.text);
    const rm::RootText &t = m_scene.text;
    const int len = int(s.size());
    switch (op) {
    case Start: return 0;
    case End: return len;
    case PreviousCharacter: case Left: return std::max(0, index - 1);
    case NextCharacter: case Right: return std::min(len, index + 1);
    case StartOfWord: case PreviousWord: case WordLeft: return wordStart(s, index);
    case EndOfWord: case NextWord: case WordRight: return wordEnd(s, index);
    case StartOfBlock: return blockStart(s, index);
    case EndOfBlock: return blockEnd(s, index);
    case PreviousBlock: return std::max(0, blockStart(s, index) - 1) == 0 ? 0 : blockStart(s, std::max(0, blockStart(s, index) - 1));
    case NextBlock: return std::min(len, blockEnd(s, index) + 1);
    case StartOfLine: return render::textLineEdge(t, index, false);
    case EndOfLine: return render::textLineEdge(t, index, true);
    case Up: case Down: {
        const render::TextCursorInfo ci = render::textCursorInfo(t, index);
        const double x = m_wantedX >= 0 ? m_wantedX : ci.pos.x();
        const int target = render::textMoveVertical(t, index, op == Up ? -1 : 1, x);
        // at the first/last line the caret goes to the start/end of the text
        if (op == Up && target == index)
            return 0;
        if (op == Down && target == index)
            return len;
        return target;
    }
    default: return index;
    }
}

void SceneController::moveCursor(int operation, int mode)
{
    if (operation == Up || operation == Down) {
        if (m_wantedX < 0)
            m_wantedX = render::textCursorInfo(m_scene.text, m_cursor).pos.x();
    }
    const int target = moveIndex(m_cursor, operation);
    const bool keep = mode == 1;
    // collapsing a selection with Left/Right jumps to its edge, as in any text field
    if (!keep && m_cursor != m_anchor && (operation == Left || operation == PreviousCharacter || operation == Right || operation == NextCharacter)) {
        const int edge = (operation == Left || operation == PreviousCharacter) ? std::min(m_cursor, m_anchor) : std::max(m_cursor, m_anchor);
        setTextCursor(edge, edge);
        return;
    }
    setTextCursor(target, keep ? m_anchor : target, operation == Up || operation == Down);
}

void SceneController::setCursorIndex(int index, int mode)
{
    const int len = render::textLength(m_scene.text);
    index = qBound(0, index, len);
    setTextCursor(index, mode == 1 ? m_anchor : index);
}

void SceneController::setCursorPosition(const QPointF &position, int mode, int overscroll)
{
    Q_UNUSED(overscroll)
    const int idx = render::textHitTest(m_scene.text, position);
    setTextCursor(idx, mode == 1 ? m_anchor : idx);
}

void SceneController::setCursorPosition(const QPointF &position, int mode) { setCursorPosition(position, mode, 1); }

void SceneController::setCursorVisible(bool visible, bool updateScene)
{
    m_cursorVisible = visible;
    if (!updateScene)
        m_textActive = visible; // QML hides the cursor without a scene update when text mode ends
    setProp("isTextCursorVisible", visible);
    Q_EMIT caretChanged();
}

void SceneController::focusRootDocument(const QPointF &cursorPosition)
{
    setCursorPosition(cursorPosition, 0, 1);
}

void SceneController::focusRootDocument()
{
    const int len = render::textLength(m_scene.text);
    setTextCursor(len, len);
}

void SceneController::createRootDocument(const QVariant &initalParagraphFormat, const QVariant &textWidth)
{
    if (m_scene.text.present)
        return;
    int style = 1;
    if (initalParagraphFormat.canConvert<scene::ParagraphStyle>())
        style = initalParagraphFormat.value<scene::ParagraphStyle>().fileCode();
    else if (initalParagraphFormat.isValid() && !initalParagraphFormat.isNull())
        style = scene::ParagraphStyle(static_cast<scene::ParagraphStyle::Type>(initalParagraphFormat.toInt())).fileCode();
    const double w = textWidth.isValid() && textWidth.toDouble() > 0 ? textWidth.toDouble() : 936;
    editText([&](rm::TextModel &m) {
        m.width = w;
        rm::TextStyleEntry e;
        e.code = style;
        m.styles.insert(CrdtId{0, 0}, e);
    }, QStringLiteral("create text"));
}
void SceneController::createRootDocument(const QVariant &s) { createRootDocument(s, QVariant()); }
void SceneController::createRootDocument(int s) { createRootDocument(QVariant(s), QVariant()); }
void SceneController::createRootDocument(const QVariant &s, double w) { createRootDocument(s, QVariant(w)); }

void SceneController::clearRootDocument()
{
    editText([](rm::TextModel &m) { m.erase(0, m.liveCount()); }, QStringLiteral("clear text"));
    setTextCursor(0, 0);
}

QString SceneController::selectedText() const
{
    const QString s = fullText(m_scene.text);
    const int a = std::min(m_cursor, m_anchor), b = std::max(m_cursor, m_anchor);
    return s.mid(a, b - a);
}

void SceneController::replaceSelection(const QString &str, bool coalesce)
{
    const int a = std::min(m_cursor, m_anchor), b = std::max(m_cursor, m_anchor);
    QString text = str;
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n")).replace(QLatin1Char('\r'), QLatin1Char('\n'));
    const int author = m_scene.author();
    const CrdtId first{quint8(author), rm::nextCounter(m_bytes, author)};
    const int typing = text.isEmpty() ? -1 : m_typingStyle;
    const int inherited = styleBeforeCaret(a);
    const bool ok = editText([&](rm::TextModel &m) {
        if (b > a)
            m.erase(a, b);
        m.insertText(a, text, first);
        if (typing < 0)
            return;
        // format marks around the new text: its own style, then back to what surrounded it
        quint64 counter = first.part2 + quint64(text.size());
        auto markAt = [&](int live, quint32 code) {
            rm::TextChar mark;
            mark.id = CrdtId{first.part1, counter++};
            mark.isFormat = true;
            mark.format = code;
            m.chars.insert(live == 0 ? 0 : m.rawIndexOfLive(live - 1) + 1, mark);
        };
        const int end = a + int(text.size());
        for (int bit = 1; bit <= 2; ++bit) {
            if ((typing & bit) == (inherited & bit))
                continue;
            const quint32 on = bit == 1 ? 1 : 3, off = bit == 1 ? 2 : 4;
            if (end < m.liveCount())
                markAt(end, (inherited & bit) ? on : off);
            markAt(a, (typing & bit) ? on : off);
        }
    }, text.isEmpty() ? QStringLiteral("delete text") : QStringLiteral("type"), coalesce && text.size() == 1 && a == b);
    if (ok) {
        const int pos = a + int(text.size());
        setTextCursor(pos, pos);
        Q_EMIT textPasted(a, qsizetype(text.size()));
    }
}

void SceneController::keyAction(const ::SceneKeyHandlerAction &action) { keyAction(action, 0); }

void SceneController::keyAction(const ::SceneKeyHandlerAction &action, int flags)
{
    Q_UNUSED(flags)
    using T = ::SceneKeyHandlerAction::Type;
    const int len = render::textLength(m_scene.text);
    const bool hasSel = m_cursor != m_anchor;
    auto deleteRange = [&](int a, int b) {
        if (a == b)
            return;
        editText([&](rm::TextModel &m) { m.erase(std::min(a, b), std::max(a, b)); }, QStringLiteral("delete text"), true);
        const int p = std::min(a, b);
        setTextCursor(p, p);
    };
    switch (T(action.m_type)) {
    case T::KeyStroke:
        replaceSelection(m_pendingText);
        break;
    case T::Enter: case T::LineBreak:
        replaceSelection(QStringLiteral("\n"), false);
        break;
    case T::Backspace:
        if (hasSel) deleteRange(m_cursor, m_anchor);
        else if (m_cursor > 0) deleteRange(m_cursor - 1, m_cursor);
        break;
    case T::Delete:
        if (hasSel) deleteRange(m_cursor, m_anchor);
        else if (m_cursor < len) deleteRange(m_cursor, m_cursor + 1);
        break;
    case T::DeleteStartOfWord:
        deleteRange(hasSel ? m_anchor : moveIndex(m_cursor, StartOfWord), m_cursor);
        break;
    case T::DeleteEndOfWord:
        deleteRange(hasSel ? m_anchor : moveIndex(m_cursor, EndOfWord), m_cursor);
        break;
    case T::DeleteStartOfLine:
        deleteRange(moveIndex(m_cursor, StartOfLine), m_cursor);
        break;
    case T::DeleteEndOfLine:
        deleteRange(m_cursor, moveIndex(m_cursor, EndOfLine));
        break;
    case T::CursorMove: {
        const bool shift = m_pendingMods & Qt::ShiftModifier;
        const bool ctrl = m_pendingMods & Qt::ControlModifier;
        int op = NoMove;
        switch (m_pendingKey) {
        case Qt::Key_Left: op = ctrl ? WordLeft : Left; break;
        case Qt::Key_Right: op = ctrl ? WordRight : Right; break;
        case Qt::Key_Up: op = Up; break;
        case Qt::Key_Down: op = Down; break;
        case Qt::Key_Home: op = ctrl ? Start : StartOfLine; break;
        case Qt::Key_End: op = ctrl ? End : EndOfLine; break;
        default: break;
        }
        if (op != NoMove)
            moveCursor(op, shift ? 1 : 0);
        break;
    }
    case T::SelectAll:
        setTextCursor(len, 0);
        break;
    case T::Undo: undo(); break;
    case T::Redo: redo(); break;
    case T::Copy: copySelectedText(); break;
    case T::Cut: cutSelectedText(); break;
    case T::Paste: case T::PasteAndMatchStyle: {
        Clipboard cb;
        replaceSelection(cb.textString(), false);
        break;
    }
    case T::BoldStyle: setTextStyle(1); break;
    case T::ItalicStyle: setTextStyle(2); break;
    case T::Indent: indentParagraph(); break;
    case T::Unindent: unindentParagraph(); break;
    case T::TitleStyle: cycleParagraphStyle(int(scene::ParagraphStyle::Type::Title)); break;
    case T::SubheadingStyle: cycleParagraphStyle(int(scene::ParagraphStyle::Type::Subheading)); break;
    case T::Subheading2Style: cycleParagraphStyle(int(scene::ParagraphStyle::Type::Subheading2)); break;
    case T::ParagraphStyle: cycleParagraphStyle(int(scene::ParagraphStyle::Type::Paragraph)); break;
    case T::BulletpointStyle: cycleParagraphStyle(int(scene::ParagraphStyle::Type::Bulletpoint)); break;
    case T::CheckboxStyle: cycleParagraphStyle(int(scene::ParagraphStyle::Type::CheckboxUnchecked)); break;
    case T::NumberedList: cycleParagraphStyle(int(scene::ParagraphStyle::Type::NumberedList)); break;
    default: break;
    }
}

void SceneController::replaceText(const QString &text, int start, int length, int relativeCursorPos, int flags)
{
    Q_UNUSED(flags)
    const int len = render::textLength(m_scene.text);
    start = qBound(0, start, len);
    const int end = qBound(start, start + length, len);
    m_anchor = start;
    m_cursor = end;
    replaceSelection(text, false);
    if (relativeCursorPos != 0) {
        const int p = qBound(0, m_cursor + relativeCursorPos, render::textLength(m_scene.text));
        setTextCursor(p, p);
    }
}
void SceneController::replaceText(const QString &text, int start, int length) { replaceText(text, start, length, 0, 0); }

void SceneController::pasteText(const QVariant &content, int pasteMode, int mergeAction)
{
    Q_UNUSED(pasteMode) Q_UNUSED(mergeAction)
    replaceSelection(content.toString(), false);
}
void SceneController::pasteClipboardContent(const QVariant &content, int pasteMode, int mergeAction) { pasteText(content, pasteMode, mergeAction); }
void SceneController::pasteClipboardContent(const QVariant &content, int pasteMode) { pasteText(content, pasteMode, 0); }
bool SceneController::shouldPasteClipboardContentInTextMode(const QVariant &content)
{
    return !content.toString().isEmpty();
}
void SceneController::insertItemsAtCursorPosition(const QVariant &items)
{
    if (items.metaType().id() == QMetaType::QString)
        replaceSelection(items.toString(), false);
}

void SceneController::copySelectedText()
{
    if (m_cursor == m_anchor)
        return;
    Q_EMIT textCopied(QVariant(selectedText()));
}

void SceneController::cutSelectedText()
{
    if (m_cursor == m_anchor)
        return;
    Q_EMIT textCopied(QVariant(selectedText()));
    replaceSelection(QString(), false);
}

void SceneController::selectText(int mode)
{
    const QString s = fullText(m_scene.text);
    switch (mode) {
    case 5: setTextCursor(int(s.size()), 0); break; // SelectAll
    case 1: case 2: { // word / token
        int a = m_cursor, b = m_cursor;
        while (a > 0 && isWordChar(s[a - 1])) --a;
        while (b < s.size() && isWordChar(s[b])) ++b;
        setTextCursor(b, a);
        break;
    }
    case 3: case 4: setTextCursor(blockEnd(s, m_cursor), blockStart(s, m_cursor)); break; // line / block
    default: clearSelectedText(); break;
    }
    Q_EMIT textSelected();
}

void SceneController::clearSelectedText()
{
    if (m_cursor == m_anchor)
        return;
    m_anchor = m_cursor;
    updateTextState();
}

void SceneController::deleteText(int startOp, int endOp)
{
    const int a = moveIndex(m_cursor, startOp), b = moveIndex(m_cursor, endOp);
    if (a == b)
        return;
    editText([&](rm::TextModel &m) { m.erase(std::min(a, b), std::max(a, b)); }, QStringLiteral("delete text"));
    const int p = std::min(a, b);
    setTextCursor(p, p);
}

void SceneController::selectTextRange(int start, int end)
{
    const int len = render::textLength(m_scene.text);
    setTextCursor(qBound(0, end, len), qBound(0, start, len));
}
void SceneController::selectTextRange(const QPointF &startPosition, int end)
{
    selectTextRange(render::textHitTest(m_scene.text, startPosition), end);
}

// ---- paragraph styles ----------------------------------------------------------------------------

void SceneController::applyStyleToSelection(int code, bool cycle)
{
    const int a = std::min(m_cursor, m_anchor), b = std::max(m_cursor, m_anchor);
    const rm::RootText &t = m_scene.text;
    const int author = m_scene.author();
    const CrdtId stamp{quint8(author), rm::nextCounter(m_bytes, author)};
    // live index of the first character of every paragraph overlapping the selection
    QList<int> starts;
    QList<int> current;
    int start = 0;
    for (const rm::Paragraph &p : t.paragraphs) {
        const int end = start + int(p.text.size());
        if (b >= start && a <= end) {
            starts.append(start);
            current.append(p.style);
        }
        start = end + 1;
    }
    if (starts.isEmpty()) {
        starts.append(0);
        current.append(1);
    }
    const bool allSame = std::all_of(current.begin(), current.end(), [&](int c) { return c == code || (code == 6 && c == 7); });
    const int target = (cycle && allSame) ? 1 : code;
    editText([&](rm::TextModel &m) {
        for (int s : starts)
            m.setParagraphStyle(s, target, stamp);
    }, QStringLiteral("paragraph style"));
    updateTextState();
}

void SceneController::setParagraphStyle(const QVariant &style)
{
    int code = 1;
    if (style.canConvert<scene::ParagraphStyle>())
        code = style.value<scene::ParagraphStyle>().fileCode();
    else
        code = scene::ParagraphStyle(static_cast<scene::ParagraphStyle::Type>(style.toInt())).fileCode();
    applyStyleToSelection(code, false);
}
void SceneController::setParagraphStyle(const QVariant &style, const QVariant &) { setParagraphStyle(style); }
void SceneController::cycleParagraphStyle(const QVariant &baseStyle) { cycleParagraphStyle(baseStyle.canConvert<scene::ParagraphStyle>() ? int(baseStyle.value<scene::ParagraphStyle>().m_type) : baseStyle.toInt()); }
void SceneController::cycleParagraphStyle(int type)
{
    applyStyleToSelection(scene::ParagraphStyle(static_cast<scene::ParagraphStyle::Type>(type)).fileCode(), true);
}

void SceneController::indentParagraph()
{
    const int cur = m_scene.text.paragraphs.isEmpty() ? 1 : [&] {
        int start = 0;
        for (const rm::Paragraph &p : m_scene.text.paragraphs) {
            const int end = start + int(p.text.size());
            if (m_cursor >= start && m_cursor <= end)
                return p.style;
            start = end + 1;
        }
        return 1;
    }();
    if (cur == 4)
        applyStyleToSelection(5, false);
    else if (cur != 5 && cur != 6 && cur != 7 && cur != 10)
        replaceSelection(QStringLiteral("\t"), false);
}

void SceneController::unindentParagraph()
{
    int start = 0, cur = 1;
    for (const rm::Paragraph &p : m_scene.text.paragraphs) {
        const int end = start + int(p.text.size());
        if (m_cursor >= start && m_cursor <= end) {
            cur = p.style;
            break;
        }
        start = end + 1;
    }
    if (cur == 5)
        applyStyleToSelection(4, false);
}

void SceneController::setTextStyle(int style)
{
    // Bold = 1, Italic = 2. Toggles the style over the selection by inserting format marks (ids of their own).
    const int bit = style & 3;
    if (bit != 1 && bit != 2)
        return;
    const int a = std::min(m_cursor, m_anchor), b = std::max(m_cursor, m_anchor);
    if (a == b) { // nothing selected: toggle for what gets typed next
        if (!canEditText())
            return;
        m_typingStyle = (m_typingStyle >= 0 ? m_typingStyle : styleBeforeCaret(a)) ^ bit;
        updateTextState();
        return;
    }
    bool allOn = true, afterOn = false;
    {
        int idx = 0;
        for (const rm::Paragraph &p : m_scene.text.paragraphs) {
            for (int c = 0; c < p.text.size(); ++c, ++idx) {
                const bool on = c < p.charFlags.size() && (p.charFlags[c] & bit);
                if (idx >= a && idx < b && !on)
                    allOn = false;
                if (idx == b)
                    afterOn = on;
            }
            ++idx; // the newline
        }
    }
    const int author = m_scene.author();
    const quint64 first = rm::nextCounter(m_bytes, author);
    const quint32 onCode = bit == 1 ? 1 : 3, offCode = bit == 1 ? 2 : 4;
    const bool turnOn = !allOn;
    editText([&](rm::TextModel &m) {
        auto markAt = [&](int live, quint32 code, quint64 counter) {
            rm::TextChar mc;
            mc.id = CrdtId{quint8(author), counter};
            mc.isFormat = true;
            mc.format = code;
            const int raw = live == 0 ? 0 : m.rawIndexOfLive(live - 1) + 1;
            m.chars.insert(raw, mc);
        };
        quint64 n = first;
        // end mark first so the start index stays valid; the text after the selection keeps its old look
        if (b < m.liveCount() && (turnOn ? !afterOn : afterOn))
            markAt(b, turnOn ? offCode : onCode, n++);
        markAt(a, turnOn ? onCode : offCode, n++);
    }, QStringLiteral("text style"));
}

void SceneController::toggleCheckboxByIndex(int index)
{
    int start = 0, cur = 1;
    bool found = false;
    for (const rm::Paragraph &p : m_scene.text.paragraphs) {
        const int end = start + int(p.text.size());
        if (index >= start && index <= end) {
            cur = p.style;
            found = true;
            break;
        }
        start = end + 1;
    }
    if (!found || (cur != 6 && cur != 7))
        return;
    const int author = m_scene.author();
    const CrdtId stamp{quint8(author), rm::nextCounter(m_bytes, author)};
    editText([&](rm::TextModel &m) { m.setParagraphStyle(start, cur == 6 ? 7 : 6, stamp); }, QStringLiteral("checkbox"));
}

QString SceneController::textContent() const { return fullText(m_scene.text); }

void SceneController::setPreedit(const QString &text, int cursor)
{
    QString s = text;
    s.replace(QLatin1Char('\n'), QLatin1Char(' '));
    cursor = qBound(0, cursor, int(s.size()));
    if (s == m_preedit && cursor == m_preeditCursor)
        return;
    m_preedit = s;
    m_preeditCursor = cursor;
    if (!s.isEmpty()) {
        m_textActive = true;
        m_cursorVisible = true;
    }
    Q_EMIT caretChanged();
}

rm::Scene SceneController::composedScene(int *caret) const
{
    rm::Scene scene = m_scene;
    int at = std::min(m_cursor, m_anchor);
    rm::RootText &t = scene.text;
    if (!t.present) { // the first characters typed on a page: where the writer would put them
        const rm::TextModel defaults;
        t.present = true;
        t.pos = QPointF(defaults.x, defaults.y);
        t.width = defaults.width;
    }
    if (t.paragraphs.isEmpty())
        t.paragraphs.append(rm::Paragraph());
    // a selection is replaced by what is being composed
    int drop = std::abs(m_cursor - m_anchor);
    int start = 0;
    for (int i = 0; i < t.paragraphs.size(); ++i) {
        rm::Paragraph &p = t.paragraphs[i];
        const int len = int(p.text.size());
        if (at <= start + len) {
            const int off = at - start;
            while (drop > 0) {
                if (off < p.text.size()) {
                    p.text.remove(off, 1);
                    if (off < p.charIds.size()) p.charIds.removeAt(off);
                    if (off < p.charFlags.size()) p.charFlags.removeAt(off);
                } else if (i + 1 < t.paragraphs.size()) {
                    const rm::Paragraph next = t.paragraphs.takeAt(i + 1);
                    t.paragraphs[i].text += next.text;
                    t.paragraphs[i].charIds += next.charIds;
                    t.paragraphs[i].charFlags += next.charFlags;
                } else {
                    break;
                }
                --drop;
            }
            rm::Paragraph &q = t.paragraphs[i];
            q.charIds.resize(q.text.size());
            q.charFlags.resize(q.text.size());
            for (int c = 0; c < m_preedit.size(); ++c) {
                q.text.insert(off + c, m_preedit.at(c));
                q.charIds.insert(off + c, CrdtId{255, ~quint64(c)});
                q.charFlags.insert(off + c, quint8(4)); // underline, display only
            }
            break;
        }
        start += len + 1;
    }
    if (caret)
        *caret = at + m_preeditCursor;
    return scene;
}

QRectF SceneController::caretRect() const
{
    int caret = m_cursor;
    const rm::Scene composed = composing() ? composedScene(&caret) : rm::Scene();
    const render::TextCursorInfo ci = render::textCursorInfo(composing() ? composed.text : m_scene.text, caret);
    return QRectF(ci.pos.x(), ci.pos.y(), 3, ci.height);
}
