#include "pentool.h"
#include "sceneview.h"

#include <QCoreApplication>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QLoggingCategory>
#include <QMouseEvent>
#include <QPointingDevice>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSettings>
#include <QTabletEvent>

#include <algorithm>
#include <cmath>

Q_LOGGING_CATEGORY(lcPen, "rm.pen")

namespace {
constexpr double kTwoPi = 6.283185307179586;

bool isHighlighterColor(int c) { return c == 3 || c == 4 || c == 5 || c == 9; }

// The deepest item under a window point that draws something or takes input. Plain containers (an Item that
// only groups others, an empty popup overlay) are looked through.
QQuickItem *itemAt(QQuickItem *item, const QPointF &windowPos, int depth = 0)
{
    if (!item || !item->isVisible() || item->opacity() <= 0.0 || depth > 256)
        return nullptr;
    // A ShaderEffectSource only shows other items (the main view keeps one over the whole window for its blur)
    // and never takes input: what lies under it is what the click reaches.
    if (item->inherits("QQuickShaderEffectSource"))
        return nullptr;
    const bool inside = item->contains(item->mapFromScene(windowPos));
    if (item->clip() && !inside)
        return nullptr;
    QList<QQuickItem *> kids = item->childItems();
    std::stable_sort(kids.begin(), kids.end(), [](QQuickItem *a, QQuickItem *b) { return a->z() < b->z(); });
    for (auto it = kids.crbegin(); it != kids.crend(); ++it)
        if (QQuickItem *hit = itemAt(*it, windowPos, depth + 1))
            return hit;
    const bool solid = item->flags().testFlag(QQuickItem::ItemHasContents) || item->acceptedMouseButtons() != Qt::NoButton
        || item->acceptTouchEvents();
    return inside && solid ? item : nullptr;
}

QString describe(const QQuickItem *item)
{
    if (!item)
        return QStringLiteral("(none)");
    QString s = QString::fromLatin1(item->metaObject()->className());
    if (!item->objectName().isEmpty())
        s += QLatin1Char('"') + item->objectName() + QLatin1Char('"');
    return s;
}

bool isControlOrPopup(const QQuickItem *item)
{
    return item->inherits("QQuickControl") || item->inherits("QQuickOverlay") || item->inherits("QQuickPopupItem");
}

int depthOf(const QQuickItem *item)
{
    int d = 0;
    for (const QQuickItem *p = item; p; p = p->parentItem())
        ++d;
    return d;
}
} // namespace

PenTool *PenTool::instance()
{
    static PenTool *tool = new PenTool(QCoreApplication::instance());
    return tool;
}

PenTool::PenTool(QObject *parent) : QObject(parent)
{
    QSettings s;
    m_tool = s.value(QStringLiteral("pen/tool"), int(Ballpoint)).toInt();
    m_color = s.value(QStringLiteral("pen/color"), 0).toInt();
    m_size = std::clamp(s.value(QStringLiteral("pen/size"), 1).toInt(), 0, 2);
    m_mouseDraws = s.value(QStringLiteral("pen/mouseDraws"), true).toBool();
    if (!colorSuits(m_tool, m_color))
        m_color = m_tool == Highlighter ? 3 : 0;
    m_clock.start();
    QCoreApplication::instance()->installEventFilter(this);
}

void PenTool::save() const
{
    QSettings s;
    s.setValue(QStringLiteral("pen/tool"), m_tool);
    s.setValue(QStringLiteral("pen/color"), m_color);
    s.setValue(QStringLiteral("pen/size"), m_size);
    s.setValue(QStringLiteral("pen/mouseDraws"), m_mouseDraws);
}

void PenTool::setActive(bool on)
{
    if (m_active == on)
        return;
    if (!on)
        release();
    m_active = on;
    if (!on && m_cursorWindow) {
        m_cursorWindow->unsetCursor();
        m_cursorWindow = nullptr;
    }
    Q_EMIT activeChanged();
}

void PenTool::setTool(int tool)
{
    switch (tool) {
    case Ballpoint: case Fineliner: case Pencil: case MechanicalPencil: case Marker: case Calligraphy:
    case Highlighter: case Eraser:
        break;
    default:
        return;
    }
    if (m_tool == tool)
        return;
    m_tool = tool;
    Q_EMIT toolChanged();
    if (tool != Eraser && !colorSuits(tool, m_color))
        setColor(tool == Highlighter ? 3 : 0);
    save();
}

void PenTool::setColor(int color)
{
    if (m_color == color || color < 0 || color > 13)
        return;
    m_color = color;
    Q_EMIT colorChanged();
    save();
}

void PenTool::setSize(int size)
{
    size = std::clamp(size, 0, 2);
    if (m_size == size)
        return;
    m_size = size;
    Q_EMIT sizeChanged();
    save();
}

void PenTool::setMouseDraws(bool on)
{
    if (m_mouseDraws == on)
        return;
    m_mouseDraws = on;
    Q_EMIT mouseDrawsChanged();
    save();
}

double PenTool::widthFor(int tool, int size)
{
    const int i = std::clamp(size, 0, 2);
    // scene pixels (226 per inch), close to what the tablet's pens leave at their three sizes
    static const double ballpoint[3] = {2.0, 3.5, 6.0};
    static const double fineliner[3] = {1.8, 3.2, 5.6};
    static const double pencil[3] = {3.0, 5.0, 8.0};
    static const double marker[3] = {5.0, 9.0, 15.0};
    static const double highlighter[3] = {20.0, 30.0, 42.0};
    static const double eraser[3] = {8.0, 16.0, 32.0}; // radius
    switch (tool) {
    case Fineliner: case MechanicalPencil: return fineliner[i];
    case Pencil: case Calligraphy: return pencil[i];
    case Marker: return marker[i];
    case Highlighter: return highlighter[i];
    case Eraser: return eraser[i];
    default: return ballpoint[i];
    }
}

bool PenTool::colorSuits(int tool, int color)
{
    return tool == Highlighter ? isHighlighterColor(color) : !isHighlighterColor(color);
}

// ---------------------------------------------------------------------------------------------
// Where the pen is

SceneView *PenTool::viewAt(QQuickWindow *window, const QPointF &windowPos) const
{
    SceneView *found = nullptr;
    for (SceneView *v : SceneView::instances()) {
        if (v->window() != window || !v->isVisible() || v->opacity() <= 0.0 || !v->controller())
            continue;
        if (!v->contains(v->mapFromScene(windowPos)) || !v->controller()->canDraw())
            continue;
        if (v->status() != int(SceneView::Status::Active))
            continue;
        if (!found || depthOf(v) > depthOf(found) || (depthOf(v) == depthOf(found) && v->z() >= found->z()))
            found = v;
    }
    if (!found)
        return nullptr;

    // Is something of the interface on top of the page here? Anything inside the page's own delegate is part of
    // the page (selection frames, overlays). Above that, a control, a popup, or anything that takes clicks and is
    // smaller than the page (a toolbar, the page switcher) wins over the pen. Overlays as large as the page
    // (gesture areas of the viewport) do not.
    QQuickItem *top = itemAt(window->contentItem(), windowPos);
    if (!top || top == found || found->isAncestorOf(top) || top->isAncestorOf(found))
        return found;
    const QQuickItem *common = top->parentItem();
    while (common && !common->isAncestorOf(found))
        common = common->parentItem();
    int levels = 0;
    for (const QQuickItem *p = found; p && p != common; p = p->parentItem())
        ++levels;
    const QRectF page = found->mapRectToScene(found->boundingRect()).intersected(QRectF(QPointF(), window->size()));
    for (const QQuickItem *p = top; p && p != common; p = p->parentItem()) {
        if (isControlOrPopup(p) || p->objectName().startsWith(QLatin1String("rml:"))) {
            qCDebug(lcPen) << "pen blocked by" << describe(p) << "on top of the page";
            return nullptr;
        }
        if (p->acceptedMouseButtons() != Qt::NoButton && levels > 3) {
            const QRectF r = p->mapRectToScene(p->boundingRect()).intersected(page);
            const double cover = page.isEmpty() ? 0 : (r.width() * r.height()) / (page.width() * page.height());
            if (cover < 0.9) {
                qCDebug(lcPen) << "pen blocked by" << describe(p) << "covering" << cover << "of the page";
                return nullptr;
            }
        }
    }
    if (lcPen().isDebugEnabled()) {
        QStringList chain;
        for (const QQuickItem *p = top; p && p != common; p = p->parentItem())
            chain << describe(p);
        qCDebug(lcPen) << "pen on page" << found->pageId() << "under" << chain.join(QLatin1String(" < "));
    }
    return found;
}

QPointF PenTool::toScene(const QPointF &windowPos) const
{
    if (!m_view)
        return {};
    return m_view->tileManager()->viewToScene(m_view->mapFromScene(windowPos));
}

rm::Point PenTool::pointFor(const QPointF &scenePos, double pressure, qint64 time)
{
    rm::Point p;
    p.x = float(scenePos.x());
    p.y = float(scenePos.y());
    p.pressure = float(std::clamp(pressure, 0.0, 1.0));
    double w = widthFor(m_tool, m_size);
    if (m_tool == Marker || m_tool == Calligraphy)
        w *= 0.7 + 0.6 * p.pressure; // these keep no pressure of their own when drawn
    p.width = float(w);
    const QPointF d = scenePos - m_lastScene;
    const double dist = std::hypot(d.x(), d.y());
    if (dist > 0) {
        double a = std::atan2(d.y(), d.x());
        if (a < 0)
            a += kTwoPi;
        p.direction = float(a);
    }
    const double dt = std::max<qint64>(1, time - m_lastTime);
    p.speed = float(std::min(dist / dt * 10.0, 16000.0));
    return p;
}

void PenTool::updateCursor(QQuickWindow *window, const QPointF &windowPos)
{
    const bool over = m_active && viewAt(window, windowPos);
    if (over && m_cursorWindow != window) {
        if (m_cursorWindow)
            m_cursorWindow->unsetCursor();
        window->setCursor(Qt::CrossCursor);
        m_cursorWindow = window;
    } else if (!over && m_cursorWindow == window) {
        window->unsetCursor();
        m_cursorWindow = nullptr;
    }
}

// ---------------------------------------------------------------------------------------------
// A stroke

bool PenTool::press(QQuickWindow *window, const Sample &s)
{
    SceneView *view = viewAt(window, s.windowPos);
    if (!view)
        return false;
    m_view = view;
    m_lastView = view;
    m_erasing = s.erase || m_tool == Eraser;
    m_lastScene = toScene(s.windowPos);
    m_lastTime = s.time;
    SceneController *c = view->controller();
    if (m_erasing) {
        c->eraseAlong(m_lastScene, m_lastScene, widthFor(Eraser, m_size));
    } else {
        rm::Stroke style;
        style.tool = m_tool;
        style.color = colorSuits(m_tool, m_color) ? m_color : (m_tool == Highlighter ? 3 : 0);
        style.thicknessScale = 1.0 + m_size; // the tablet stores its sizes 1, 2 and 3 here
        c->beginStroke(style);
        c->extendStroke(pointFor(m_lastScene, s.pressure, s.time));
    }
    Q_EMIT drawingChanged();
    return true;
}

void PenTool::move(const Sample &s)
{
    if (!m_view)
        return;
    const QPointF p = toScene(s.windowPos);
    const QPointF d = p - m_lastScene;
    if (d.x() * d.x() + d.y() * d.y() < 0.25) // under half a scene pixel
        return;
    SceneController *c = m_view->controller();
    if (m_erasing)
        c->eraseAlong(m_lastScene, p, widthFor(Eraser, m_size));
    else
        c->extendStroke(pointFor(p, s.pressure, s.time));
    m_lastScene = p;
    m_lastTime = s.time;
}

void PenTool::release()
{
    if (!m_view)
        return;
    SceneController *c = m_view->controller();
    if (m_erasing)
        c->finishErase();
    else
        c->finishStroke();
    m_view = nullptr;
    Q_EMIT drawingChanged();
}

void PenTool::abort()
{
    if (!m_view)
        return;
    m_view->controller()->cancelStroke();
    m_view = nullptr;
    Q_EMIT drawingChanged();
}

bool PenTool::testStroke(QObject *sceneView, const QVariantList &scenePoints)
{
    auto *view = qobject_cast<SceneView *>(sceneView);
    if (!sceneView) // the page on screen
        for (SceneView *v : SceneView::instances())
            if (!view && v->isVisible() && v->status() == int(SceneView::Status::Active))
                view = v;
    if (qEnvironmentVariableIsEmpty("RM_TEST_JS") || !view || !view->controller()->canDraw() || scenePoints.isEmpty())
        return false;
    // scene points to window points through the view's current transform
    QList<QPointF> window;
    for (const QVariant &v : scenePoints)
        window << view->mapToScene(view->tileManager()->sceneToView(v.toPointF()));
    m_view = view;
    m_lastView = view;
    m_erasing = m_tool == Eraser;
    m_lastScene = toScene(window.first());
    m_lastTime = 0;
    if (m_erasing) {
        view->controller()->eraseAlong(m_lastScene, m_lastScene, widthFor(Eraser, m_size));
    } else {
        rm::Stroke style;
        style.tool = m_tool;
        style.color = colorSuits(m_tool, m_color) ? m_color : (m_tool == Highlighter ? 3 : 0);
        style.thicknessScale = 1.0 + m_size;
        view->controller()->beginStroke(style);
        view->controller()->extendStroke(pointFor(m_lastScene, 0.6, 0));
    }
    for (int i = 1; i < window.size(); ++i)
        move(Sample{window[i], 0.6, false, qint64(i) * 8});
    release();
    return true;
}

// ---------------------------------------------------------------------------------------------
// Input. Events reach the window before any item; those the pen uses are kept from the interface.

bool PenTool::eventFilter(QObject *watched, QEvent *event)
{
    auto *window = qobject_cast<QQuickWindow *>(watched);
    if (!window)
        return false;
    switch (event->type()) {
    case QEvent::TabletPress:
    case QEvent::TabletMove:
    case QEvent::TabletRelease: {
        auto *e = static_cast<QTabletEvent *>(event);
        const bool eraserEnd = e->pointerType() == QPointingDevice::PointerType::Eraser;
        const Sample s{e->scenePosition(), e->pressure(), eraserEnd, qint64(e->timestamp())};
        if (event->type() == QEvent::TabletPress) {
            if (!m_active || m_view || !(e->buttons() & Qt::LeftButton))
                return false;
            if (!press(window, s))
                return false;
            m_fromTablet = true;
        } else if (event->type() == QEvent::TabletMove) {
            if (!m_view) {
                if (e->buttons() == Qt::NoButton)
                    updateCursor(window, e->scenePosition());
                return false;
            }
            if (!m_fromTablet)
                return false;
            move(s);
        } else {
            if (!m_view || !m_fromTablet)
                return false;
            move(s);
            release();
        }
        e->accept(); // no mouse event is made from it
        return true;
    }
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonDblClick:
    case QEvent::MouseMove:
    case QEvent::MouseButtonRelease: {
        auto *e = static_cast<QMouseEvent *>(event);
        // fingers scroll and zoom as before
        if (e->device() && e->device()->type() == QInputDevice::DeviceType::TouchScreen)
            return false;
        const bool fromStylus = e->device() && e->device()->type() == QInputDevice::DeviceType::Stylus;
        const Sample s{e->scenePosition(), 0.6, false, qint64(e->timestamp())};
        if (event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonDblClick) {
            if (m_view)
                return true; // a stroke is already running (e.g. from the tablet)
            if (!m_active || e->button() != Qt::LeftButton || (!m_mouseDraws && !fromStylus))
                return false;
            if (!press(window, s))
                return false;
            m_fromTablet = false;
            return true;
        }
        if (event->type() == QEvent::MouseMove) {
            if (!m_view) {
                if (e->buttons() == Qt::NoButton)
                    updateCursor(window, e->scenePosition());
                return false;
            }
            if (m_fromTablet)
                return true;
            move(s);
            return true;
        }
        if (!m_view)
            return false;
        if (!m_fromTablet && e->button() == Qt::LeftButton) {
            move(s);
            release();
        }
        return true;
    }
    case QEvent::KeyPress: {
        if (!m_active)
            return false;
        auto *e = static_cast<QKeyEvent *>(event);
        if (e->key() == Qt::Key_Escape && m_view) {
            abort();
            return true;
        }
        const bool ctrl = e->modifiers() & Qt::ControlModifier;
        const bool shift = e->modifiers() & Qt::ShiftModifier;
        if (!ctrl || !m_lastView || m_view)
            return false;
        if (e->key() == Qt::Key_Z && !shift) {
            m_lastView->controller()->undo();
            return true;
        }
        if ((e->key() == Qt::Key_Z && shift) || e->key() == Qt::Key_Y) {
            m_lastView->controller()->redo();
            return true;
        }
        return false;
    }
    case QEvent::FocusOut:
    case QEvent::Leave:
        if (m_cursorWindow == window) {
            window->unsetCursor();
            m_cursorWindow = nullptr;
        }
        return false;
    default:
        return false;
    }
}
