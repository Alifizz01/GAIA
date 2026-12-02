#include "script.hpp"

#include "celllabpage.hpp"
#include "mainwindow.hpp"
#include "nodeparams.hpp"
#include "soclabpage.hpp"
#include "studio.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QStringList>
#include <algorithm>

namespace {
bool number(const QString& s, double& v)
{
    bool ok = false;
    v = s.toDouble(&ok);
    return ok;
}

bool fail(QString* error, const QString& text)
{
    if (error) *error = text;
    return false;
}

int chemistryIndex(const QString& name)
{
    return static_cast<int>(nodeparams::chemistryNames().indexOf(name.toUpper()));
}

bool command(Studio& st, const QString& name, const QStringList& a, QString* error)
{
    PackController& pack = st.pack();
    double v = 0;
    if (name == "pack") {
        PackSettings& s = pack.edited();
        const int chem = a.size() > 1 ? chemistryIndex(a[1]) : -1;
        if (a.size() < 2 || a.size() > 4 || !number(a[0], v) || chem < 0) return fail(error, "pack=<series>:<chemistry>[:<capacity_ah>[:<initial_soc>]]");
        s.series = static_cast<int>(v);
        s.chemistry = chem;
        if (a.size() > 2) {
            if (!number(a[2], s.capacityAh)) return fail(error, "pack: bad capacity " + a[2]);
        }
        if (a.size() > 3) {
            if (!number(a[3], s.initialSocPct)) return fail(error, "pack: bad initial SOC " + a[3]);
        }
        if (!pack.newPack()) return fail(error, "pack: the pack could not be built");
        st.showNode(st.currentNode());
    } else if (name == "current") {
        if (a.size() != 1 || !number(a[0], v)) return fail(error, "current=<A>");
        st.setManualCurrent(v);
    } else if (name == "profile") {
        const QString p = a.value(0).toLower();
        if (a.size() != 1 || (p != "manual" && p != "pulsed" && p != "drive")) return fail(error, "profile=<manual|pulsed|drive>");
        st.setProfile(p == "manual" ? loadprofile::Kind::Manual : p == "pulsed" ? loadprofile::Kind::Pulsed : loadprofile::Kind::Drive);
    } else if (name == "ambient") {
        if (a.size() != 1 || !number(a[0], v)) return fail(error, "ambient=<degC>");
        st.setAmbient(v);
    } else if (name == "run") {
        if (a.size() != 1 || !number(a[0], v) || v < 0) return fail(error, "run=<simulated seconds>");
        st.setScopeWindow(std::max(60.0, pack.state().time + v));  // a scripted run shows all of its history
        pack.advance(v);
    } else if (name == "fault") {
        const QString k = a.value(1).toLower();
        int cell = 0;
        bool ok = false;
        if (a.size() == 2) cell = a[0].toInt(&ok);
        const QStringList kinds{"overheat", "short", "fade", "heal"};
        if (!ok || !kinds.contains(k)) return fail(error, "fault=<cell>:<overheat|short|fade|heal>");
        if (!pack.inject(cell, static_cast<gaia::PackFaultKind>(kinds.indexOf(k)))) return fail(error, "fault: no such cell");
    } else if (name == "resetfault") {
        pack.resetFault();
    } else if (name == "cell") {
        if (a.size() < 3 || a.size() > 4 || !number(a[1], v) || chemistryIndex(a[0]) < 0) return fail(error, "cell=<chemistry>:<c_rate>:<discharge|charge>[:thermal]");
        const QString mode = a[2].toLower();
        if (mode != "discharge" && mode != "charge") return fail(error, "cell: mode must be discharge or charge");
        const bool thermal = a.size() == 4 && a[3].toLower() == "thermal";
        if (a.size() == 4 && !thermal) return fail(error, "cell: the fourth field can only be thermal");
        CellLabPage* lab = st.window().cellLab();
        lab->setControls(a[0], mode == "charge", v, thermal);
        if (thermal && !lab->thermalBox()->isChecked()) return fail(error, "cell: " + a[0].toUpper() + " has no thermal model");
        if (!lab->addRun(lab->requestFromControls())) return fail(error, "cell: the run was refused");
    } else if (name == "cellx") {
        const QString x = a.value(0).toLower();
        if (a.size() != 1 || (x != "ah" && x != "dod")) return fail(error, "cellx=<ah|dod>");
        st.window().cellLab()->xAxisBox()->setCurrentIndex(x == "dod" ? 1 : 0);
    } else if (name == "socbench") {
        if (a.isEmpty() || a.size() > 3 || chemistryIndex(a[0]) < 0) return fail(error, "socbench=<chemistry>[:<recorded|fitted>[:<datasheet|default>]]");
        const QString truth = a.value(1, "recorded").toLower(), r = a.value(2, "datasheet").toLower();
        if ((truth != "recorded" && truth != "fitted") || (r != "datasheet" && r != "default")) return fail(error, "socbench: bad truth or resistance");
        SocLabPage* lab = st.window().socLab();
        lab->setControls(a[0], truth == "recorded", r == "datasheet" ? gaia::ResistanceMode::Datasheet : gaia::ResistanceMode::Default);
        if (!lab->run()) return fail(error, "socbench: the run was refused");
    } else if (name == "select") {
        if (a.size() != 1 || !st.window().hasNode(a[0])) return fail(error, "select=<node id>: unknown node");
        st.window().selectNode(a[0]);
    } else {
        return fail(error, "unknown command " + name);
    }
    return true;
}
}  // namespace

bool runScript(Studio& studio, const QString& script, QString* error)
{
    for (const QString& raw : script.split(';', Qt::SkipEmptyParts)) {
        const QString item = raw.trimmed();
        const int eq = item.indexOf('=');
        const QString name = (eq < 0 ? item : item.left(eq)).trimmed().toLower();
        const QStringList args = eq < 0 ? QStringList() : item.mid(eq + 1).split(':');
        if (!command(studio, name, args, error)) return false;
    }
    studio.refresh(true);
    return true;
}
