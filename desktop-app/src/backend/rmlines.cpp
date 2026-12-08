#include "rmlines.h"

#include <QFile>
#include <QLineF>
#include <QLoggingCategory>
#include <QSet>
#include <QUuid>
#include <QtEndian>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <map>
#include <set>

Q_LOGGING_CATEGORY(lcLines, "rm.lines")

namespace rm {

QRectF Stroke::bounds() const
{
    if (points.isEmpty())
        return {};
    float x0 = points[0].x, x1 = x0, y0 = points[0].y, y1 = y0, w = 0;
    for (const Point &p : points) {
        x0 = std::min(x0, p.x); x1 = std::max(x1, p.x);
        y0 = std::min(y0, p.y); y1 = std::max(y1, p.y);
        w = std::max(w, p.width);
    }
    return QRectF(QPointF(x0, y0), QPointF(x1, y1)).adjusted(-w, -w, w, w);
}

QColor penColor(int color, const std::optional<QRgb> &argb)
{
    if (argb)
        return QColor::fromRgba(*argb);
    switch (color) {
    case 0: return QColor(0, 0, 0);          // black
    case 1: return QColor(144, 144, 144);    // gray
    case 2: return QColor(255, 255, 255);    // white
    case 3: return QColor(251, 247, 25);     // yellow (highlighter)
    case 4: return QColor(0, 255, 0);        // green (highlighter)
    case 5: return QColor(255, 192, 203);    // pink (highlighter)
    case 6: return QColor(78, 105, 201);     // blue
    case 7: return QColor(179, 62, 57);      // red
    case 8: return QColor(125, 125, 125);    // gray overlap
    case 9: return QColor(251, 247, 25);     // highlight (argb normally given)
    case 10: return QColor(161, 216, 125);   // green 2
    case 11: return QColor(139, 208, 229);   // cyan
    case 12: return QColor(183, 130, 205);   // magenta
    case 13: return QColor(247, 232, 81);    // yellow 2
    default: return QColor(0, 0, 0);
    }
}

namespace {

constexpr int kHeaderSize = 43;
thread_local QHash<int, quint64> *tlIdSink = nullptr; // set while parsing: collects the highest counter per author

enum TagKind { TagByte1 = 0x1, TagByte4 = 0x4, TagByte8 = 0x8, TagLength4 = 0xC, TagId = 0xF };

// Bounded little-endian reader with the tagged-value helpers of the v6 format.
class Reader
{
public:
    Reader(const QByteArray &d) : m_data(d), m_end(d.size()) {}
    qsizetype pos() const { return m_pos; }
    qsizetype end() const { return m_end; }
    qsizetype remaining() const { return m_end - m_pos; }
    bool ok() const { return m_ok; }
    void fail() { m_ok = false; m_pos = m_end; }
    void seek(qsizetype p) { m_pos = p; }
    void setEnd(qsizetype e) { m_end = e; }

    bool need(qsizetype n) { if (!m_ok || remaining() < n) { fail(); return false; } return true; }
    quint8 u8() { if (!need(1)) return 0; return quint8(m_data[m_pos++]); }
    quint16 u16() { if (!need(2)) return 0; quint16 v = qFromLittleEndian<quint16>(m_data.constData() + m_pos); m_pos += 2; return v; }
    quint32 u32() { if (!need(4)) return 0; quint32 v = qFromLittleEndian<quint32>(m_data.constData() + m_pos); m_pos += 4; return v; }
    float f32() { quint32 v = u32(); float f; std::memcpy(&f, &v, 4); return f; }
    double f64()
    {
        if (!need(8)) return 0;
        quint64 v = qFromLittleEndian<quint64>(m_data.constData() + m_pos);
        m_pos += 8;
        double d; std::memcpy(&d, &v, 8); return d;
    }
    quint64 varuint()
    {
        quint64 result = 0;
        int shift = 0;
        while (true) {
            const quint8 b = u8();
            if (!m_ok) return 0;
            result |= quint64(b & 0x7f) << shift;
            if (!(b & 0x80)) break;
            shift += 7;
            if (shift > 63) { fail(); return 0; }
        }
        return result;
    }
    QByteArray bytes(qsizetype n) { if (!need(n)) return {}; QByteArray b = m_data.mid(m_pos, n); m_pos += n; return b; }
    CrdtId rawId()
    {
        CrdtId id;
        id.part1 = u8();
        id.part2 = varuint();
        if (tlIdSink && m_ok) {
            quint64 &m = (*tlIdSink)[id.part1];
            m = std::max(m, id.part2);
        }
        return id;
    }

    // peek the next tag without consuming
    bool peekTag(int index, int kind)
    {
        if (!m_ok || remaining() <= 0) return false;
        const qsizetype save = m_pos;
        const quint64 t = varuint();
        const bool okay = m_ok;
        m_pos = save;
        m_ok = true;
        return okay && int(t >> 4) == index && int(t & 0xf) == kind;
    }
    bool tag(int index, int kind)
    {
        if (!peekTag(index, kind)) { fail(); return false; }
        varuint();
        return true;
    }
    CrdtId id(int index) { if (!tag(index, TagId)) return {}; return rawId(); }
    bool boolean(int index) { if (!tag(index, TagByte1)) return false; return u8() != 0; }
    quint8 byte(int index) { if (!tag(index, TagByte1)) return 0; return u8(); }
    quint32 int32(int index) { if (!tag(index, TagByte4)) return 0; return u32(); }
    float flt(int index) { if (!tag(index, TagByte4)) return 0; return f32(); }
    double dbl(int index) { if (!tag(index, TagByte8)) return 0; return f64(); }

    // sub-block: returns the end position, caller restores with endSub
    qsizetype beginSub(int index)
    {
        if (!tag(index, TagLength4)) return m_pos;
        const quint32 len = u32();
        const qsizetype e = m_pos + len;
        if (e > m_end) { fail(); return m_pos; }
        m_stack.append(m_end);
        m_end = e;
        return e;
    }
    void endSub()
    {
        if (m_stack.isEmpty()) return;
        if (m_ok) m_pos = m_end;
        m_end = m_stack.takeLast();
    }

    QString string(int index)
    {
        beginSub(index);
        const quint64 len = varuint();
        u8(); // is_ascii flag
        const QByteArray b = bytes(qsizetype(len));
        endSub();
        return QString::fromUtf8(b);
    }

private:
    const QByteArray &m_data;
    qsizetype m_pos = 0;
    qsizetype m_end;
    bool m_ok = true;
    QList<qsizetype> m_stack;
};

struct SeqItem {
    CrdtId id, left, right;
    int deletedLength = 0;
};

// Order CRDT sequence items by their left/right neighbours (same algorithm as the reference tools).
template <typename T>
QList<T> toposort(const QList<T> &items, CrdtId (*idOf)(const T &), CrdtId (*leftOf)(const T &), CrdtId (*rightOf)(const T &))
{
    // node keys: 0 = start, 1 = end, 2+n = item n
    QHash<CrdtId, int> index;
    for (int i = 0; i < items.size(); ++i)
        index.insert(idOf(items[i]), i);
    std::map<int, std::set<int>> deps; // key comes after values
    auto key = [&](const CrdtId &id, bool left) -> int {
        if (id.isNull()) return left ? 0 : 1;
        const auto it = index.constFind(id);
        if (it == index.cend()) return -1 - int(qHash(id) & 0x3fffffff); // unknown neighbour: treated as a free source
        return 2 + *it;
    };
    for (int i = 0; i < items.size(); ++i) {
        const int self = 2 + i;
        deps[self].insert(key(leftOf(items[i]), true));
        deps[key(rightOf(items[i]), false)].insert(self);
    }
    std::set<int> all;
    for (const auto &[k, v] : deps) { all.insert(k); all.insert(v.begin(), v.end()); }
    for (int k : all) deps[k];

    QList<T> out;
    while (!deps.empty()) {
        std::vector<int> ready;
        for (const auto &[k, v] : deps)
            if (v.empty()) ready.push_back(k);
        if (ready.empty()) {
            // cycle (corrupt file): append the rest in file order
            for (const auto &[k, v] : deps)
                if (k >= 2) out.append(items[k - 2]);
            break;
        }
        if (ready.size() == 1 && ready[0] == 1 && deps.size() == 1)
            break;
        std::vector<int> readyItems;
        for (int k : ready) {
            if (k == 1 && deps.size() > 1) continue; // end marker waits for everything
            readyItems.push_back(k);
        }
        if (readyItems.empty()) { // only "end" left with dependants pending: shouldn't happen
            for (const auto &[k, v] : deps)
                if (k >= 2) out.append(items[k - 2]);
            break;
        }
        // emit items ordered by id for determinism
        std::sort(readyItems.begin(), readyItems.end(), [&](int a, int b) {
            if (a < 2 || b < 2) return a < b;
            return idOf(items[a - 2]) < idOf(items[b - 2]);
        });
        for (int k : readyItems) {
            if (k >= 2) out.append(items[k - 2]);
            deps.erase(k);
        }
        for (auto &[k, v] : deps)
            for (int r : readyItems) v.erase(r);
    }
    return out;
}

struct RawItem {
    SeqItem seq;
    int type = 0;           // block type
    bool hasValue = false;
    Stroke stroke;
    Highlight highlight;
    Image image;
    CrdtId groupNode;
};
CrdtId rawId(const RawItem &r) { return r.seq.id; }
CrdtId rawLeft(const RawItem &r) { return r.seq.left; }
CrdtId rawRight(const RawItem &r) { return r.seq.right; }


struct NodeInfo {
    CrdtId parent;
    bool known = false;
    std::shared_ptr<Group> group = std::make_shared<Group>();
};

void readLwwHeader(Reader &r) { r.id(1); }

struct TextRun {
    SeqItem seq;
    QString text;               // empty for deleted items and format marks
    int length = 0;             // number of ids the item covers
    bool hasFormat = false;
    quint32 format = 0;
};
CrdtId runId(const TextRun &r) { return r.seq.id; }
CrdtId runLeft(const TextRun &r) { return r.seq.left; }
CrdtId runRight(const TextRun &r) { return r.seq.right; }

// Reads the payload of a RootTextBlock (reader positioned at the first field) into an ordered per-character model.
bool readTextBlock(Reader &b, TextModel &m)
{
    QList<TextRun> runs;
    m.blockId = b.id(1);
    b.beginSub(2);
    {
        b.beginSub(1);
        b.beginSub(1);
        const quint64 n = b.varuint();
        for (quint64 i = 0; i < n && b.ok(); ++i) {
            TextRun t;
            b.beginSub(0);
            t.seq.id = b.id(2);
            t.seq.left = b.id(3);
            t.seq.right = b.id(4);
            t.seq.deletedLength = int(b.int32(5));
            if (b.peekTag(6, TagLength4)) {
                b.beginSub(6);
                const quint64 len = b.varuint();
                b.u8();
                t.text = QString::fromUtf8(b.bytes(qsizetype(len)));
                if (b.peekTag(2, TagByte4)) {
                    t.format = b.int32(2);
                    t.hasFormat = true;
                }
                b.endSub();
                t.length = t.text.isEmpty() ? 1 : int(t.text.size());
            } else {
                t.length = qMax(1, t.seq.deletedLength);
            }
            b.endSub();
            if (b.ok())
                runs.append(t);
        }
        b.endSub();
        b.endSub();
        b.beginSub(2);
        b.beginSub(1);
        const quint64 cnt = b.varuint();
        for (quint64 i = 0; i < cnt && b.ok(); ++i) {
            const CrdtId charId = b.rawId();
            TextStyleEntry e;
            e.ts = b.id(1);
            b.beginSub(2);
            e.marker = b.u8();
            e.code = b.u8();
            b.endSub();
            if (b.ok())
                m.styles.insert(charId, e);
        }
        b.endSub();
        b.endSub();
    }
    b.endSub();
    b.beginSub(3);
    m.x = b.f64();
    m.y = b.f64();
    b.endSub();
    m.width = b.flt(4);
    if (!b.ok() && runs.isEmpty())
        return false;

    // Neighbour ids may point into the middle of an item: split there so that every reference
    // targets the first (right) or last (left) id of an item.
    QSet<CrdtId> splitAfter, splitBefore;
    for (const TextRun &r : std::as_const(runs)) {
        if (!r.seq.left.isNull()) splitAfter.insert(r.seq.left);
        if (!r.seq.right.isNull()) splitBefore.insert(r.seq.right);
    }
    QList<TextRun> parts;
    for (const TextRun &r : std::as_const(runs)) {
        if (r.length <= 1 || r.text.isEmpty()) {
            if (r.text.isEmpty() && r.length > 1) { // deleted span: one entry per id keeps splitting simple
                for (int i = 0; i < r.length; ++i) {
                    TextRun p = r;
                    p.seq.id = CrdtId{r.seq.id.part1, r.seq.id.part2 + quint64(i)};
                    p.length = 1;
                    p.seq.deletedLength = r.seq.deletedLength > 0 ? 1 : 0;
                    if (i > 0) p.seq.left = CrdtId{r.seq.id.part1, r.seq.id.part2 + quint64(i) - 1};
                    if (i < r.length - 1) p.seq.right = CrdtId{r.seq.id.part1, r.seq.id.part2 + quint64(i) + 1};
                    parts.append(p);
                }
            } else {
                parts.append(r);
            }
            continue;
        }
        int start = 0;
        TextRun cur = r;
        QList<int> cuts;
        for (int i = 1; i < r.length; ++i) {
            const CrdtId prev{r.seq.id.part1, r.seq.id.part2 + quint64(i) - 1};
            const CrdtId here{r.seq.id.part1, r.seq.id.part2 + quint64(i)};
            if (splitAfter.contains(prev) || splitBefore.contains(here))
                cuts.append(i);
        }
        cuts.append(int(r.length));
        for (int ci = 0; ci < cuts.size(); ++ci) {
            const int end = cuts[ci];
            TextRun p = r;
            p.seq.id = CrdtId{r.seq.id.part1, r.seq.id.part2 + quint64(start)};
            p.text = r.text.mid(start, end - start);
            p.length = end - start;
            if (start > 0) p.seq.left = CrdtId{r.seq.id.part1, r.seq.id.part2 + quint64(start) - 1};
            if (end < r.length) p.seq.right = CrdtId{r.seq.id.part1, r.seq.id.part2 + quint64(end)};
            parts.append(p);
            start = end;
        }
        Q_UNUSED(cur)
    }
    // Rewrite left references from "last id of an item" to "first id of that item" (what toposort keys on).
    QHash<CrdtId, CrdtId> lastToFirst;
    for (const TextRun &p : std::as_const(parts))
        lastToFirst.insert(CrdtId{p.seq.id.part1, p.seq.id.part2 + quint64(p.length) - 1}, p.seq.id);
    for (TextRun &p : parts) {
        const auto it = lastToFirst.constFind(p.seq.left);
        if (it != lastToFirst.cend())
            p.seq.left = *it;
    }
    const QList<TextRun> ordered = toposort<TextRun>(parts, runId, runLeft, runRight);
    for (const TextRun &r : ordered) {
        if (r.text.isEmpty()) {
            for (int i = 0; i < r.length; ++i) {
                TextChar c;
                c.id = CrdtId{r.seq.id.part1, r.seq.id.part2 + quint64(i)};
                c.deleted = r.seq.deletedLength > 0;
                c.isFormat = !c.deleted && r.hasFormat;
                c.format = r.format;
                m.chars.append(c);
            }
            continue;
        }
        for (int i = 0; i < r.text.size(); ++i) {
            TextChar c;
            c.id = CrdtId{r.seq.id.part1, r.seq.id.part2 + quint64(i)};
            c.ch = r.text.at(i);
            c.deleted = r.seq.deletedLength > 0;
            c.format = r.format;
            m.chars.append(c);
        }
    }
    m.present = true;
    return true;
}

bool parseV6(const QByteArray &data, Scene &scene, QString *error)
{
    QHash<int, quint64> idSink;
    tlIdSink = &idSink;
    struct SinkReset { ~SinkReset() { tlIdSink = nullptr; } } sinkReset;
    Reader r(data);
    r.seek(kHeaderSize);
    QHash<CrdtId, NodeInfo> nodes;
    QHash<CrdtId, QList<RawItem>> children; // parent group -> items
    TextModel textModel;
    QHash<QByteArray, QString> imageFiles; // asset id -> PNG name (block 0x0E)

    auto node = [&](const CrdtId &id) -> NodeInfo & {
        auto it = nodes.find(id);
        if (it == nodes.end()) {
            it = nodes.insert(id, NodeInfo{});
            it->group->id = id;
        }
        return *it;
    };

    while (r.ok() && r.remaining() >= 8) {
        const quint32 length = r.u32();
        r.u8();
        r.u8(); // min version
        const int version = r.u8();
        const int type = r.u8();
        const qsizetype blockStart = r.pos();
        const qsizetype blockEnd = blockStart + length;
        if (blockEnd > data.size()) {
            if (error) *error = QStringLiteral("truncated block");
            break;
        }
        Reader b(data);
        b.seek(blockStart);
        b.setEnd(blockEnd);

        switch (type) {
        case 0x01: { // SceneTreeBlock
            const CrdtId treeId = b.id(1);
            b.id(2);
            b.boolean(3);
            b.beginSub(4);
            const CrdtId parent = b.id(1);
            b.endSub();
            if (b.ok()) {
                NodeInfo &n = node(treeId);
                n.parent = parent;
                n.known = true;
            }
            break;
        }
        case 0x02: { // TreeNodeBlock
            const CrdtId id = b.id(1);
            NodeInfo &n = node(id);
            b.beginSub(2); readLwwHeader(b); n.group->label = b.string(2); b.endSub();
            b.beginSub(3); readLwwHeader(b); n.group->visible = b.boolean(2); b.endSub();
            if (b.ok() && b.peekTag(7, TagLength4)) {
                b.beginSub(7); readLwwHeader(b); const CrdtId a = b.id(2); b.endSub();
                if (b.ok()) n.group->anchorId = a;
                if (b.peekTag(8, TagLength4)) { b.beginSub(8); b.endSub(); }
                if (b.peekTag(9, TagLength4)) { b.beginSub(9); b.endSub(); }
                if (b.peekTag(10, TagLength4)) {
                    b.beginSub(10); readLwwHeader(b); const float x = b.flt(2); b.endSub();
                    if (b.ok()) n.group->anchorOriginX = x;
                }
            }
            break;
        }
        case 0x03: case 0x04: case 0x05: case 0x06: case 0x08: case 0x0F: { // scene items
            RawItem it;
            it.type = type;
            const CrdtId parent = b.id(1);
            it.seq.id = b.id(2);
            it.seq.left = b.id(3);
            it.seq.right = b.id(4);
            it.seq.deletedLength = int(b.int32(5));
            if (b.ok() && b.peekTag(6, TagLength4)) {
                b.beginSub(6);
                b.u8(); // item type
                it.hasValue = true;
                if (type == 0x04) {
                    it.groupNode = b.id(2);
                } else if (type == 0x05) {
                    Stroke &s = it.stroke;
                    s.tool = int(b.int32(1));
                    s.color = int(b.int32(2));
                    s.thicknessScale = b.dbl(3);
                    b.flt(4); // starting length
                    const qsizetype e = b.beginSub(5);
                    const int pointSize = version >= 2 ? 14 : 24;
                    const qsizetype n = (e - b.pos()) / pointSize;
                    s.points.reserve(n);
                    for (qsizetype i = 0; i < n && b.ok(); ++i) {
                        Point p;
                        p.x = b.f32();
                        p.y = b.f32();
                        if (version >= 2) {
                            p.speed = b.u16() / 4.0f;
                            p.width = b.u16() / 4.0f;
                            p.direction = b.u8() * float(2 * 3.14159265358979 / 255.0);
                            p.pressure = b.u8() / 255.0f;
                        } else {
                            p.speed = b.f32();
                            p.direction = b.f32();
                            p.width = b.f32();
                            p.pressure = b.f32();
                        }
                        s.points.append(p);
                    }
                    b.endSub();
                    b.id(6); // timestamp
                    if (b.peekTag(7, TagId)) b.id(7); // move id
                    if (b.peekTag(8, TagByte4)) s.argb = QRgb(b.int32(8));
                } else if (type == 0x03) {
                    Highlight &h = it.highlight;
                    if (b.peekTag(2, TagByte4)) b.int32(2); // start
                    b.int32(3);                              // length
                    h.color = int(b.int32(4));
                    h.text = b.string(5);
                    b.beginSub(6);
                    const quint64 n = b.varuint();
                    for (quint64 i = 0; i < n && b.ok(); ++i) {
                        const double x = b.f64(), y = b.f64(), w = b.f64(), hh = b.f64();
                        h.rects.append(QRectF(x, y, w, hh));
                    }
                    b.endSub();
                    if (b.peekTag(7, TagByte4)) h.argb = QRgb(b.int32(7));
                } else if (type == 0x0F) {
                    Image &img = it.image;
                    b.beginSub(1);
                    b.id(1);
                    const qsizetype ae = b.beginSub(2);
                    img.asset = b.bytes(ae - b.pos());
                    b.endSub();
                    b.endSub();
                    b.id(2);
                    b.beginSub(3);
                    const quint64 n = b.varuint();
                    for (quint64 i = 0; i < n && b.ok(); ++i)
                        img.vertices.append(b.f32());
                    b.endSub();
                }
                b.endSub();
            }
            it.stroke.itemId = it.seq.id;
            it.highlight.itemId = it.seq.id;
            it.image.itemId = it.seq.id;
            if (b.ok() || it.hasValue)
                children[parent].append(it);
            break;
        }
        case 0x07: // RootTextBlock
            readTextBlock(b, textModel);
            break;
        case 0x0E: { // image table
            b.beginSub(1);
            const quint64 n = b.varuint();
            for (quint64 i = 0; i < n && b.ok(); ++i) {
                b.beginSub(0);
                const QByteArray asset = b.bytes(16);
                b.beginSub(1);
                b.id(1);
                const QString file = b.string(2);
                b.endSub();
                b.endSub();
                // the name must stay inside the page folder
                if (b.ok() && !file.contains(QLatin1Char('/')) && !file.contains(QLatin1Char('\\')) && !file.startsWith(QLatin1Char('.')))
                    imageFiles.insert(asset, file);
            }
            break;
        }
        case 0x0D: { // SceneInfo
            if (b.peekTag(1, TagLength4)) { b.beginSub(1); b.endSub(); }
            if (b.peekTag(2, TagLength4)) { b.beginSub(2); b.endSub(); }
            if (b.peekTag(3, TagLength4)) { b.beginSub(3); b.endSub(); }
            if (b.peekTag(5, TagLength4)) {
                b.beginSub(5);
                const quint32 w = b.u32(), h = b.u32();
                b.endSub();
                if (b.ok() && w > 0 && h > 0) scene.paperSize = QSizeF(w, h);
            }
            break;
        }
        default:
            break; // migration info, author ids, page info, unknown
        }
        r.seek(blockEnd);
    }

    // assemble the tree
    std::function<void(const CrdtId &, Group &, int)> fill = [&](const CrdtId &id, Group &g, int depth) {
        if (depth > 64) return;
        const QList<RawItem> ordered = toposort<RawItem>(children.value(id), rawId, rawLeft, rawRight);
        for (const RawItem &ri : ordered) {
            if (ri.seq.deletedLength > 0 || !ri.hasValue)
                continue;
            Item item;
            if (ri.type == 0x05) {
                item.kind = Item::StrokeItem;
                item.stroke = ri.stroke;
            } else if (ri.type == 0x03) {
                item.kind = Item::HighlightItem;
                item.highlight = ri.highlight;
            } else if (ri.type == 0x0F) {
                item.kind = Item::ImageItem;
                item.image = ri.image;
                item.image.file = imageFiles.value(ri.image.asset);
            } else if (ri.type == 0x04) {
                item.kind = Item::GroupItem;
                NodeInfo &n = node(ri.groupNode);
                item.group = n.group;
                item.group->itemId = ri.seq.id;
                fill(ri.groupNode, *item.group, depth + 1);
            } else {
                continue;
            }
            g.items.append(item);
        }
    };
    const CrdtId root{0, 1};
    Group rootGroup;
    fill(root, rootGroup, 0);
    for (const Item &i : std::as_const(rootGroup.items)) {
        if (i.kind == Item::GroupItem) {
            scene.layers.append(i.group);
        } else { // stray items directly under the root: put them in a layer of their own
            if (scene.layers.isEmpty() || scene.layers.last()->id.part2 != quint64(-1)) {
                auto g = std::make_shared<Group>();
                g->id = CrdtId{0, quint64(-1)};
                g->label = QStringLiteral("Layer 1");
                scene.layers.append(g);
            }
            scene.layers.last()->items.append(i);
        }
    }

    // root text
    if (textModel.present) {
        scene.text.present = true;
        scene.text.pos = QPointF(textModel.x, textModel.y);
        scene.text.width = textModel.width;
        Paragraph para;
        { const auto it0 = textModel.styles.constFind(CrdtId{0, 0}); para.style = it0 == textModel.styles.cend() ? 1 : it0->code; }
        quint8 fmtState = 0;
        for (const TextChar &c : std::as_const(textModel.chars)) {
            if (c.isFormat) {
                if (!c.deleted) {
                    switch (c.format) {
                    case 1: fmtState |= 1; break;
                    case 2: fmtState &= ~1; break;
                    case 3: fmtState |= 2; break;
                    case 4: fmtState &= ~2; break;
                    default: break;
                    }
                }
                continue;
            }
            if (c.deleted)
                continue;
            if (c.ch == QLatin1Char('\n')) {
                scene.text.paragraphs.append(para);
                para = Paragraph();
                const auto st = textModel.styles.constFind(c.id);
                para.style = st == textModel.styles.cend() ? 1 : st->code;
            } else {
                para.text.append(c.ch);
                para.charIds.append(c.id);
                para.charFlags.append(fmtState);
            }
        }
        scene.text.paragraphs.append(para);
        if (scene.text.paragraphs.size() == 1 && scene.text.paragraphs[0].text.isEmpty())
            scene.text.paragraphs.clear();
        for (const TextChar &c : std::as_const(textModel.chars))
            idSink[c.id.part1] = std::max(idSink.value(c.id.part1), c.id.part2);
    }
    scene.maxIds = idSink;
    return true;
}

// v3/v5: flat layers of strokes, x from 0..1404 (we shift to the v6 centred coordinates)
bool parseV5(const QByteArray &data, Scene &scene, int version)
{
    Reader r(data);
    r.seek(kHeaderSize);
    const quint32 layers = r.u32();
    for (quint32 l = 0; l < layers && r.ok(); ++l) {
        auto g = std::make_shared<Group>();
        g->label = QStringLiteral("Layer %1").arg(l + 1);
        const quint32 lines = r.u32();
        for (quint32 i = 0; i < lines && r.ok(); ++i) {
            Stroke s;
            s.tool = int(r.u32());
            s.color = int(r.u32());
            r.u32();
            const float width = r.f32();
            if (version >= 5) r.u32();
            s.thicknessScale = width;
            const quint32 n = r.u32();
            for (quint32 k = 0; k < n && r.ok(); ++k) {
                Point p;
                p.x = r.f32() - 702.0f;
                p.y = r.f32();
                p.speed = r.f32();
                p.direction = r.f32();
                p.width = r.f32();
                p.pressure = r.f32();
                s.points.append(p);
            }
            // v5 tool numbers match v6 except the newer pens
            Item it;
            it.stroke = s;
            g->items.append(it);
        }
        scene.layers.append(g);
    }
    return r.ok();
}

} // namespace

int Scene::author() const
{
    int a = 0;
    for (auto it = maxIds.cbegin(); it != maxIds.cend(); ++it)
        if (it.key() != 0 && (a == 0 || it.key() < a))
            a = it.key();
    return a ? a : 1;
}

QRectF Image::bounds() const
{
    QRectF r;
    for (int i = 0; i + 3 < vertices.size(); i += 4) {
        const QPointF p(vertices[i], vertices[i + 1]);
        r = i == 0 ? QRectF(p, p) : QRectF(QPointF(std::min<double>(r.left(), p.x()), std::min<double>(r.top(), p.y())),
                                           QPointF(std::max<double>(r.right(), p.x()), std::max<double>(r.bottom(), p.y())));
    }
    return r;
}

void resolveImagePaths(Scene &scene, const QString &pageDir)
{
    std::function<void(Group &, int)> walk = [&](Group &g, int depth) {
        for (Item &i : g.items) {
            if (i.kind == Item::ImageItem && !i.image.file.isEmpty())
                i.image.path = pageDir + QLatin1Char('/') + i.image.file;
            else if (i.kind == Item::GroupItem && i.group && depth < 64)
                walk(*i.group, depth + 1);
        }
    };
    for (const auto &l : scene.layers)
        walk(*l, 0);
}

bool Scene::hasContent() const
{
    std::function<bool(const Group &)> any = [&](const Group &g) {
        for (const Item &i : g.items) {
            if (i.kind != Item::GroupItem) return true;
            if (i.group && any(*i.group)) return true;
        }
        return false;
    };
    for (const auto &l : layers)
        if (any(*l)) return true;
    for (const Paragraph &p : text.paragraphs)
        if (!p.text.trimmed().isEmpty()) return true;
    return false;
}

QRectF Scene::contentBounds() const
{
    QRectF r;
    std::function<void(const Group &)> walk = [&](const Group &g) {
        for (const Item &i : g.items) {
            if (i.kind == Item::StrokeItem) r |= i.stroke.bounds();
            else if (i.kind == Item::ImageItem) r |= i.image.bounds();
            else if (i.kind == Item::HighlightItem) for (const QRectF &q : i.highlight.rects) r |= q;
            else if (i.group) walk(*i.group);
        }
    };
    for (const auto &l : layers)
        walk(*l);
    return r;
}

bool readSceneData(const QByteArray &data, Scene &out, QString *error)
{
    out = Scene();
    if (data.isEmpty())
        return true;
    if (data.size() < kHeaderSize || !data.startsWith("reMarkable .lines file, version=")) {
        if (error) *error = QStringLiteral("not a reMarkable lines file");
        return false;
    }
    const int version = data.mid(32, 1).toInt();
    out.version = version;
    if (version == 6)
        return parseV6(data, out, error);
    if (version == 3 || version == 5)
        return parseV5(data, out, version);
    if (error) *error = QStringLiteral("unsupported lines version %1").arg(version);
    return false;
}

bool readScene(const QString &path, Scene &out, QString *error)
{
    QFile f(path);
    if (!f.exists()) {
        out = Scene();
        return true;
    }
    if (!f.open(QIODevice::ReadOnly)) {
        if (error) *error = f.errorString();
        return false;
    }
    const bool ok = readSceneData(f.readAll(), out, error);
    resolveImagePaths(out, path.endsWith(QLatin1String(".rm")) ? path.chopped(3) : path);
    return ok;
}

// ---------------------------------------------------------------------------------------------
// Editing

namespace {
struct BlockInfo {
    qsizetype lengthPos = 0, payload = 0, end = 0;
    int type = 0, version = 0;
};
QList<BlockInfo> scanBlocks(const QByteArray &data)
{
    QList<BlockInfo> out;
    qsizetype pos = kHeaderSize;
    while (pos + 8 <= data.size()) {
        const quint32 len = qFromLittleEndian<quint32>(data.constData() + pos);
        BlockInfo b;
        b.lengthPos = pos;
        b.payload = pos + 8;
        b.end = b.payload + len;
        b.version = quint8(data[pos + 6]);
        b.type = quint8(data[pos + 7]);
        if (b.end > data.size())
            break;
        out.append(b);
        pos = b.end;
    }
    return out;
}

// Layout of a scene item block: id, the end of field 4 (where deleted_length starts) and the value sub-block.
struct ItemLayout {
    bool ok = false;
    CrdtId id;
    qsizetype afterRight = 0;
    bool hasValue = false;
    qsizetype valueStart = 0; // first byte inside the field-6 sub-block (the item type byte)
    qsizetype valueEnd = 0;
};
ItemLayout layoutOf(const QByteArray &data, const BlockInfo &blk)
{
    ItemLayout L;
    Reader b(data);
    b.seek(blk.payload);
    b.setEnd(blk.end);
    b.id(1);
    L.id = b.id(2);
    b.id(3);
    b.id(4);
    L.afterRight = b.pos();
    b.int32(5);
    if (!b.ok())
        return L;
    if (b.peekTag(6, TagLength4)) {
        b.tag(6, TagLength4);
        const quint32 len = b.u32();
        L.valueStart = b.pos();
        L.valueEnd = L.valueStart + len;
        L.hasValue = L.valueEnd <= blk.end;
    }
    L.ok = b.ok();
    return L;
}
} // namespace

QByteArray deleteItems(const QByteArray &data, const QSet<CrdtId> &ids, int *changed)
{
    if (changed) *changed = 0;
    if (!data.startsWith("reMarkable .lines file, version=6"))
        return data;
    QByteArray out = data.left(kHeaderSize);
    qsizetype copied = kHeaderSize;
    int n = 0;
    for (const BlockInfo &blk : scanBlocks(data)) {
        if (blk.type != 0x05 && blk.type != 0x03 && blk.type != 0x04 && blk.type != 0x0F)
            continue;
        const ItemLayout L = layoutOf(data, blk);
        if (!L.ok || !L.hasValue || !ids.contains(L.id))
            continue;
        out.append(data.mid(copied, blk.lengthPos - copied));
        QByteArray payload = data.mid(blk.payload, L.afterRight - blk.payload);
        payload.append(char(0x54)); // tag of field 5 (u32): deleted_length
        const char one[4] = {1, 0, 0, 0};
        payload.append(one, 4);
        QByteArray head = data.mid(blk.lengthPos, 8);
        qToLittleEndian(quint32(payload.size()), head.data());
        out.append(head);
        out.append(payload);
        copied = blk.end;
        ++n;
    }
    out.append(data.mid(copied));
    if (changed) *changed = n;
    return n ? out : data;
}

QByteArray transformStrokes(const QByteArray &data, const QSet<CrdtId> &ids,
                            const std::function<PointXform(float, float)> &fn, int *changed)
{
    if (changed) *changed = 0;
    if (!data.startsWith("reMarkable .lines file, version=6"))
        return data;
    QByteArray out = data;
    int n = 0;
    for (const BlockInfo &blk : scanBlocks(data)) {
        if (blk.type != 0x05 && blk.type != 0x0F)
            continue;
        const ItemLayout L = layoutOf(data, blk);
        if (!L.ok || !L.hasValue || !ids.contains(L.id))
            continue;
        if (blk.type == 0x0F) { // image: move the corners, keep the texture coordinates
            Reader b(data);
            b.seek(L.valueStart);
            b.setEnd(L.valueEnd);
            b.u8();
            b.beginSub(1);
            b.endSub();
            b.id(2);
            b.beginSub(3);
            const quint64 count = b.varuint();
            for (quint64 i = 0; i + 3 < count && b.ok(); i += 4) {
                char *d = out.data() + b.pos();
                const float x = b.f32(), y = b.f32();
                b.f32();
                b.f32();
                if (!b.ok())
                    break;
                const PointXform t = fn(x, y);
                std::memcpy(d, &t.x, 4);
                std::memcpy(d + 4, &t.y, 4);
            }
            ++n;
            continue;
        }
        Reader b(data);
        b.seek(L.valueStart);
        b.setEnd(L.valueEnd);
        b.u8();
        b.int32(1);
        b.int32(2);
        b.dbl(3);
        b.flt(4);
        const qsizetype e = b.beginSub(5);
        if (!b.ok())
            continue;
        const int pointSize = blk.version >= 2 ? 14 : 24;
        for (qsizetype p = b.pos(); p + pointSize <= e; p += pointSize) {
            char *d = out.data() + p;
            float x, y;
            std::memcpy(&x, d, 4);
            std::memcpy(&y, d + 4, 4);
            const PointXform t = fn(x, y);
            std::memcpy(d, &t.x, 4);
            std::memcpy(d + 4, &t.y, 4);
            if (blk.version >= 2) {
                const quint16 w = qFromLittleEndian<quint16>(d + 10);
                qToLittleEndian(quint16(qBound(0.0, w * double(t.widthScale), 65535.0)), d + 10);
            } else {
                float w;
                std::memcpy(&w, d + 16, 4);
                w *= t.widthScale;
                std::memcpy(d + 16, &w, 4);
            }
        }
        ++n;
    }
    if (changed) *changed = n;
    return out;
}

QList<QByteArray> extractStrokeBlocks(const QByteArray &data, const QSet<CrdtId> &ids)
{
    QList<QByteArray> out;
    if (!data.startsWith("reMarkable .lines file, version=6"))
        return out;
    for (const BlockInfo &blk : scanBlocks(data)) {
        if (blk.type != 0x05 && blk.type != 0x0F)
            continue;
        const ItemLayout L = layoutOf(data, blk);
        if (L.ok && L.hasValue && ids.contains(L.id))
            out.append(data.mid(blk.lengthPos, blk.end - blk.lengthPos));
    }
    return out;
}

namespace {
void appendId(QByteArray &o, int field, const CrdtId &id)
{
    o.append(char((field << 4) | 0xF));
    o.append(char(id.part1));
    quint64 v = id.part2;
    do {
        char c = char(v & 0x7F);
        v >>= 7;
        if (v)
            c |= char(0x80);
        o.append(c);
    } while (v);
}
} // namespace

QByteArray insertStrokeBlocks(const QByteArray &data, const QList<QByteArray> &blocks, const CrdtId &parent,
                              const CrdtId &lastLeft, QSet<CrdtId> *newIds)
{
    if (newIds) newIds->clear();
    if (blocks.isEmpty() || !data.startsWith("reMarkable .lines file, version=6"))
        return data;
    QHash<int, quint64> maxId;
    for (const BlockInfo &blk : scanBlocks(data)) {
        if (blk.type != 0x05 && blk.type != 0x03 && blk.type != 0x0F)
            continue;
        const ItemLayout L = layoutOf(data, blk);
        if (L.ok)
            maxId[L.id.part1] = qMax(maxId.value(L.id.part1), L.id.part2);
    }
    QByteArray out = data;
    CrdtId left = lastLeft;
    for (const QByteArray &src : blocks) {
        BlockInfo b;
        b.lengthPos = 0;
        b.payload = 8;
        b.end = src.size();
        const ItemLayout L = layoutOf(src, b);
        if (!L.ok || !L.hasValue)
            continue;
        CrdtId id;
        id.part1 = L.id.part1 ? L.id.part1 : 1;
        id.part2 = ++maxId[id.part1];
        QByteArray payload;
        appendId(payload, 1, parent);
        appendId(payload, 2, id);
        appendId(payload, 3, left);
        appendId(payload, 4, CrdtId{});
        payload.append(char(0x54));
        payload.append(4, char(0));
        payload.append(src.mid(L.valueStart - 5, 5 + (L.valueEnd - L.valueStart)));
        QByteArray head = src.left(8);
        qToLittleEndian(quint32(payload.size()), head.data());
        out.append(head);
        out.append(payload);
        left = id;
        if (newIds) newIds->insert(id);
    }
    return out;
}
// ---------------------------------------------------------------------------------------------
// Typed text model: reading and writing the root text block

int TextModel::liveCount() const
{
    int n = 0;
    for (const TextChar &c : chars)
        if (!c.deleted && !c.isFormat)
            ++n;
    return n;
}

QString TextModel::text() const
{
    QString s;
    for (const TextChar &c : chars)
        if (!c.deleted && !c.isFormat)
            s.append(c.ch);
    return s;
}

int TextModel::rawIndexOfLive(int live) const
{
    int n = 0;
    for (int i = 0; i < chars.size(); ++i) {
        if (chars[i].deleted || chars[i].isFormat)
            continue;
        if (n == live)
            return i;
        ++n;
    }
    return int(chars.size());
}

namespace {
// Key (id of the newline that starts it, {0,0} for the first) of the paragraph containing a live position.
CrdtId paragraphKeyAt(const TextModel &m, int liveIndex)
{
    CrdtId key{0, 0};
    int n = 0;
    for (const TextChar &c : m.chars) {
        if (c.deleted || c.isFormat)
            continue;
        if (n >= liveIndex)
            break;
        if (c.ch == QLatin1Char('\n'))
            key = c.id;
        ++n;
    }
    return key;
}
} // namespace

int TextModel::paragraphStyleAt(int liveIndex) const
{
    const auto it = styles.constFind(paragraphKeyAt(*this, liveIndex));
    return it == styles.cend() ? 1 : it->code;
}

void TextModel::insertText(int liveIndex, const QString &s, const CrdtId &firstId)
{
    if (s.isEmpty())
        return;
    liveIndex = qBound(0, liveIndex, liveCount());
    const int style = paragraphStyleAt(liveIndex);
    const int raw = liveIndex == 0 ? 0 : rawIndexOfLive(liveIndex - 1) + 1;
    for (int i = 0; i < s.size(); ++i) {
        TextChar c;
        c.id = CrdtId{firstId.part1, firstId.part2 + quint64(i)};
        c.ch = s.at(i);
        chars.insert(raw + i, c);
        if (c.ch == QLatin1Char('\n')) {
            TextStyleEntry e;
            e.ts = firstId;
            // a new paragraph continues lists and checkboxes; headings are followed by plain text
            e.code = (style == 6 || style == 7) ? 6 : (style == 2 || style == 3 || style == 0) ? 1 : style;
            styles.insert(c.id, e);
        }
    }
}

void TextModel::erase(int liveStart, int liveEnd)
{
    int n = 0;
    for (TextChar &c : chars) {
        if (c.deleted || c.isFormat)
            continue;
        if (n >= liveStart && n < liveEnd)
            c.deleted = true;
        ++n;
    }
}

// xochitl only accepts a bold/italic span whose end mark has the id right after its start mark, so the
// marks of a style are never edited one by one: they are all replaced by one new pair per span.
void TextModel::restyle(int bit, int liveStart, int liveEnd, bool on, quint8 author, quint64 &counter)
{
    const quint32 onCode = bit == 1 ? 1 : 3, offCode = onCode + 1;
    QList<bool> flags;
    bool state = false;
    for (TextChar &c : chars) {
        if (c.deleted)
            continue;
        if (!c.isFormat) {
            flags.append(state);
        } else if (c.format == onCode || c.format == offCode) {
            state = c.format == onCode;
            c.deleted = true;
            c.isFormat = false;
            c.format = 0;
        }
    }
    for (int i = qMax(0, liveStart); i < liveEnd && i < flags.size(); ++i)
        flags[i] = on;

    auto insertMark = [&](int raw, quint32 code, quint64 id) {
        TextChar mark;
        mark.id = CrdtId{author, id};
        mark.isFormat = true;
        mark.format = code;
        chars.insert(raw, mark);
    };
    // back to front, so the live indices still to be used stay valid
    for (int end = int(flags.size()); end > 0; --end) {
        if (!flags[end - 1])
            continue;
        int start = end - 1;
        while (start > 0 && flags[start - 1])
            --start;
        insertMark(rawIndexOfLive(end - 1) + 1, offCode, counter + 1);
        insertMark(rawIndexOfLive(start), onCode, counter);
        counter += 2;
        end = start + 1;
    }
}

void TextModel::setParagraphStyle(int liveIndex, int code, const CrdtId &stamp)
{
    TextStyleEntry e;
    e.ts = stamp;
    e.code = code;
    styles.insert(paragraphKeyAt(*this, liveIndex), e);
}

bool readTextModel(const QByteArray &data, TextModel &out)
{
    out = TextModel();
    if (!data.startsWith("reMarkable .lines file, version=6"))
        return false;
    for (const BlockInfo &blk : scanBlocks(data)) {
        if (blk.type != 0x07)
            continue;
        Reader b(data);
        b.seek(blk.payload);
        b.setEnd(blk.end);
        return readTextBlock(b, out);
    }
    return true; // no text block yet: empty model with present = false
}

namespace {
void appendVarUint(QByteArray &o, quint64 v)
{
    do {
        char c = char(v & 0x7F);
        v >>= 7;
        if (v)
            c |= char(0x80);
        o.append(c);
    } while (v);
}
void appendSub(QByteArray &o, int field, const QByteArray &content)
{
    o.append(char((field << 4) | 0xC));
    char len[4];
    qToLittleEndian(quint32(content.size()), len);
    o.append(len, 4);
    o.append(content);
}
void appendU32(QByteArray &o, int field, quint32 v)
{
    o.append(char((field << 4) | 0x4));
    char b[4];
    qToLittleEndian(v, b);
    o.append(b, 4);
}
void appendF32(QByteArray &o, int field, float f)
{
    quint32 v;
    std::memcpy(&v, &f, 4);
    appendU32(o, field, v);
}
void appendF64(QByteArray &o, double d)
{
    quint64 v;
    std::memcpy(&v, &d, 8);
    char b[8];
    qToLittleEndian(v, b);
    o.append(b, 8);
}
void appendRawId(QByteArray &o, const CrdtId &id)
{
    o.append(char(id.part1));
    appendVarUint(o, id.part2);
}
} // namespace

QByteArray writeTextModel(const QByteArray &data, const TextModel &m)
{
    // group characters into items: contiguous ids with the same state and format
    struct Item { CrdtId id; QString text; int length = 0; bool deleted = false, isFormat = false; quint32 format = 0; };
    QList<Item> items;
    for (const TextChar &c : m.chars) {
        if (!items.isEmpty()) {
            Item &it = items.last();
            const bool contiguous = it.id.part1 == c.id.part1 && it.id.part2 + quint64(it.length) == c.id.part2;
            if (contiguous && !c.isFormat && !it.isFormat && c.deleted == it.deleted && c.format == it.format) {
                it.length++;
                if (!c.deleted)
                    it.text.append(c.ch);
                continue;
            }
        }
        Item it;
        it.id = c.id;
        it.length = 1;
        it.deleted = c.deleted;
        it.isFormat = c.isFormat;
        it.format = c.format;
        if (!c.deleted && !c.isFormat)
            it.text = QString(c.ch);
        items.append(it);
    }
    QByteArray list;
    appendVarUint(list, quint64(items.size()));
    CrdtId prevLast{0, 0};
    for (const Item &it : std::as_const(items)) {
        QByteArray body;
        appendId(body, 2, it.id);
        appendId(body, 3, prevLast);
        appendId(body, 4, CrdtId{0, 0});
        appendU32(body, 5, it.deleted ? quint32(it.length) : 0);
        if (!it.deleted) {
            QByteArray str;
            const QByteArray utf8 = it.text.toUtf8();
            appendVarUint(str, quint64(utf8.size()));
            str.append(char(utf8.size() == it.text.size() ? 1 : 0));
            str.append(utf8);
            if (it.isFormat || it.format)
                appendU32(str, 2, it.format);
            appendSub(body, 6, str);
        }
        QByteArray wrapped;
        appendSub(wrapped, 0, body);
        list.append(wrapped);
        prevLast = CrdtId{it.id.part1, it.id.part2 + quint64(it.length) - 1};
    }
    QByteArray itemsSub;
    {
        QByteArray inner;
        appendSub(inner, 1, list);
        appendSub(itemsSub, 1, inner);
    }
    QByteArray stylesList;
    appendVarUint(stylesList, quint64(m.styles.size()));
    for (auto it = m.styles.cbegin(); it != m.styles.cend(); ++it) {
        appendRawId(stylesList, it.key());
        appendId(stylesList, 1, it.value().ts);
        QByteArray v;
        v.append(char(it.value().marker));
        v.append(char(it.value().code));
        appendSub(stylesList, 2, v);
    }
    QByteArray stylesSub;
    {
        QByteArray inner;
        appendSub(inner, 1, stylesList);
        appendSub(stylesSub, 2, inner);
    }
    QByteArray textSub = itemsSub + stylesSub;

    QByteArray payload;
    appendId(payload, 1, m.blockId);
    appendSub(payload, 2, textSub);
    QByteArray pos;
    appendF64(pos, m.x);
    appendF64(pos, m.y);
    appendSub(payload, 3, pos);
    appendF32(payload, 4, float(m.width));

    QByteArray block(8, char(0));
    qToLittleEndian(quint32(payload.size()), block.data());
    block[4] = 0;
    block[5] = 0; // min version
    block[6] = 1; // current version
    block[7] = char(0x07);
    block.append(payload);

    QByteArray base = data.isEmpty() ? blankPage() : data;
    for (const BlockInfo &blk : scanBlocks(base)) {
        if (blk.type == 0x07) {
            QByteArray out = base.left(blk.lengthPos);
            out.append(block);
            out.append(base.mid(blk.end));
            return out;
        }
    }
    base.append(block);
    return base;
}

quint64 nextCounter(const QByteArray &data, int author)
{
    Scene s;
    readSceneData(data, s, nullptr);
    return qMax<quint64>(s.maxIds.value(author), 1) + 1;
}


// ---------------------------------------------------------------------------------------------
// Layers (scene tree nodes)

namespace {
void appendBool(QByteArray &o, int field, bool v)
{
    o.append(char((field << 4) | 0x1));
    o.append(char(v ? 1 : 0));
}
QByteArray makeBlock(int type, int minVer, int curVer, const QByteArray &payload)
{
    QByteArray b(8, char(0));
    qToLittleEndian(quint32(payload.size()), b.data());
    b[5] = char(minVer);
    b[6] = char(curVer);
    b[7] = char(type);
    b.append(payload);
    return b;
}
QByteArray labelField(const QString &label)
{
    const QByteArray utf8 = label.toUtf8();
    QByteArray str;
    appendVarUint(str, quint64(utf8.size()));
    str.append(char(utf8.size() == label.size() ? 1 : 0));
    str.append(utf8);
    QByteArray f;
    appendSub(f, 2, str);
    return f;
}
} // namespace

// ---------------------------------------------------------------------------------------------
// Drawing

namespace {
constexpr double kTwoPi = 6.283185307179586;
double distToSegment(const QPointF &p, const QPointF &a, const QPointF &b)
{
    const QPointF d = b - a;
    const double len2 = QPointF::dotProduct(d, d);
    double t = len2 > 0 ? QPointF::dotProduct(p - a, d) / len2 : 0;
    t = std::clamp(t, 0.0, 1.0);
    const QPointF q = a + d * t - p;
    return std::sqrt(QPointF::dotProduct(q, q));
}
double segmentDistance(const QPointF &a, const QPointF &b, const QPointF &c, const QPointF &d)
{
    if (QLineF(a, b).intersects(QLineF(c, d), nullptr) == QLineF::BoundedIntersection)
        return 0;
    return std::min({distToSegment(a, c, d), distToSegment(b, c, d), distToSegment(c, a, b), distToSegment(d, a, b)});
}
} // namespace

bool strokeTouches(const Stroke &stroke, const QPointF &a, const QPointF &b, double radius)
{
    if (stroke.points.isEmpty())
        return false;
    const QRectF hit = QRectF(a, b).normalized().adjusted(-radius, -radius, radius, radius);
    if (!stroke.bounds().intersects(hit))
        return false;
    if (stroke.points.size() == 1) {
        const QPointF p(stroke.points[0].x, stroke.points[0].y);
        return distToSegment(p, a, b) <= radius + stroke.points[0].width / 2;
    }
    for (int i = 1; i < stroke.points.size(); ++i) {
        const Point &p0 = stroke.points[i - 1], &p1 = stroke.points[i];
        const double reach = radius + std::max(p0.width, p1.width) / 2;
        if (segmentDistance(QPointF(p0.x, p0.y), QPointF(p1.x, p1.y), a, b) <= reach)
            return true;
    }
    return false;
}

QByteArray insertStroke(const QByteArray &data, const Stroke &stroke, const CrdtId &parent, const CrdtId &lastLeft,
                        int author, CrdtId *newId)
{
    if (newId) *newId = CrdtId{};
    if (!data.startsWith("reMarkable .lines file, version=6") || stroke.points.isEmpty() || author <= 0 || author > 255)
        return data;
    const CrdtId id{quint8(author), nextCounter(data, author)};

    QByteArray points;
    for (const Point &p : stroke.points) {
        char raw[14];
        qToLittleEndian(p.x, raw);
        qToLittleEndian(p.y, raw + 4);
        qToLittleEndian(quint16(std::clamp(std::lround(p.speed * 4.0), 0L, 65535L)), raw + 8);
        qToLittleEndian(quint16(std::clamp(std::lround(p.width * 4.0), 0L, 65535L)), raw + 10);
        double turn = std::fmod(double(p.direction), kTwoPi);
        if (turn < 0)
            turn += kTwoPi;
        raw[12] = char(quint8(std::lround(turn * 255.0 / (kTwoPi)) % 256));
        raw[13] = char(quint8(std::clamp(std::lround(p.pressure * 255.0), 0L, 255L)));
        points.append(raw, 14);
    }

    QByteArray value;
    value.append(char(0x03)); // item type: line
    appendU32(value, 1, quint32(stroke.tool));
    appendU32(value, 2, quint32(stroke.color));
    value.append(char((3 << 4) | 0x8));
    appendF64(value, stroke.thicknessScale);
    appendF32(value, 4, 0.0f); // starting length
    appendSub(value, 5, points);
    appendId(value, 6, CrdtId{0, 1}); // timestamp, as rmscene writes it
    if (stroke.argb) { // field 8 needs a two-byte tag
        appendVarUint(value, (8 << 4) | 0x4);
        char raw[4];
        qToLittleEndian(quint32(*stroke.argb), raw);
        value.append(raw, 4);
    }

    QByteArray payload;
    appendId(payload, 1, parent);
    appendId(payload, 2, id);
    appendId(payload, 3, lastLeft);
    appendId(payload, 4, CrdtId{0, 0});
    appendU32(payload, 5, 0);
    appendSub(payload, 6, value);
    if (newId) *newId = id;
    return data + makeBlock(0x05, 2, 2, payload);
}

QByteArray setNodeProps(const QByteArray &data, const CrdtId &node, const QString *label, const bool *visible)
{
    if (!data.startsWith("reMarkable .lines file, version=6"))
        return data;
    for (const BlockInfo &blk : scanBlocks(data)) {
        if (blk.type != 0x02)
            continue;
        Reader b(data);
        b.seek(blk.payload);
        b.setEnd(blk.end);
        if (!(b.id(1) == node))
            continue;
        const qsizetype s2 = b.pos();
        const qsizetype e2 = b.beginSub(2);
        const qsizetype inner2 = b.pos();
        b.id(1);
        const qsizetype afterTs2 = b.pos();
        b.endSub();
        const qsizetype s3 = b.pos();
        b.beginSub(3);
        b.id(1);
        const qsizetype boolTag = b.pos();
        if (!b.ok() || !b.peekTag(2, TagByte1))
            return data;
        Q_UNUSED(s3)
        QByteArray payload = data.mid(blk.payload, s2 - blk.payload);
        if (label) {
            QByteArray inner = data.mid(inner2, afterTs2 - inner2);
            inner.append(labelField(*label));
            appendSub(payload, 2, inner);
        } else {
            payload.append(data.mid(s2, e2 - s2));
        }
        QByteArray rest = data.mid(e2, blk.end - e2);
        if (visible)
            rest[boolTag + 1 - e2] = char(*visible ? 1 : 0);
        payload.append(rest);
        QByteArray out = data.left(blk.lengthPos);
        out.append(makeBlock(0x02, quint8(data[blk.lengthPos + 5]), blk.version, payload));
        out.append(data.mid(blk.end));
        return out;
    }
    return data;
}

QByteArray blankPage()
{
    QByteArray out("reMarkable .lines file, version=6");
    out.append(QByteArray(kHeaderSize - out.size(), ' '));

    // 0x09: author table (this client is author 1)
    QByteArray author;
    appendVarUint(author, 16);
    author.append(QUuid::createUuid().toRfc4122());
    author.append(char(1)).append(char(0));
    QByteArray authors;
    appendVarUint(authors, 1);
    appendSub(authors, 0, author);
    out.append(makeBlock(0x09, 1, 1, authors));

    // 0x00: migration info
    QByteArray migration;
    appendId(migration, 1, CrdtId{1, 1});
    appendBool(migration, 2, true);
    appendBool(migration, 3, false);
    out.append(makeBlock(0x00, 1, 1, migration));

    // 0x0A: page info (load/merge/text counters)
    QByteArray info;
    appendU32(info, 1, 1);
    for (int field = 2; field <= 5; ++field)
        appendU32(info, field, 0);
    out.append(makeBlock(0x0A, 0, 1, info));

    // root node (0,1) with an empty name, then "Layer 1" = (0,11)
    const CrdtId root{0, 1}, layer{0, 11};
    auto node = [](const CrdtId &id, const CrdtId &ts, const QString &label) {
        QByteArray n;
        appendId(n, 1, id);
        QByteArray name;
        appendId(name, 1, ts);
        name.append(labelField(label));
        appendSub(n, 2, name);
        QByteArray vis;
        appendId(vis, 1, CrdtId{0, 0});
        appendBool(vis, 2, true);
        appendSub(n, 3, vis);
        return makeBlock(0x02, 1, 2, n);
    };
    QByteArray tree;
    appendId(tree, 1, layer);
    appendId(tree, 2, CrdtId{0, 0});
    appendBool(tree, 3, true);
    QByteArray parent;
    appendId(parent, 1, root);
    appendSub(tree, 4, parent);
    out.append(makeBlock(0x01, 1, 1, tree));
    out.append(node(root, CrdtId{0, 0}, QString()));
    out.append(node(layer, CrdtId{0, 12}, QStringLiteral("Layer 1")));

    QByteArray item;
    appendId(item, 1, root);
    appendId(item, 2, CrdtId{0, 13});
    appendId(item, 3, CrdtId{0, 0});
    appendId(item, 4, CrdtId{0, 0});
    appendU32(item, 5, 0);
    QByteArray value;
    value.append(char(0x02));
    appendId(value, 2, layer);
    appendSub(item, 6, value);
    out.append(makeBlock(0x04, 1, 1, item));
    return out;
}

namespace {
QByteArray lwwRaw(int field, const CrdtId &ts, const QByteArray &value)
{
    QByteArray inner;
    appendId(inner, 1, ts);
    appendSub(inner, 2, value);
    QByteArray f;
    appendSub(f, field, inner);
    return f;
}
} // namespace

QByteArray declareImage(const QByteArray &data, const QByteArray &asset, const QString &file)
{
    if (!data.startsWith("reMarkable .lines file, version=6") || asset.size() != 16)
        return data;
    const CrdtId ts{1, nextCounter(data, 1)};
    QByteArray entry = asset;
    QByteArray name;
    appendId(name, 1, ts);
    name.append(labelField(file));
    appendSub(entry, 1, name);
    entry.append(lwwRaw(2, ts, QByteArray("\x11\x00", 2)));
    QByteArray wrapped;
    appendSub(wrapped, 0, entry);

    qsizetype insertAt = data.size();
    for (const BlockInfo &blk : scanBlocks(data)) {
        if (blk.type == 0x01 && insertAt == data.size())
            insertAt = blk.lengthPos; // a new table goes in front of the scene tree
        if (blk.type != 0x0E)
            continue;
        Reader b(data);
        b.seek(blk.payload);
        b.setEnd(blk.end);
        const qsizetype e = b.beginSub(1);
        const quint64 count = b.varuint();
        if (!b.ok())
            return data;
        const QByteArray entries = data.mid(b.pos(), e - b.pos());
        if (entries.contains(asset))
            return data;
        QByteArray list;
        appendVarUint(list, count + 1);
        list.append(entries).append(wrapped);
        QByteArray payload;
        appendSub(payload, 1, list);
        payload.append(data.mid(e, blk.end - e));
        QByteArray out = data.left(blk.lengthPos);
        out.append(makeBlock(0x0E, 3, 3, payload));
        out.append(data.mid(blk.end));
        return out;
    }
    QByteArray list;
    appendVarUint(list, 1);
    list.append(wrapped);
    QByteArray payload;
    appendSub(payload, 1, list);
    QByteArray out = data;
    out.insert(insertAt, makeBlock(0x0E, 3, 3, payload));
    return out;
}

QByteArray insertImageItem(const QByteArray &data, const QByteArray &asset, const QRectF &rect, const CrdtId &parent,
                           const CrdtId &lastLeft, CrdtId *newId)
{
    if (!data.startsWith("reMarkable .lines file, version=6") || asset.size() != 16)
        return data;
    const CrdtId id{1, nextCounter(data, 1)}, ts{1, id.part2 + 1};
    QByteArray value;
    value.append(char(0x07));
    value.append(lwwRaw(1, ts, asset));
    appendId(value, 2, ts);
    QByteArray vertices;
    appendVarUint(vertices, 16);
    const QPointF corner[4] = {rect.topLeft(), rect.topRight(), rect.bottomRight(), rect.bottomLeft()};
    const float uv[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    for (int i = 0; i < 4; ++i) {
        for (float f : {float(corner[i].x()), float(corner[i].y()), uv[i][0], uv[i][1]}) {
            char raw[4];
            qToLittleEndian(f, raw);
            vertices.append(raw, 4);
        }
    }
    appendSub(value, 3, vertices);
    QByteArray indices;
    appendVarUint(indices, 6);
    for (quint32 i : {0u, 1u, 2u, 2u, 3u, 0u}) {
        char raw[4];
        qToLittleEndian(i, raw);
        indices.append(raw, 4);
    }
    appendSub(value, 4, indices);

    QByteArray payload;
    appendId(payload, 1, parent);
    appendId(payload, 2, id);
    appendId(payload, 3, lastLeft);
    appendId(payload, 4, CrdtId{0, 0});
    appendU32(payload, 5, 0);
    appendSub(payload, 6, value);
    if (newId) *newId = id;
    return data + makeBlock(0x0F, 2, 2, payload);
}

// Appends a new empty layer as the last child of the scene root. Returns the new bytes; node = its group id.
QByteArray addLayerBlocks(const QByteArray &data, const CrdtId &lastItemId, const QString &label, CrdtId *node)
{
    if (!data.startsWith("reMarkable .lines file, version=6"))
        return data;
    Scene s;
    readSceneData(data, s, nullptr);
    // layer nodes and their items use author 0 in the files written by xochitl
    quint64 c = qMax<quint64>(s.maxIds.value(0), 1);
    const CrdtId nodeId{0, ++c}, ts{0, ++c}, itemId{0, ++c};
    QByteArray tree;
    appendId(tree, 1, nodeId);
    appendId(tree, 2, CrdtId{0, 0});
    appendBool(tree, 3, true);
    QByteArray parent;
    appendId(parent, 1, CrdtId{0, 1});
    appendSub(tree, 4, parent);
    QByteArray tn;
    appendId(tn, 1, nodeId);
    QByteArray name;
    appendId(name, 1, ts);
    name.append(labelField(label));
    appendSub(tn, 2, name);
    QByteArray vis;
    appendId(vis, 1, CrdtId{0, 0});
    appendBool(vis, 2, true);
    appendSub(tn, 3, vis);
    QByteArray item;
    appendId(item, 1, CrdtId{0, 1});
    appendId(item, 2, itemId);
    appendId(item, 3, lastItemId);
    appendId(item, 4, CrdtId{0, 0});
    appendU32(item, 5, 0);
    QByteArray val;
    val.append(char(0x02));
    appendId(val, 2, nodeId);
    appendSub(item, 6, val);
    QByteArray out = data;
    out.append(makeBlock(0x01, 1, 1, tree));
    out.append(makeBlock(0x02, 1, 2, tn));
    out.append(makeBlock(0x04, 1, 1, item));
    if (node) *node = nodeId;
    return out;
}

// Self-check used by tests: rebuilds the three blocks of the first layer and compares with the file.
bool layerBlocksMatchTemplate(const QByteArray &data)
{
    Scene s;
    readSceneData(data, s, nullptr);
    if (s.layers.isEmpty() || s.layers[0]->id.part2 == quint64(-1))
        return false;
    const Group &g = *s.layers[0];
    int found = 0, matched = 0;
    for (const BlockInfo &blk : scanBlocks(data)) {
        Reader b(data);
        b.seek(blk.payload);
        b.setEnd(blk.end);
        QByteArray rebuilt;
        if (blk.type == 0x02) {
            if (!(b.id(1) == g.id))
                continue;
            QByteArray tn;
            appendId(tn, 1, g.id);
            b.beginSub(2);
            const CrdtId ts = b.id(1);
            b.endSub();
            QByteArray name;
            appendId(name, 1, ts);
            name.append(labelField(g.label));
            appendSub(tn, 2, name);
            QByteArray vis;
            appendId(vis, 1, CrdtId{0, 0});
            appendBool(vis, 2, g.visible);
            appendSub(tn, 3, vis);
            rebuilt = makeBlock(0x02, 1, blk.version, tn);
        } else if (blk.type == 0x01) {
            if (!(b.id(1) == g.id))
                continue;
            QByteArray tree;
            appendId(tree, 1, g.id);
            appendId(tree, 2, CrdtId{0, 0});
            appendBool(tree, 3, true);
            QByteArray parent;
            appendId(parent, 1, CrdtId{0, 1});
            appendSub(tree, 4, parent);
            rebuilt = makeBlock(0x01, 1, blk.version, tree);
        } else if (blk.type == 0x04) {
            const ItemLayout L = layoutOf(data, blk);
            Reader r(data);
            r.seek(L.valueStart);
            r.setEnd(L.valueEnd);
            r.u8();
            if (!L.ok || !(r.id(2) == g.id))
                continue;
            Reader h(data);
            h.seek(blk.payload);
            h.setEnd(blk.end);
            const CrdtId parent = h.id(1);
            h.id(2);
            const CrdtId left = h.id(3);
            QByteArray item;
            appendId(item, 1, parent);
            appendId(item, 2, L.id);
            appendId(item, 3, left);
            appendId(item, 4, CrdtId{0, 0});
            appendU32(item, 5, 0);
            QByteArray val;
            val.append(char(0x02));
            appendId(val, 2, g.id);
            appendSub(item, 6, val);
            rebuilt = makeBlock(0x04, 1, blk.version, item);
        } else {
            continue;
        }
        ++found;
        if (rebuilt.mid(8) == data.mid(blk.payload, blk.end - blk.payload))
            ++matched;
        else
            qCWarning(lcLines) << "layer template mismatch, type" << blk.type << rebuilt.mid(8).toHex() << data.mid(blk.payload, blk.end - blk.payload).toHex();
    }
    return found == 3 && matched == 3;
}


// Rewrites the left neighbour of the given group items so that they appear in the given order.
QByteArray reorderGroupItems(const QByteArray &data, const QList<CrdtId> &order)
{
    if (!data.startsWith("reMarkable .lines file, version=6") || order.size() < 2)
        return data;
    QHash<CrdtId, CrdtId> newLeft;
    for (int i = 0; i < order.size(); ++i)
        newLeft.insert(order[i], i == 0 ? CrdtId{0, 0} : order[i - 1]);
    QByteArray out = data.left(kHeaderSize);
    qsizetype copied = kHeaderSize;
    for (const BlockInfo &blk : scanBlocks(data)) {
        if (blk.type != 0x04)
            continue;
        Reader b(data);
        b.seek(blk.payload);
        b.setEnd(blk.end);
        const CrdtId parent = b.id(1);
        const CrdtId id = b.id(2);
        b.id(3);
        const CrdtId right = b.id(4);
        const qsizetype rest = b.pos();
        if (!b.ok() || !newLeft.contains(id))
            continue;
        QByteArray payload;
        appendId(payload, 1, parent);
        appendId(payload, 2, id);
        appendId(payload, 3, newLeft.value(id));
        appendId(payload, 4, right);
        payload.append(data.mid(rest, blk.end - rest));
        out.append(data.mid(copied, blk.lengthPos - copied));
        QByteArray head = data.mid(blk.lengthPos, 8);
        qToLittleEndian(quint32(payload.size()), head.data());
        out.append(head);
        out.append(payload);
        copied = blk.end;
    }
    out.append(data.mid(copied));
    return out;
}

// ---------------------------------------------------------------------------------------------
// Three-way merge of a page. Every scene item and text character has an id, so two sets of edits made
// from the same base combine by rule, with no conflict: what one side added or changed is taken, a
// deletion beats a change, and when both changed the same thing the remote one wins.

namespace {

struct MergeBlock {
    QByteArray key;
    QByteArray bytes; // the whole block, header included
    int type = 0;
    CrdtId item;      // scene item blocks only
    bool deleted = false;
};

bool isItemType(int t) { return t == 0x03 || t == 0x04 || t == 0x05 || t == 0x06 || t == 0x08 || t == 0x0F; }
QByteArray idKey(const CrdtId &id) { return QByteArray::number(id.part1) + ':' + QByteArray::number(id.part2); }

QList<MergeBlock> mergeBlocks(const QByteArray &data)
{
    QList<MergeBlock> out;
    for (const BlockInfo &blk : scanBlocks(data)) {
        MergeBlock m;
        m.type = blk.type;
        m.bytes = data.mid(blk.lengthPos, blk.end - blk.lengthPos);
        Reader b(data);
        b.seek(blk.payload);
        b.setEnd(blk.end);
        if (isItemType(blk.type)) {
            const CrdtId parent = b.id(1);
            m.item = b.id(2);
            b.id(3);
            b.id(4);
            m.deleted = b.int32(5) > 0;
            m.key = "i" + idKey(parent) + "/" + idKey(m.item);
        } else if (blk.type == 0x01 || blk.type == 0x02) {
            m.key = QByteArray(blk.type == 0x01 ? "t" : "n") + idKey(b.id(1));
        } else {
            m.key = "s" + QByteArray::number(blk.type);
        }
        out.append(m);
    }
    return out;
}

QHash<QByteArray, MergeBlock> byKey(const QList<MergeBlock> &blocks)
{
    QHash<QByteArray, MergeBlock> h;
    for (const MergeBlock &b : blocks)
        h.insert(b.key, b);
    return h;
}

using IdMap = QHash<CrdtId, CrdtId>;

// Renumbers the ids a block refers to (its own, its neighbours', the layer it creates or names).
QByteArray remapBlock(const MergeBlock &m, const IdMap &map)
{
    const bool item = isItemType(m.type);
    if (map.isEmpty() || (!item && m.type != 0x01 && m.type != 0x02))
        return m.bytes;
    const QByteArray payload = m.bytes.mid(8);
    Reader b(payload);
    auto mapped = [&](const CrdtId &id) { return map.value(id, id); };
    QByteArray out;
    if (item) {
        for (int field = 1; field <= 4; ++field)
            appendId(out, field, mapped(b.id(field)));
        const qsizetype rest = b.pos();
        QByteArray tail = payload.mid(rest);
        if (m.type == 0x04) { // the value names the layer's node
            Reader v(payload);
            v.seek(rest);
            v.int32(5);
            if (v.ok() && v.peekTag(6, TagLength4)) {
                v.beginSub(6);
                const quint8 kind = v.u8();
                const CrdtId node = v.id(2);
                if (v.ok()) {
                    QByteArray value(1, char(kind));
                    appendId(value, 2, mapped(node));
                    tail = payload.mid(rest, 5); // deleted_length
                    appendSub(tail, 6, value);
                }
            }
        }
        out.append(tail);
    } else {
        appendId(out, 1, mapped(b.id(1)));
        out.append(payload.mid(b.pos()));
    }
    if (!b.ok())
        return m.bytes;
    return makeBlock(m.type, quint8(m.bytes[5]), quint8(m.bytes[6]), out);
}

// id -> what it stands for
QHash<CrdtId, QByteArray> idsOf(const QList<MergeBlock> &blocks, const TextModel &text)
{
    QHash<CrdtId, QByteArray> out;
    for (const MergeBlock &b : blocks)
        if (isItemType(b.type))
            out.insert(b.item, b.bytes);
    for (const TextChar &c : text.chars)
        out.insert(c.id, QByteArray()); // characters alone say nothing: two people can type the same one
    return out;
}

TextModel mergeText(const TextModel &base, const TextModel &local, const TextModel &remote)
{
    TextModel out = remote.present ? remote : local;
    QSet<CrdtId> baseIds;
    for (const TextChar &c : base.chars)
        baseIds.insert(c.id);
    CrdtId previous{0, 0};
    for (const TextChar &c : local.chars) {
        auto indexOf = [&](const CrdtId &id) {
            for (int i = 0; i < out.chars.size(); ++i)
                if (out.chars[i].id == id)
                    return i;
            return -1;
        };
        const int at = indexOf(c.id);
        if (at >= 0) {
            if (c.deleted && !out.chars[at].deleted) {
                out.chars[at].deleted = true;
                out.chars[at].isFormat = false;
                out.chars[at].format = 0;
            }
        } else if (!baseIds.contains(c.id)) {
            out.chars.insert(previous.isNull() ? 0 : indexOf(previous) + 1, c);
        } else {
            continue; // the remote side dropped it for good
        }
        previous = c.id;
    }
    for (auto it = local.styles.cbegin(); it != local.styles.cend(); ++it) {
        const auto theirs = out.styles.constFind(it.key());
        const auto old = base.styles.constFind(it.key());
        const bool changed = old == base.styles.cend() || old->code != it->code;
        if (theirs == out.styles.cend() || (changed && theirs->ts < it->ts))
            out.styles.insert(it.key(), *it);
    }
    if (remote.x == base.x && remote.y == base.y && remote.width == base.width) {
        out.x = local.x;
        out.y = local.y;
        out.width = local.width;
    }
    out.present = true;
    return out;
}

// Image table: the union of both, one entry per asset.
QByteArray mergeImageTable(const QByteArray &local, const QByteArray &remote)
{
    auto entries = [](const QByteArray &block) {
        QList<QByteArray> out;
        const QByteArray payload = block.mid(8);
        Reader b(payload);
        b.beginSub(1);
        const quint64 n = b.varuint();
        for (quint64 i = 0; i < n && b.ok(); ++i) {
            const qsizetype start = b.pos();
            const qsizetype end = b.beginSub(0);
            b.endSub();
            if (b.ok())
                out.append(payload.mid(start, end - start));
        }
        return out;
    };
    QList<QByteArray> all = entries(remote);
    QSet<QByteArray> assets;
    for (const QByteArray &e : std::as_const(all))
        assets.insert(e.mid(5, 16));
    const qsizetype theirs = all.size();
    for (const QByteArray &e : entries(local))
        if (!assets.contains(e.mid(5, 16)))
            all.append(e);
    if (all.size() == theirs)
        return remote;
    QByteArray list;
    appendVarUint(list, quint64(all.size()));
    for (const QByteArray &e : std::as_const(all))
        list.append(e);
    QByteArray payload;
    appendSub(payload, 1, list);
    return makeBlock(0x0E, quint8(remote[5]), quint8(remote[6]), payload);
}

} // namespace

QByteArray mergePage(const QByteArray &base, const QByteArray &local, const QByteArray &remote)
{
    if (local == remote || local == base)
        return remote;
    if (remote == base)
        return local;
    const QByteArray v6("reMarkable .lines file, version=6");
    if (!local.startsWith(v6) || !remote.startsWith(v6))
        return remote;

    const QList<MergeBlock> baseBlocks = mergeBlocks(base), localBlocks = mergeBlocks(local),
                            remoteBlocks = mergeBlocks(remote);
    TextModel baseText, localText, remoteText;
    readTextModel(base, baseText);
    readTextModel(local, localText);
    readTextModel(remote, remoteText);

    // Both sides number their new items from the same point, so the same id can mean two different
    // things. Then all of our new ids move past everything in use (together, so format mark pairs stay
    // consecutive). Only a scene item that is byte for byte the same on both sides is the same item.
    const QHash<CrdtId, QByteArray> inBase = idsOf(baseBlocks, baseText), inLocal = idsOf(localBlocks, localText),
                                    inRemote = idsOf(remoteBlocks, remoteText);
    auto sameItem = [&](const CrdtId &id) { return !inLocal.value(id).isEmpty() && inLocal.value(id) == inRemote.value(id); };
    QSet<int> clashing;
    QHash<int, quint64> firstNew, usedMax;
    for (auto it = inLocal.cbegin(); it != inLocal.cend(); ++it) {
        if (inBase.contains(it.key()) || sameItem(it.key()))
            continue;
        const int author = it.key().part1;
        firstNew[author] = firstNew.contains(author) ? std::min(firstNew[author], it.key().part2) : it.key().part2;
        if (inRemote.contains(it.key()))
            clashing.insert(author);
    }
    for (const QByteArray *data : {&local, &remote}) {
        Scene scene;
        readSceneData(*data, scene, nullptr); // counts timestamp ids too
        for (int author : std::as_const(clashing))
            usedMax[author] = std::max(usedMax[author], quint64(scene.maxIds.value(author)));
    }
    IdMap map;
    for (auto it = inLocal.cbegin(); it != inLocal.cend(); ++it) {
        const int author = it.key().part1;
        if (clashing.contains(author) && !inBase.contains(it.key()) && !sameItem(it.key()))
            map.insert(it.key(), CrdtId{it.key().part1, usedMax.value(author) + 1 + it.key().part2 - firstNew.value(author)});
    }
    for (TextChar &c : localText.chars)
        c.id = map.value(c.id, c.id);
    QMap<CrdtId, TextStyleEntry> styles;
    for (auto it = localText.styles.cbegin(); it != localText.styles.cend(); ++it)
        styles.insert(map.value(it.key(), it.key()), it.value());
    localText.styles = styles;

    QList<MergeBlock> mine = localBlocks;
    for (MergeBlock &m : mine) {
        m.bytes = remapBlock(m, map);
        if (isItemType(m.type) || m.type == 0x01 || m.type == 0x02) {
            const QByteArray whole = local.left(kHeaderSize) + m.bytes;
            m.key = mergeBlocks(whole).value(0).key;
        }
    }

    const QHash<QByteArray, MergeBlock> B = byKey(baseBlocks), L = byKey(mine), R = byKey(remoteBlocks);
    QByteArray out = remote.left(kHeaderSize);
    bool textDone = false;
    for (const MergeBlock &r : remoteBlocks) {
        const bool hasL = L.contains(r.key), hasB = B.contains(r.key);
        const MergeBlock l = L.value(r.key), b = B.value(r.key);
        if (!hasL) {
            if (!(hasB && b.bytes == r.bytes)) // dropped here and unchanged there: stays dropped
                out.append(r.bytes);
        } else if (r.type == 0x07) {
            textDone = true;
            if (l.bytes == b.bytes && map.isEmpty()) {
                out.append(r.bytes);
            } else {
                const QByteArray merged = writeTextModel(remote, mergeText(baseText, localText, remoteText));
                for (const MergeBlock &m : mergeBlocks(merged))
                    if (m.type == 0x07)
                        out.append(m.bytes);
            }
        } else if (r.type == 0x0E) {
            out.append(mergeImageTable(l.bytes, r.bytes));
        } else if (hasB && r.bytes == b.bytes) {
            out.append(r.deleted ? r.bytes : l.bytes);
        } else if (l.deleted && !r.deleted) {
            out.append(l.bytes);
        } else {
            out.append(r.bytes);
        }
    }
    for (const MergeBlock &l : std::as_const(mine)) {
        if (R.contains(l.key) || (B.contains(l.key) && B.value(l.key).bytes == l.bytes))
            continue;
        if (l.type == 0x07 && !textDone) {
            const QByteArray written = writeTextModel(remote, localText);
            for (const MergeBlock &m : mergeBlocks(written))
                if (m.type == 0x07)
                    out.append(m.bytes);
        } else {
            out.append(l.bytes);
        }
    }
    return out;
}

} // namespace rm
