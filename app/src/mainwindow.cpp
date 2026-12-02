#include "mainwindow.hpp"
#include "numfmt.hpp"

#include "blockcanvas.hpp"
#include "celllabpage.hpp"
#include "diagnosticviewer.hpp"
#include "packtable.hpp"
#include "propertyinspector.hpp"
#include "scopewidget.hpp"
#include "soclabpage.hpp"
#include "toolstrip.hpp"

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDockWidget>
#include <QDoubleSpinBox>
#include <QHeaderView>
#include <QLabel>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QSettings>
#include <QSpinBox>
#include <QStatusBar>
#include <QTabBar>
#include <QTabBar>
#include <QTabWidget>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace {
QIcon icon(const QString& name) { return QIcon(":/icons/" + name + ".svg"); }
constexpr int kNodeId = Qt::UserRole;
}  // namespace

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent)
{
    setWindowTitle("GAIA Studio");
    setWindowIcon(QIcon(":/app_icon.svg"));
    setDockNestingEnabled(false);
    setCorner(Qt::BottomLeftCorner, Qt::LeftDockWidgetArea);
    setCorner(Qt::BottomRightCorner, Qt::RightDockWidgetArea);

    canvas_ = new BlockCanvas;
    packTable_ = new PackTable;
    cellLab_ = new CellLabPage;
    socLab_ = new SocLabPage;
    centre_ = new QTabWidget;
    centre_->setDocumentMode(true);
    centre_->addTab(canvas_, "System");
    centre_->addTab(packTable_, "Pack");
    centre_->addTab(cellLab_, "Cell Lab");
    centre_->addTab(socLab_, "SOC Lab");
    setCentralWidget(centre_);

    buildDocks();
    createActions();

    auto* top = new QWidget;
    auto* v = new QVBoxLayout(top);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(0);
    v->addWidget(new QMenuBar);
    toolstrip_ = new Toolstrip;
    v->addWidget(toolstrip_);
    setMenuWidget(top);
    buildToolstrip();
    buildMenus();

    stateLabel_ = new QLabel;
    timeLabel_ = new QLabel;
    socLabel_ = new QLabel;
    bmsLabel_ = new QLabel;
    for (QLabel* l : {stateLabel_, timeLabel_, socLabel_, bmsLabel_}) l->setContentsMargins(6, 0, 6, 0);
    for (QLabel* l : {timeLabel_, socLabel_, bmsLabel_}) l->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    timeLabel_->setMinimumWidth(100);
    socLabel_->setMinimumWidth(190);
    bmsLabel_->setMinimumWidth(150);
    statusBar()->setSizeGripEnabled(false);
    statusBar()->setStyleSheet("QStatusBar::item{border:0;} QStatusBar{border-top:1px solid #c8c8c8;}");
    statusBar()->addWidget(stateLabel_, 1);
    statusBar()->addPermanentWidget(timeLabel_);
    statusBar()->addPermanentWidget(socLabel_);
    statusBar()->addPermanentWidget(bmsLabel_);
    setTelemetry(0, 0, 0, "idle");
    setRunState(RunState::Ready);

    // browser and canvas selection stay in sync
    connect(tree_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem* it) {
        if (!it || syncing_) return;
        const QString id = it->data(0, kNodeId).toString();
        syncing_ = true;
        canvas_->selectBlock(id);
        syncing_ = false;
        emit nodeSelected(id);
    });
    connect(canvas_, &BlockCanvas::blockSelected, this, [this](const QString& id) {
        if (syncing_) return;
        syncing_ = true;
        if (QTreeWidgetItem* it = nodes_.value(id)) tree_->setCurrentItem(it);
        syncing_ = false;
        emit nodeSelected(id);
    });
    // toolstrip tab and centre tab follow each other
    connect(toolstrip_, &Toolstrip::currentTabChanged, this, &MainWindow::syncTabsFromToolstrip);
    connect(centre_, &QTabWidget::currentChanged, this, &MainWindow::syncToolstripFromCentre);
    connect(centre_, &QTabWidget::currentChanged, this, &MainWindow::updateDocksForTab);

    applyDefaultLayout();
}

double MainWindow::speedFactor() const { return speed_->currentData().toDouble(); }

bool MainWindow::showCentre(const QString& title)
{
    for (int i = 0; i < centre_->count(); ++i)
        if (centre_->tabText(i).compare(title, Qt::CaseInsensitive) == 0) {
            centre_->setCurrentIndex(i);
            return true;
        }
    return false;
}

bool MainWindow::showBottom(const QString& name)
{
    QDockWidget* d = name.compare("Scopes", Qt::CaseInsensitive) == 0 ? scopesDock_
                     : name.compare("Diagnostics", Qt::CaseInsensitive) == 0 ? diagDock_
                                                                              : nullptr;
    if (!d) return false;
    d->show();
    d->raise();
    // raise() alone can leave the old tab in front: select the tab of the tabbed dock by its bar
    for (QTabBar* bar : findChildren<QTabBar*>())
        for (int i = 0; i < bar->count(); ++i)
            if (bar->tabText(i) == d->windowTitle()) bar->setCurrentIndex(i);
    return true;
}

void MainWindow::syncTabsFromToolstrip(const QString& name)
{
    if (syncing_) return;
    syncing_ = true;
    if (name == "CELL LAB") showCentre("Cell Lab");
    else if (name == "SOC LAB") showCentre("SOC Lab");
    else if (name == "SIMULATION" && centre_->currentIndex() >= 2) showCentre("System");
    syncing_ = false;
}

void MainWindow::syncToolstripFromCentre(int index)
{
    if (syncing_) return;
    syncing_ = true;
    const QString t = centre_->tabText(index), now = toolstrip_->currentTabName();
    if (t == "Cell Lab") toolstrip_->setCurrentTab("Cell Lab");
    else if (t == "SOC Lab") toolstrip_->setCurrentTab("SOC Lab");
    else if (now == "CELL LAB" || now == "SOC LAB") toolstrip_->setCurrentTab("Simulation");
    syncing_ = false;
}

// The lab tabs have no use for the pack scopes: the bottom docks give their room to the plots while a lab tab is
// shown and come back on System and Pack. A dock the user closed by hand stays closed. The Diagnostics button
// and the View panel buttons still open them.
void MainWindow::updateDocksForTab(int index)
{
    const QString t = centre_->tabText(index);
    const bool lab = t == "Cell Lab" || t == "SOC Lab";
    if (lab && !labMode_) {
        labMode_ = true;
        for (QDockWidget* d : {scopesDock_, diagDock_})
            if (!d->isHidden()) {
                d->hide();
                autoHidden_ << d;
            }
    } else if (!lab && labMode_) {
        labMode_ = false;
        restoreAutoHidden();
    }
}

void MainWindow::restoreAutoHidden()
{
    for (QDockWidget* d : autoHidden_) d->show();
    if (autoHidden_.contains(scopesDock_)) scopesDock_->raise();
    autoHidden_.clear();
}

QString MainWindow::aboutText() { return "GAIA Studio\nVersion " GAIA_STUDIO_VERSION "\nMIT licence"; }

void MainWindow::buildDocks()
{
    tree_ = new QTreeWidget;
    tree_->setHeaderHidden(true);
    tree_->setFrameShape(QFrame::NoFrame);
    tree_->setIndentation(14);
    tree_->setUniformRowHeights(true);
    browserDock_ = new QDockWidget("Model Browser", this);
    browserDock_->setObjectName("dockBrowser");
    browserDock_->setWidget(tree_);

    inspector_ = new PropertyInspector;
    inspectorDock_ = new QDockWidget("Property Inspector", this);
    inspectorDock_->setObjectName("dockInspector");
    inspectorDock_->setWidget(inspector_);

    scopePanel_ = new ScopePanel;
    scopesDock_ = new QDockWidget("Scopes", this);
    scopesDock_->setObjectName("dockScopes");
    scopesDock_->setWidget(scopePanel_);

    diag_ = new DiagnosticViewer;
    diagDock_ = new QDockWidget("Diagnostic Viewer", this);
    diagDock_->setObjectName("dockDiagnostics");
    diagDock_->setWidget(diag_);
}

void MainWindow::applyDefaultLayout()
{
    for (QDockWidget* d : {browserDock_, inspectorDock_, scopesDock_, diagDock_}) {
        d->setFloating(false);
        removeDockWidget(d);
    }
    addDockWidget(Qt::LeftDockWidgetArea, browserDock_);
    addDockWidget(Qt::RightDockWidgetArea, inspectorDock_);
    addDockWidget(Qt::BottomDockWidgetArea, scopesDock_);
    addDockWidget(Qt::BottomDockWidgetArea, diagDock_);
    tabifyDockWidget(scopesDock_, diagDock_);
    for (QDockWidget* d : {browserDock_, inspectorDock_, scopesDock_, diagDock_}) d->show();
    scopesDock_->raise();
    resizeDocks({browserDock_, inspectorDock_}, {200, 300}, Qt::Horizontal);
    resizeDocks({scopesDock_}, {280}, Qt::Vertical);
}

void MainWindow::resetLayout() { applyDefaultLayout(); }

void MainWindow::restoreSavedLayout()
{
    QSettings s;
    if (s.contains("geometry")) restoreGeometry(s.value("geometry").toByteArray());
    if (s.contains("state")) restoreState(s.value("state").toByteArray(), 1);
}

void MainWindow::closeEvent(QCloseEvent* e)
{
    if (persist_) {
        restoreAutoHidden();  // the saved layout is the user's, not the one of the lab tab
        QSettings s;
        s.setValue("geometry", saveGeometry());
        s.setValue("state", saveState(1));
    }
    QMainWindow::closeEvent(e);
}

void MainWindow::createActions()
{
    auto mk = [this](const QString& text, const QString& ic, bool enabled, const QKeySequence& ks = {}) {
        auto* a = new QAction(icon(ic), text, this);
        a->setEnabled(enabled);
        if (!ks.isEmpty()) a->setShortcut(ks);
        return a;
    };
    Actions& a = act_;
    a.newPack = mk("New Pack", "new_pack", true, Qt::CTRL | Qt::Key_N);
    a.newPack->setToolTip("Build the pack from the configuration in the Property Inspector");
    a.exportLog = mk("Export Log", "export", true, QKeySequence::Save);
    a.exportLog->setToolTip("Write the pack history as CSV");
    a.exit = new QAction("Exit", this);
    a.exit->setShortcut(QKeySequence::Quit);
    a.run = mk("Run", "run", true, Qt::Key_F5);
    a.pause = mk("Pause", "pause", false, Qt::Key_F6);
    a.step = mk("Step", "step", true, Qt::Key_F10);
    a.step->setToolTip("Advance one simulated second");
    a.reset = mk("Reset", "reset", true, Qt::CTRL | Qt::Key_R);
    a.reset->setToolTip("Rebuild the pack of the last New Pack at time zero");
    a.inject = mk("Inject", "inject", true);
    a.resetFault = mk("Reset Fault", "reset_fault", true);
    a.resetFault->setToolTip("Ask the BMS to leave FAULT or EMERGENCY (refused while the condition is present)");
    a.scopes = mk("Scopes", "scopes", true);
    a.diagnostics = mk("Diagnostics", "diagnostics", true);
    a.fitView = mk("Fit View", "fit", true, Qt::CTRL | Qt::Key_0);
    a.zoomIn = mk("Zoom In", "zoom_in", true, QKeySequence::ZoomIn);
    a.zoomOut = mk("Zoom Out", "zoom_out", true, QKeySequence::ZoomOut);
    a.signalValues = mk("Signal Values", "values", true);
    a.signalValues->setCheckable(true);
    a.signalValues->setChecked(true);
    a.resetLayout = mk("Reset Layout", "reset_layout", true);
    a.clearDiagnostics = new QAction("Clear Diagnostics", this);
    a.clearScopes = new QAction("Clear Scopes", this);
    a.about = new QAction("About GAIA Studio", this);

    a.toggleBrowser = browserDock_->toggleViewAction();
    a.toggleBrowser->setIcon(icon("dock_browser"));
    a.toggleInspector = inspectorDock_->toggleViewAction();
    a.toggleInspector->setIcon(icon("dock_inspector"));
    a.toggleScopes = scopesDock_->toggleViewAction();
    a.toggleScopes->setIcon(icon("scopes"));
    a.toggleDiagnostics = diagDock_->toggleViewAction();
    a.toggleDiagnostics->setIcon(icon("diagnostics"));

    connect(a.exit, &QAction::triggered, this, &QWidget::close);
    connect(a.scopes, &QAction::triggered, this, [this] {
        scopesDock_->show();
        scopesDock_->raise();
    });
    connect(a.diagnostics, &QAction::triggered, this, [this] {
        diagDock_->show();
        diagDock_->raise();
    });
    connect(a.fitView, &QAction::triggered, canvas_, &BlockCanvas::fitAll);
    connect(a.zoomIn, &QAction::triggered, canvas_, &BlockCanvas::zoomIn);
    connect(a.zoomOut, &QAction::triggered, canvas_, &BlockCanvas::zoomOut);
    connect(a.signalValues, &QAction::toggled, canvas_, &BlockCanvas::setSignalValuesVisible);
    connect(a.resetLayout, &QAction::triggered, this, &MainWindow::resetLayout);
    connect(a.clearDiagnostics, &QAction::triggered, diag_, &QTreeWidget::clear);
    connect(a.clearScopes, &QAction::triggered, scopePanel_, &ScopePanel::clearAll);
    connect(a.about, &QAction::triggered, this, [this] {
        QMessageBox::about(this, "About GAIA Studio", aboutText());
    });
}

void MainWindow::buildToolstrip()
{
    const Actions& a = act_;

    profile_ = new QComboBox;
    profile_->addItems({"Manual", "Pulsed", "Drive cycle"});
    profile_->setFixedWidth(100);
    current_ = new QDoubleSpinBox;
    current_->setRange(-1000, 1000);
    current_->setDecimals(1);
    current_->setSingleStep(5);
    current_->setSuffix(" A");
    current_->setFixedWidth(84);
    current_->setToolTip("Manual profile: positive = discharge, negative = charge");
    ambient_ = new QDoubleSpinBox;
    ambient_->setRange(-30, 60);
    ambient_->setDecimals(1);
    ambient_->setValue(25);
    ambient_->setSuffix(" degC");
    ambient_->setFixedWidth(88);
    faultCell_ = new QSpinBox;
    faultCell_->setRange(1, 12);
    faultCell_->setFixedWidth(56);
    faultKind_ = new QComboBox;
    faultKind_->addItems({"Overheat", "Short", "Fade", "Heal"});
    faultKind_->setFixedWidth(84);
    speed_ = new QComboBox;
    for (double f : {1.0, 10.0, 60.0, 600.0}) speed_->addItem(fixedNumber(f, 0) + "x", f);
    speed_->setFixedWidth(68);
    speed_->setToolTip("Simulated seconds per second of wall time");

    ToolstripPage* p = toolstrip_->addTab("Simulation");
    p->beginSection("Pack");
    p->addButton(a.newPack);
    p->addButton(a.exportLog);
    p->beginSection("Simulate");
    p->addButton(a.run);
    p->addButton(a.pause);
    p->addButton(a.step);
    p->addButton(a.reset);
    p->addForm({{"Speed", speed_}});
    p->beginSection("Load");
    p->addForm({{"Profile", profile_}, {"Current", current_}});
    p->beginSection("Conditions");
    p->addForm({{"Ambient", ambient_}});
    p->beginSection("Faults");
    p->addForm({{"Cell", faultCell_}, {"Kind", faultKind_}});
    p->addButton(a.inject);
    p->addButton(a.resetFault);
    p->beginSection("Review");
    p->addButton(a.scopes);
    p->addButton(a.diagnostics);

    cellLab_->populateToolstrip(toolstrip_->addTab("Cell Lab"));
    socLab_->populateToolstrip(toolstrip_->addTab("SOC Lab"));

    p = toolstrip_->addTab("View");
    p->beginSection("Panels");
    p->addButton(a.toggleBrowser);
    p->addButton(a.toggleInspector);
    p->addButton(a.toggleScopes);
    p->addButton(a.toggleDiagnostics);
    p->beginSection("Diagram");
    p->addButton(a.fitView);
    p->addButton(a.zoomIn);
    p->addButton(a.zoomOut);
    p->addButton(a.signalValues);
    p->beginSection("Layout");
    p->addButton(a.resetLayout);
}

void MainWindow::buildMenus()
{
    const Actions& a = act_;
    auto* bar = menuWidget()->findChild<QMenuBar*>();
    QMenu* m = bar->addMenu("File");
    m->addActions({a.newPack, a.exportLog});
    m->addSeparator();
    m->addAction(a.exit);

    m = bar->addMenu("Edit");
    m->addActions({a.clearDiagnostics, a.clearScopes});

    m = bar->addMenu("View");
    m->addActions({a.fitView, a.zoomIn, a.zoomOut, a.signalValues});
    m->addSeparator();
    m->addActions({a.toggleBrowser, a.toggleInspector, a.toggleScopes, a.toggleDiagnostics});
    m->addSeparator();
    m->addAction(a.resetLayout);

    m = bar->addMenu("Simulation");
    m->addActions({a.run, a.pause, a.step, a.reset});
    m->addSeparator();
    m->addActions({a.inject, a.resetFault});

    m = bar->addMenu("Help");
    m->addAction(a.about);
    m->addAction("About Qt", qApp, &QApplication::aboutQt);
}

void MainWindow::addModelNode(const QString& id, const QString& label, const QString& parentId)
{
    QTreeWidgetItem* parent = nodes_.value(parentId);
    auto* it = parent ? new QTreeWidgetItem(parent) : new QTreeWidgetItem(tree_);
    it->setText(0, label);
    it->setData(0, kNodeId, id);
    nodes_.insert(id, it);
    if (parent) parent->setExpanded(true);
}

void MainWindow::selectNode(const QString& id)
{
    QTreeWidgetItem* it = nodes_.value(id);
    if (!it) return;
    if (tree_->currentItem() == it)
        emit nodeSelected(id);
    else
        tree_->setCurrentItem(it);
}

void MainWindow::clearModelNodes()
{
    tree_->blockSignals(true);
    tree_->clear();
    tree_->blockSignals(false);
    nodes_.clear();
}

void MainWindow::setRunState(RunState s)
{
    state_ = s;
    updateStateLabel();
    act_.run->setEnabled(s != RunState::Running);
    act_.pause->setEnabled(s == RunState::Running);
    act_.step->setEnabled(s != RunState::Running);
}

void MainWindow::updateStateLabel()
{
    static const char* const names[] = {"Ready", "Running", "Paused"};
    stateLabel_->setText(QString(names[static_cast<int>(state_)]) + (status_.isEmpty() ? "" : "  |  " + status_));
}

QString MainWindow::statusLine() const { return stateLabel_->text(); }

void MainWindow::setStatus(const QString& text)
{
    status_ = text;
    updateStateLabel();
}

void MainWindow::setTelemetry(double seconds, double socEstimated, double socTrue, const QString& bmsState)
{
    timeLabel_->setText(QString("T = %1 s").arg(fixedNumber(seconds, 1)));
    socLabel_->setText(QString("SOC est %1 % / true %2 %").arg(fixedNumber(socEstimated, 1)).arg(fixedNumber(socTrue, 1)));
    bmsLabel_->setText("BMS " + bmsState);
}

void MainWindow::setFaultCellMax(int cells) { faultCell_->setMaximum(qMax(1, cells)); }
