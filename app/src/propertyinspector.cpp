#include "propertyinspector.hpp"
#include "numfmt.hpp"

#include "theme.hpp"

#include <QComboBox>
#include <QDoubleSpinBox>
#include <QHeaderView>
#include <QLabel>
#include <QLocale>
#include <QPainter>
#include <QRegularExpression>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>

namespace {
enum Role { KeyRole = Qt::UserRole, MinRole, MaxRole, DecimalsRole, UnitRole, OptionsRole, SignRole };

QString formatValue(const QModelIndex& i)
{
    const QStringList options = i.data(OptionsRole).toStringList();
    if (!options.isEmpty()) return options.value(static_cast<int>(i.data(Qt::EditRole).toDouble()));
    const QString unit = i.data(UnitRole).toString();
    QString number = fixedNumber(i.data(Qt::EditRole).toDouble(), i.data(DecimalsRole).toInt());
    if (i.data(SignRole).toBool() && !number.startsWith('-') && number.contains(QRegularExpression("[1-9]"))) number.prepend('+');
    return number + (unit.isEmpty() ? QString() : " " + unit);
}

class Delegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    QWidget* createEditor(QWidget* parent, const QStyleOptionViewItem&, const QModelIndex& i) const override
    {
        if (i.column() != 1) return nullptr;
        const QStringList options = i.data(OptionsRole).toStringList();
        if (!options.isEmpty()) {
            auto* box = new QComboBox(parent);
            box->addItems(options);
            return box;
        }
        auto* sp = new QDoubleSpinBox(parent);
        sp->setLocale(QLocale::c());
        sp->setFrame(false);
        sp->setButtonSymbols(QAbstractSpinBox::NoButtons);
        sp->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        sp->setKeyboardTracking(false);
        sp->setDecimals(i.data(DecimalsRole).toInt());
        sp->setRange(i.data(MinRole).toDouble(), i.data(MaxRole).toDouble());
        const QString unit = i.data(UnitRole).toString();
        if (!unit.isEmpty()) sp->setSuffix(" " + unit);
        return sp;
    }
    void setEditorData(QWidget* e, const QModelIndex& i) const override
    {
        if (auto* box = qobject_cast<QComboBox*>(e)) {
            box->setCurrentIndex(static_cast<int>(i.data(Qt::EditRole).toDouble()));
            return;
        }
        static_cast<QDoubleSpinBox*>(e)->setValue(i.data(Qt::EditRole).toDouble());
    }
    void setModelData(QWidget* e, QAbstractItemModel* m, const QModelIndex& i) const override
    {
        if (auto* box = qobject_cast<QComboBox*>(e)) {
            m->setData(i, static_cast<double>(box->currentIndex()), Qt::EditRole);
            return;
        }
        auto* sp = static_cast<QDoubleSpinBox*>(e);
        sp->interpretText();
        m->setData(i, sp->value(), Qt::EditRole);
    }
    void initStyleOption(QStyleOptionViewItem* o, const QModelIndex& i) const override
    {
        QStyledItemDelegate::initStyleOption(o, i);
        if (i.column() == 1 && i.parent().isValid()) {
            o->text = formatValue(i);
            o->displayAlignment = Qt::AlignRight | Qt::AlignVCenter;
        }
    }
    QSize sizeHint(const QStyleOptionViewItem& o, const QModelIndex& i) const override
    {
        return QSize(QStyledItemDelegate::sizeHint(o, i).width(), 20);
    }
    void updateEditorGeometry(QWidget* e, const QStyleOptionViewItem& o, const QModelIndex&) const override
    {
        e->setGeometry(o.rect);
    }
    void paint(QPainter* p, const QStyleOptionViewItem& o, const QModelIndex& i) const override
    {
        QStyledItemDelegate::paint(p, o, i);
        p->setPen(QColor("#e4e4e4"));
        p->drawLine(o.rect.bottomLeft(), o.rect.bottomRight());
    }
};
}  // namespace

PropertyInspector::PropertyInspector(QWidget* parent) : QWidget(parent)
{
    title_ = new QLabel(this);
    QFont f = title_->font();
    f.setBold(true);
    title_->setFont(f);
    title_->setContentsMargins(8, 4, 8, 4);

    tree_ = new QTreeWidget(this);
    tree_->setColumnCount(2);
    tree_->setHeaderLabels({"Property", "Value"});
    tree_->setTextElideMode(Qt::ElideNone);  // a label is never cut
    tree_->setRootIsDecorated(false);
    tree_->setItemsExpandable(false);
    tree_->setIndentation(12);
    tree_->setUniformRowHeights(true);
    tree_->setFrameShape(QFrame::NoFrame);
    tree_->setItemDelegate(new Delegate(tree_));
    tree_->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::SelectedClicked
                           | QAbstractItemView::EditKeyPressed);
    tree_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    tree_->header()->setSectionResizeMode(1, QHeaderView::Fixed);
    tree_->header()->setSectionsMovable(false);
    tree_->header()->resizeSection(1, 132);  // refitted by setObject

    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(0);
    lay->addWidget(title_);
    lay->addWidget(tree_);

    connect(tree_, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem* it, int col) {
        if (loading_ || col != 1 || !it->parent()) return;
        const double v = std::clamp(it->data(1, Qt::EditRole).toDouble(), it->data(1, MinRole).toDouble(),
                                    it->data(1, MaxRole).toDouble());
        emit paramChanged(it->data(0, KeyRole).toString(), v);
    });
}

void PropertyInspector::setObject(const QString& title, const QVector<Param>& params)
{
    loading_ = true;
    tree_->clear();
    items_.clear();
    title_->setText(title);

    QHash<QString, QTreeWidgetItem*> groups;
    for (const Param& p : params) {
        QTreeWidgetItem*& g = groups[p.group];
        if (!g) {
            g = new QTreeWidgetItem(tree_);
            g->setText(0, p.group);
            g->setFlags(Qt::ItemIsEnabled);
            QFont f = g->font(0);
            f.setBold(true);
            g->setFont(0, f);
            for (int c = 0; c < 2; ++c) g->setBackground(c, QColor("#e6e6e6"));
            g->setFirstColumnSpanned(true);
            g->setExpanded(true);
        }
        auto* it = new QTreeWidgetItem(g);
        it->setText(0, p.label);
        it->setData(0, KeyRole, p.key);
        it->setData(1, Qt::EditRole, std::clamp(p.value, p.min, p.max));
        it->setData(1, MinRole, p.min);
        it->setData(1, MaxRole, p.max);
        it->setData(1, DecimalsRole, p.decimals);
        it->setData(1, UnitRole, p.unit);
        it->setData(1, OptionsRole, p.options);
        it->setData(1, SignRole, p.showSign);
        Qt::ItemFlags fl = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
        if (p.readOnly)
            it->setForeground(1, theme::mutedText);
        else
            fl |= Qt::ItemIsEditable;
        it->setFlags(fl);
        items_.insert(p.key, it);
    }
    loading_ = false;
    fitColumns();
}

// The Value column is as wide as its longest value (with room for one more digit), the Property column takes the
// rest and is at least as wide as its longest label; the widget's minimum width follows, so the dock cannot be
// made narrower than that.
void PropertyInspector::fitColumns()
{
    const QFontMetrics fm(tree_->font());
    int w0 = 0, w1 = 0;
    for (auto it = items_.cbegin(); it != items_.cend(); ++it) {
        w0 = std::max(w0, fm.horizontalAdvance(it.value()->text(0)));
        w1 = std::max(w1, fm.horizontalAdvance(formatValue(tree_->indexFromItem(it.value(), 1))));
    }
    w1 = std::max(w1 + 2 * fm.horizontalAdvance('0'), 70);
    constexpr int pad = 14, indent = 12;
    tree_->header()->resizeSection(1, w1 + pad);
    setMinimumWidth(indent + w0 + pad + w1 + pad + 4);
}

QStringList PropertyInspector::labels() const
{
    QStringList out;
    for (auto it = items_.cbegin(); it != items_.cend(); ++it) out << it.value()->text(0);
    return out;
}

bool PropertyInspector::allTextFits() const
{
    const QFontMetrics fm(tree_->font());
    const int c0 = tree_->columnWidth(0), c1 = tree_->columnWidth(1);
    for (auto it = items_.cbegin(); it != items_.cend(); ++it) {
        if (it.value()->text(0).endsWith("...")) return false;
        if (12 + fm.horizontalAdvance(it.value()->text(0)) + 14 > c0) return false;
        if (fm.horizontalAdvance(formatValue(tree_->indexFromItem(it.value(), 1))) + 14 > c1) return false;
    }
    return true;
}

void PropertyInspector::setValue(const QString& key, double v)
{
    QTreeWidgetItem* it = items_.value(key);
    if (!it) return;
    loading_ = true;
    it->setData(1, Qt::EditRole, std::clamp(v, it->data(1, MinRole).toDouble(), it->data(1, MaxRole).toDouble()));
    loading_ = false;
}
