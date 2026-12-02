#include "systemview.hpp"
#include "numfmt.hpp"

#include "blockcanvas.hpp"

#include <QString>
#include <algorithm>

namespace {
const QStringList kBlocks{"load", "contactors", "pack", "soc", "balancing", "protection", "environment"};
const QStringList kWires{"w_req", "w_cur", "w_amb", "w_soc", "w_prot", "w_est", "w_bleed", "w_cmd"};

// Short names for the badge of the Protection block (the full names are in the status bar).
QString shortFault(gaia::ProtectionFaultType t)
{
    using T = gaia::ProtectionFaultType;
    switch (t) {
    case T::OVERVOLTAGE: return "over-voltage";
    case T::UNDERVOLTAGE: return "under-voltage";
    case T::OVERCURRENT_CHARGE: return "over-current chg";
    case T::OVERCURRENT_DISCHARGE: return "over-current dsg";
    case T::OVERTEMPERATURE: return "over-temp";
    case T::UNDERTEMPERATURE: return "under-temp";
    case T::CELL_IMBALANCE: return "imbalance";
    case T::SHORT_CIRCUIT: return "short circuit";
    case T::OPEN_CIRCUIT: return "open circuit";
    case T::INTERNAL_FAULT: return "internal fault";
    }
    return {};
}

QString f(double v, int decimals) { return fixedNumber(v, decimals); }

struct Range {
    double lo = 0, hi = 0;
};
Range range(const std::vector<gaia::PackCell>& cells, double gaia::PackCell::*member)
{
    Range r;
    if (cells.empty()) return r;
    r.lo = r.hi = cells.front().*member;
    for (const gaia::PackCell& c : cells) {
        r.lo = std::min(r.lo, c.*member);
        r.hi = std::max(r.hi, c.*member);
    }
    return r;
}
}  // namespace

QStringList SystemView::wireIds() { return kWires; }
QStringList SystemView::blockIds() { return kBlocks; }

void SystemView::build(const gaia::PackState& s)
{
    BlockCanvas* c = canvas_;
    c->clear();
    const QString pack = QString("Pack %1s%2p %3")
                             .arg(s.config.cells_in_series).arg(s.config.cells_in_parallel).arg(QString::fromStdString(s.config.chemistry));
    c->addFrame("bms", "BMS", QRectF(772, -26, 200, 342));
    c->addBlock("load", "Load / Charger", BlockKind::Load, {0, 0});
    c->addBlock("contactors", "Contactors", BlockKind::Contactor, {250, 0}, {130, 70});
    c->addBlock("pack", pack, BlockKind::Battery, {500, 0});
    c->addBlock("soc", "SOC estimator", BlockKind::Estimator, {790, 0});
    c->addBlock("balancing", "Balancing", BlockKind::Balancing, {790, 110});
    c->addBlock("protection", "Protection", BlockKind::Protection, {790, 220});
    c->addBlock("environment", "Environment", BlockKind::Environment, {250, 110});

    // Explicit routes (scene coordinates, blocks are 110 x 70). Where two wires bend near each other the one
    // with the lower port on the pack turns first, so that none of them crosses another.
    auto route = [c](const char* id, const char* from, const char* to, std::initializer_list<QPointF> pts) {
        c->addWireRoute(id, from, to, QVector<QPointF>(pts));
    };
    route("w_req", "load", "contactors", {{110, 25}, {250, 25}});
    route("w_cur", "contactors", "pack", {{380, 25}, {500, 25}});
    route("w_amb", "environment", "pack", {{360, 145}, {468, 145}, {468, 45}, {500, 45}});
    route("w_soc", "pack", "soc", {{610, 25}, {790, 25}});
    route("w_prot", "pack", "protection", {{610, 60}, {640, 60}, {640, 245}, {790, 245}});
    route("w_est", "soc", "balancing", {{893, 70}, {893, 110}});
    route("w_bleed", "balancing", "pack", {{790, 145}, {700, 145}, {700, 45}, {610, 45}});
    route("w_cmd", "protection", "contactors", {{790, 270}, {226, 270}, {226, 45}, {250, 45}});
    update(s);
}

void SystemView::update(const gaia::PackState& s)
{
    BlockCanvas* c = canvas_;
    const Range v = range(s.cells, &gaia::PackCell::voltage), t = range(s.cells, &gaia::PackCell::temperature);
    int bleeding = 0;
    for (const gaia::PackCell& cell : s.cells) bleeding += cell.bleeding;
    const QString vMinMax = QString("V %1 / %2 V").arg(f(v.lo, 3), f(v.hi, 3));
    const QString closed = "closed", open = "open";
    const bool tripped = !s.latched.empty();

    c->setWireLabel("w_req", QString("requested\n%1 A").arg(f(s.requested_current, 1)));
    c->setWireLabel("w_cur", QString("pack current %1 A\npack voltage %2 V").arg(f(s.pack_current, 1), f(s.pack_voltage, 2)));
    c->setWireLabel("w_amb", QString("ambient\n%1 degC").arg(f(s.ambient_c, 1)));
    c->setWireLabel("w_soc", QString("%1\n%2 A").arg(vMinMax, f(s.pack_current, 1)));
    c->setWireLabel("w_prot", QString("%1\nT %2 / %3 degC").arg(vMinMax, f(t.lo, 1), f(t.hi, 1)));
    c->setWireLabel("w_est", QString("SOC est\n%1 %").arg(f(s.soc_estimated, 1)));
    c->setWireLabel("w_bleed", QString("bleed\n%1 cell%2").arg(bleeding).arg(bleeding == 1 ? "" : "s"));
    c->setWireLabel("w_cmd", QString("contactor commands\ncharge %1, discharge %2")
                                 .arg(s.charge_contactor ? closed : open, s.discharge_contactor ? closed : open));

    const double i = s.requested_current;
    c->setBlockBadge("load", i > 0.05 ? QString("discharge %1 A").arg(f(i, 1)) : i < -0.05 ? QString("charge %1 A").arg(f(-i, 1)) : "rest");
    c->setBlockBadge("contactors", QString("chg %1, dsg %2").arg(s.charge_contactor ? closed : open, s.discharge_contactor ? closed : open));
    c->setBlockBadge("pack", QString("SOC %1 %").arg(f(s.soc_true, 1)));
    c->setBlockBadge("soc", QString("est %1 %").arg(f(s.soc_estimated, 1)));
    c->setBlockBadge("balancing", QString("%1 bleeding").arg(bleeding));
    const std::vector<gaia::ProtectionFaultType>& shown = tripped ? s.latched : s.faults;
    QString prot = shown.empty() ? QString("OK") : shortFault(shown.front());
    if (shown.size() > 1) prot += QString(" +%1").arg(shown.size() - 1);
    c->setBlockBadge("protection", prot);
    c->setBlockBadge("environment", QString("%1 degC").arg(f(s.ambient_c, 1)));
    c->setFrameTitle("bms", QString("BMS, state %1").arg(QString::fromStdString(gaia::to_string(s.state))));

    c->setBlockFault("protection", tripped);
    c->setBlockFault("contactors", tripped);
}
