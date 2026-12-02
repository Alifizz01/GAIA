#include "celllabpage.hpp"
#include "numfmt.hpp"

#include "diagnosticviewer.hpp"
#include "plotwidget.hpp"
#include "theme.hpp"
#include "toolstrip.hpp"

#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QHeaderView>
#include <QListWidget>
#include <QPixmap>
#include <QSplitter>
#include <QTableWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

#include "gaia/ecm_cell.hpp"
#include "gaia/ocv.hpp"

namespace {
QIcon icon(const QString& name) { return QIcon(":/icons/" + name + ".svg"); }

// Cumulative |charge| in Ah and |energy| in Wh of a recorded trace, trapezoid rule on its own time grid.
// simplification: the recorded files carry no capacity column, so the axis and the totals are integrated here.
void integrate(const gaia::ReferenceTrace& r, QVector<double>& ah, double& totalAh, double& totalWh)
{
    ah = QVector<double>(static_cast<qsizetype>(r.t_s.size()), 0.0);
    totalAh = totalWh = 0;
    for (std::size_t k = 1; k < r.t_s.size(); ++k) {
        const double dt = r.t_s[k] - r.t_s[k - 1];
        totalAh += 0.5 * (std::fabs(r.current_a[k]) + std::fabs(r.current_a[k - 1])) * dt / 3600.0;
        totalWh += 0.5 * (std::fabs(r.current_a[k] * r.voltage_v[k]) + std::fabs(r.current_a[k - 1] * r.voltage_v[k - 1])) * dt / 3600.0;
        ah[static_cast<qsizetype>(k)] = totalAh;
    }
}

QVector<double> scaled(QVector<double> v, double k)
{
    for (double& x : v) x *= k;
    return v;
}

QVector<double> vec(const std::vector<double>& v) { return QVector<double>(v.begin(), v.end()); }

QString number(double v, int decimals) { return std::isfinite(v) ? fixedNumber(v, decimals) : QString("-"); }
}  // namespace

CellLabPage::CellLabPage(QWidget* parent) : QWidget(parent)
{
    chemistry_ = new QComboBox;
    for (const std::string& c : gaia::CHEMISTRIES) chemistry_->addItem(QString::fromStdString(c));
    chemistry_->setFixedWidth(72);
    mode_ = new QComboBox;
    mode_->addItems({"Discharge", "Charge"});
    mode_->setFixedWidth(88);
    xAxis_ = new QComboBox;
    xAxis_->addItems({"Delivered capacity (Ah)", "Depth of discharge (%)"});
    xAxis_->setFixedWidth(172);
    xAxis_->setToolTip("Depth of discharge = delivered capacity / nominal capacity of the run's cell * 100 (charged capacity for a charge)");
    cRate_ = new QDoubleSpinBox;
    cRate_->setRange(0.01, 20);
    cRate_->setDecimals(2);
    cRate_->setValue(1.0);
    cRate_->setSuffix(" C");
    cRate_->setFixedWidth(80);
    startSoc_ = new QDoubleSpinBox;
    startSoc_->setRange(-1, 100);
    startSoc_->setDecimals(0);
    startSoc_->setValue(-1);
    startSoc_->setSpecialValueText("auto");
    startSoc_->setSuffix(" %");
    startSoc_->setFixedWidth(80);
    startSoc_->setToolTip("auto: 100 % for a discharge, 0 % for a charge");
    thermal_ = new QCheckBox("on");
    ambient_ = new QDoubleSpinBox;
    ambient_->setRange(-20, 60);
    ambient_->setDecimals(1);
    ambient_->setValue(25);
    ambient_->setSuffix(" degC");
    ambient_->setFixedWidth(88);

    run_ = new QAction(icon("run"), "Run", this);
    clear_ = new QAction(icon("clear_runs"), "Clear Runs", this);
    reference_ = new QAction(icon("reference"), "Recorded PyBaMM reference", this);
    reference_->setCheckable(true);
    reference_->setChecked(true);
    reference_->setToolTip("Draw the recorded PyBaMM trace dashed next to each run it matches");

    list_ = new QListWidget;
    list_->setFrameShape(QFrame::NoFrame);
    list_->setIconSize(QSize(8, 8));
    voltage_ = new PlotWidget("Cell voltage against delivered capacity");
    voltage_->setAxisTitles("Delivered capacity (Ah)", "Voltage (V)");
    temperature_ = new PlotWidget("Cell temperature against time");
    temperature_->setAxisTitles("Time (s)", "Temperature (degC)");
    temperature_->hide();
    table_ = new QTableWidget(0, 5);
    table_->setHorizontalHeaderLabels({"Run", "Delivered (Ah)", "Delivered (Wh)", "RMS 10-100 % (mV)", "Max 10-100 % (mV)"});
    table_->verticalHeader()->hide();
    table_->verticalHeader()->setDefaultSectionSize(20);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setSelectionMode(QAbstractItemView::NoSelection);
    table_->setShowGrid(false);
    table_->setFrameShape(QFrame::NoFrame);
    table_->horizontalHeader()->setSectionsClickable(false);
    const int widths[5] = {210, 100, 100, 130, 130};
    for (int c = 0; c < 5; ++c) {
        table_->setColumnWidth(c, widths[c]);
        table_->horizontalHeaderItem(c)->setTextAlignment((c == 0 ? Qt::AlignLeft : Qt::AlignRight) | Qt::AlignVCenter);
    }

    auto* right = new QWidget;
    auto* v = new QVBoxLayout(right);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(2);
    v->addWidget(voltage_, 4);
    v->addWidget(temperature_, 3);
    v->addWidget(table_);
    auto* split = new QSplitter;
    split->addWidget(list_);
    split->addWidget(right);
    split->setStretchFactor(1, 1);
    split->setSizes({200, 900});
    split->setChildrenCollapsible(false);
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->addWidget(split);

    connect(run_, &QAction::triggered, this, &CellLabPage::runClicked);
    connect(clear_, &QAction::triggered, this, &CellLabPage::clearRuns);
    connect(reference_, &QAction::toggled, this, &CellLabPage::refresh);
    connect(xAxis_, &QComboBox::currentIndexChanged, this, &CellLabPage::refresh);
    connect(chemistry_, &QComboBox::currentIndexChanged, this, &CellLabPage::updateThermalControl);
    connect(list_, &QListWidget::itemChanged, this, [this](QListWidgetItem* it) {
        if (filling_) return;
        const int row = list_->row(it);
        if (row >= 0 && row < static_cast<int>(entries_.size())) entries_[static_cast<std::size_t>(row)].visible = it->checkState() == Qt::Checked;
        refresh();
    });
    updateThermalControl();
    refresh();
}

void CellLabPage::populateToolstrip(ToolstripPage* page)
{
    page->beginSection("Cell");
    page->addForm({{"Chemistry", chemistry_}, {"Mode", mode_}});
    page->addForm({{"C-rate", cRate_}, {"Start SOC", startSoc_}});
    page->beginSection("Conditions");
    page->addForm({{"Thermal", thermal_}, {"Ambient", ambient_}});
    page->beginSection("Runs");
    page->addButton(run_);
    page->addButton(clear_);
    page->beginSection("Reference");
    page->addButton(reference_);
    page->beginSection("Plot");
    page->addForm({{"X axis", xAxis_}});
}

// LFP: the Prada2013 parameter set has no thermal data, so the option is off and says why.
void CellLabPage::updateThermalControl()
{
    bool has = true;
    try {
        has = gaia::load_ecm_params(chemistry_->currentText().toStdString()).has_thermal();
    } catch (const std::exception&) {
    }
    thermal_->setEnabled(has);
    if (!has) thermal_->setChecked(false);
    thermal_->setToolTip(has ? "Lumped thermal model: the cell heats from its own losses"
                             : QString("%1 has no thermal model: its parameter set lacks thermal data").arg(chemistry_->currentText()));
}

void CellLabPage::setControls(const QString& chemistry, bool charge, double cRate, bool thermal)
{
    chemistry_->setCurrentText(chemistry.toUpper());
    mode_->setCurrentIndex(charge ? 1 : 0);
    cRate_->setValue(cRate);
    thermal_->setChecked(thermal && thermal_->isEnabled());
}

gaia::CellRequest CellLabPage::requestFromControls() const
{
    gaia::CellRequest r;
    r.chemistry = chemistry_->currentText().toStdString();
    r.mode = mode_->currentIndex() == 1 ? gaia::CellMode::Charge : gaia::CellMode::Discharge;
    r.c_rate = cRate_->value();
    if (startSoc_->value() >= 0) r.start_soc_pct = startSoc_->value();
    r.thermal = thermal_->isChecked();
    r.ambient_k = ambient_->value() + 273.15;
    return r;
}

QString CellLabPage::stopText(const gaia::CellRun& run)
{
    if (run.stop_reason != gaia::StopReason::SocLimit || run.t_s.empty()) return QString::fromStdString(run.stop_text);
    const bool discharge = run.request.mode == gaia::CellMode::Discharge;
    // The run stops at the first sample at or past the limit; the SOC of that sample overshoots it slightly (-0.1 %),
    // so the sentence names the limit itself.
    const double limit = discharge ? run.request.soc_floor_pct : run.request.soc_ceiling_pct;
    return QString("stopped at the %1 % SOC limit after %2 s at %3 V, the %4 cut-off %5 V was not reached")
        .arg(QString::number(limit, 'g', 6), fixedNumber(run.t_s.back(), 1), fixedNumber(run.voltage_v.back(), 3),
             QString(discharge ? "lower" : "upper"), QString::number(discharge ? run.v_min : run.v_max, 'g', 6));
}

void CellLabPage::runClicked() { addRun(requestFromControls()); }

bool CellLabPage::addRun(const gaia::CellRequest& rq)
{
    Entry e;
    try {
        e.run = gaia::run_cell(rq);
    } catch (const std::exception& ex) {
        emit message(DiagnosticViewer::Error, QString("Cell run refused: %1").arg(ex.what()));
        return false;
    }
    try {
        e.reference = gaia::reference_for(rq);
        if (e.reference) e.comparison = gaia::compare(e.run, *e.reference);
    } catch (const std::exception& ex) {
        e.reference.reset();
        e.comparison.reset();
        emit message(DiagnosticViewer::Warning, QString("Recorded reference not usable: %1").arg(ex.what()));
    }
    const double startSoc = e.run.soc_pct.empty() ? 0.0 : e.run.soc_pct.front();
    e.description = QString("%1 %2C %3")
                        .arg(QString::fromStdString(e.run.chemistry), QString::number(rq.c_rate, 'g', 4), QString::fromStdString(gaia::to_string(rq.mode)));
    if (rq.thermal) e.description += ", thermal";
    if (rq.start_soc_pct) e.description += QString(", start %1 %").arg(fixedNumber(startSoc, 0));
    if (rq.ambient_k && std::fabs(*rq.ambient_k - 298.15) > 1e-9) e.description += QString(", %1 degC").arg(fixedNumber(*rq.ambient_k - 273.15, 0));
    entries_.push_back(e);

    filling_ = true;
    auto* it = new QListWidgetItem(e.description, list_);
    it->setFlags(Qt::ItemIsEnabled | Qt::ItemIsUserCheckable);
    it->setCheckState(Qt::Checked);
    it->setToolTip(QString("%1, %2, start %3 %").arg(e.description, QString(rq.thermal ? "thermal" : "isothermal")).arg(fixedNumber(startSoc, 0)));
    filling_ = false;
    refresh();
    emit message(DiagnosticViewer::Info, QString("Cell lab: %1: %2").arg(e.description, stopText(e.run)));
    return true;
}

void CellLabPage::clearRuns()
{
    entries_.clear();
    filling_ = true;
    list_->clear();
    filling_ = false;
    refresh();
}

bool CellLabPage::temperaturePlotShown() const { return !temperature_->isHidden(); }

void CellLabPage::refresh()
{
    const bool showRef = reference_->isChecked();
    voltage_->clearAll();
    temperature_->clearAll();
    const bool dod = xAxis_->currentIndex() == 1;
    const QString what = dod ? "depth of discharge" : "delivered capacity";
    voltage_->setAxisTitles(xAxis_->currentText(), "Voltage (V)");
    voltage_->setTitle(showRef ? "Cell voltage against " + what + " (dashed: recorded PyBaMM reference)" : "Cell voltage against " + what);
    temperature_->setTitle(showRef ? "Cell temperature against time (dashed: recorded PyBaMM reference)" : "Cell temperature against time");
    bool anyThermal = false;
    filling_ = true;
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        const Entry& e = entries_[i];
        QPixmap swatch(8, 8);
        swatch.fill(theme::seriesColor(static_cast<int>(i)));
        list_->item(static_cast<int>(i))->setIcon(QIcon(swatch));
        if (!e.visible) continue;
        const QColor color = theme::seriesColor(static_cast<int>(i));
        const int s = voltage_->addSeries(e.description);
        voltage_->setSeriesColor(s, color);
        const double k = dod && e.run.nominal_capacity_ah > 0 ? 100.0 / e.run.nominal_capacity_ah : 1.0;  // Ah to % of the nominal capacity
        voltage_->setData(s, scaled(vec(e.run.capacity_ah), k), vec(e.run.voltage_v));

        QVector<double> refAh;
        double rAh = 0, rWh = 0;
        const bool drawRef = showRef && e.reference;
        if (drawRef) {
            integrate(*e.reference, refAh, rAh, rWh);
            const int d = voltage_->addSeries(QString(), SeriesStyle::Dashed);  // no legend entry: the title says what dashed means
            voltage_->setSeriesColor(d, color);
            voltage_->setData(d, scaled(refAh, k), vec(e.reference->voltage_v));
        }
        if (e.run.request.thermal) {
            anyThermal = true;
            QVector<double> t = vec(e.run.t_s), degC;
            for (double k : e.run.temperature_k) degC.push_back(k - 273.15);
            const int ts = temperature_->addSeries(e.description);
            temperature_->setSeriesColor(ts, color);
            temperature_->setData(ts, t, degC);
            if (drawRef && !e.reference->temperature_k.empty()) {
                QVector<double> refC;
                for (double k : e.reference->temperature_k) refC.push_back(k - 273.15);
                const int td = temperature_->addSeries(QString(), SeriesStyle::Dashed);
                temperature_->setSeriesColor(td, color);
                temperature_->setData(td, vec(e.reference->t_s), refC);
            }
        }
    }
    filling_ = false;
    temperature_->setVisible(anyThermal);
    fillTable();
}

void CellLabPage::fillTable()
{
    const bool showRef = reference_->isChecked();
    int visible = 0;
    for (const Entry& e : entries_) visible += e.visible;
    table_->clearSpans();
    table_->setRowCount(visible * 3);
    int row = 0;
    auto put = [this](int r, int c, const QString& text, bool muted = false) {
        auto* it = new QTableWidgetItem(text);
        it->setTextAlignment((c == 0 ? Qt::AlignLeft : Qt::AlignRight) | Qt::AlignVCenter);
        if (muted) it->setForeground(theme::mutedText);
        table_->setItem(r, c, it);
    };
    // Per visible run: the run, its recorded trace (or why there is none), and why it stopped.
    for (const Entry& e : entries_) {
        if (!e.visible) continue;
        const bool cmp = showRef && e.comparison;
        put(row, 0, e.description);
        put(row, 1, number(e.run.capacity_ah.back(), 3));
        put(row, 2, number(e.run.energy_wh.back(), 2));
        put(row, 3, cmp ? number(e.comparison->rms_mv_10_100, 1) : "-");
        put(row, 4, cmp ? number(e.comparison->max_mv_10_100, 1) : "-");
        if (showRef && e.reference) {
            QVector<double> unused;
            double rAh = 0, rWh = 0;
            integrate(*e.reference, unused, rAh, rWh);
            put(row + 1, 0, "  recorded, " + QString::fromStdString(e.reference->info.file), true);
            put(row + 1, 1, number(rAh, 3), true);
            put(row + 1, 2, number(rWh, 2), true);
            if (e.comparison && e.comparison->points_beyond_run > 0) {
                put(row + 1, 3, QString("%1 points after the run not compared").arg(e.comparison->points_beyond_run), true);
                table_->setSpan(row + 1, 3, 1, 2);
            }
        } else {
            put(row + 1, 0, showRef ? "  no recorded reference for this rate" : "  recorded PyBaMM reference is off", true);
            table_->setSpan(row + 1, 0, 1, 5);
        }
        put(row + 2, 0, "  Stop: " + stopText(e.run), true);
        table_->setSpan(row + 2, 0, 1, 5);
        row += 3;
    }
    // the table is as tall as its rows (header 24 px, rows 20 px), with a limit; more rows scroll
    table_->setFixedHeight(std::min(24 + table_->rowCount() * 20 + 4, 250));
}
