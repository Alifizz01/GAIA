#pragma once
#include <QString>

class Studio;

// The commands of --script "<cmd>;<cmd>;...", run synchronously, in order:
//   pack=<series>:<chemistry>[:<capacity_ah>[:<initial_soc>]]   build a new pack
//   current=<A>              manual load current (positive = discharge)
//   profile=<manual|pulsed|drive>
//   ambient=<degC>
//   run=<simulated seconds>  advance the pack, in fixed chunks, no timer
//   fault=<cell>:<overheat|short|fade|heal>   cell numbers start at 1
//   resetfault
//   cell=<chemistry>:<c_rate>:<discharge|charge>[:thermal]      one cell lab run
//   cellx=<ah|dod>           x axis of the cell lab voltage plot: delivered Ah or depth of discharge in %
//   socbench=<chemistry>[:<recorded|fitted>[:<datasheet|default>]]   one SOC lab run
//   select=<node id>         for example cell3, protection, pack
// Returns false and fills `error` for an unknown or malformed command (the commands before it have run).
bool runScript(Studio& studio, const QString& script, QString* error);
