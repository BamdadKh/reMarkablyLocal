// Pen drawing in the document view (our own addition: the official desktop app has no pen).
//
// PenTool is the QML singleton "PenTool" (com.remarkable): which tool, colour and size, and whether the pen is
// out. While it is, it watches the input of the app's windows: a press of the stylus or the left mouse button on
// a page starts a stroke in that page's SceneView, and its moves and release end up in the page's .rm file as one
// v6 line item (SceneController::finishStroke). Fingers keep scrolling and zooming, the stylus's eraser end
// erases, and presses on the app's own controls are left to them.
#pragma once

#include "rmlines.h"

#include <QElapsedTimer>
#include <QObject>
#include <QPointF>
#include <QPointer>
#include <QVariant>

class QQuickItem;
class QQuickWindow;
class QSinglePointEvent;
class SceneView;

class PenTool : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool active READ active WRITE setActive NOTIFY activeChanged)
    // one of Tools (an rm::Pen value): what a stroke is written as
    Q_PROPERTY(int tool READ tool WRITE setTool NOTIFY toolChanged)
    // a colour index of the .rm format (0 black, 1 gray, 2 white, 6 blue, 7 red; highlighter 3 yellow, 4 green, 5 pink)
    Q_PROPERTY(int color READ color WRITE setColor NOTIFY colorChanged)
    Q_PROPERTY(int size READ size WRITE setSize NOTIFY sizeChanged) // 0 thin, 1 medium, 2 thick
    Q_PROPERTY(bool mouseDraws READ mouseDraws WRITE setMouseDraws NOTIFY mouseDrawsChanged)
    Q_PROPERTY(bool drawing READ drawing NOTIFY drawingChanged)

public:
    enum Tools {
        Ballpoint = rm::Ballpoint2,
        Fineliner = rm::Fineliner2,
        Pencil = rm::Pencil2,
        MechanicalPencil = rm::MechanicalPencil2,
        Marker = rm::Marker2,
        Calligraphy = rm::Calligraphy,
        Highlighter = rm::Highlighter2,
        Eraser = rm::Eraser,
    };
    Q_ENUM(Tools)

    static PenTool *instance();

    bool active() const { return m_active; }
    void setActive(bool on);
    int tool() const { return m_tool; }
    void setTool(int tool);
    int color() const { return m_color; }
    void setColor(int color);
    int size() const { return m_size; }
    void setSize(int size);
    bool mouseDraws() const { return m_mouseDraws; }
    void setMouseDraws(bool on);
    bool drawing() const { return !m_view.isNull(); }

    // stroke width in scene pixels for a tool and size (the eraser: the radius it reaches)
    Q_INVOKABLE static double widthFor(int tool, int size);
    // the colour a stroke of that tool gets when the chosen colour does not suit it (highlighter vs pens)
    Q_INVOKABLE static bool colorSuits(int tool, int color);

    // Test aid (RM_TEST_JS): draw a stroke through the given points of the view's scene, as a press, moves and
    // a release would (null: the page on screen). Returns false when the view cannot be drawn on.
    // RM_TEST_JS="PenTool.testStroke(null, [Qt.point(-300, 300), Qt.point(0, 400)])" 
    Q_INVOKABLE bool testStroke(QObject *sceneView, const QVariantList &scenePoints);

Q_SIGNALS:
    void activeChanged();
    void toolChanged();
    void colorChanged();
    void sizeChanged();
    void mouseDrawsChanged();
    void drawingChanged();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    explicit PenTool(QObject *parent = nullptr);
    struct Sample {
        QPointF windowPos;
        double pressure = 0.6;
        bool erase = false;
        qint64 time = 0;
    };
    bool press(QQuickWindow *window, const Sample &s);
    void move(const Sample &s);
    void release();
    void abort();
    SceneView *viewAt(QQuickWindow *window, const QPointF &windowPos) const;
    QPointF toScene(const QPointF &windowPos) const;
    rm::Point pointFor(const QPointF &scenePos, double pressure, qint64 time);
    void updateCursor(QQuickWindow *window, const QPointF &windowPos);
    void save() const;

    bool m_active = false;
    int m_tool = Ballpoint;
    int m_color = 0;
    int m_size = 1;
    bool m_mouseDraws = true;

    // the stroke in progress
    QPointer<SceneView> m_view;
    QPointer<SceneView> m_lastView; // where the last stroke went: Ctrl+Z goes there
    bool m_erasing = false;
    bool m_fromTablet = false;
    QPointF m_lastScene;
    qint64 m_lastTime = 0;
    QElapsedTimer m_clock;
    QPointer<QQuickWindow> m_cursorWindow;
};
