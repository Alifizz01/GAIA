#include "packcontroller.hpp"
#include "numfmt.hpp"

#include "diagnosticviewer.hpp"

#include <QFile>
#include <QTextStream>
#include <algorithm>
#include <stdexcept>

#include "gaia/ocv.hpp"

namespace {
int severityOf(const std::string& text)
{
    if (text.rfind("TRIP", 0) == 0 || text.find("refused") != std::string::npos) return DiagnosticViewer::Error;
    if (text.rfind("inject", 0) == 0 && text.rfind("inject heal", 0) != 0) return DiagnosticViewer::Warning;
    return DiagnosticViewer::Info;
}
}  // namespace

PackController::PackController(QObject* parent) : QObject(parent)
{
    timer_.setInterval(50);
    connect(&timer_, &QTimer::timeout, this, &PackController::onTick);
    build(applied_);
}

double PackController::packCapacityAh() const
{
    return state_.config.nominal_capacity * state_.config.cells_in_parallel;
}

bool PackController::build(const PackSettings& s)
{
    gaia::PackResetRequest req;
    req.cells_in_series = s.series;
    req.cells_in_parallel = s.parallel;
    req.nominal_capacity = s.capacityAh;
    req.chemistry = gaia::CHEMISTRIES.at(static_cast<std::size_t>(s.chemistry));
    req.initial_soc = s.initialSocPct;
    req.ambient_temperature = ambientC_ + 273.15;
    req.cell_variation = gaia::CellVariation{s.variationCapacityPct / 100, s.variationResistancePct / 100, s.variationSocPct};
    req.balance_current = s.balanceCurrentA;
    req.sensor_noise = s.sensorNoise;
    req.seed = static_cast<std::uint64_t>(s.seed);
    try {
        state_ = session_.pack_reset(req);
    } catch (const std::exception& e) {
        emit message(DiagnosticViewer::Error, QString("Cannot build the pack: %1. The running pack is unchanged.").arg(e.what()));
        return false;
    }
    applied_ = s;
    timer_.stop();
    pending_ = 0;
    haveLastEvent_ = false;
    run_ = Run::Ready;
    command();
    emit runChanged(run_);
    emit rebuilt();
    drainEvents();
    emit updated();
    return true;
}

bool PackController::newPack() { return build(edited_); }

bool PackController::reset() { return build(applied_); }

void PackController::setRun(Run r)
{
    run_ = r;
    emit runChanged(r);
}

void PackController::start()
{
    if (run_ == Run::Running) return;
    wall_.restart();
    timer_.start();
    setRun(Run::Running);
}

void PackController::pause()
{
    if (run_ != Run::Running) return;
    timer_.stop();
    setRun(Run::Paused);
}

void PackController::stepOnce()
{
    if (run_ == Run::Running) return;
    advance(1.0);
    if (run_ == Run::Ready) setRun(Run::Paused);
}

void PackController::onTick()
{
    const double wallS = std::min(0.25, wall_.restart() / 1000.0);  // a stalled GUI catches up by at most 0.25 s of wall time
    advance(wallS * speed_);
}

void PackController::command()
{
    const double amps = loadprofile::currentAt(profile_, state_.time, manualA_, packCapacityAh());
    gaia::PackCommandRequest req;
    req.current = amps;
    req.ambient = ambientC_ + 273.15;
    // The views show what the last simulated step applied (PackState::requested_current), so the answer of
    // pack_command is not kept, except for the ambient temperature, which has no step of its own.
    state_.ambient_c = session_.pack_command(req).ambient_c;
}

void PackController::advance(double simSeconds)
{
    pending_ += simSeconds;
    while (pending_ >= kMinStepS - 1e-9) {
        command();
        double chunk = std::min({pending_, loadprofile::secondsToChange(profile_, state_.time), kChunkS});
        // simplification: an edge closer than 0.1 s is crossed, pack_step cannot step less than 0.1 s
        chunk = std::max(chunk, kMinStepS);
        state_ = session_.pack_step(gaia::PackStepRequest{chunk});
        pending_ -= chunk;
        emit sampled(state_);
        drainEvents();
    }
    emit updated();
}

void PackController::setProfile(loadprofile::Kind kind)
{
    profile_ = kind;
    command();
    emit updated();
}

void PackController::setManualCurrent(double amps)
{
    manualA_ = amps;
    command();
    emit updated();
}

void PackController::setAmbientC(double degC)
{
    ambientC_ = degC;
    command();
    emit updated();
}

bool PackController::inject(int cellNumber, gaia::PackFaultKind kind)
{
    try {
        state_ = session_.pack_fault(gaia::PackFaultRequest{cellNumber - 1, kind});
    } catch (const std::out_of_range&) {
        emit message(DiagnosticViewer::Error, QString("Cannot inject: the pack has no cell %1 (1 to %2).").arg(cellNumber).arg(state_.cells.size()));
        return false;
    }
    drainEvents();
    emit updated();
    return true;
}

bool PackController::resetFault()
{
    const gaia::PackResetFaultResult r = session_.pack_reset_fault();
    state_ = r.state;
    const int logged = drainEvents();
    if (logged == 0)  // PackSession does not repeat an event equal to the one before it: the app logs the answer itself
        emit message(r.reset_accepted ? DiagnosticViewer::Info : DiagnosticViewer::Error,
                     QString("t = %1 s: %2").arg(fixedNumber(state_.time, 1),
                                                 r.reset_accepted ? QString("fault reset accepted") : QString("fault reset refused: condition still present")));
    emit resetFaultAnswer(r.reset_accepted);
    emit updated();
    return r.reset_accepted;
}

// Every PackEvent goes to the Diagnostic Viewer once. The session keeps the last 40 and does not repeat an event
// whose text equals the one before it, so the newest event already logged marks the place to continue from.
int PackController::drainEvents()
{
    int logged = 0;
    const std::vector<gaia::PackEvent>& ev = session_.events();
    std::size_t first = 0;
    if (haveLastEvent_) {
        for (std::size_t i = ev.size(); i-- > 0;)
            if (ev[i].t == lastEvent_.t && ev[i].text == lastEvent_.text) {
                first = i + 1;
                break;
            }
    }
    for (std::size_t i = first; i < ev.size(); ++i, ++logged)
        emit message(severityOf(ev[i].text), QString("t = %1 s: %2").arg(fixedNumber(ev[i].t, 1)).arg(QString::fromStdString(ev[i].text)));
    if (!ev.empty()) {
        lastEvent_ = ev.back();
        haveLastEvent_ = true;
    }
    return logged;
}

QString PackController::exportCsv(const QString& path) const
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) return f.errorString();
    const gaia::PackHistory& h = state_.history;
    QTextStream out(&f);
    out << "time_s,pack_current_a,pack_voltage_v,soc_estimated_pct,soc_true_pct,temperature_true_max_k\n";
    for (std::size_t i = 0; i < h.time.size(); ++i)
        out << QString::number(h.time[i], 'g', 9) << ',' << QString::number(h.pack_current[i], 'g', 9) << ','
            << QString::number(h.pack_voltage[i], 'g', 9) << ',' << QString::number(h.soc_estimated[i], 'g', 9) << ','
            << QString::number(h.soc_true[i], 'g', 9) << ',' << QString::number(h.temperature_true_max[i], 'g', 9) << '\n';
    out.flush();
    return f.error() == QFile::NoError ? QString() : f.errorString();
}
