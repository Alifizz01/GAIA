#pragma once
#include <QWidget>
#include <optional>

#include "gaia/soc_benchmark.hpp"

class PlotWidget;
class QAction;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QTableWidget;
class ToolstripPage;

// The SOC Lab tab: the three SOC estimators against a truth cell (recorded PyBaMM trace or the fitted cell).
class SocLabPage : public QWidget {
    Q_OBJECT
public:
    explicit SocLabPage(QWidget* parent = nullptr);

    void populateToolstrip(ToolstripPage* page);

    // Controls
    void setControls(const QString& chemistry, bool recordedTruth, gaia::ResistanceMode resistance);
    gaia::SocBenchmarkRequest requestFromControls() const;
    QAction* runAction() const { return run_; }
    QDoubleSpinBox* resistanceValueBox() const { return resistanceValue_; }  // mOhm, editable in the Value mode only

    // Result of the last run
    bool run();  // false: refused, the reason went out through message()
    const std::optional<gaia::SocBenchmarkResult>& result() const { return result_; }
    QTableWidget* table() const { return table_; }
    QString infoLine() const;
    PlotWidget* socPlot() const { return soc_; }
    PlotWidget* errorPlot() const { return error_; }

signals:
    void message(int severity, const QString& text);

private:
    void updateEnabled();
    void display(const gaia::SocBenchmarkResult& r);

    QComboBox *chemistry_, *truth_, *resistance_;
    QDoubleSpinBox *duration_, *guess_, *voltageNoise_, *currentNoise_, *currentOffset_, *resistanceValue_, *seed_;
    QAction* run_;
    PlotWidget *soc_, *error_;
    QTableWidget* table_;
    QLabel* info_;
    std::optional<gaia::SocBenchmarkResult> result_;
    double durationS_ = 0;
};
