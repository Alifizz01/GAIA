#include "blockcanvas.hpp"

#include "theme.hpp"

#include <QGraphicsItem>
#include <QGraphicsSimpleTextItem>
#include <QFontMetricsF>
#include <QMouseEvent>
#include <QPainter>
#include <QScrollBar>
#include <QSet>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>

namespace {
const QColor kRed("#d01f1f");
const QColor kBlack("#000000");

QPen cosmetic(const QColor& c, double w)
{
    QPen p(c, w);
    p.setCosmetic(true);
    return p;
}

constexpr double kNamePt = 9;   // block name at scale 1.0
constexpr double kSmallPt = 8;  // badge and wire label at scale 1.0

QFont labelFont(double pt)
{
    QFont f("Segoe UI");
    f.setPointSizeF(pt);
    // Hinted glyph positions are rounded for the font size, not for the view scale: at a fractional fit scale
    // they give uneven gaps ("Environm ent"). Unhinted, antialiased text spaces letters evenly at any scale.
    f.setHintingPreference(QFont::PreferNoHinting);
    f.setStyleStrategy(QFont::PreferAntialias);
    return f;
}
}  // namespace

// ------------------------------------------------------------------ block
class BlockItem : public QGraphicsItem {
public:
    BlockItem(QString id, const QString& name, BlockKind kind, QSizeF size)
        : id_(std::move(id)), kind_(kind), size_(size)
    {
        setFlag(ItemIsSelectable);
        setZValue(1);
        auto* label = new QGraphicsSimpleTextItem(name, this);
        label->setFont(labelFont(kNamePt));
        label->setBrush(theme::text);
        label->setAcceptedMouseButtons(Qt::NoButton);
        label->setPos(size.width() / 2 - label->boundingRect().width() / 2, size.height() + 4);
    }
    const QString& id() const { return id_; }
    QSizeF size() const { return size_; }
    void setBadge(const QString& t) { badge_ = t; update(); }
    void setFault(bool f) { fault_ = f; update(); }
    void setBadgeVisible(bool v) { badgeVisible_ = v; update(); }
    const QString& badge() const { return badge_; }
    bool fault() const { return fault_; }

    QRectF boundingRect() const override { return QRectF(-4, -4, size_.width() + 8, size_.height() + 8); }

    void paint(QPainter* p, const QStyleOptionGraphicsItem*, QWidget*) override
    {
        p->setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing);
        const QRectF r(QPointF(0, 0), size_);
        p->setBrush(Qt::white);
        p->setPen(cosmetic(kBlack, 1));
        p->drawRect(r);
        p->setBrush(Qt::NoBrush);
        symbol(p, r.adjusted(8, 6, -8, -17));
        if (badgeVisible_ && !badge_.isEmpty()) {
            p->setFont(labelFont(kSmallPt));
            p->setPen(theme::text);
            p->drawText(QRectF(0, r.height() - 17, r.width(), 15), Qt::AlignCenter, badge_);
        }
        p->setBrush(Qt::NoBrush);  // a symbol may leave a white brush behind, which would paint over the block
        if (fault_) {
            p->setPen(cosmetic(kRed, 2));
            p->drawRect(isSelected() ? r.adjusted(2, 2, -2, -2) : r);
        }
        if (isSelected()) {
            p->setPen(cosmetic(theme::accent, 2));
            p->drawRect(r);
        }
    }

private:
    void symbol(QPainter* p, const QRectF& s) const
    {
        const QPointF c = s.center();
        p->setPen(cosmetic(kBlack, 1));
        switch (kind_) {
        case BlockKind::Battery: {  // two cells: long plate, short plate, long plate, short plate
            p->drawLine(QPointF(s.left(), c.y()), QPointF(c.x() - 14, c.y()));
            p->drawLine(QPointF(c.x() - 9, c.y()), QPointF(c.x() + 1, c.y()));
            p->drawLine(QPointF(c.x() + 6, c.y()), QPointF(s.right(), c.y()));
            p->setPen(cosmetic(kBlack, 2));
            const double longH = s.height() * 0.8, shortH = s.height() * 0.45;
            p->drawLine(QPointF(c.x() - 14, c.y() - longH / 2), QPointF(c.x() - 14, c.y() + longH / 2));
            p->drawLine(QPointF(c.x() - 9, c.y() - shortH / 2), QPointF(c.x() - 9, c.y() + shortH / 2));
            p->drawLine(QPointF(c.x() + 1, c.y() - longH / 2), QPointF(c.x() + 1, c.y() + longH / 2));
            p->drawLine(QPointF(c.x() + 6, c.y() - shortH / 2), QPointF(c.x() + 6, c.y() + shortH / 2));
            p->setPen(cosmetic(kBlack, 1));
            const QPointF plus(s.left() + 6, c.y() - 8);
            p->drawLine(plus + QPointF(-3, 0), plus + QPointF(3, 0));
            p->drawLine(plus + QPointF(0, -3), plus + QPointF(0, 3));
            break;
        }
        case BlockKind::Bms: {  // box with a switch
            const QRectF box(c.x() - 24, s.top(), 48, s.height());
            p->drawRect(box);
            const QPointF a(c.x() - 13, c.y() + 4), b(c.x() + 13, c.y() + 4);
            p->drawLine(a, QPointF(c.x() + 9, c.y() - 9));
            p->setBrush(Qt::white);
            p->drawEllipse(a, 2, 2);
            p->drawEllipse(b, 2, 2);
            break;
        }
        case BlockKind::Inverter: {  // box, diagonal, "=" and "~"
            const QRectF box(c.x() - 24, s.top(), 48, s.height());
            p->drawRect(box);
            p->drawLine(box.bottomLeft(), box.topRight());
            p->setFont(labelFont(10));
            p->setPen(theme::text);
            p->drawText(QRectF(box.left(), box.top(), box.width() / 2, box.height() / 2), Qt::AlignCenter, "=");
            p->drawText(QRectF(c.x(), c.y(), box.width() / 2, box.height() / 2), Qt::AlignCenter, "~");
            break;
        }
        case BlockKind::Motor: {
            const double rad = s.height() / 2;
            p->drawEllipse(c, rad, rad);
            QFont f = labelFont(11);
            f.setBold(true);
            p->setFont(f);
            p->setPen(theme::text);
            p->drawText(QRectF(c.x() - rad, c.y() - rad, 2 * rad, 2 * rad), Qt::AlignCenter, "M");
            break;
        }
        case BlockKind::Propeller: {  // two blades and a hub
            p->save();
            p->translate(c);
            p->rotate(-25);
            p->drawEllipse(QPointF(-11, 0), 10, 4);
            p->drawEllipse(QPointF(11, 0), 10, 4);
            p->drawEllipse(QPointF(0, 0), 2.5, 2.5);
            p->restore();
            break;
        }
        case BlockKind::Airframe: {  // X frame seen from above, four rotor discs
            const double dx = 16, dy = 11;
            p->drawLine(c + QPointF(-dx, -dy), c + QPointF(dx, dy));
            p->drawLine(c + QPointF(-dx, dy), c + QPointF(dx, -dy));
            for (double sx : {-dx, dx})
                for (double sy : {-dy, dy}) p->drawEllipse(c + QPointF(sx, sy), 6, 6);
            p->setBrush(Qt::white);
            p->drawRect(QRectF(c.x() - 4, c.y() - 4, 8, 8));
            break;
        }
        case BlockKind::Environment: {  // wind: three wavy lines
            for (int k = -1; k <= 1; ++k) {
                const double y = c.y() + k * 11, x0 = c.x() - 22 + (k == 0 ? 6 : 0);
                QPainterPath path(QPointF(x0, y));
                path.cubicTo(x0 + 8, y - 6, x0 + 12, y + 6, x0 + 20, y);
                path.cubicTo(x0 + 28, y - 6, x0 + 32, y + 6, x0 + 40 - (k == 0 ? 6 : 0), y);
                p->drawPath(path);
            }
            break;
        }
        case BlockKind::Scope: {  // screen with axes and a sine
            const QRectF scr(c.x() - 22, s.top(), 44, s.height());
            p->drawRect(scr);
            QPainterPath path(QPointF(scr.left() + 4, c.y()));
            path.cubicTo(scr.left() + 12, c.y() - 16, scr.left() + 18, c.y() - 16, scr.left() + 22, c.y());
            path.cubicTo(scr.left() + 26, c.y() + 16, scr.left() + 32, c.y() + 16, scr.right() - 4, c.y());
            p->drawPath(path);
            break;
        }
        case BlockKind::Contactor: {  // switch: two terminals and a blade
            p->drawLine(QPointF(s.left(), c.y()), QPointF(c.x() - 12, c.y()));
            p->drawLine(QPointF(c.x() + 12, c.y()), QPointF(s.right(), c.y()));
            p->drawLine(QPointF(c.x() - 12, c.y()), QPointF(c.x() + 9, c.y() - 11));
            p->setBrush(Qt::white);
            p->drawEllipse(QPointF(c.x() - 12, c.y()), 2, 2);
            p->drawEllipse(QPointF(c.x() + 12, c.y()), 2, 2);
            break;
        }
        case BlockKind::Load: {  // resistor
            const double x0 = c.x() - 24;
            p->drawLine(QPointF(s.left(), c.y()), QPointF(x0, c.y()));
            p->drawLine(QPointF(c.x() + 24, c.y()), QPointF(s.right(), c.y()));
            QPolygonF z;
            z << QPointF(x0, c.y());
            for (int k = 0; k < 6; ++k) z << QPointF(x0 + 4 + k * 8, c.y() + (k % 2 ? 7 : -7));
            z << QPointF(c.x() + 24, c.y());
            p->drawPolyline(z);
            break;
        }
        case BlockKind::Estimator: {  // an estimate (solid) settling on the true value (dashed)
            const double y = s.top() + s.height() * 0.35;
            QPen dashed(kBlack, 1, Qt::DashLine);
            dashed.setCosmetic(true);
            p->setPen(dashed);
            p->drawLine(QPointF(c.x() - 24, y), QPointF(c.x() + 24, y));
            p->setPen(cosmetic(kBlack, 1));
            QPainterPath path(QPointF(c.x() - 24, s.bottom() - 2));
            path.cubicTo(c.x() - 12, s.top() - 4, c.x() - 4, y + 7, c.x() + 4, y - 3);
            path.cubicTo(c.x() + 10, y - 6, c.x() + 14, y + 1, c.x() + 24, y);
            p->drawPath(path);
            break;
        }
        case BlockKind::Protection: {  // fuse
            p->drawLine(QPointF(s.left(), c.y()), QPointF(c.x() - 22, c.y()));
            p->drawLine(QPointF(c.x() + 22, c.y()), QPointF(s.right(), c.y()));
            p->drawRect(QRectF(c.x() - 22, c.y() - 7, 44, 14));
            p->drawLine(QPointF(c.x() - 22, c.y()), QPointF(c.x() + 22, c.y()));
            break;
        }
        case BlockKind::Balancing: {  // two cell levels and a bleed arrow from the higher to the lower
            const double h = s.height();
            const QRectF a(c.x() - 24, s.top(), 14, h), b(c.x() + 10, s.top(), 14, h);
            p->drawRect(a);
            p->drawRect(b);
            p->drawLine(QPointF(a.left(), a.top() + h * 0.2), QPointF(a.right(), a.top() + h * 0.2));
            p->drawLine(QPointF(b.left(), b.top() + h * 0.5), QPointF(b.right(), b.top() + h * 0.5));
            p->drawLine(QPointF(a.right() + 3, c.y()), QPointF(b.left() - 3, c.y()));
            const QPointF tip(b.left() - 3, c.y());
            p->drawLine(tip, tip + QPointF(-4, -3));
            p->drawLine(tip, tip + QPointF(-4, 3));
            break;
        }
        }
    }

    QString id_;
    BlockKind kind_;
    QSizeF size_;
    QString badge_;
    bool fault_ = false;
    bool badgeVisible_ = true;
};

// ------------------------------------------------------------------ wire
class WireItem : public QGraphicsItem {
public:
    WireItem() { setZValue(0); }

    // `labelBelow`: the label goes under the long segment (a wire that wraps to the next row).
    void setPoints(const QVector<QPointF>& pts, bool labelBelow)
    {
        prepareGeometryChange();
        pts_ = pts;
        below_ = labelBelow;
        layoutLabel();
    }
    void setLabel(const QString& t)
    {
        prepareGeometryChange();
        label_ = t;
        layoutLabel();
    }
    void setLabelVisible(bool v) { labelVisible_ = v; update(); }
    const QString& label() const { return label_; }

    QRectF boundingRect() const override
    {
        QRectF r = QPolygonF(pts_).boundingRect();
        if (!label_.isEmpty()) r = r.united(labelRect_);
        return r.adjusted(-10, -10, 10, 10);
    }

    void paint(QPainter* p, const QStyleOptionGraphicsItem*, QWidget*) override
    {
        if (pts_.size() < 2) return;
        p->setRenderHint(QPainter::Antialiasing, false);
        p->setPen(cosmetic(kBlack, 1));
        p->drawPolyline(QPolygonF(pts_));
        p->setRenderHint(QPainter::Antialiasing, true);
        const QPointF tip = pts_.last();
        // The arrow follows the last segment (always pointing right for the automatic routes).
        QPointF dir = tip - pts_[pts_.size() - 2];
        const double len = std::hypot(dir.x(), dir.y());
        dir = len > 0 ? dir / len : QPointF(1, 0);
        const QPointF back = tip - dir * 8, side(-dir.y() * 3.5, dir.x() * 3.5);
        p->setPen(Qt::NoPen);
        p->setBrush(kBlack);
        p->drawPolygon(QPolygonF({tip, back + side, back - side}));
        if (labelVisible_ && !label_.isEmpty()) {
            p->setPen(Qt::NoPen);
            p->setBrush(Qt::white);  // canvas colour: a wire never strikes through the text
            p->drawRect(labelRect_);
            p->setFont(labelFont(kSmallPt));
            p->setPen(theme::text);
            p->drawText(labelRect_, Qt::AlignCenter, label_);
        }
    }

private:
    // The label sits above the middle of the first horizontal segment (one or two lines).
    // A segment shorter than the label is skipped in favour of the longest one.
    void layoutLabel()
    {
        const QFontMetricsF fm(labelFont(kSmallPt));
        const QSizeF tb = fm.boundingRect(QRectF(0, 0, 1e4, 1e4), Qt::AlignLeft, label_).size();
        const QSizeF sz(tb.width() + 6, tb.height() + 2);
        double bestLen = -1, firstLen = -1;
        QPointF best, first;
        for (int i = 1; i < pts_.size(); ++i) {
            const QPointF a = pts_[i - 1], b = pts_[i];
            const double len = std::abs(a.x() - b.x());
            if (a.y() != b.y()) continue;
            if (firstLen < 0) {
                firstLen = len;
                first = (a + b) / 2;
            }
            if (len > bestLen) {
                bestLen = len;
                best = (a + b) / 2;
            }
        }
        if (bestLen < 0) {  // no horizontal segment: the label goes right of the longest vertical one
            double vLen = -1;
            QPointF vMid;
            for (int i = 1; i < pts_.size(); ++i) {
                const double l = std::abs(pts_[i].y() - pts_[i - 1].y());
                if (l > vLen) {
                    vLen = l;
                    vMid = (pts_[i] + pts_[i - 1]) / 2;
                }
            }
            labelRect_ = QRectF(vMid.x() + 4, vMid.y() - sz.height() / 2, sz.width(), sz.height());
            return;
        }
        const QPointF mid = (!below_ && firstLen >= sz.width()) ? first : best;
        labelRect_ = QRectF(mid.x() - sz.width() / 2, below_ ? mid.y() + 2 : mid.y() - 2 - sz.height(), sz.width(),
                            sz.height());
    }

    QVector<QPointF> pts_;
    QString label_;
    QRectF labelRect_;
    bool labelVisible_ = true;
    bool below_ = false;
};

// ------------------------------------------------------------------ frame
class FrameItem : public QGraphicsItem {
public:
    FrameItem(const QString& title, const QRectF& rect) : title_(title), rect_(rect) { setZValue(-2); }
    void setTitle(const QString& t) { title_ = t; update(); }
    QRectF boundingRect() const override { return rect_.adjusted(-2, -2, 2, 2); }
    void paint(QPainter* p, const QStyleOptionGraphicsItem*, QWidget*) override
    {
        p->setBrush(Qt::NoBrush);
        p->setPen(cosmetic(theme::line, 1));
        p->drawRect(rect_);
        p->setFont(labelFont(kSmallPt));
        p->setPen(theme::mutedText);
        p->drawText(rect_.adjusted(6, 3, -6, 0), Qt::AlignLeft | Qt::AlignTop, title_);
    }

private:
    QString title_;
    QRectF rect_;
};

// ------------------------------------------------------------------ canvas
BlockCanvas::BlockCanvas(QWidget* parent) : QGraphicsView(parent)
{
    setScene(&scene_);
    scene_.setBackgroundBrush(Qt::white);
    setFrameShape(QFrame::NoFrame);
    setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setTransformationAnchor(AnchorUnderMouse);
    setResizeAnchor(AnchorViewCenter);
    setDragMode(NoDrag);

    connect(&scene_, &QGraphicsScene::selectionChanged, this, [this] {
        if (quiet_) return;
        for (QGraphicsItem* it : scene_.selectedItems())
            if (auto* b = dynamic_cast<BlockItem*>(it)) {
                emit blockSelected(b->id());
                return;
            }
    });
}

void BlockCanvas::addBlock(const QString& id, const QString& name, BlockKind kind, QPointF pos, QSizeF size)
{
    if (blocks_.contains(id)) return;
    auto* b = new BlockItem(id, name, kind, size);
    b->setPos(pos);
    b->setBadgeVisible(showValues_);
    scene_.addItem(b);
    blocks_.insert(id, b);
    routeWires();
    updateSceneRect();
}

void BlockCanvas::addWire(const QString& wireId, const QString& fromBlock, const QString& toBlock)
{
    if (wireIndex_.contains(wireId) || !blocks_.contains(fromBlock) || !blocks_.contains(toBlock)) return;
    auto* w = new WireItem;
    w->setLabelVisible(showValues_);
    scene_.addItem(w);
    wireIndex_.insert(wireId, wires_.size());
    wires_.push_back({w, fromBlock, toBlock, {}, false});
    routeWires();
}

void BlockCanvas::addWireRoute(const QString& wireId, const QString& fromBlock, const QString& toBlock,
                               const QVector<QPointF>& points, bool labelBelow)
{
    if (wireIndex_.contains(wireId) || !blocks_.contains(fromBlock) || !blocks_.contains(toBlock) || points.size() < 2)
        return;
    auto* w = new WireItem;
    w->setLabelVisible(showValues_);
    scene_.addItem(w);
    wireIndex_.insert(wireId, wires_.size());
    wires_.push_back({w, fromBlock, toBlock, points, labelBelow});
    routeWires();
}

void BlockCanvas::addFrame(const QString& id, const QString& title, const QRectF& rect)
{
    if (frames_.contains(id)) return;
    auto* f = new FrameItem(title, rect);
    scene_.addItem(f);
    frames_.insert(id, f);
    updateSceneRect();
}

void BlockCanvas::setFrameTitle(const QString& id, const QString& title)
{
    if (FrameItem* f = frames_.value(id)) f->setTitle(title);
}

// Ports are spread evenly along the right (outputs) and left (inputs) edge.
void BlockCanvas::routeWires()
{
    QHash<QString, int> outCount, inCount, outSeen, inSeen;
    for (const Wire& w : wires_) {
        if (!w.fixed.isEmpty()) continue;
        ++outCount[w.from];
        ++inCount[w.to];
    }
    constexpr double stub = 16;
    // Wires that run back below the diagram: the first one added is the deepest and leaves
    // and enters furthest out, so that two of them never run on top of each other.
    auto isBelow = [&](const Wire& w) {
        const BlockItem *a = blocks_.value(w.from), *b = blocks_.value(w.to);
        return b->pos().x() - (a->pos().x() + a->size().width()) < 2 * stub &&
               b->pos().y() <= a->pos().y() + a->size().height();
    };
    int nBelow = 0;
    QSet<QString> belowFrom;  // blocks that have such a wire
    for (const Wire& w : wires_)
        if (w.fixed.isEmpty() && isBelow(w)) {
            ++nBelow;
            belowFrom.insert(w.from);
        }
    int below = 0;
    for (const Wire& w : wires_) {
        if (!w.fixed.isEmpty()) {
            w.item->setPoints(w.fixed, w.fixedBelow);
            continue;
        }
        const BlockItem *a = blocks_.value(w.from), *b = blocks_.value(w.to);
        const double ya = a->pos().y() + a->size().height() * (++outSeen[w.from]) / (outCount[w.from] + 1);
        const double yb = b->pos().y() + b->size().height() * (++inSeen[w.to]) / (inCount[w.to] + 1);
        const QPointF p0(a->pos().x() + a->size().width(), ya), p1(b->pos().x(), yb);
        QVector<QPointF> pts{p0};
        bool wrap = false;
        const double aBottom = a->pos().y() + a->size().height();
        if (p1.x() - p0.x() >= 2 * stub) {
            if (std::abs(p1.y() - p0.y()) > 0.01) {
                // the jog sits 28 px before the target, so the label has room on the first segment
                const double mx = p1.x() - 28;
                pts << QPointF(mx, p0.y()) << QPointF(mx, p1.y());
            }
        } else if (b->pos().y() > aBottom) {
            // Target on a lower row: run through the gap between the rows, below the block names.
            // When wires also run below the row, this one leaves further out and runs deeper (first added = upper port).
            const int shared = belowFrom.contains(w.from) ? 1 : 0;
            const double gy = aBottom + 30 + 24.0 * shared, sx = stub + 8.0 * shared;
            wrap = true;
            pts << QPointF(p0.x() + sx, p0.y()) << QPointF(p0.x() + sx, gy) << QPointF(p1.x() - stub, gy)
                << QPointF(p1.x() - stub, p1.y());
        } else {
            const double low = std::max(aBottom, b->pos().y() + b->size().height());
            const int depth = nBelow - 1 - below;  // 0 = shallowest
            ++below;
            const double by = low + 44 + 10 * depth, sx = stub + 8 * depth;
            pts << QPointF(p0.x() + sx, p0.y()) << QPointF(p0.x() + sx, by) << QPointF(p1.x() - sx, by)
                << QPointF(p1.x() - sx, p1.y());
            wrap = depth > 0;  // the deeper wire keeps its label under the line, the shallower one above
        }
        pts << p1;
        w.item->setPoints(pts, wrap);
    }
}

void BlockCanvas::setWireLabel(const QString& wireId, const QString& text)
{
    const int i = wireIndex_.value(wireId, -1);
    if (i >= 0) wires_[i].item->setLabel(text);
}

QString BlockCanvas::wireLabel(const QString& wireId) const
{
    const int i = wireIndex_.value(wireId, -1);
    return i >= 0 ? wires_[i].item->label() : QString();
}

QString BlockCanvas::blockBadge(const QString& id) const
{
    const BlockItem* b = blocks_.value(id);
    return b ? b->badge() : QString();
}

bool BlockCanvas::blockFault(const QString& id) const
{
    const BlockItem* b = blocks_.value(id);
    return b && b->fault();
}

bool BlockCanvas::blockBadgeFits(const QString& id) const
{
    const BlockItem* b = blocks_.value(id);
    return !b || QFontMetricsF(labelFont(kSmallPt)).horizontalAdvance(b->badge()) + 8 <= b->size().width();
}

void BlockCanvas::setBlockBadge(const QString& id, const QString& text)
{
    if (BlockItem* b = blocks_.value(id)) b->setBadge(text);
}

void BlockCanvas::setBlockFault(const QString& id, bool fault)
{
    if (BlockItem* b = blocks_.value(id)) b->setFault(fault);
}

void BlockCanvas::selectBlock(const QString& id)
{
    quiet_ = true;
    scene_.clearSelection();
    if (BlockItem* b = blocks_.value(id)) b->setSelected(true);
    quiet_ = false;
}

void BlockCanvas::setSignalValuesVisible(bool visible)
{
    showValues_ = visible;
    for (BlockItem* b : blocks_) b->setBadgeVisible(visible);
    for (const Wire& w : wires_) w.item->setLabelVisible(visible);
}

void BlockCanvas::clear()
{
    quiet_ = true;
    scene_.clear();
    quiet_ = false;
    blocks_.clear();
    frames_.clear();
    wires_.clear();
    wireIndex_.clear();
}

void BlockCanvas::updateSceneRect()
{
    scene_.setSceneRect(scene_.itemsBoundingRect().adjusted(-3000, -3000, 3000, 3000));
}

void BlockCanvas::fitAll()
{
    updateSceneRect();
    const QRectF r = scene_.itemsBoundingRect().adjusted(-12, -12, 12, 12);
    if (r.isEmpty()) return;
    // Scale between 0.6 and 1.25: text stays readable and a small diagram is not blown up.
    const double s = std::clamp(std::min(viewport()->width() / r.width(), viewport()->height() / r.height()), 0.6, 1.25);
    resetTransform();
    scale(s, s);
    centerOn(r.center());
}

void BlockCanvas::zoomBy(double factor)
{
    const double next = transform().m11() * factor;
    if (next < 0.15 || next > 6) return;
    scale(factor, factor);
}

void BlockCanvas::wheelEvent(QWheelEvent* e)
{
    zoomBy(std::pow(1.15, e->angleDelta().y() / 120.0));
    e->accept();
}

void BlockCanvas::mousePressEvent(QMouseEvent* e)
{
    if (e->button() == Qt::MiddleButton || e->button() == Qt::RightButton) {
        panning_ = true;
        lastPos_ = e->pos();
        viewport()->setCursor(Qt::ClosedHandCursor);
        e->accept();
        return;
    }
    QGraphicsView::mousePressEvent(e);
}

void BlockCanvas::mouseMoveEvent(QMouseEvent* e)
{
    if (panning_) {
        const QPoint d = e->pos() - lastPos_;
        lastPos_ = e->pos();
        horizontalScrollBar()->setValue(horizontalScrollBar()->value() - d.x());
        verticalScrollBar()->setValue(verticalScrollBar()->value() - d.y());
        e->accept();
        return;
    }
    QGraphicsView::mouseMoveEvent(e);
}

void BlockCanvas::mouseReleaseEvent(QMouseEvent* e)
{
    if (panning_ && (e->button() == Qt::MiddleButton || e->button() == Qt::RightButton)) {
        panning_ = false;
        viewport()->unsetCursor();
        e->accept();
        return;
    }
    QGraphicsView::mouseReleaseEvent(e);
}

void BlockCanvas::mouseDoubleClickEvent(QMouseEvent* e)
{
    QGraphicsView::mouseDoubleClickEvent(e);
    if (e->button() != Qt::LeftButton) return;
    for (QGraphicsItem* it = itemAt(e->pos()); it; it = it->parentItem())
        if (auto* b = dynamic_cast<BlockItem*>(it)) {
            emit blockActivated(b->id());
            return;
        }
}
