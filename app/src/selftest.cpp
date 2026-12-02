#include "selftest.hpp"
#include "numfmt.hpp"

#include "blockcanvas.hpp"
#include "celllabpage.hpp"
#include "diagnosticviewer.hpp"
#include "loadprofile.hpp"
#include "mainwindow.hpp"
#include "nodeparams.hpp"
#include "packtable.hpp"
#include "plotwidget.hpp"
#include "paths.hpp"
#include "script.hpp"
#include "soclabpage.hpp"
#include "studio.hpp"
#include "systemview.hpp"
#include "toolstrip.hpp"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QSet>
#include <QTabBar>
#include <QDockWidget>
#include <QRegularExpression>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QDockWidget>
#include <QEventLoop>
#include <QFile>
#include <QLocale>
#include <QTableWidget>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTimer>
#include <cmath>
#include <cstdio>

#include "gaia/cell_lab.hpp"
#include "gaia/soc_benchmark.hpp"

namespace {
int failures = 0;

void check(bool ok, const QString& name, const QString& detail = {})
{
    std::printf("%s: %s%s\n", ok ? "PASS" : "FAIL", name.toUtf8().constData(), detail.isEmpty() ? "" : (" (" + detail + ")").toUtf8().constData());
    if (!ok) ++failures;
}

int diagnosticCount(DiagnosticViewer* dv, const QString& severity, const QString& contains)
{
    int n = 0;
    for (int i = 0; i < dv->topLevelItemCount(); ++i)
        n += dv->topLevelItem(i)->text(1) == severity && dv->topLevelItem(i)->text(2).contains(contains);
    return n;
}

// The three profiles against values computed by hand from the formulas of app.js for a 50 Ah pack
// (profileAt: current = segment C-rate * Ah, with x = t % period walked through the segments).
//   pulsed, period 30 s: [0,10) 1.8C, [10,30) 0C.
//   drive, period 120 s: [0,10) 1.8C, [10,50) 0.6C, [50,58) -0.5C, [58,68) 0C, [68,80) 1.4C, [80,110) 1.0C, [110,120) -0.8C.
void testProfiles()
{
    struct Sample {
        double t, amps;
    };
    const Sample pulsed[10] = {{0, 90}, {5, 90}, {9.9, 90}, {10, 0}, {15, 0}, {29.9, 0}, {30, 90}, {40, 0}, {100, 0}, {125, 90}};
    const Sample drive[10] = {{0, 90}, {9.9, 90}, {10, 30}, {49.9, 30}, {50, -25}, {60, 0}, {70, 70}, {85, 50}, {115, -40}, {130, 30}};
    bool okP = true, okD = true, okM = true;
    for (const Sample& s : pulsed) okP = okP && std::abs(loadprofile::currentAt(loadprofile::Kind::Pulsed, s.t, 7, 50) - s.amps) < 1e-9;
    for (const Sample& s : drive) okD = okD && std::abs(loadprofile::currentAt(loadprofile::Kind::Drive, s.t, 7, 50) - s.amps) < 1e-9;
    for (const Sample& s : pulsed) okM = okM && loadprofile::currentAt(loadprofile::Kind::Manual, s.t, 37.5, 50) == 37.5;
    check(okP, "pulsed profile: 10 sample times equal the values of the app.js formula (90 A in [0,10) s, 0 A in [10,30) s)");
    check(okD, "drive profile: 10 sample times equal the values of the app.js formula (90, 90, 30, 30, -25, 0, 70, 50, -40, 30 A)");
    check(okM, "manual profile: the set current at 10 sample times");
    check(std::abs(loadprofile::secondsToChange(loadprofile::Kind::Pulsed, 9.9) - 0.1) < 1e-9 &&
              std::abs(loadprofile::secondsToChange(loadprofile::Kind::Drive, 58) - 10) < 1e-9,
          "profile edges: 0.1 s to the pulse edge at 9.9 s, 10 s from 58 s to 68 s in the drive cycle");
}

void testShell(Studio& st)
{
    MainWindow& w = st.window();
    PackController& pc = st.pack();
    const gaia::PackState& s = pc.state();
    check(s.cells.size() == 12 && w.packTable()->table()->rowCount() == 12, "default pack builds and the Pack table has one row per cell",
          QString("%1 cells, %2 rows").arg(s.cells.size()).arg(w.packTable()->table()->rowCount()));
    check(w.windowTitle() == "GAIA Studio", "window title is GAIA Studio");

    w.toolstrip()->setCurrentTab("CELL LAB");
    const bool a = w.centreTabs()->tabText(w.centreTabs()->currentIndex()) == "Cell Lab";
    w.centreTabs()->setCurrentIndex(3);
    const bool b = w.toolstrip()->currentTabName() == "SOC LAB";
    w.centreTabs()->setCurrentIndex(1);
    const bool c = w.toolstrip()->currentTabName() == "SIMULATION";
    check(a && b && c, "toolstrip tab and centre tab follow each other (CELL LAB, SOC LAB, back to SIMULATION)");

    // a 1C discharge (50 A on 50 Ah)
    const double soc0 = s.soc_true;
    st.setManualCurrent(50);
    pc.advance(600);
    check(s.soc_true < soc0 - 5 && st.scopeSamples() > 50, "1C discharge: the true SOC goes down and the scopes receive samples",
          QString("true SOC %1 % to %2 %, %3 scope samples").arg(fixedNumber(soc0, 2)).arg(fixedNumber(s.soc_true, 2)).arg(st.scopeSamples()));
    bool labels = true;
    for (const QString& id : SystemView::wireIds()) labels = labels && !w.canvas()->wireLabel(id).trimmed().isEmpty();
    check(labels && SystemView::wireIds().size() == 8, "every wire has a non-empty label", w.canvas()->wireLabel("w_cur").replace('\n', ' '));
    check(w.canvas()->wireLabel("w_cur").contains("50.0 A"), "wire label shows the pack current of the library state", w.canvas()->wireLabel("w_cur").replace('\n', ' '));
}

void testTrip(Studio& st)
{
    MainWindow& w = st.window();
    PackController& pc = st.pack();
    pc.newPack();
    st.window().diagnostics()->clear();
    st.setManualCurrent(150);
    pc.advance(5);
    check(!pc.state().latched.empty() && pc.state().state == gaia::BMSState::FAULT, "150 A discharge trips the BMS into FAULT",
          QString::fromStdString(gaia::to_string(pc.state().state)));
    check(diagnosticCount(w.diagnostics(), "Error", "TRIP") == 1, "the TRIP event appears once in the Diagnostic Viewer");
    pc.advance(5);
    check(diagnosticCount(w.diagnostics(), "Error", "TRIP") == 1, "and still once after 5 more seconds");
    check(w.canvas()->blockFault("protection") && w.canvas()->blockFault("contactors"), "the fault border is set on Protection and Contactors");
    check(w.canvas()->blockBadge("contactors").contains("dsg open"), "the contactor badge shows the discharge contactor open", w.canvas()->blockBadge("contactors"));
    st.setManualCurrent(0);
}

void testReset(Studio& st)
{
    PackController& pc = st.pack();
    pc.newPack();
    st.setManualCurrent(0);
    pc.advance(2);
    pc.inject(3, gaia::PackFaultKind::OVERHEAT);
    pc.advance(5);
    const bool tripped = !pc.state().latched.empty();
    const bool hot = pc.resetFault();
    pc.inject(3, gaia::PackFaultKind::HEAL);
    pc.advance(3);
    const bool cool = pc.resetFault();
    check(tripped && !hot && cool, "overheated cell: reset refused while hot, accepted after cooling",
          QString("tripped %1, reset while hot %2, reset after heal %3").arg(tripped).arg(hot).arg(cool));
}

void testProfilesOnPack(Studio& st)
{
    PackController& pc = st.pack();
    st.setManualCurrent(0);
    pc.newPack();
    st.setProfile(loadprofile::Kind::Pulsed);
    pc.advance(2);
    const double on = pc.state().requested_current;
    pc.advance(10);
    const double off = pc.state().requested_current;
    check(std::abs(on - 90) < 1e-9 && std::abs(off) < 1e-9, "pulsed profile on the pack: 90 A at t = 2.1 s, 0 A at t = 12.1 s",
          QString("%1 A, %2 A").arg(on).arg(off));
    st.setProfile(loadprofile::Kind::Manual);
}

void testNewPack(Studio& st)
{
    PackController& pc = st.pack();
    MainWindow& w = st.window();
    st.setManualCurrent(0);
    pc.edited().series = 8;
    pc.edited().chemistry = 1;  // LFP
    pc.newPack();
    const gaia::PackState& s = pc.state();
    check(s.cells.size() == 8 && s.config.chemistry == "LFP" && w.packTable()->table()->rowCount() == 8 && w.hasNode("cell8") && !w.hasNode("cell9") &&
              nodeparams::title("pack", s) == "Pack 8s1p LFP" && w.canvas()->blockBadge("pack").startsWith("SOC"),
          "New Pack with 8 LFP cells rebuilds the engine, the table, the Model Browser and the diagram", nodeparams::title("pack", s));
    pc.edited() = PackSettings();
    pc.newPack();
}

void testCellLab(Studio& st)
{
    CellLabPage* lab = st.window().cellLab();
    lab->clearRuns();
    lab->setControls("NMC", false, 1.0, false);
    const gaia::CellRequest req = lab->requestFromControls();
    check(lab->addRun(req) && lab->entries().size() == 1 && lab->entries()[0].reference && lab->entries()[0].comparison, "cell lab: NMC 1C finds its recorded reference");
    gaia::CellRequest direct;
    direct.chemistry = "NMC";
    direct.c_rate = 1.0;
    const gaia::CellRun run = gaia::run_cell(direct);
    const auto ref = gaia::reference_for(direct);
    const gaia::CellComparison cmp = gaia::compare(run, *ref);
    const double app = lab->entries()[0].comparison->rms_mv_10_100;
    const QString cell = lab->table()->item(0, 3) ? lab->table()->item(0, 3)->text() : QString();
    check(std::abs(app - cmp.rms_mv_10_100) < 1e-9 && cell == fixedNumber(cmp.rms_mv_10_100, 1),
          "cell lab: the RMS error in the table equals compare() called directly",
          QString("app %1 mV, direct %2 mV, table '%3'").arg(fixedNumber(app, 3)).arg(fixedNumber(cmp.rms_mv_10_100, 3)).arg(cell));
    lab->addRun([&] { gaia::CellRequest r; r.chemistry = "NMC"; r.c_rate = 0.7; return r; }());
    const QString none = lab->table()->item(4, 0) ? lab->table()->item(4, 0)->text().trimmed() : QString();
    check(none == "no recorded reference for this rate", "cell lab: 0.7C has no recorded trace and the table says so", none);
    lab->setControls("LFP", false, 1.0, true);
    check(!lab->thermalBox()->isEnabled() && !lab->thermalBox()->isChecked() && lab->thermalBox()->toolTip().contains("no thermal model"),
          "cell lab: thermal is refused for LFP in the UI state", lab->thermalBox()->toolTip());
    QString err;
    check(!runScript(st, "cell=LFP:1:discharge:thermal", &err), "script: cell=LFP:1:discharge:thermal is refused", err);
    lab->setControls("NMC", false, 1.0, true);
    lab->addRun(lab->requestFromControls());
    check(lab->temperaturePlotShown(), "cell lab: a thermal run shows the temperature plot");
    lab->clearRuns();
    check(!lab->temperaturePlotShown() && lab->entries().empty(), "cell lab: Clear Runs empties the list and hides the temperature plot");
}

void testSocLab(Studio& st)
{
    SocLabPage* lab = st.window().socLab();
    lab->setControls("NMC", true, gaia::ResistanceMode::Datasheet);
    check(lab->requestFromControls().resistance == gaia::ResistanceMode::Datasheet, "SOC lab: Datasheet is selectable and the default of the control is Datasheet");
    for (gaia::ResistanceMode mode : {gaia::ResistanceMode::Datasheet, gaia::ResistanceMode::Default}) {
        lab->setControls("NMC", true, mode);
        const gaia::SocBenchmarkRequest req = lab->requestFromControls();
        lab->run();
        const gaia::SocBenchmarkResult direct = gaia::run_soc_benchmark(req);
        bool same = lab->result().has_value();
        QString shown;
        for (int k = 0; k < 3 && same; ++k) {
            const double a = lab->result()->estimators[static_cast<std::size_t>(k)].rmse_after_10min_pct, d = direct.estimators[static_cast<std::size_t>(k)].rmse_after_10min_pct;
            same = same && std::abs(a - d) < 1e-12 && lab->table()->item(k, 1)->text() == fixedNumber(d, 2);
            shown += fixedNumber(d, 2) + " ";
        }
        const QString info = lab->infoLine();
        same = same && info.contains(fixedNumber(direct.kalman_r0_ohm * 1000.0, 2) + " mOhm");
        check(same, QString("SOC lab (%1): RMSE after 10 min in the table equals run_soc_benchmark called directly").arg(QString::fromStdString(gaia::to_string(mode))),
              "CC, KF, AEKF = " + shown.trimmed() + " % SOC; " + info);
    }
}

void testExport(Studio& st)
{
    PackController& pc = st.pack();
    pc.newPack();
    st.setManualCurrent(20);
    pc.advance(700);
    QTemporaryDir dir;
    const QString path = dir.filePath("log.csv");
    const bool ok = st.exportLog(path);
    QFile f(path);
    int lines = 0;
    if (f.open(QIODevice::ReadOnly | QIODevice::Text))
        while (!f.readLine().isEmpty()) ++lines;
    check(ok && lines - 1 == static_cast<int>(pc.state().history.time.size()) && lines > 100, "Export Log writes a CSV with one row per history point",
          QString("%1 rows, history length %2 (PackSession thins its history to at most 600 points)").arg(lines - 1).arg(pc.state().history.time.size()));
    st.setManualCurrent(0);
}

void testPackTable(Studio& st)
{
    PackController& pc = st.pack();
    pc.newPack();
    pc.inject(4, gaia::PackFaultKind::SHORT);
    pc.advance(60);
    PackTable* t = st.window().packTable();
    check(t->rowIsRed(3) && !t->rowIsRed(0), "Pack table: the cell with an internal short is written in red, the others are not");
    t->selectCell(5);
    st.window().selectNode("cell7");
    check(st.currentNode() == "cell7" && t->table()->currentRow() == 6, "selecting a cell in the browser selects its row in the Pack table");
}

void testTimer(Studio& st)
{
    PackController& pc = st.pack();
    pc.newPack();
    const double t0 = pc.state().time;
    QEventLoop loop;
    QTimer::singleShot(500, &loop, &QEventLoop::quit);
    pc.start();
    loop.exec();
    const bool running = pc.run() == PackController::Run::Running;
    pc.pause();
    check(running && pc.state().time > t0 + 0.2 && pc.state().time < t0 + 1.0 && pc.run() == PackController::Run::Paused,
          "timer: 500 ms of Run advance the simulated clock by about 0.5 s at 1x, Pause stops it",
          QString("t = %1 s").arg(fixedNumber(pc.state().time, 2)));
}

bool hasNegativeZero(const QString& text)
{
    static const QRegularExpression re(R"((^|[^\d.])-0(\.0*)?($|[^\d.]))");
    return re.match(text).hasMatch();
}

void testNegativeZero(Studio& st)
{
    check(fixedNumber(-0.04, 1) == "0.0" && fixedNumber(-0.0, 2) == "0.00" && fixedNumber(-0.004, 2) == "0.00" && fixedNumber(-0.06, 1) == "-0.1" &&
              fixedNumber(3.14159, 2) == "3.14",
          "number format: a value that rounds to zero is a plain zero (-0.04 to 0.0, -0.0 to 0.00), other negatives keep their sign");
    MainWindow& w = st.window();
    CellLabPage* lab = w.cellLab();
    lab->clearRuns();
    lab->setControls("NMC", false, 0.5, false);
    lab->addRun(lab->requestFromControls());
    lab->setControls("NMC", false, 1.0, false);
    lab->addRun(lab->requestFromControls());
    const gaia::CellRun& run = lab->entries()[0].run;
    QString lib = QString::fromStdString(run.stop_text);
    const QString mine = CellLabPage::stopText(run);
    check(run.stop_reason == gaia::StopReason::SocLimit && lib.contains("-0.0") && mine.contains("stopped at the 0 % SOC limit after 7200.0 s at 2.676 V") && !hasNegativeZero(mine),
          "stop text of the 0.5C run: the library sentence holds the overshoot '-0.0 %', the app names the 0 % SOC limit instead", mine);
    SocLabPage* soc = w.socLab();
    soc->setControls("NMC", true, gaia::ResistanceMode::Datasheet);
    soc->run();
    st.pack().newPack();
    bool clean = !hasNegativeZero(soc->infoLine());
    QString where;
    auto scan = [&](QTableWidget* t, const QString& name) {
        for (int r = 0; r < t->rowCount(); ++r)
            for (int c = 0; c < t->columnCount(); ++c)
                if (t->item(r, c) && hasNegativeZero(t->item(r, c)->text())) {
                    clean = false;
                    where += name + QString(" %1,%2 ").arg(r).arg(c);
                }
    };
    scan(lab->table(), "cell lab");
    scan(soc->table(), "soc lab");
    scan(w.packTable()->table(), "pack");
    for (const QString& id : SystemView::wireIds())
        if (hasNegativeZero(w.canvas()->wireLabel(id))) clean = false, where += id + " ";
    for (const QString& id : SystemView::blockIds())
        if (hasNegativeZero(w.canvas()->blockBadge(id))) clean = false, where += id + " ";
    check(clean, "no table cell, wire label, badge or info line shows '-0', '-0.0' or '-0.00'", where);
}

void testDocks(Studio& st)
{
    MainWindow& w = st.window();
    w.showCentre("System");
    const bool start = !w.scopesDock()->isHidden() && !w.diagnosticsDock()->isHidden();
    w.showCentre("Cell Lab");
    const bool hiddenCell = w.scopesDock()->isHidden() && w.diagnosticsDock()->isHidden();
    w.showCentre("SOC Lab");
    const bool hiddenSoc = w.scopesDock()->isHidden() && w.diagnosticsDock()->isHidden();
    w.showCentre("Pack");
    const bool back = !w.scopesDock()->isHidden() && !w.diagnosticsDock()->isHidden();
    check(start && hiddenCell && hiddenSoc && back, "Scopes and Diagnostic Viewer docks hide on the Cell Lab and SOC Lab tabs and return on Pack");
    w.scopesDock()->hide();  // the user closes Scopes by hand
    w.showCentre("Cell Lab");
    w.actions().diagnostics->trigger();
    const bool reachable = !w.diagnosticsDock()->isHidden();
    w.showCentre("System");
    check(reachable && w.scopesDock()->isHidden() && !w.diagnosticsDock()->isHidden(),
          "a dock closed by hand stays closed after a lab tab, and the Diagnostics button still opens the Diagnostic Viewer there");
    w.scopesDock()->show();
}

void testXAxis(Studio& st)
{
    CellLabPage* lab = st.window().cellLab();
    lab->clearRuns();
    lab->setControls("NMC", false, 1.0, false);
    lab->xAxisBox()->setCurrentIndex(1);
    lab->addRun(lab->requestFromControls());
    const gaia::CellRun& run = lab->entries()[0].run;
    auto lastX = [lab](const QString& seriesPrefix, QString* header) {
        const QStringList lines = lab->voltagePlot()->toCsv().split('\n', Qt::SkipEmptyParts);
        if (header) *header = lines.first();
        double x = std::nan("");
        for (const QString& l : lines)
            if (l.startsWith(seriesPrefix)) x = l.split(',')[1].toDouble();
        return x;
    };
    QString header;
    const double dod = lastX("NMC 1C discharge,", &header);
    const double refDod = lastX(",", nullptr);  // the dashed recorded trace has no name
    const double expected = run.capacity_ah.back() / 5.0 * 100.0;
    check(run.nominal_capacity_ah == 5.0 && std::abs(dod - expected) < 1e-4 * expected && header.contains("Depth of discharge (%)"),
          "x axis depth of discharge: last x of the NMC 1C run is delivered Ah / 5.0 * 100",
          QString("%1 Ah gives %2 %, plot has %3").arg(run.capacity_ah.back(), 0, 'f', 3).arg(expected, 0, 'f', 2).arg(dod, 0, 'f', 2));
    check(refDod > 95 && refDod < 101, "x axis depth of discharge: the recorded reference curve is scaled too", fixedNumber(refDod, 2) + " %");
    lab->xAxisBox()->setCurrentIndex(0);
    const double ah = lastX("NMC 1C discharge,", &header);
    check(std::abs(ah - run.capacity_ah.back()) < 1e-4 * ah && header.contains("Delivered capacity (Ah)"), "x axis delivered capacity: back to Ah", header);
    QString err;
    check(runScript(st, "cellx=dod;cellx=ah", &err), "script: cellx=dod and cellx=ah are accepted", err);
    lab->clearRuns();
}

void testVersion()
{
    const QString v = GAIA_STUDIO_VERSION;
    check(v == QString::fromStdString(gaia::PackSession::info().version) && MainWindow::aboutText().contains("Version " + v) &&
              MainWindow::aboutText().contains("MIT licence"),
          "version: About text and the library version both come from the top-level CMake project version", v);
}

void settle(MainWindow& w, int width = 1440)
{
    w.resize(width, 900);
    w.show();
    for (int i = 0; i < 3; ++i) QApplication::processEvents();
}

void testInspector(Studio& st)
{
    MainWindow& w = st.window();
    settle(w);
    st.pack().newPack();
    bool fit = true, unique = true, shortLabels = true;
    QString where;
    for (const QString& id : QStringList{"pack", "cell1", "bms", "soc", "protection", "balancing", "contactors", "load", "environment"}) {
        w.selectNode(id);
        QApplication::processEvents();
        const QStringList labels = w.inspector()->labels();
        if (!w.inspector()->allTextFits()) fit = false, where += id + " ";
        if (QSet<QString>(labels.begin(), labels.end()).size() != labels.size()) unique = false;
        for (const QString& l : labels) { if (l.size() > 28 || l.endsWith("...")) where += "[long " + l + "] "; shortLabels = shortLabels && l.size() <= 28 && !l.endsWith("..."); }
        if (QSet<QString>(labels.begin(), labels.end()).size() != labels.size()) where += "[dup " + id + "] ";
    }
    check(fit && unique && shortLabels, "inspector: for every Model Browser node at 1440 x 900 every label and value is fully visible, labels are unique and at most 28 characters", where);
}

void testBadges(Studio& st)
{
    MainWindow& w = st.window();
    PackController& pc = st.pack();
    bool fit = true;
    QString where;
    auto look = [&](const QString& state) {
        for (const QString& id : SystemView::blockIds())
            if (!w.canvas()->blockBadgeFits(id)) fit = false, where += state + ":" + id + "=" + w.canvas()->blockBadge(id) + " ";
    };
    pc.newPack();
    st.setManualCurrent(50), pc.advance(10), look("normal");
    st.setManualCurrent(-30), pc.advance(10), look("charge");
    st.setManualCurrent(0), pc.advance(10), look("rest");
    st.setManualCurrent(150), pc.advance(10), look("over-current");
    const QString badge = w.canvas()->blockBadge("protection");
    pc.newPack();
    st.setManualCurrent(0);
    pc.inject(3, gaia::PackFaultKind::OVERHEAT);
    pc.advance(5);
    look("over-temperature");
    st.setProfile(loadprofile::Kind::Drive);
    pc.newPack();
    pc.advance(130);
    look("drive");
    st.setProfile(loadprofile::Kind::Manual);
    check(fit && badge.startsWith("over-current"), "every block badge fits inside its block with 4 px margin (normal, charge, rest, over-current, over-temperature, drive)",
          where.isEmpty() ? "Protection shows '" + badge + "'" : where);
    st.setManualCurrent(0);
}

void testRequested(Studio& st)
{
    MainWindow& w = st.window();
    PackController& pc = st.pack();
    bool same = true;
    QString seen;
    auto look = [&](const QString& what) {
        const double r = pc.state().requested_current;
        const QString a = fixedNumber(r, 1) + " A";
        const QString badge = w.canvas()->blockBadge("load");
        const bool load = std::fabs(r) < 0.05 ? badge == "rest" : badge.contains(fixedNumber(std::fabs(r), 1));
        same = same && w.canvas()->wireLabel("w_req").contains(a) && load;
        seen += what + " " + a + "; ";
    };
    for (loadprofile::Kind k : {loadprofile::Kind::Pulsed, loadprofile::Kind::Drive}) {
        st.setProfile(k);
        pc.newPack();
        for (double t : {2.0, 10.0, 7.0, 31.0, 50.0}) pc.advance(t), look(loadprofile::name(k));
    }
    st.setProfile(loadprofile::Kind::Manual);
    st.setManualCurrent(20);
    pc.newPack();
    pc.advance(5);
    const double applied = pc.state().requested_current;
    st.setManualCurrent(77);  // paused: nothing was simulated with 77 A, so it is not shown as requested
    const bool kept = pc.state().requested_current == applied && w.canvas()->wireLabel("w_req").contains(fixedNumber(applied, 1) + " A");
    check(same && kept, "requested current on screen (wire, Load badge) equals PackState::requested_current of the last step under every profile and after an edit while paused", seen);
    st.setManualCurrent(0);
}

void testSocRow(Studio& st)
{
    PackController& pc = st.pack();
    st.setManualCurrent(50);
    pc.newPack();
    pc.advance(300);
    double err = std::nan("");
    for (const Param& p : nodeparams::forNode("soc", pc))
        if (p.key == "live|err") err = p.value;
    const double diff = pc.state().soc_estimated - pc.state().soc_true;
    check(err == diff, "inspector row 'Estimate minus true' is the unrounded difference of the two rows above it",
          QString("estimate %1, true %2, difference %3 (a difference below 0.005 reads 0.00)").arg(pc.state().soc_estimated, 0, 'f', 4).arg(pc.state().soc_true, 0, 'f', 4).arg(diff, 0, 'f', 4));
    st.setManualCurrent(0);
}

void testR0Field(Studio& st)
{
    SocLabPage* lab = st.window().socLab();
    auto field = [lab](const QString& chem, gaia::ResistanceMode m) {
        lab->setControls(chem, true, m);
        return lab->resistanceValueBox()->value();
    };
    const double nmcData = field("NMC", gaia::ResistanceMode::Datasheet), nmcDef = field("NMC", gaia::ResistanceMode::Default), lfpData = field("LFP", gaia::ResistanceMode::Datasheet);
    const bool greyed = !lab->resistanceValueBox()->isEnabled();
    lab->setControls("NMC", true, gaia::ResistanceMode::Datasheet);
    const double used = gaia::run_soc_benchmark(lab->requestFromControls()).kalman_r0_ohm * 1000.0;
    check(std::abs(nmcData - 28.47) < 0.005 && std::abs(nmcDef - 12.00) < 0.005 && std::abs(lfpData - 23.82) < 0.005 && greyed && std::abs(nmcData - used) < 0.005,
          "SOC lab: the greyed R0 field shows the resistance that will be used (NMC datasheet, NMC old default, LFP datasheet) and matches the benchmark",
          QString("%1, %2, %3 mOhm; benchmark used %4 mOhm").arg(nmcData, 0, 'f', 2).arg(nmcDef, 0, 'f', 2).arg(lfpData, 0, 'f', 2).arg(used, 0, 'f', 2));
}

void testBottom(Studio& st)
{
    MainWindow& w = st.window();
    w.showCentre("System");
    settle(w);
    // the tab bar of the tabbed bottom docks tells which dock is in front
    auto isFront = [&w](const QString& title) {
        for (QTabBar* bar : w.findChildren<QTabBar*>())
            for (int i = 0; i < bar->count(); ++i)
                if (bar->tabText(i) == title) return bar->currentIndex() == i;
        return false;
    };
    auto front = [&](const char* name) {
        const bool ok = w.showBottom(name);
        for (int i = 0; i < 5; ++i) QApplication::processEvents();
        return ok;
    };
    front("Diagnostics");
    const bool a = isFront("Diagnostic Viewer") && !isFront("Scopes");
    front("Scopes");
    const bool b = isFront("Scopes") && !isFront("Diagnostic Viewer");
    check(a && b && !w.showBottom("Nothing"), "--bottom: Diagnostics and Scopes each bring their tab to the front, an unknown name is refused");
}
void testResetNote(Studio& st)
{
    MainWindow& w = st.window();
    PackController& pc = st.pack();
    st.setManualCurrent(0);
    pc.newPack();
    w.diagnostics()->clear();
    pc.advance(2);
    pc.inject(3, gaia::PackFaultKind::OVERHEAT);
    pc.advance(5);
    pc.resetFault();
    const bool first = w.statusLine().contains("reset refused: condition still present");
    pc.resetFault();
    const bool second = w.statusLine().contains("reset refused: condition still present");
    const int lines = diagnosticCount(w.diagnostics(), "Error", "reset refused");
    pc.inject(3, gaia::PackFaultKind::HEAL);
    pc.advance(3);
    pc.resetFault();
    const bool accepted = w.statusLine().contains("reset accepted") && diagnosticCount(w.diagnostics(), "Info", "reset accepted") == 1;
    check(first && second && lines == 2 && accepted,
          "Reset Fault: the answer stays in the status bar, and every use puts a line in the Diagnostic Viewer (two refused, one accepted)",
          QString("status '%1', %2 refused lines").arg(w.statusLine()).arg(lines));
}
}  // namespace

int runSelfTest()
{
    QLocale::setDefault(QLocale::c());
    paths::init();
    MainWindow win;
    win.setPersistLayout(false);
    Studio st(win);
    testProfiles();
    testShell(st);
    testTrip(st);
    testReset(st);
    testProfilesOnPack(st);
    testNewPack(st);
    testCellLab(st);
    testSocLab(st);
    testExport(st);
    testPackTable(st);
    testTimer(st);
    testNegativeZero(st);
    testDocks(st);
    testXAxis(st);
    testVersion();
    testInspector(st);
    testBadges(st);
    testRequested(st);
    testSocRow(st);
    testR0Field(st);
    testResetNote(st);
    testBottom(st);
    std::printf("%s: %d failed check(s)\n", failures ? "FAILED" : "ALL PASSED", failures);
    return failures ? 1 : 0;
}
