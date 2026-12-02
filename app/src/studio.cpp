#include "studio.hpp"

#include "blockcanvas.hpp"
#include "celllabpage.hpp"
#include "diagnosticviewer.hpp"
#include "mainwindow.hpp"
#include "nodeparams.hpp"
#include "packtable.hpp"
#include "propertyinspector.hpp"
#include "scopewidget.hpp"
#include "soclabpage.hpp"

#include <QAction>
#include <QComboBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QSpinBox>
#include <QTimer>
#include <QTreeWidget>
#include <algorithm>

namespace {
constexpr int kBaseWindowS = 60;  // scope window at 1x
}

Studio::Studio(MainWindow& win, QObject* parent) : QObject(parent), win_(win), pack_(this), system_(win.canvas())
{
    const MainWindow::Actions& a = win_.actions();
    connect(a.newPack, &QAction::triggered, &pack_, &PackController::newPack);
    connect(a.exportLog, &QAction::triggered, this, &Studio::exportDialog);
    connect(a.run, &QAction::triggered, &pack_, &PackController::start);
    connect(a.pause, &QAction::triggered, &pack_, &PackController::pause);
    connect(a.step, &QAction::triggered, &pack_, &PackController::stepOnce);
    connect(a.reset, &QAction::triggered, &pack_, &PackController::reset);
    connect(a.inject, &QAction::triggered, this, [this] {
        const int cell = win_.faultCellSpin()->value();
        const auto kind = static_cast<gaia::PackFaultKind>(win_.faultKindCombo()->currentIndex());  // same order as the combo
        pack_.inject(cell, kind);
    });
    connect(a.resetFault, &QAction::triggered, &pack_, &PackController::resetFault);
    connect(a.clearScopes, &QAction::triggered, this, [this] { samples_ = 0; });

    connect(win_.profileCombo(), &QComboBox::currentIndexChanged, this, [this](int i) {
        win_.currentSpin()->setEnabled(i == 0);
        pack_.setProfile(static_cast<loadprofile::Kind>(i));
    });
    connect(win_.currentSpin(), &QDoubleSpinBox::valueChanged, &pack_, &PackController::setManualCurrent);
    connect(win_.ambientSpin(), &QDoubleSpinBox::valueChanged, &pack_, &PackController::setAmbientC);
    connect(win_.speedCombo(), &QComboBox::currentIndexChanged, this, [this] {
        pack_.setSpeed(win_.speedFactor());
        setScopeWindow(kBaseWindowS * win_.speedFactor());
    });

    connect(&pack_, &PackController::rebuilt, this, &Studio::rebuilt);
    connect(&pack_, &PackController::sampled, this, &Studio::sampled);
    connect(&pack_, &PackController::updated, this, [this] { refresh(false); });
    connect(&pack_, &PackController::runChanged, this, &Studio::onRunChanged);
    connect(&pack_, &PackController::message, this, &Studio::log);
    // The answer to Reset Fault stays in the status bar until the BMS state next changes.
    connect(&pack_, &PackController::resetFaultAnswer, this, [this](bool ok) {
        note_ = ok ? "reset accepted" : "reset refused: condition still present";
        noteState_ = pack_.state().state;
    });
    connect(win_.cellLab(), &CellLabPage::message, this, &Studio::log);
    connect(win_.socLab(), &SocLabPage::message, this, &Studio::log);
    connect(&win_, &MainWindow::nodeSelected, this, &Studio::showNode);
    connect(win_.packTable(), &PackTable::cellSelected, this, [this](int i) { win_.selectNode(QString("cell%1").arg(i + 1)); });
    connect(win_.inspector(), &PropertyInspector::paramChanged, this, &Studio::onParam);

    win_.currentSpin()->setEnabled(true);
    pack_.setSpeed(win_.speedFactor());
    addScopes();
    liveClock_.start();
    log(DiagnosticViewer::Info, "GAIA Studio started");
    rebuilt();
}

void Studio::log(int severity, const QString& text)
{
    win_.diagnostics()->log(static_cast<DiagnosticViewer::Severity>(severity), text);
}

void Studio::addScopes()
{
    ScopePanel* sp = win_.scopes();
    sp->addScope("Pack voltage", "V")->addSeries("pack voltage");
    ScopeWidget* i = sp->addScope("Current", "A");
    i->addSeries("requested");
    i->addSeries("actual");
    ScopeWidget* s = sp->addScope("State of charge", "%");
    s->addSeries("estimated");
    s->addSeries("true");
    sp->addScope("Hottest cell", "degC")->addSeries("temperature");
}

void Studio::setScopeWindow(double seconds)
{
    for (ScopeWidget* s : win_.scopes()->scopes()) s->setWindowSeconds(seconds);
}

void Studio::sampled(const gaia::PackState& st)
{
    const auto& scopes = win_.scopes()->scopes();
    double hottest = st.cells.empty() ? 0.0 : st.cells.front().temperature;
    for (const gaia::PackCell& c : st.cells) hottest = std::max(hottest, c.temperature);
    scopes.at(0)->append("pack voltage", st.time, st.pack_voltage);
    scopes.at(1)->append("requested", st.time, st.requested_current);
    scopes.at(1)->append("actual", st.time, st.pack_current);
    scopes.at(2)->append("estimated", st.time, st.soc_estimated);
    scopes.at(2)->append("true", st.time, st.soc_true);
    scopes.at(3)->append("temperature", st.time, hottest);
    ++samples_;
}

void Studio::onRunChanged(PackController::Run r)
{
    win_.setRunState(r == PackController::Run::Ready ? MainWindow::RunState::Ready
                     : r == PackController::Run::Running ? MainWindow::RunState::Running
                                                         : MainWindow::RunState::Paused);
}

// The Model Browser: Pack with its cells, BMS with its three functions, Contactors, Load, Environment.
void Studio::buildNodes()
{
    win_.clearModelNodes();
    win_.addModelNode("pack", "Pack");
    for (std::size_t i = 0; i < pack_.state().cells.size(); ++i) win_.addModelNode(QString("cell%1").arg(i + 1), QString("Cell %1").arg(i + 1), "pack");
    win_.addModelNode("bms", "BMS");
    win_.addModelNode("soc", "SOC estimator", "bms");
    win_.addModelNode("protection", "Protection", "bms");
    win_.addModelNode("balancing", "Balancing", "bms");
    win_.addModelNode("contactors", "Contactors");
    win_.addModelNode("load", "Load");
    win_.addModelNode("environment", "Environment");
    win_.modelBrowser()->expandAll();
}

void Studio::rebuilt()
{
    building_ = true;
    note_.clear();
    const QString keep = node_;
    system_.build(pack_.state());
    buildNodes();
    win_.scopes()->clearAll();
    samples_ = 0;
    win_.setFaultCellMax(static_cast<int>(pack_.state().cells.size()));
    QTimer::singleShot(0, win_.canvas(), &BlockCanvas::fitAll);
    building_ = false;
    node_.clear();
    win_.selectNode(win_.hasNode(keep) ? keep : "pack");
    refresh(true);
}

void Studio::showNode(const QString& id)
{
    if (id.isEmpty()) return;
    node_ = id;
    win_.inspector()->setObject(nodeparams::title(id, pack_.state()), nodeparams::forNode(id, pack_));
    if (id.startsWith("cell")) win_.packTable()->selectCell(id.mid(4).toInt() - 1);
}

void Studio::onParam(const QString& key, double value)
{
    if (key.startsWith("cfg|")) nodeparams::applyConfig(key, value, pack_.edited());
}

void Studio::refresh(bool forceInspector)
{
    if (building_) return;
    const gaia::PackState& st = pack_.state();
    system_.update(st);
    win_.packTable()->refresh(st, pack_.session().engine().bms_controller.protection_system.config);
    const QString bms = QString::fromStdString(gaia::to_string(st.state));
    win_.setTelemetry(st.time, st.soc_estimated, st.soc_true, bms);
    if (!note_.isEmpty() && st.state != noteState_) note_.clear();
    if (!note_.isEmpty()) {
        win_.setStatus(note_);
    } else if (!st.latched.empty()) {
        QStringList names;
        for (gaia::ProtectionFaultType t : st.latched) names << QString::fromStdString(gaia::to_string(t));
        win_.setStatus("TRIP: " + names.join(", "));
    } else if (!st.faults.empty()) {
        win_.setStatus("protection alarm active");
    } else {
        win_.setStatus("no fault");
    }
    if (forceInspector || liveClock_.elapsed() >= 200) {  // live values about 5 times per second
        liveClock_.restart();
        for (const Param& p : nodeparams::forNode(node_, pack_))
            if (p.key.startsWith("live|")) win_.inspector()->setValue(p.key, p.value);
    }
}

void Studio::setProfile(loadprofile::Kind kind) { win_.profileCombo()->setCurrentIndex(static_cast<int>(kind)); }
void Studio::setManualCurrent(double amps) { win_.currentSpin()->setValue(amps); }
void Studio::setAmbient(double degC) { win_.ambientSpin()->setValue(degC); }

bool Studio::exportLog(const QString& path)
{
    const QString err = pack_.exportCsv(path);
    if (!err.isEmpty()) {
        log(DiagnosticViewer::Error, QString("Cannot write %1: %2").arg(QFileInfo(path).fileName(), err));
        return false;
    }
    log(DiagnosticViewer::Info, QString("Log exported: %1 (%2 rows)").arg(QFileInfo(path).fileName()).arg(pack_.state().history.time.size()));
    return true;
}

void Studio::exportDialog()
{
    const QString f = QFileDialog::getSaveFileName(&win_, "Export Log", QDir::homePath() + "/gaia_log.csv", "CSV (*.csv)");
    if (!f.isEmpty()) exportLog(f);
}
