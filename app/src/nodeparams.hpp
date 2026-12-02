#pragma once
#include "packcontroller.hpp"
#include "propertyinspector.hpp"

// What the Property Inspector shows for a Model Browser node: editable pack configuration (Pack), the protection
// thresholds (read-only: PackSession has no call to change them) and the live values of the node.
// Keys: "cfg|<name>" for the configuration, "ro|<name>" for fixed read-only values, "live|<name>" for live values.
namespace nodeparams {

QString title(const QString& nodeId, const gaia::PackState& state);
QVector<Param> forNode(const QString& nodeId, PackController& pack);

// A cfg| key edited in the inspector. False for an unknown key.
bool applyConfig(const QString& key, double value, PackSettings& settings);

const QStringList& chemistryNames();

}  // namespace nodeparams
