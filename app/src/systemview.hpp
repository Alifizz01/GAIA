#pragma once
#include <QStringList>

#include "gaia/api.hpp"

class BlockCanvas;

// The System tab: the blocks the engine really has, drawn on a BlockCanvas. Block ids are also the ids of the
// Model Browser nodes. Every label and badge is formatted from a PackState, nothing is invented here.
class SystemView {
public:
    explicit SystemView(BlockCanvas* canvas) : canvas_(canvas) {}

    void build(const gaia::PackState& state);   // blocks, wires and the BMS frame (new pack)
    void update(const gaia::PackState& state);  // wire labels, badges, fault borders

    static QStringList wireIds();
    static QStringList blockIds();

private:
    BlockCanvas* canvas_;
};
