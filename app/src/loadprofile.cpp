#include "loadprofile.hpp"

#include <cmath>
#include <limits>
#include <vector>

namespace loadprofile {
namespace {
struct Segment {
    double seconds, cRate;
};

// The segs of PROFILES in app.js: pulse [[10, 1.8], [20, 0]] and
// drive [[10, 1.8], [40, 0.6], [8, -0.5], [10, 0], [12, 1.4], [30, 1.0], [10, -0.8]].
const std::vector<Segment>& segments(Kind kind)
{
    static const std::vector<Segment> pulsed{{10, 1.8}, {20, 0}};
    static const std::vector<Segment> drive{{10, 1.8}, {40, 0.6}, {8, -0.5}, {10, 0}, {12, 1.4}, {30, 1.0}, {10, -0.8}};
    return kind == Kind::Pulsed ? pulsed : drive;
}

// [C-rate, seconds until the next change] at time t, as profileAt() of app.js (JS % is fmod).
void locate(Kind kind, double t, double& cRate, double& until)
{
    const std::vector<Segment>& segs = segments(kind);
    double period = 0;
    for (const Segment& s : segs) period += s.seconds;
    double x = std::fmod(t, period);
    if (x < 0) x += period;
    for (const Segment& s : segs) {
        if (x < s.seconds) {
            cRate = s.cRate;
            until = s.seconds - x;
            return;
        }
        x -= s.seconds;
    }
    cRate = 0;  // unreachable: x < period
    until = 1;
}
}  // namespace

QString name(Kind kind)
{
    switch (kind) {
    case Kind::Manual: return "Manual";
    case Kind::Pulsed: return "Pulsed";
    case Kind::Drive: return "Drive cycle";
    }
    return {};
}

double currentAt(Kind kind, double t, double manualAmps, double packAh)
{
    if (kind == Kind::Manual) return manualAmps;
    double c = 0, until = 0;
    locate(kind, t, c, until);
    return c * packAh;
}

double secondsToChange(Kind kind, double t)
{
    if (kind == Kind::Manual) return std::numeric_limits<double>::infinity();
    double c = 0, until = 0;
    locate(kind, t, c, until);
    return until;
}

}  // namespace loadprofile
