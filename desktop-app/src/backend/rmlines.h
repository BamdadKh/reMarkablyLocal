// Reader for reMarkable .rm "lines" files (v3/v5 and the v6 CRDT scene format).
//
// v6 layout (as written by xochitl 3.x and this app's original):
//   43-byte ASCII header "reMarkable .lines file, version=6" padded with spaces, then blocks:
//   u32 length, u8 0, u8 minVersion, u8 currentVersion, u8 type, <length bytes>.
//   Inside a block, values are tagged: varuint tag = (index << 4) | kind, kind 1=byte, 4=u32/float,
//   8=double, 0xC=length-prefixed sub-block, 0xF=CRDT id (u8 + varuint).
// The scene is a tree of groups (layers are the root's children). Groups hold lines (strokes),
// glyph ranges (PDF highlights) and nested groups; sibling order is a CRDT sequence (left/right ids).
// The root text (typed text on note pages) is one CRDT character sequence plus paragraph styles.
#pragma once

#include <QColor>
#include <QHash>
#include <QMap>
#include <QList>
#include <QPointF>
#include <QRectF>
#include <QString>
#include <QVector>

#include <QByteArray>
#include <QSet>

#include <functional>
#include <memory>
#include <optional>

namespace rm {

struct CrdtId {
    quint8 part1 = 0;
    quint64 part2 = 0;
    bool operator==(const CrdtId &o) const { return part1 == o.part1 && part2 == o.part2; }
    bool operator<(const CrdtId &o) const { return part1 != o.part1 ? part1 < o.part1 : part2 < o.part2; }
    bool isNull() const { return part1 == 0 && part2 == 0; }
};
inline size_t qHash(const CrdtId &id, size_t seed = 0) { return ::qHash(quint64(id.part1) << 56 ^ id.part2, seed); }

struct Point {
    float x = 0, y = 0;
    float speed = 0, direction = 0, width = 0, pressure = 0; // width in scene px, pressure 0..1
};

enum Pen {
    PaintBrush1 = 0, Pencil1 = 1, Ballpoint1 = 2, Marker1 = 3, Fineliner1 = 4, Highlighter1 = 5,
    Eraser = 6, MechanicalPencil1 = 7, EraseArea = 8,
    PaintBrush2 = 12, MechanicalPencil2 = 13, Pencil2 = 14, Ballpoint2 = 15, Marker2 = 16,
    Fineliner2 = 17, Highlighter2 = 18, Calligraphy = 21, Shader = 23,
};

struct Stroke {
    CrdtId itemId;                 // id of the scene item block (v6 only; null for v3/v5)
    int tool = 0;
    int color = 0;
    std::optional<QRgb> argb;      // explicit colour (newer files)
    double thicknessScale = 1.0;
    QVector<Point> points;
    QRectF bounds() const;
};

struct Highlight {                 // SceneGlyphItem: text highlighted on a PDF/EPUB page
    CrdtId itemId;
    int color = 0;
    std::optional<QRgb> argb;
    QString text;
    QList<QRectF> rects;
};

// SceneImageItem (block 0x0F). The pixels are a PNG next to the page, <doc>/<page>/<file>; block 0x0E maps
// the 16-byte asset id to that file name.
struct Image {
    CrdtId itemId;
    QByteArray asset;               // 16 bytes
    QString file;                   // PNG file name (empty when block 0x0E does not declare the asset)
    QString path;                   // set by resolveImagePaths()
    QVector<float> vertices;        // x, y, u, v per corner
    QRectF bounds() const;
};

struct Group;
struct Item {
    enum Kind { StrokeItem, HighlightItem, GroupItem, ImageItem } kind = StrokeItem;
    Stroke stroke;
    Highlight highlight;
    Image image;
    std::shared_ptr<Group> group;
};

struct Group {
    CrdtId id;
    CrdtId itemId;                    // id of the scene item (in the parent) that holds this group
    QString label;
    bool visible = true;
    std::optional<CrdtId> anchorId;   // anchored to a character of the root text
    std::optional<float> anchorOriginX;
    QList<Item> items;                // in CRDT order
};

struct Paragraph {
    QString text;
    int style = 1;                    // 0 basic, 1 plain, 2 heading, 3 bold, 4 bullet, 5 bullet2, 6 checkbox, 7 checkbox checked, 10 numbered
    QList<CrdtId> charIds;            // one per character (for anchors)
    QList<quint8> charFlags;          // parallel to charIds: 1 bold, 2 italic
};

struct RootText {
    QList<Paragraph> paragraphs;
    QPointF pos;
    double width = 0;
    bool present = false;
};

struct Scene {
    int version = 0;
    QList<std::shared_ptr<Group>> layers; // root children that are groups, bottom first
    RootText text;
    std::optional<QSizeF> paperSize;      // SceneInfo block (newer files)
    QHash<int, quint64> maxIds;           // highest CRDT counter seen per author (any id in the file)
    int author() const;                   // author id for new items: the lowest non-zero author in the file, else 1
    bool hasContent() const;
    QRectF contentBounds() const;          // strokes, highlights and text
};

// Parses a .rm file; returns false with error for unreadable files. An empty or missing file is a
// valid empty scene.
bool readScene(const QString &path, Scene &out, QString *error = nullptr);
bool readSceneData(const QByteArray &data, Scene &out, QString *error = nullptr);

// Fills Image::path for a page whose files are in pageDir.
void resolveImagePaths(Scene &scene, const QString &pageDir);

// ---- images (v6) ----
// Adds the asset to the image table (block 0x0E) if it is not there yet.
QByteArray declareImage(const QByteArray &data, const QByteArray &asset, const QString &file);
// Appends an image item covering rect to the group parent, after the item lastLeft.
QByteArray insertImageItem(const QByteArray &data, const QByteArray &asset, const QRectF &rect, const CrdtId &parent,
                           const CrdtId &lastLeft, CrdtId *newId = nullptr);

// ---- editing (v6 only) -------------------------------------------------------------------
// Edits work on the raw block bytes: every block that is not touched stays byte-identical.
// Marks line/glyph items as deleted (deleted_length = 1, value dropped), the way xochitl does.
QByteArray deleteItems(const QByteArray &data, const QSet<CrdtId> &ids, int *changed = nullptr);
// Applies fn to every point of the given strokes in place (same size). widthScale multiplies the stored width.
struct PointXform { float x, y, widthScale; };
QByteArray transformStrokes(const QByteArray &data, const QSet<CrdtId> &ids,
                            const std::function<PointXform(float x, float y)> &fn, int *changed = nullptr);

// Copy/paste of strokes: raw blocks of the given strokes, and appending copies (fresh ids, chained after lastLeft)
// to the given parent group.
QList<QByteArray> extractStrokeBlocks(const QByteArray &data, const QSet<CrdtId> &ids);
QByteArray insertStrokeBlocks(const QByteArray &data, const QList<QByteArray> &blocks, const CrdtId &parent,
                              const CrdtId &lastLeft, QSet<CrdtId> *newIds = nullptr);

// ---- drawing (v6) ----
// Appends a new line item (block 0x05, version 2) holding the stroke to the group parent, after the item
// lastLeft. Ids come from author `author` above every id in the file. Points keep x/y as floats; speed and width
// are stored in quarter units, direction in 1/255 turns and pressure in 1/255, as xochitl writes them.
QByteArray insertStroke(const QByteArray &data, const Stroke &stroke, const CrdtId &parent, const CrdtId &lastLeft,
                        int author = 1, CrdtId *newId = nullptr);
// True when the stroke passes within radius of the segment a-b (used by the eraser).
bool strokeTouches(const Stroke &stroke, const QPointF &a, const QPointF &b, double radius);

// ---- typed text (root text block 0x07) ---------------------------------------------------
// One entry per character, in CRDT order. Deleted characters stay (they keep their ids for anchors and sync).
struct TextChar {
    CrdtId id;
    QChar ch;                 // 0 for format marks
    bool deleted = false;
    bool isFormat = false;    // bold/italic toggle: occupies one id, draws nothing
    quint32 format = 0;
};
struct TextStyleEntry {
    CrdtId ts;                // LWW timestamp id
    int code = 1;             // see Paragraph::style
    quint8 marker = 0x11;     // tag byte that precedes the value inside the LWW sub-block
};
struct TextModel {
    bool present = false;
    QList<TextChar> chars;
    QMap<CrdtId, TextStyleEntry> styles; // key: id of the newline that starts the paragraph; {0,0} = first paragraph
    CrdtId blockId;
    double x = -468, y = 234, width = 936;

    int liveCount() const;
    QString text() const;                               // live characters, "\n" between paragraphs
    int rawIndexOfLive(int live) const;                 // index into chars of the live char `live` (chars.size() when live == liveCount)
    int paragraphStyleAt(int liveIndex) const;          // style of the paragraph that contains the live position
    void insertText(int liveIndex, const QString &s, const CrdtId &firstId);
    void erase(int liveStart, int liveEnd);
    // Turns bold (bit 1) or italic (bit 2) on or off for the live range; takes mark ids from `counter`.
    void restyle(int bit, int liveStart, int liveEnd, bool on, quint8 author, quint64 &counter);
    void setParagraphStyle(int liveIndex, int code, const CrdtId &stamp);
};
bool readTextModel(const QByteArray &data, TextModel &out);
// A page with no content, as xochitl writes it: author table, migration info, page info and one empty
// layer. xochitl rejects files without this preamble ("File missing uuidmap").
QByteArray blankPage();
// Replaces the root text block (or appends one) and returns the new file bytes.
QByteArray writeTextModel(const QByteArray &data, const TextModel &m);
// Next free CRDT counter for `author` (above every id in the file).
quint64 nextCounter(const QByteArray &data, int author);

// ---- layers (v6) ----
// Changes the label and/or visibility of a scene tree node (other bytes of its block are kept).
QByteArray setNodeProps(const QByteArray &data, const CrdtId &node, const QString *label, const bool *visible);
// Appends an empty layer after the item lastItemId of the root group.
QByteArray addLayerBlocks(const QByteArray &data, const CrdtId &lastItemId, const QString &label, CrdtId *node = nullptr);
// Rewrites the left neighbours of the given group items (layers) so that they appear in this order.
QByteArray reorderGroupItems(const QByteArray &data, const QList<CrdtId> &order);
// Test aid: the block layouts written by addLayerBlocks reproduce the first layer of the file byte for byte.
bool layerBlocksMatchTemplate(const QByteArray &data);

QColor penColor(int color, const std::optional<QRgb> &argb);

// Combines the edits two sides made to a page since base. Never fails and never conflicts (see rmlines.cpp).
QByteArray mergePage(const QByteArray &base, const QByteArray &local, const QByteArray &remote);

} // namespace rm
