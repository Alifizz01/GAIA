#include "soclabpage.hpp"
#include "numfmt.hpp"

#include "diagnosticviewer.hpp"
#include "plotwidget.hpp"
#include "theme.hpp"
#include "toolstrip.hpp"

#include <QAction>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QHeaderView>
#include <QLabel>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

#include "gaia/ecm_cell.hpp"
#include "gaia/ocv.hpp"

namespace {
QIcon icon(const QString& name) { return QIcon(":/icons/" + name + ".svg"); }

QDoubleSpinBox* spin(double lo, double hi, double value, int decimals, const QString& suffix, int width = 84)
{
    auto* s = new QDoubleSpinBox;
    s->setRange(lo, hi);
    s->setDecimals(decimals);
    s->setValue(value);
    s->setSuffix(suffix);
    s->setFixedWidth(width);
    return s;
}

const char* const kNames[3] = {"Coulomb counting", "Kalman filter", "Adaptive EKF"};
}  // namespace

SocLabPage::SocLabPage(QWidget* parent) : QWidget(parent)
{
    chemistry_ = new QComboBox;
    for (const std::string& c : gaia::CHEMISTRIES) chemistry_->addItem(QString::fromStdString(c));
    chemistry_->setFixedWidth(72);
    truth_ = new QComboBox;
    truth_->addItems({"Recorded PyBaMM reference", "Fitted cell"});
    truth_->setFixedWidth(204);
    resistance_ = new QComboBox;
    resistance_->addItems({"Datasheet", "Old default", "Value"});
    resistance_->setCurrentIndex(0);  // the UI default is the datasheet DC resistance
    resistance_->setFixedWidth(100);
    resistance_->setToolTip("R0 the Kalman filters assume: the datasheet DC resistance of the fitted cell, their old default of 0.06 / capacity ohm, or a value");
    duration_ = spin(60, 21600, 2700, 0, " s");
    guess_ = spin(0, 100, 80, 0, " %");
    voltageNoise_ = spin(0, 100, 5, 1, " mV");
    currentNoise_ = spin(0, 20, 2, 1, " % C");
    currentNoise_->setToolTip("Standard deviation of the current noise, in percent of the cell capacity");
    currentOffset_ = spin(-20, 20, 1, 1, " % C");
    currentOffset_->setToolTip("Constant current sensor offset, in percent of the cell capacity");
    resistanceValue_ = spin(0.1, 500, 5, 2, " mOhm", 100);
    seed_ = spin(0, 999999, 0, 0, "", 80);
    run_ = new QAction(icon("run"), "Run", this);

    soc_ = new PlotWidget("State of charge");
    soc_->setAxisTitles("Time (s)", "SOC (%)");
    error_ = new PlotWidget("Estimation error in % SOC (estimate minus truth)");
    error_->setAxisTitles("Time (s)", "Error (%)");
    table_ = new QTableWidget(3, 3);
    table_->setHorizontalHeaderLabels({"Estimator", "RMSE after 10 min (% SOC)", "Final error (% SOC)"});
    table_->verticalHeader()->hide();
    table_->verticalHeader()->setDefaultSectionSize(20);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setSelectionMode(QAbstractItemView::NoSelection);
    table_->setShowGrid(false);
    table_->setFrameShape(QFrame::NoFrame);
    table_->horizontalHeader()->setSectionsClickable(false);
    table_->setColumnWidth(0, 200);
    table_->setColumnWidth(1, 200);
    table_->setColumnWidth(2, 200);
    for (int c = 1; c < 3; ++c) table_->horizontalHeaderItem(c)->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
    table_->setFixedHeight(24 + 3 * 20 + 2);
    info_ = new QLabel("No run yet. Press Run.");
    info_->setContentsMargins(8, 4, 8, 4);

    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(2);
    v->addWidget(soc_, 5);
    v->addWidget(error_, 4);
    v->addWidget(table_);
    v->addWidget(info_);

    connect(run_, &QAction::triggered, this, [this] { run(); });
    connect(truth_, &QComboBox::currentIndexChanged, this, &SocLabPage::updateEnabled);
    connect(chemistry_, &QComboBox::currentIndexChanged, this, &SocLabPage::updateEnabled);
    connect(resistance_, &QComboBox::currentIndexChanged, this, &SocLabPage::updateEnabled);
    updateEnabled();
}

void SocLabPage::populateToolstrip(ToolstripPage* page)
{
    page->beginSection("Truth");
    page->addForm({{"Chemistry", chemistry_}, {"Truth source", truth_}});
    page->addForm({{"Duration", duration_}, {"Initial guess", guess_}});
    page->beginSection("Sensors");
    page->addForm({{"Voltage noise", voltageNoise_}, {"Current noise", currentNoise_}});
    page->addForm({{"Current offset", currentOffset_}, {"Seed", seed_}});
    page->beginSection("Kalman filters");
    page->addForm({{"Assumed R0", resistance_}, {"R0 value", resistanceValue_}});
    page->beginSection("Run");
    page->addButton(run_);
}

// The recorded truth is the fixed 2700 s profile; only the fitted cell runs for any duration.
void SocLabPage::updateEnabled()
{
    const bool recorded = truth_->currentIndex() == 0;
    if (recorded) duration_->setValue(2700);
    duration_->setEnabled(!recorded);
    // Datasheet and Old default show the resistance the Kalman filters will really use for the chosen chemistry;
    // only Value can be edited.
    const int mode = resistance_->currentIndex();
    resistanceValue_->setEnabled(mode == 2);
    if (mode != 2) {
        try {
            const gaia::EcmParams p = gaia::load_ecm_params(chemistry_->currentText().toStdString());
            const QSignalBlocker block(resistanceValue_);
            resistanceValue_->setValue(mode == 0 ? p.dc_resistance_10s_50pct_mohm : 60.0 / p.capacity_ah);  // old default: 0.06 / capacity_ah ohm
        } catch (const std::exception&) {
        }
    }
}

void SocLabPage::setControls(const QString& chemistry, bool recordedTruth, gaia::ResistanceMode resistance)
{
    chemistry_->setCurrentText(chemistry.toUpper());
    truth_->setCurrentIndex(recordedTruth ? 0 : 1);
    resistance_->setCurrentIndex(resistance == gaia::ResistanceMode::Datasheet ? 0 : resistance == gaia::ResistanceMode::Default ? 1 : 2);
}

gaia::SocBenchmarkRequest SocLabPage::requestFromControls() const
{
    gaia::SocBenchmarkRequest r;
    r.chemistry = chemistry_->currentText().toStdString();
    r.truth = truth_->currentIndex() == 0 ? gaia::TruthSource::RecordedPyBaMM : gaia::TruthSource::EcmCell;
    r.duration_s = duration_->value();
    r.initial_soc_guess_pct = guess_->value();
    r.voltage_noise_v = voltageNoise_->value() / 1000.0;
    r.current_noise_frac = currentNoise_->value() / 100.0;
    r.current_offset_frac = currentOffset_->value() / 100.0;
    r.seed = static_cast<std::uint64_t>(seed_->value());
    switch (resistance_->currentIndex()) {
    case 0: r.resistance = gaia::ResistanceMode::Datasheet; break;
    case 1: r.resistance = gaia::ResistanceMode::Default; break;
    default:
        r.resistance = gaia::ResistanceMode::Explicit;
        r.resistance_ohm = resistanceValue_->value() / 1000.0;
    }
    return r;
}

bool SocLabPage::run()
{
    try {
        const gaia::SocBenchmarkRequest req = requestFromControls();
        result_ = gaia::run_soc_benchmark(req);
        durationS_ = req.duration_s;
    } catch (const std::exception& e) {
        emit message(DiagnosticViewer::Error, QString("SOC lab run refused: %1").arg(e.what()));
        return false;
    }
    display(*result_);
    emit message(DiagnosticViewer::Info, "SOC lab: " + infoLine());
    return true;
}

QString SocLabPage::infoLine() const { return info_->text(); }

void SocLabPage::display(const gaia::SocBenchmarkResult& r)
{
    const QVector<double> t(r.truth.t_s.begin(), r.truth.t_s.end());
    soc_->clearAll();
    error_->clearAll();
    const QColor colours[4] = {theme::text, theme::seriesColor(1), theme::seriesColor(0), theme::seriesColor(2)};
    const int truth = soc_->addSeries("Truth");
    soc_->setSeriesColor(truth, colours[0]);
    soc_->setData(truth, t, QVector<double>(r.truth.soc_pct.begin(), r.truth.soc_pct.end()));
    for (int k = 0; k < 3; ++k) {
        const gaia::SocEstimatorResult& e = r.estimators[static_cast<std::size_t>(k)];
        const int s = soc_->addSeries(kNames[k]);
        soc_->setSeriesColor(s, colours[k + 1]);
        soc_->setData(s, t, QVector<double>(e.soc_pct.begin(), e.soc_pct.end()));
        QVector<double> err;
        for (std::size_t i = 0; i < e.soc_pct.size(); ++i) err.push_back(e.soc_pct[i] - r.truth.soc_pct[i]);
        const int d = error_->addSeries(kNames[k]);
        error_->setSeriesColor(d, colours[k + 1]);
        error_->setData(d, t, err);

        auto cell = [this, k](int col, const QString& text, bool right) {
            auto* it = new QTableWidgetItem(text);
            it->setTextAlignment((right ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter);
            table_->setItem(k, col, it);
        };
        cell(0, kNames[k], false);
        cell(1, std::isfinite(e.rmse_after_10min_pct) ? fixedNumber(e.rmse_after_10min_pct, 2) : QString("-"), true);
        cell(2, fixedNumber(e.final_error_pct, 2), true);
    }
    error_->addVLine(r.settle_time_s, "10 min settling");
    // a tidy SOC axis: the data rounded out to whole tens (the estimates can leave 0 to 100 %)
    double lo = 0, hi = 100;
    for (const gaia::SocEstimatorResult& e : r.estimators)
        for (double v : e.soc_pct) lo = std::min(lo, v), hi = std::max(hi, v);
    soc_->setYRange(std::floor(lo / 10) * 10, std::ceil(hi / 10) * 10);
    const bool recorded = r.truth_source == gaia::TruthSource::RecordedPyBaMM;
    const char* mode = r.resistance == gaia::ResistanceMode::Datasheet ? "datasheet"
                       : r.resistance == gaia::ResistanceMode::Default  ? "old default"
                                                                         : "value";
    info_->setText(QString("Truth: %1, %2 %3 Ah, %4 s.   Kalman filters assumed R0 = %5 mOhm (%6).")
                       .arg(QString(recorded ? "recorded PyBaMM reference" : "fitted cell"), QString::fromStdString(r.chemistry),
                            QString::number(r.capacity_ah, 'g', 3), fixedNumber(durationS_, 0),
                            fixedNumber(r.kalman_r0_ohm * 1000.0, 2), QString(mode)));
}
