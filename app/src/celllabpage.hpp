#pragma once
#include <QWidget>
#include <optional>
#include <vector>

#include "gaia/cell_lab.hpp"

class PlotWidget;
class QAction;
class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QListWidget;
class QTableWidget;
class ToolstripPage;

// The Cell Lab tab: runs of the fitted equivalent-circuit cell, optionally against the recorded PyBaMM traces.
class CellLabPage : public QWidget {
    Q_OBJECT
public:
    struct Entry {
        gaia::CellRun run;
        std::optional<gaia::ReferenceTrace> reference;      // the recorded trace that matches, if any
        std::optional<gaia::CellComparison> comparison;     // compare(run, *reference)
        QString description;
        bool visible = true;
    };

    explicit CellLabPage(QWidget* parent = nullptr);

    void populateToolstrip(ToolstripPage* page);

    // Controls
    void setControls(const QString& chemistry, bool charge, double cRate, bool thermal);
    gaia::CellRequest requestFromControls() const;
    QCheckBox* thermalBox() const { return thermal_; }
    QComboBox* chemistryBox() const { return chemistry_; }
    QAction* referenceAction() const { return reference_; }
    QComboBox* xAxisBox() const { return xAxis_; }  // 0 = delivered capacity (Ah), 1 = depth of discharge (%)
    // The sentence of run.stop_text, with every number formatted by fixedNumber (no "-0.0 %").
    static QString stopText(const gaia::CellRun& run);

    // Runs
    bool addRun(const gaia::CellRequest& request);  // false: refused, the reason went out through message()
    void clearRuns();
    const std::vector<Entry>& entries() const { return entries_; }
    QTableWidget* table() const { return table_; }
    PlotWidget* voltagePlot() const { return voltage_; }
    PlotWidget* temperaturePlot() const { return temperature_; }
    bool temperaturePlotShown() const;

signals:
    void message(int severity, const QString& text);

private:
    void runClicked();
    void refresh();
    void fillTable();
    void updateThermalControl();

    QComboBox *chemistry_, *mode_, *xAxis_;
    QDoubleSpinBox *cRate_, *startSoc_, *ambient_;
    QCheckBox* thermal_;
    QAction *run_, *clear_, *reference_;
    QListWidget* list_;
    PlotWidget *voltage_, *temperature_;
    QTableWidget* table_;
    std::vector<Entry> entries_;
    bool filling_ = false;
};
