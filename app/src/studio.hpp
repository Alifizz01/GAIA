#pragma once
#include "packcontroller.hpp"
#include "systemview.hpp"

#include <QElapsedTimer>
#include <QObject>

class MainWindow;

// Wires the main window to the live pack: block diagram, Pack table, Model Browser, Property Inspector, scopes,
// status bar and Diagnostic Viewer all show what the PackController reports, nothing else.
class Studio : public QObject {
    Q_OBJECT
public:
    explicit Studio(MainWindow& win, QObject* parent = nullptr);

    PackController& pack() { return pack_; }
    MainWindow& window() { return win_; }
    SystemView& system() { return system_; }
    QString currentNode() const { return node_; }
    int scopeSamples() const { return samples_; }  // scope samples received since the pack was built

    // What the toolstrip does, callable from the script and the self-test. They move the widgets, the widgets move the pack.
    void setProfile(loadprofile::Kind kind);
    void setManualCurrent(double amps);
    void setAmbient(double degC);
    bool exportLog(const QString& path);  // the Export Log action asks for the path, then calls this
    void showNode(const QString& id);
    void refresh(bool forceInspector = false);  // every view from the last state
    void setScopeWindow(double seconds);

    void log(int severity, const QString& text);

private:
    void rebuilt();
    void sampled(const gaia::PackState& s);
    void onParam(const QString& key, double value);
    void onRunChanged(PackController::Run r);
    void exportDialog();
    void buildNodes();
    void addScopes();

    MainWindow& win_;
    PackController pack_;
    SystemView system_;
    QString node_ = "pack";
    QElapsedTimer liveClock_;
    int samples_ = 0;
    QString note_;                                       // answer to Reset Fault, shown until the BMS state changes
    gaia::BMSState noteState_ = gaia::BMSState::IDLE;
    bool building_ = false;
};
