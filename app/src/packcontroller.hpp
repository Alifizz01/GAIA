#pragma once
#include "loadprofile.hpp"

#include <QElapsedTimer>
#include <QObject>
#include <QTimer>
#include <cstdint>

#include "gaia/api.hpp"

// The pack configuration the inspector edits. The defaults are DEFAULT_PACK of gaia/api.cpp.
struct PackSettings {
    int series = 12, parallel = 1;
    int chemistry = 0;                  // index into gaia::CHEMISTRIES
    double capacityAh = 50;             // per cell
    double initialSocPct = 80;
    double variationCapacityPct = 2;    // relative standard deviation
    double variationResistancePct = 5;  // relative standard deviation
    double variationSocPct = 1.5;       // standard deviation in SOC points
    double balanceCurrentA = 0.1;       // per bleeding cell
    bool sensorNoise = true;
    double seed = 3;
};

// Owns the PackSession and the 50 ms timer on the GUI thread (one engine step costs about 6 microseconds, so no
// worker thread). The app computes the profile current at the present simulated time and sends it with
// pack_command before every chunk, so a pulse edge is not skipped at 600x.
class PackController : public QObject {
    Q_OBJECT
public:
    enum class Run { Ready, Running, Paused };
    static constexpr double kChunkS = 5.0;     // longest single pack_step, for scope resolution
    static constexpr double kMinStepS = 0.1;   // pack_step clips shorter steps to 0.1 s

    explicit PackController(QObject* parent = nullptr);

    gaia::PackSession& session() { return session_; }
    const gaia::PackState& state() const { return state_; }
    PackSettings& edited() { return edited_; }  // what the inspector shows; applied by newPack()
    const PackSettings& applied() const { return applied_; }
    Run run() const { return run_; }
    loadprofile::Kind profile() const { return profile_; }
    double manualCurrent() const { return manualA_; }
    double ambientC() const { return ambientC_; }
    double speed() const { return speed_; }
    double packCapacityAh() const;  // nominal capacity times cells in parallel, the base of the profile C-rates

    bool newPack();  // rebuild from the edited settings
    bool reset();    // rebuild from the settings of the last New Pack
    void start();
    void pause();
    void stepOnce();                  // one simulated second, run state Paused
    void advance(double simSeconds);  // profile aware, in chunks; the timer and the script use this
    void setProfile(loadprofile::Kind kind);
    void setManualCurrent(double amps);
    void setAmbientC(double degC);
    void setSpeed(double factor) { speed_ = factor; }
    bool inject(int cellNumber, gaia::PackFaultKind kind);  // cell numbers start at 1
    bool resetFault();                                      // true = accepted
    // Writes the history of the state as CSV. Empty string = done, else the error.
    QString exportCsv(const QString& path) const;

signals:
    void rebuilt();                                 // a new pack exists
    void sampled(const gaia::PackState& state);     // after every pack_step (scopes)
    void updated();                                 // views refresh
    void runChanged(PackController::Run run);
    void resetFaultAnswer(bool accepted);
    void message(int severity, const QString& text);  // DiagnosticViewer::Severity

private:
    bool build(const PackSettings& s);
    void command();
    int drainEvents();  // returns the number of new events logged
    void onTick();
    void setRun(Run r);

    gaia::PackSession session_;
    gaia::PackState state_;
    PackSettings edited_, applied_;
    Run run_ = Run::Ready;
    loadprofile::Kind profile_ = loadprofile::Kind::Manual;
    double manualA_ = 0, ambientC_ = 25, speed_ = 1, pending_ = 0;
    QTimer timer_;
    QElapsedTimer wall_;
    gaia::PackEvent lastEvent_;
    bool haveLastEvent_ = false;
};
