#include "packtable.hpp"
#include "numfmt.hpp"

#include "theme.hpp"

#include <QApplication>
#include <QHeaderView>
#include <QLabel>
#include <QPainter>
#include <QStyledItemDelegate>
#include <QTableWidget>
#include <QVBoxLayout>
#include <algorithm>

namespace {
enum Column { CCell, CVoltage, CSocTrue, CSocEst, CTemp, CBalancing, CLeak, CCapacity, CCount };
constexpr int kEstimateRole = Qt::UserRole + 1;
constexpr int kRedRole = Qt::UserRole + 2;
constexpr int kSocRole = Qt::UserRole + 3;

// Text colour of the row, light selection (a red row stays red when selected) and, in the SOC column,
// the bar and the tick.
class CellDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void initStyleOption(QStyleOptionViewItem* o, const QModelIndex& i) const override
    {
        QStyledItemDelegate::initStyleOption(o, i);
        const QColor text = i.data(kRedRole).toBool() ? theme::alarm : theme::text;
        o->palette.setColor(QPalette::Highlight, QColor("#dce6f0"));
        o->palette.setColor(QPalette::HighlightedText, text);
        o->palette.setColor(QPalette::Text, text);
        o->palette.setColor(QPalette::WindowText, text);
    }

    void paint(QPainter* p, const QStyleOptionViewItem& opt, const QModelIndex& i) const override
    {
        QStyleOptionViewItem o = opt;
        initStyleOption(&o, i);
        if (i.column() != CSocTrue) {
            QStyledItemDelegate::paint(p, opt, i);
            return;
        }
        const QString number = o.text;
        o.text.clear();
        const QWidget* w = o.widget;
        (w ? w->style() : QApplication::style())->drawControl(QStyle::CE_ItemViewItem, &o, p, w);

        const QRect r = o.rect.adjusted(6, 0, -6, 0);
        const int textW = 40;
        const QRect bar(r.left(), r.center().y() - 2, r.width() - textW - 8, 5);
        p->save();
        p->setPen(theme::line);
        p->setBrush(Qt::white);
        p->drawRect(bar);
        const double soc = std::clamp(i.data(kSocRole).toDouble(), 0.0, 100.0);
        const double est = std::clamp(i.data(kEstimateRole).toDouble(), 0.0, 100.0);
        p->fillRect(QRectF(bar.left() + 1, bar.top() + 1, (bar.width() - 1) * soc / 100.0, bar.height() - 1), theme::accent);
        const int tickX = bar.left() + static_cast<int>((bar.width() - 1) * est / 100.0);
        p->setPen(theme::text);
        p->drawLine(tickX, bar.top() - 3, tickX, bar.bottom() + 3);
        p->setPen(i.data(kRedRole).toBool() ? theme::alarm : theme::text);
        p->drawText(QRect(bar.right() + 8, r.top(), textW, r.height()), Qt::AlignRight | Qt::AlignVCenter, number);
        p->restore();
    }
};

QTableWidgetItem* item(const QString& text, bool right)
{
    auto* it = new QTableWidgetItem(text);
    it->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
    it->setTextAlignment((right ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter);
    return it;
}
}  // namespace

PackTable::PackTable(QWidget* parent) : QWidget(parent)
{
    summary_ = new QLabel;
    summary_->setContentsMargins(8, 6, 8, 6);
    table_ = new QTableWidget(0, CCount);
    table_->setHorizontalHeaderLabels({"Cell", "Voltage (V)", "SOC true (%)", "SOC estimated (%)", "Temperature (degC)",
                                       "Balancing", "Leak", "Capacity (Ah)"});
    table_->verticalHeader()->hide();
    table_->verticalHeader()->setDefaultSectionSize(22);
    table_->setItemDelegate(new CellDelegate(table_));
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setShowGrid(false);
    table_->setFrameShape(QFrame::NoFrame);
    table_->horizontalHeader()->setHighlightSections(false);
    table_->horizontalHeader()->setSectionsClickable(false);
    table_->horizontalHeader()->setStretchLastSection(false);
    const int widths[CCount] = {60, 100, 200, 130, 140, 90, 60, 110};
    for (int c = 0; c < CCount; ++c) {
        table_->setColumnWidth(c, widths[c]);
        const bool text = c == CCell || c == CBalancing || c == CLeak;  // headers sit on the side of their values
        table_->horizontalHeaderItem(c)->setTextAlignment((text ? Qt::AlignLeft : Qt::AlignRight) | Qt::AlignVCenter);
    }

    auto* l = new QVBoxLayout(this);
    l->setContentsMargins(0, 0, 0, 0);
    l->setSpacing(0);
    l->addWidget(summary_);
    l->addWidget(table_);
    connect(table_, &QTableWidget::currentCellChanged, this, [this](int row) {
        if (!filling_ && row >= 0) emit cellSelected(row);
    });
}

void PackTable::refresh(const gaia::PackState& s, const gaia::ProtectionConfig& limits)
{
    filling_ = true;
    const int n = static_cast<int>(s.cells.size());
    const int keep = table_->currentRow();
    if (table_->rowCount() != n) table_->setRowCount(n);
    for (int r = 0; r < n; ++r) {
        const gaia::PackCell& c = s.cells[static_cast<std::size_t>(r)];
        const bool red = c.leak || c.voltage > limits.overvoltage_threshold || c.voltage < limits.undervoltage_threshold ||
                         c.temperature > limits.overtemperature_threshold || c.temperature < limits.undertemperature_threshold;
        const QString text[CCount] = {QString::number(r + 1),           fixedNumber(c.voltage, 3),
                                      fixedNumber(c.soc, 1),    fixedNumber(c.soc_est, 1),
                                      fixedNumber(c.temperature, 1), c.bleeding ? "on" : "off",
                                      c.leak ? "yes" : "no",             fixedNumber(c.capacity, 2)};
        for (int col = 0; col < CCount; ++col) {
            QTableWidgetItem* it = table_->item(r, col);
            if (!it) {
                it = item(text[col], col != CCell && col != CBalancing && col != CLeak);
                table_->setItem(r, col, it);
            }
            it->setText(text[col]);
            it->setData(kRedRole, red);
            if (col == CSocTrue) {  // the bar and the tick read these, the text is the number beside the bar
                it->setData(kSocRole, c.soc);
                it->setData(kEstimateRole, c.soc_est);
            }
        }
    }
    if (keep >= 0 && keep < n) table_->selectRow(keep);
    filling_ = false;

    auto onOff = [](bool closed) { return QString(closed ? "closed" : "open"); };
    summary_->setText(QString("Pack %1 V   |   %2 A   |   BMS state %3   |   charge contactor %4   |   discharge contactor %5   |   "
                              "SOC estimate %6 % against true %7 %   |   energy out %8 Wh, in %9 Wh")
                          .arg(fixedNumber(s.pack_voltage, 2)).arg(fixedNumber(s.pack_current, 1))
                          .arg(QString::fromStdString(gaia::to_string(s.state)), onOff(s.charge_contactor), onOff(s.discharge_contactor))
                          .arg(fixedNumber(s.soc_estimated, 1)).arg(fixedNumber(s.soc_true, 1))
                          .arg(fixedNumber(s.energy_out_wh, 1)).arg(fixedNumber(s.energy_in_wh, 1)));
}

QString PackTable::summary() const { return summary_->text(); }
bool PackTable::rowIsRed(int row) const
{
    const QTableWidgetItem* it = table_->item(row, CCell);
    return it && it->data(kRedRole).toBool();
}

void PackTable::selectCell(int index)
{
    filling_ = true;
    if (index >= 0 && index < table_->rowCount()) table_->selectRow(index);
    filling_ = false;
}
