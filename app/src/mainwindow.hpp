#pragma once
#include <QHash>
#include <QVector>
#include <QMainWindow>

class BlockCanvas;
class CellLabPage;
class DiagnosticViewer;
class PackTable;
class PropertyInspector;
class QAction;
class QComboBox;
class QDockWidget;
class QDoubleSpinBox;
class QLabel;
class QSpinBox;
class QTabWidget;
class QTreeWidget;
class QTreeWidgetItem;
class ScopePanel;
class SocLabPage;
class Toolstrip;

// The shell: toolstrip, menus, docks, centre tabs, status bar. It builds the widgets and holds the QActions;
// what they do is wired by Studio.
class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    enum class RunState { Ready, Running, Paused };

    struct Actions {
        QAction *newPack, *exportLog, *exit;                                     // PACK
        QAction *run, *pause, *step, *reset;                                     // SIMULATE
        QAction *inject, *resetFault;                                            // FAULTS
        QAction *scopes, *diagnostics;                                           // REVIEW
        QAction *fitView, *zoomIn, *zoomOut, *signalValues;                     // diagram (signalValues is checkable)
        QAction *toggleBrowser, *toggleInspector, *toggleScopes, *toggleDiagnostics;  // VIEW (checkable)
        QAction *resetLayout;
        QAction *clearDiagnostics, *clearScopes, *about;                         // Edit and Help menus
    };

    explicit MainWindow(QWidget* parent = nullptr);

    const Actions& actions() const { return act_; }
    QComboBox* profileCombo() const { return profile_; }    // Manual / Pulsed / Drive cycle
    QDoubleSpinBox* currentSpin() const { return current_; }  // A, manual profile
    QDoubleSpinBox* ambientSpin() const { return ambient_; }  // degC
    QSpinBox* faultCellSpin() const { return faultCell_; }    // cell number, from 1
    QComboBox* faultKindCombo() const { return faultKind_; }  // Overheat / Short / Fade / Heal
    QComboBox* speedCombo() const { return speed_; }          // item data = simulated seconds per second
    double speedFactor() const;
    QDockWidget* scopesDock() const { return scopesDock_; }
    QDockWidget* diagnosticsDock() const { return diagDock_; }
    static QString aboutText();  // name, version of the top-level CMake project, licence

    QTabWidget* centreTabs() const { return centre_; }
    Toolstrip* toolstrip() const { return toolstrip_; }
    BlockCanvas* canvas() const { return canvas_; }
    PackTable* packTable() const { return packTable_; }
    CellLabPage* cellLab() const { return cellLab_; }
    SocLabPage* socLab() const { return socLab_; }
    PropertyInspector* inspector() const { return inspector_; }
    ScopePanel* scopes() const { return scopePanel_; }
    DiagnosticViewer* diagnostics() const { return diag_; }
    QTreeWidget* modelBrowser() const { return tree_; }
    bool showCentre(const QString& title);  // false: no such tab
    bool showBottom(const QString& name);   // "Scopes" or "Diagnostics": shows that dock and brings its tab to the front

    // Model Browser nodes. The id of a node that is also a canvas block is the block id.
    void addModelNode(const QString& id, const QString& label, const QString& parentId = QString());
    void selectNode(const QString& id);  // selects tree node and canvas block, emits nodeSelected
    void clearModelNodes();
    bool hasNode(const QString& id) const { return nodes_.contains(id); }

    RunState runState() const { return state_; }
    void setRunState(RunState s);
    QString statusLine() const;           // the left text of the status bar
    void setStatus(const QString& text);  // status bar, left, after the run state
    void setTelemetry(double seconds, double socEstimated, double socTrue, const QString& bmsState);
    void setFaultCellMax(int cells);

    void restoreSavedLayout();
    void setPersistLayout(bool on) { persist_ = on; }
    void resetLayout();

signals:
    void nodeSelected(const QString& id);

protected:
    void closeEvent(QCloseEvent*) override;

private:
    void createActions();
    void buildToolstrip();
    void buildMenus();
    void buildDocks();
    void applyDefaultLayout();
    void updateStateLabel();
    void syncTabsFromToolstrip(const QString& name);
    void syncToolstripFromCentre(int index);
    void updateDocksForTab(int index);
    void restoreAutoHidden();

    Actions act_{};
    Toolstrip* toolstrip_ = nullptr;
    QTabWidget* centre_ = nullptr;
    BlockCanvas* canvas_ = nullptr;
    PackTable* packTable_ = nullptr;
    CellLabPage* cellLab_ = nullptr;
    SocLabPage* socLab_ = nullptr;
    PropertyInspector* inspector_ = nullptr;
    ScopePanel* scopePanel_ = nullptr;
    DiagnosticViewer* diag_ = nullptr;
    QTreeWidget* tree_ = nullptr;
    QDockWidget *browserDock_ = nullptr, *inspectorDock_ = nullptr, *scopesDock_ = nullptr, *diagDock_ = nullptr;
    QComboBox *profile_ = nullptr, *speed_ = nullptr, *faultKind_ = nullptr;
    QDoubleSpinBox *current_ = nullptr, *ambient_ = nullptr;
    QSpinBox* faultCell_ = nullptr;
    QLabel *stateLabel_ = nullptr, *timeLabel_ = nullptr, *socLabel_ = nullptr, *bmsLabel_ = nullptr;
    QString status_;
    QHash<QString, QTreeWidgetItem*> nodes_;
    RunState state_ = RunState::Ready;
    bool syncing_ = false;
    bool persist_ = true;
    bool labMode_ = false;                 // a lab tab is shown: the bottom docks are out of the way
    QVector<QDockWidget*> autoHidden_;     // the docks this window hid itself (a dock the user closed is not in here)
};
