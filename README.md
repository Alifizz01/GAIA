<p align="center"><img src="assets/mark.svg" alt="" width="84"></p>

# GAIA

**A battery management system simulator, as a compiled C++ program: a simulated pack, a real BMS
on top (SOC estimation, protection, balancing, contactors), fault injection, and a desktop studio
to watch it work.**

[![ci](https://github.com/Alifizz01/GAIA/actions/workflows/ci.yml/badge.svg)](https://github.com/Alifizz01/GAIA/actions/workflows/ci.yml)

![GAIA Studio: a 12 cell pack at 1C, the BMS and its three functions](docs/img/studio_system.png)

Every view of the program, each one a screenshot it made itself: [docs/GALLERY.md](docs/GALLERY.md).

GAIA is a set of C++17 libraries (cells, pack, SOC estimators, protection, balancing, BMS
controller, simulation engine) and **GAIA Studio**, a Qt 6 desktop program on top of them. It was
first written in Python around PyBaMM, with a browser front end. That version is kept in
[`archive/`](archive) as the reference the C++ is tested against.

---

## The problem

A BMS decides when a battery may charge, how hard it may discharge, which cell needs balancing and
when to open the contactor. Developing and validating that logic runs into the same walls:

| # | Problem | What it costs | How GAIA approaches it |
|---|---|---|---|
| 1 | **Real cells are slow to test against.** A single 1C cycle takes about two hours; an ageing or temperature study takes weeks. | Algorithm iterations are paced by the battery, not the engineer. | Packs run in **simulated time**. One engine step of a 12 cell pack takes about 6 microseconds, so an hour of battery passes in well under a second, deterministic and repeatable. |
| 2 | **The interesting cases are destructive.** Over-temperature, internal shorts and over-discharge cannot be provoked on a bench without risking the cell, the rig or the lab. | Fault handling is the least tested part of most BMS code. | **Fault injection** on any cell (overheat, internal short, capacity fade) against a BMS whose protections really open the contactors, latch, and refuse to reset while the condition is still present. |
| 3 | **Toy battery models hide the physics.** A linear voltage curve has no rate-dependent polarisation and no chemistry-specific OCV. | Algorithms tuned on toy models break on real cells, and LFP's flat plateau defeats voltage-based SOC. | The OCV tables come from **PyBaMM electrochemistry**, and a small equivalent-circuit cell is fitted to it with the fit error stated per trace. The PyBaMM runs themselves ship as recorded reference traces. |
| 4 | **"Is my SOC estimator any good?" is rarely measured honestly.** Filters are usually tested against the same model they contain. | Optimistic accuracy claims that collapse on hardware. | A **benchmark against recorded electrochemical truth**: a PyBaMM cell, noisy and biased sensors, a 20 % wrong starting SOC, and estimators that know only an OCV table and one resistance. |

**Who it is for:** BMS and battery engineers prototyping algorithms, students learning how a BMS
works, and anyone who needs realistic Li-ion behaviour without lab hardware.

---

## GAIA Studio

One window, laid out like the engineering tools it sits next to: a toolstrip on top, the model
as a tree on the left, the work area in the centre, a property inspector on the right, scopes
and a diagnostic log below.

**System.** The pack in its loop as a block diagram: load or charger, contactors, the series
string, and the BMS with its three functions (SOC estimator, protection, balancing). A block
exists only if the engine has that object, and every wire carries a live quantity with its unit.
The load is a manual current, a pulsed profile or a synthetic drive cycle with regenerative
braking. The profiles are test inputs, not a standard cycle.

![Drive cycle load with regenerative braking](docs/img/studio_drive.png)

**Pack.** One row per cell: voltage, true SOC as a bar with the BMS estimate as a tick,
temperature, whether the cell is bleeding for balance, whether it leaks.

| | |
|---|---|
| ![Over-temperature trip](docs/img/studio_trip.png) | ![Internal short on one cell](docs/img/studio_short.png) |
| **Fault injection.** Cell 7 overheats during a 1C discharge: the BMS goes to emergency and both contactors open while 50 A is still requested. A reset is refused until the cell cools. | **Internal short.** Cell 4 drains on its own with the pack at rest. The BMS sees it only as an imbalance and bleeds the healthy cells down to follow it: the reason internal shorts are dangerous to miss. |

**Cell Lab.** One cell at any C-rate, discharge or charge, isothermal or with a lumped thermal
model. The cell is the fitted equivalent circuit. Where a PyBaMM run was recorded for the same
case, it is drawn dashed in the same colour and the difference is stated in millivolts.

| | |
|---|---|
| ![NMC at 0.5C, 1C and 2C against the recorded PyBaMM reference](docs/img/cell_lab_rates.png) | ![NMC, LFP and NCA at 1C against depth of discharge](docs/img/cell_lab_chemistries.png) |
| **Current matters.** More current, more polarisation, lower voltage at the same charge delivered. | **Chemistry matters.** LFP's flat plateau near 3.3 V, NCA's steep knee near empty, NMC's gradual slope. |

**SOC Lab.** Coulomb counting, a Kalman filter and an adaptive EKF against a recorded PyBaMM
cell, with your choice of starting error, sensor noise, current-sensor offset and the resistance
the filters assume.

![SOC lab: three estimators against recorded PyBaMM truth, NMC](docs/img/soc_lab_nmc.png)

---

## Results

### SOC estimation against electrochemical truth

45 minutes of pulsed, drive-like load (0 to 2C) on a recorded PyBaMM SPMe cell. The BMS starts
**20 % wrong**, voltage noise is 5 mV, current noise 2 % of C, and the current sensor reads 1 % of
C high. RMS error after a 10 minute settling window, in % SOC:

| Cell | Coulomb counting | Kalman filter, generic resistance | Adaptive EKF, generic resistance | Kalman filter, datasheet resistance | Adaptive EKF, datasheet resistance |
|---|---|---|---|---|---|
| NMC (Chen2020, 5 Ah) | 21.37 | 14.42 | 14.08 | 5.32 | 5.45 |
| LFP (Prada2013, 2.3 Ah) | 21.38 | 8.42 | 5.93 | 6.77 | 5.87 |
| NCA (Kim2011, 0.43 Ah) | 21.36 | 7.41 | 6.03 | 2.30 | 2.29 |

Regenerate the table with `test_cell --table`. These numbers use the sensor noise recorded with
the reference. The Studio draws its own noise from a seed, so its numbers differ in the second
decimal (5.33 and 5.47 for NMC in the screenshot above).

Three things this table says:

- **Coulomb counting never recovers from a wrong start.** It has no way to.
- **The resistance the filter assumes matters more than the filter.** "Generic" is the filter's
  built-in guess of `0.06 / capacity` ohm: 2.4 times too low for the NMC cell and 3.5 times too
  high for the NCA cell. "Datasheet" is the cell's 10 second DC resistance at 50 % SOC (28.5, 23.8
  and 40.3 mOhm), a number a BMS engineer normally has. With it the NMC error falls from 14 % to
  5 % and the NCA error from 7 % to 2 %.
- **LFP stays hard.** On its flat plateau a voltage measurement says almost nothing about SOC,
  so the filters cannot correct there: after 45 minutes the LFP estimate is still about 15 % off,
  with either resistance. That is physics, not a tuning problem, and it is why LFP packs rely on
  rest periods and full-charge resets.

The filters do not share the truth model. They know the chemistry's OCV table and one resistance;
the truth is a recorded PyBaMM run.

### The cell model against PyBaMM

The Cell Lab cell is an equivalent circuit (OCV table, SOC-dependent series resistance, two RC
pairs, one diffusion-lag state, a lumped thermal node) fitted to PyBaMM SPMe runs. RMS voltage
error over 10 to 100 % SOC, with the maximum in brackets, in mV:

| Trace | Role | NMC | LFP | NCA |
|---|---|---|---|---|
| 0.5C discharge | fitted | 8.8 (35) | 8.2 (50) | 1.0 (4) |
| 1C discharge | fitted | 8.8 (37) | 9.4 (48) | 0.8 (8) |
| 2C discharge | fitted | 6.9 (21) | 7.0 (59) | 1.4 (15) |
| 1C pulses with rests | fitted | 10.9 (39) | 14.0 (91) | 1.3 (9) |
| benchmark load profile | never seen by the fit | 23.3 (95) | 14.1 (78) | 2.1 (13) |
| 0.5C charge | never seen by the fit | 36.4 (50) | 67.5 (260) | 1.5 (9) |
| 2C discharge with self-heating | voltage never seen by the fit | 60.1 (81) | no thermal data | 1.3 (15) |

Where it is weak, and why: the resistances are fitted to discharge only, so **charging** is off
(LFP by 260 mV near full). They do not depend on temperature, so the **NMC cell at 2C with
self-heating**, which warms by about 40 K in PyBaMM, is 60 mV off. The numbers come from
[`data/ecm/fit_report.json`](data/ecm/fit_report.json), written by
[`reference/fit_ecm.py`](reference/fit_ecm.py), and the C++ test reproduces each of them.

### BMS behaviour, verified

Every row is a check in [`tests/cpp/test_sim.cpp`](tests/cpp/test_sim.cpp):

| Situation | What the BMS does |
|---|---|
| 30 min at 1C | SOC drops exactly 50 %; the estimate stays within 1 %; energy counted |
| Discharge requested without permission | No current flows: the contactor stays open |
| 150 A discharge / 80 A charge | Over-current alarm, contactor opens, state latches to FAULT |
| 0 to 95 A load step | **Not** a short circuit (the rise rate uses the real time step) |
| One cell at 65 degC | Emergency stop; reset refused while hot, accepted after it cools |
| Discharging past empty / charging past full | Under-voltage / over-voltage trip |
| 3 % SOC spread at rest | Passive balancing bleeds the high cells towards the lowest |
| Internal short on one cell | That cell drains on its own and shows up as imbalance |
| SOC estimate starts 20 % wrong | The adaptive EKF converges within 2 %; Coulomb counting stays wrong |

---

## What changed from the Python version

**The chemistries are now what their labels say.** The Python version took the first PyBaMM
parameter set that loaded for a label. For "NMC" that was Ai2020 and for "LFP" it was
Marquis2019, and both of those are LiCoO2 cells: the old "LFP" OCV table ran from 3.47 V to
3.85 V. The data in this version comes from Chen2020 (NMC, LG M50), Prada2013 (LFP) and
NCA_Kim2011 (NCA). The SOC accuracy numbers published before (1.6 %, 2.3 %, 7.4 % for the Kalman
filter) were measured on the mislabelled cells and are replaced by the table above.

**PyBaMM is no longer run by the program.** It cannot be compiled into C++. Its role is now a
recorded reference: [`reference/make_reference.py`](reference/make_reference.py) runs PyBaMM
26.9 and writes the traces in [`data/reference`](data/reference); the program replays them and
fits its own small cell to them.

**The MATLAB / Simulink bridge, the XiLoop plant and the REST API** belong to the Python package
and live in the archive. They have no C++ counterpart yet.

---

## How the C++ is verified

| Test | What it compares | Size |
|---|---|---|
| `model_golden` | every model class against the Python reference on scripted scenarios | 60,480 numbers, 4,904 other values, largest relative difference 8.7e-11 |
| `sim_golden` | engine, data logger and pack session, every field at every recorded step | 121,274 numbers, 21,826 other values, largest relative difference 2.4e-16 |
| `cell_reference` | the cell against its Python prototype (to 1e-9 V), the estimators against Python on identical inputs, the stated fit errors, the behaviour of both labs | 271 checks |
| `app_selftest` | the program without a window: what the views show equals what the libraries return | one check per line |

Random numbers are the one place where C++ and Python cannot agree bit for bit (different
generators), so the golden runs use zero noise, and the noise itself is checked by its
statistics.

---

## Build and run

Windows with [MSYS2](https://www.msys2.org) (UCRT64 environment):

```
pacman -S mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-cmake mingw-w64-ucrt-x86_64-ninja \
          mingw-w64-ucrt-x86_64-qt6-base mingw-w64-ucrt-x86_64-qt6-svg mingw-w64-ucrt-x86_64-nlohmann-json

cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build

build/app/gaia_studio
```

The libraries build without Qt (`-DGAIA_BUILD_APP=OFF`) with any C++17 compiler; nlohmann/json
is fetched by CMake if it is not installed. That is what the CI job does on Linux.

To get a folder that runs on a Windows machine without MSYS2 (the exe, the Qt and runtime DLLs,
the data, the licence texts), and a zip of it:

```
powershell -File tools/package.ps1 -Zip
```

The script builds, runs the tests, collects every DLL the program imports, and then starts the
packaged program with a PATH that holds only the Windows folders to prove nothing is missing.

From C++:

```cpp
#include <gaia/api.hpp>

gaia::PackSession pack;                                    // 12 cells in series, 50 Ah, NMC, 80 % SOC
pack.pack_command({50.0});                                 // 1C discharge
gaia::PackState s = pack.pack_state();
for (int i = 0; i < 3; ++i) s = pack.pack_step({600.0});   // half an hour of simulated time
// s.soc_true went from 79.46 % to 29.46 %, s.soc_estimated reads the same, s.state is discharging

pack.pack_fault({6, gaia::PackFaultKind::OVERHEAT});       // overheat the cell with index 6
s = pack.pack_step({2.0});
// s.state is emergency, s.faults holds overtemperature, both contactors are open, s.pack_current is 0
```

The screenshots in this README are made by the program itself
(`powershell -File tools/make_screenshots.ps1`).

## Layout

```
model/      OCV tables, pack, SOC estimators, protection, balancing, fault injection,
            the simulated pack hardware, the BMS controller, the fitted cell.
sim/        simulation engine, data logger, pack session, cell lab, SOC benchmark.
app/        GAIA Studio (Qt 6 Widgets). draws, never computes battery physics.
data/       OCV tables, fitted cell parameters, recorded PyBaMM traces.
reference/  the Python scripts that record PyBaMM and fit the cell.
tests/      cpp/ the tests, golden/ the reference numbers and the scripts that write them.
archive/    the Python version, its browser studio and the MATLAB bridge, kept as the reference.
```

## Honest limits

- Parallel cells share current equally (no circulating currents).
- Ageing is a capacity-fade injection, not a degradation model.
- The lumped thermal model is one node per cell. The LFP cell has no thermal model at all,
  because the PyBaMM parameter set has no thermal data.
- The fitted NMC and NCA cells do not reach their lower voltage cut-off before 0 % SOC, so a
  Cell Lab discharge of those stops at the SOC limit and says so.
- The protection thresholds are fixed defaults (4.25 V, 2.5 V, 100 A discharge, 50 A charge,
  60 degC) and are not adapted to the chemistry. The Studio shows them read-only.
- No real hardware interface. The Python version had a placeholder for one; it was not ported.
- Defects of the Python reference that were ported as they are, so that the comparison stays
  exact: the CC-CV charge controller returns zero or a discharge current once the cell voltage
  is at the CV level (`charging_discharging_simulation`), and active balancing assumes 50 Ah
  cells whatever the pack says. The Studio drives the pack with a commanded current and does
  not use the charge controller.

## Licence

MIT. See [LICENSE](LICENSE). GAIA Studio links Qt 6 dynamically (LGPL-3.0) and uses
nlohmann/json (MIT). The reference traces were computed with
[PyBaMM](https://www.pybamm.org) and its parameter sets Chen2020, Prada2013 and NCA_Kim2011.
