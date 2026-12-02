#pragma once
#include <QString>

// The load profiles of the old studio (archive/python/gaia/studio/app.js, PROFILES and profileAt), ported
// exactly. They are test inputs, not a standard drive cycle. Segments are (seconds, C-rate) pairs, repeated;
// the current is the C-rate times the pack capacity in Ah (nominal capacity times cells in parallel).
namespace loadprofile {

enum class Kind { Manual, Pulsed, Drive };

QString name(Kind kind);  // "Manual", "Pulsed", "Drive cycle"

// Requested pack current in A at simulated time t (s): positive = discharge, negative = charge.
// Manual returns manualAmps; the other two return C-rate(t) * packAh.
double currentAt(Kind kind, double t, double manualAmps, double packAh);

// Seconds from t until the profile changes its value (Manual: infinity).
double secondsToChange(Kind kind, double t);

}  // namespace loadprofile
