#include "nodeparams.hpp"

#include <algorithm>
#include <cmath>

#include "gaia/ocv.hpp"

namespace nodeparams {
namespace {
constexpr double kBig = 1e9;
const char* const kLive = "Live values";

Param num(const QString& key, const QString& label, const QString& unit, const QString& group, double value, int decimals)
{
    Param p;
    p.key = key;
    p.label = label;
    p.unit = unit;
    p.group = group;
    p.value = value;
    p.min = -kBig;
    p.max = kBig;
    p.decimals = decimals;
    p.readOnly = true;
    return p;
}

Param edit(const QString& key, const QString& label, const QString& unit, const QString& group, double value, double lo, double hi, int decimals)
{
    Param p = num(key, label, unit, group, value, decimals);
    p.min = lo;
    p.max = hi;
    p.readOnly = false;
    return p;
}

Param choice(const QString& key, const QString& label, const QString& group, int index, const QStringList& options, bool readOnly)
{
    Param p = num(key, label, {}, group, index, 0);
    p.options = options;
    p.min = 0;
    p.max = options.size() - 1;
    p.readOnly = readOnly;
    return p;
}

const QStringList kStates{"idle", "charging", "discharging", "balancing", "fault", "emergency", "maintenance"};
const QStringList kLevels{"ok", "warning", "pre_alarm", "alarm", "emergency"};
const QStringList kClosed{"open", "closed"};
const QStringList kNo{"no", "yes"};

int cellIndex(const QString& id) { return id.startsWith("cell") ? id.mid(4).toInt() - 1 : -1; }

void addLive(QVector<Param>& out, const QString& id, PackController& pack)
{
    const gaia::PackState& s = pack.state();
    const gaia::BMSController& bms = pack.session().engine().bms_controller;
    auto live = [&out](const QString& key, const QString& label, const QString& unit, double v, int d) {
        out << num("live|" + key, label, unit, kLive, v, d);
    };
    auto liveChoice = [&out](const QString& key, const QString& label, int i, const QStringList& options) {
        out << choice("live|" + key, label, kLive, i, options, true);
    };
    int bleeding = 0;
    double errMax = 0;
    for (const gaia::PackCell& c : s.cells) {
        bleeding += c.bleeding;
        errMax = std::max(errMax, std::fabs(c.soc_est - c.soc));
    }
    if (id == "pack") {
        live("v", "Pack voltage", "V", s.pack_voltage, 2);
        live("i", "Pack current", "A", s.pack_current, 1);
        live("soc", "SOC true", "%", s.soc_true, 1);
        live("est", "SOC estimated", "%", s.soc_estimated, 1);
        live("eout", "Energy out", "Wh", s.energy_out_wh, 1);
        live("ein", "Energy in", "Wh", s.energy_in_wh, 1);
    } else if (cellIndex(id) >= 0) {
        const std::size_t k = static_cast<std::size_t>(std::min(cellIndex(id), static_cast<int>(s.cells.size()) - 1));
        const gaia::PackCell& c = s.cells[k];
        live("v", "Voltage", "V", c.voltage, 3);
        live("soc", "SOC true", "%", c.soc, 1);
        live("est", "SOC estimated", "%", c.soc_est, 1);
        live("t", "Temperature", "degC", c.temperature, 1);
        live("cap", "Capacity", "Ah", c.capacity, 2);
        liveChoice("bleed", "Balancing", c.bleeding, kNo);
        liveChoice("leak", "Leak (internal short)", c.leak, kNo);
    } else if (id == "bms") {
        liveChoice("state", "BMS state", static_cast<int>(s.state), kStates);
        live("est", "SOC estimate", "%", s.soc_estimated, 1);
        live("faults", "Active faults", "", static_cast<double>(s.faults.size()), 0);
        live("latched", "Latched faults", "", static_cast<double>(s.latched.size()), 0);
        live("cycles", "Cycle count", "", bms.cycle_count, 0);
    } else if (id == "soc") {
        live("est", "SOC estimate (mean)", "%", s.soc_estimated, 1);
        live("true", "SOC true (mean)", "%", s.soc_true, 1);
        live("err", "Estimate minus true", "%", s.soc_estimated - s.soc_true, 2);  // unrounded difference of the two rows above
        out.back().showSign = true;
        live("errmax", "Largest cell error", "%", errMax, 2);
    } else if (id == "protection") {
        const int level = bms.last_protection_result ? static_cast<int>(bms.last_protection_result->level) : 0;
        liveChoice("level", "Alarm level", level, kLevels);
        live("faults", "Active faults", "", static_cast<double>(s.faults.size()), 0);
        live("latched", "Latched faults", "", static_cast<double>(s.latched.size()), 0);
    } else if (id == "balancing") {
        live("bleeding", "Cells bleeding", "", bleeding, 0);
        live("spread", "Estimate spread", "%", bms.battery_pack.get_cell_imbalance().max_soc_diff, 2);
    } else if (id == "contactors") {
        liveChoice("chg", "Charge contactor", s.charge_contactor, kClosed);
        liveChoice("dsg", "Discharge contactor", s.discharge_contactor, kClosed);
        liveChoice("state", "BMS state", static_cast<int>(s.state), kStates);
    } else if (id == "load") {
        live("req", "Requested current", "A", s.requested_current, 1);
        live("act", "Pack current", "A", s.pack_current, 1);
        live("capah", "Profile base capacity", "Ah", pack.packCapacityAh(), 1);
    } else if (id == "environment") {
        live("amb", "Ambient temperature", "degC", s.ambient_c, 1);
    }
}
}  // namespace

const QStringList& chemistryNames()
{
    static const QStringList names = [] {
        QStringList n;
        for (const std::string& c : gaia::CHEMISTRIES) n << QString::fromStdString(c);
        return n;
    }();
    return names;
}

QString title(const QString& id, const gaia::PackState& s)
{
    if (id == "pack") return QString("Pack %1s%2p %3").arg(s.config.cells_in_series).arg(s.config.cells_in_parallel).arg(QString::fromStdString(s.config.chemistry));
    if (cellIndex(id) >= 0) return QString("Cell %1").arg(cellIndex(id) + 1);
    if (id == "bms") return "BMS";
    if (id == "soc") return "SOC estimator";
    if (id == "protection") return "Protection";
    if (id == "balancing") return "Balancing";
    if (id == "contactors") return "Contactors";
    if (id == "load") return "Load / Charger";
    if (id == "environment") return "Environment";
    return id;
}

QVector<Param> forNode(const QString& id, PackController& pack)
{
    QVector<Param> out;
    const PackSettings& e = pack.edited();
    if (id == "pack") {
        const QString g = "Pack configuration (applied by New Pack)";
        out << edit("cfg|series", "Cells in series", "", g, e.series, 1, 24, 0);
        out << edit("cfg|parallel", "Cells in parallel", "", g, e.parallel, 1, 8, 0);
        Param chem = choice("cfg|chemistry", "Chemistry", g, e.chemistry, chemistryNames(), false);
        out << chem;
        out << edit("cfg|capacity", "Capacity per cell", "Ah", g, e.capacityAh, 0.1, 1000, 1);
        out << edit("cfg|soc", "Initial SOC", "%", g, e.initialSocPct, 0, 100, 1);
        out << edit("cfg|varcap", "Capacity spread", "%", g, e.variationCapacityPct, 0, 20, 1);
        out << edit("cfg|varres", "Resistance spread", "%", g, e.variationResistancePct, 0, 50, 1);
        out << edit("cfg|varsoc", "SOC spread", "% points", g, e.variationSocPct, 0, 10, 1);
        out << edit("cfg|balance", "Balance current", "A", g, e.balanceCurrentA, 0, 5, 2);
        out << choice("cfg|noise", "Sensor noise", g, e.sensorNoise ? 1 : 0, {"off", "on"}, false);
        out << edit("cfg|seed", "Seed", "", g, e.seed, 0, 999999, 0);
    } else if (id == "protection") {
        const gaia::ProtectionConfig& c = pack.session().engine().bms_controller.protection_system.config;
        const QString g = "Thresholds (read-only)";
        out << num("ro|ov", "Overvoltage trip", "V", g, c.overvoltage_threshold, 3);
        out << num("ro|ovw", "Overvoltage warning", "V", g, c.overvoltage_warning, 3);
        out << num("ro|uv", "Undervoltage trip", "V", g, c.undervoltage_threshold, 3);
        out << num("ro|uvw", "Undervoltage warning", "V", g, c.undervoltage_warning, 3);
        out << num("ro|ocd", "Discharge limit", "A", g, c.overcurrent_discharge_threshold, 1);
        out << num("ro|occ", "Charge limit", "A", g, c.overcurrent_charge_threshold, 1);
        out << num("ro|sc", "Short circuit", "A", g, c.short_circuit_threshold, 1);
        out << num("ro|scr", "Short circuit rise rate", "A/s", g, c.short_circuit_rise_rate, 0);
        out << num("ro|ot", "Over-temp trip", "degC", g, c.overtemperature_threshold, 1);
        out << num("ro|otw", "Over-temp warning", "degC", g, c.overtemperature_warning, 1);
        out << num("ro|ut", "Under-temp trip", "degC", g, c.undertemperature_threshold, 1);
        out << num("ro|utw", "Under-temp warning", "degC", g, c.undertemperature_warning, 1);
        out << num("ro|imb", "Imbalance", "V", g, c.imbalance_threshold, 3);
    } else if (id == "soc") {
        const std::string& m = pack.session().engine().bms_controller.bms_config.soc_estimation.method;
        out << choice("ro|method", "Method", "Configuration (read-only)", 0, {QString::fromStdString(m)}, true);
    } else if (id == "balancing") {
        const gaia::BMSConfig& c = pack.session().engine().bms_controller.bms_config;
        const QString g = "Configuration (read-only)";
        out << choice("ro|method", "Method", g, 0, {QString::fromStdString(c.balancing.method)}, true);
        out << num("ro|threshold", "SOC threshold", "%", g, c.balancing.threshold * 100.0, 1);
        out << num("ro|current", "Bleed current", "A", g, pack.state().config.balance_current, 2);
    }
    addLive(out, id, pack);
    return out;
}

bool applyConfig(const QString& key, double v, PackSettings& s)
{
    if (key == "cfg|series") s.series = static_cast<int>(v);
    else if (key == "cfg|parallel") s.parallel = static_cast<int>(v);
    else if (key == "cfg|chemistry") s.chemistry = static_cast<int>(v);
    else if (key == "cfg|capacity") s.capacityAh = v;
    else if (key == "cfg|soc") s.initialSocPct = v;
    else if (key == "cfg|varcap") s.variationCapacityPct = v;
    else if (key == "cfg|varres") s.variationResistancePct = v;
    else if (key == "cfg|varsoc") s.variationSocPct = v;
    else if (key == "cfg|balance") s.balanceCurrentA = v;
    else if (key == "cfg|noise") s.sensorNoise = v >= 0.5;
    else if (key == "cfg|seed") s.seed = v;
    else return false;
    return true;
}

}  // namespace nodeparams
