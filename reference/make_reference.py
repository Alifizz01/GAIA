r"""Record the PyBaMM reference traces that the C++ GAIA cell is fitted to and tested against.

    python reference\make_reference.py        (run from the repo root, needs the gaia venv with PyBaMM)

Output: data\reference\*.csv and data\reference\manifest.json. Re-running gives byte-identical
files (no timestamps, fixed float formats, deterministic solver). PyBaMM is never needed after
this script: fit_ecm.py, the tests and the C++ program only read the CSV files.

Chemistry mapping, fixed here on purpose (gaia\battery_model.py would pick Ai2020 for NMC and
Marquis2019 for LFP, and both of those are LiCoO2 cells):
    NMC -> Chen2020, LFP -> Prada2013, NCA -> NCA_Kim2011

Traces (current positive = discharge, SOC as GAIA defines it: 100 * (1 - discharge capacity / nominal)):
    <chem>_cc_<0p5C|1C|2C>_iso.csv    a. constant-current discharge, SPMe, isothermal 298.15 K
    <chem>_cc_<1C|2C>_thermal.csv     b. same with the lumped thermal model
    <chem>_dfn_1C_iso.csv             c. DFN, 1C, isothermal
    <chem>_pulse_1C.csv               d. [1C for 6 min, rest 20 min] repeated until the cut-off, 1 s grid
    <chem>_charge_0p5C.csv            e. 0.5C charge from the discharged state to the upper cut-off
    <chem>_benchmark.csv              f. SOC benchmark: load, truth, noisy measurements, 3 estimators
"""
from __future__ import annotations

import hashlib
import json
import os
import sys

import numpy as np
import pybamm

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(REPO, "data", "reference")
SCRATCH = os.path.join(os.path.expanduser("~"), "build", "gaia", "reference")
sys.path.insert(0, os.path.join(REPO, "archive", "python"))

# fixed mapping, see the module docstring
PARAMETER_SETS = {"NMC": "Chen2020", "LFP": "Prada2013", "NCA": "NCA_Kim2011"}
T_INIT = 298.15            # K, same as BatteryModel's default initial temperature
MAX_POINTS = 1000          # grid size of the smooth constant-current traces
REST_HOURS_BEFORE_CHARGE = 3
PULSE = dict(c_rate=1.0, on_s=360, rest_s=1200, repeats=14)   # 14 pulses is far more than any cell survives
BENCH = dict(duration=2700.0, initial_soc_guess=80.0, voltage_noise=0.005, current_noise=0.02,
             current_offset=0.01, seed=0)                       # run_benchmark defaults
TEMP_NAME = "Volume-averaged cell temperature [K]"

COLS = {"t_s": 4, "current_a": 6, "voltage_v": 6, "soc_pct": 6, "temperature_k": 6,
        "meas_current_a": 6, "meas_voltage_v": 6, "est_cc_pct": 6, "est_ekf_pct": 6, "est_aekf_pct": 6}


def fmt(x: float, decimals: int) -> str:
    s = f"{x:.{decimals}f}"
    return s[1:] if s.startswith("-") and float(s) == 0.0 else s     # no "-0.000000"


def write_csv(name: str, columns: dict) -> dict:
    """Write {column: array} with the fixed formats of COLS. Returns the manifest fragment."""
    path = os.path.join(OUT, name)
    n = len(next(iter(columns.values())))
    assert all(len(v) == n for v in columns.values()), name
    with open(path, "w", newline="") as f:
        f.write(",".join(columns) + "\n")
        for k in range(n):
            f.write(",".join(fmt(float(columns[c][k]), COLS[c]) for c in columns) + "\n")
    with open(path, "rb") as f:
        digest = hashlib.sha256(f.read()).hexdigest()
    return {"file": name, "rows": n, "columns": list(columns), "sha256": digest}


def make_params(set_name: str, ambient: bool = True) -> pybamm.ParameterValues:
    """Initial temperature 298.15 K as BatteryModel does. An isothermal PyBaMM model sits at the AMBIENT
    temperature (Prada2013 has 298 K there, the other two 298.15 K), so ambient is set too, to get the
    isothermal 298.15 K the task asks for. ambient=False reproduces BatteryModel exactly (used for the OCV check)."""
    p = pybamm.ParameterValues(set_name)
    p.update({"Initial temperature [K]": T_INIT})
    if ambient:
        p.update({"Ambient temperature [K]": T_INIT})
    return p


def make_model(kind: str, thermal: str):
    cls = {"SPMe": pybamm.lithium_ion.SPMe, "DFN": pybamm.lithium_ion.DFN}[kind]
    return cls({} if thermal == "isothermal" else {"thermal": thermal})


def pack(sol, capacity: float, t=None) -> dict:
    """Columns of a solved trace; `t` (when given) is the grid, the solution is already on it."""
    time = sol["Time [s]"].entries
    return {"t_s": time if t is None else t,
            "current_a": sol["Current [A]"].entries,
            "voltage_v": sol["Voltage [V]"].entries,
            "soc_pct": 100.0 * (1.0 - sol["Discharge capacity [A.h]"].entries / capacity),
            "temperature_k": sol[TEMP_NAME].entries}


def constant_current(set_name: str, kind: str, thermal: str, c_rate: float, capacity: float) -> dict:
    """Discharge at c_rate to the lower cut-off, on a uniform grid of MAX_POINTS points.

    Two passes: the first finds the end time (the cut-off event), the second gets the dense grid.
    The grid is rounded to 4 decimals, as written to the CSV, and ends at or just before the event.
    """
    p = make_params(set_name)
    p.update({"Current function [A]": c_rate * capacity})
    sim = pybamm.Simulation(make_model(kind, thermal), parameter_values=p)
    sol = sim.solve([0, 3 * 3600.0 / c_rate])
    assert sol.termination.startswith("event"), sol.termination      # the cut-off, not the time limit
    t_end = np.floor(float(sol["Time [s]"].entries[-1]) * 1e4) / 1e4
    grid = np.round(np.linspace(0.0, t_end, MAX_POINTS), 4)
    sol = sim.solve([0, float(grid[-1])], t_interp=grid)
    assert len(sol["Time [s]"].entries) == MAX_POINTS, "dense grid not honoured"
    return pack(sol, capacity, grid)


def interpolant_run(set_name: str, t: np.ndarray, current: np.ndarray, capacity: float, stop_at_grid: bool = False):
    """Drive the isothermal SPMe cell with a current table, the way gaia.soc_benchmark.simulate_truth does
    (t_interp only). stop_at_grid also passes the grid as t_eval: the solver then cannot step over a short
    pulse after a long rest (it did for NCA_Kim2011 without it: no pulse after the first one was drawn)."""
    p = make_params(set_name)
    p.update({"Current function [A]": pybamm.Interpolant(t, current, pybamm.t)})
    sim = pybamm.Simulation(make_model("SPMe", "isothermal"), parameter_values=p)
    return sim.solve(t, t_interp=t) if stop_at_grid else sim.solve([0, float(t[-1])], t_interp=t)


def pulse_test(set_name: str, capacity: float) -> dict:
    period = PULSE["on_s"] + PULSE["rest_s"]
    t = np.arange(0.0, period * PULSE["repeats"] + 1.0, 1.0)
    current = np.where(t % period < PULSE["on_s"], PULSE["c_rate"] * capacity, 0.0)
    sol = interpolant_run(set_name, t, current, capacity, stop_at_grid=True)
    cols = pack(sol, capacity)
    assert cols["t_s"][-1] < t[-1] - period, "pulse profile ended before the cut-off"
    assert sol.termination.startswith("event"), sol.termination
    return cols


def charge_test(set_name: str, capacity: float, v_min: float, v_max: float) -> dict:
    """Discharge 0.5C to the cut-off, rest, then charge 0.5C to the upper cut-off. Only the charge is kept.

    The discharge capacity of the PyBaMM experiment is cumulative, so the SOC of the charge trace
    starts at the SOC of the discharged state (not at 100 %).
    """
    exp = pybamm.Experiment([f"Discharge at 0.5C until {v_min} V", f"Rest for {REST_HOURS_BEFORE_CHARGE} hours",
                             f"Charge at 0.5C until {v_max} V"], period="10 seconds")
    sim = pybamm.Simulation(make_model("SPMe", "isothermal"), parameter_values=make_params(set_name), experiment=exp)
    step = sim.solve().cycles[2].steps[0]
    assert step.termination.startswith("event"), step.termination
    cols = pack(step, capacity)
    cols["t_s"] = np.round(cols["t_s"] - cols["t_s"][0], 4)
    assert len(cols["t_s"]) <= MAX_POINTS
    return cols


def benchmark(chem: str, set_name: str, capacity: float) -> tuple[dict, dict]:
    """Same load, noise (same rng call order) and estimators as gaia.soc_benchmark.run_benchmark."""
    import gaia.ocv
    gaia.ocv.DATA = os.path.join(REPO, "data")      # ocv_curve is lru_cached: set before the estimators are built
    from gaia.soc_benchmark import load_profile
    from gaia.soc_estimation import SOCEstimationMethod, SOCEstimator

    t_load, load = load_profile(capacity, BENCH["duration"])
    sol = interpolant_run(set_name, t_load, load, capacity)
    cols = pack(sol, capacity)
    assert len(cols["t_s"]) == len(t_load), "truth shorter than the load profile"
    n = len(cols["t_s"])
    rng = np.random.default_rng(BENCH["seed"])
    meas_i = cols["current_a"] + rng.normal(0, BENCH["current_noise"] * capacity, n) + BENCH["current_offset"] * capacity
    meas_v = cols["voltage_v"] + rng.normal(0, BENCH["voltage_noise"], n)
    dt = np.diff(cols["t_s"], prepend=0.0)

    est = {}
    for method in SOCEstimationMethod:
        args = {} if method == SOCEstimationMethod.COULOMB_COUNTING else {"chemistry": chem}
        e = SOCEstimator(method=method, nominal_capacity=capacity, initial_soc=BENCH["initial_soc_guess"], **args)
        est[method.name] = np.asarray([e.update(i, v, d) if method != SOCEstimationMethod.COULOMB_COUNTING
                                       else e.update(i, dt=d) for i, v, d in zip(meas_i, meas_v, dt)])
    settled = cols["t_s"] >= 600.0                  # run_benchmark: judge accuracy after a 10 minute window
    rmse = {k: float(np.sqrt(np.mean((v[settled] - cols["soc_pct"][settled]) ** 2))) for k, v in est.items()}
    cols.update({"meas_current_a": meas_i, "meas_voltage_v": meas_v, "est_cc_pct": est["COULOMB_COUNTING"],
                 "est_ekf_pct": est["KALMAN_FILTER"], "est_aekf_pct": est["AEKF"]})
    return cols, rmse


def regenerate_ocv(chem: str, set_name: str, capacity: float, ambient: bool) -> float:
    """gaia.ocv.generate() on the fixed mapping, written to the scratch folder. Returns the largest
    absolute difference to the existing data/ocv_<chem>.csv (soc and volt columns).
    ambient=False is BatteryModel's exact setup, ambient=True the setup of the reference traces."""
    p = make_params(set_name, ambient)
    p.update({"Current function [A]": capacity / 25})
    duration = 25 * 3600
    grid = np.linspace(0, duration, max(200, min(int(duration) + 1, 2000)))
    sol = pybamm.Simulation(pybamm.lithium_ion.SPMe(), parameter_values=p).solve([0, duration], t_interp=grid)
    soc = 100 * (1 - sol["Discharge capacity [A.h]"].entries / capacity)
    v = sol["Voltage [V]"].entries
    g = np.linspace(max(soc.min(), 0), min(soc.max(), 100), 201)
    curve = np.interp(g, soc[::-1], v[::-1])
    os.makedirs(os.path.join(SCRATCH, "ocv_regen"), exist_ok=True)
    new_path = os.path.join(SCRATCH, "ocv_regen", f"ocv_{chem.lower()}{'_ambient' if ambient else ''}.csv")
    np.savetxt(new_path, np.column_stack([g, curve]), delimiter=",", header="soc_percent,ocv_volt", comments="", fmt="%.6f")
    old = np.loadtxt(os.path.join(REPO, "data", f"ocv_{chem.lower()}.csv"), delimiter=",", skiprows=1)
    new = np.loadtxt(new_path, delimiter=",", skiprows=1)
    assert old.shape == new.shape, (old.shape, new.shape)
    return float(np.abs(old - new).max())


def main() -> int:
    os.makedirs(OUT, exist_ok=True)
    for f in os.listdir(OUT):                         # clean state: only files made by a previous run of this script
        if f.endswith(".csv") and not f.endswith("_ecm_1c.csv") and not f.endswith("_ecm_benchmark.csv"):
            os.remove(os.path.join(OUT, f))
    files, skipped, rmse_all, ocv_diff, caps, cutoffs = [], [], {}, {}, {}, {}

    def add(chem, name, columns, **meta):
        entry = write_csv(name, columns)
        entry.update({"chemistry": chem, "parameter_set": PARAMETER_SETS[chem], "capacity_ah": caps[chem],
                      "pybamm_version": pybamm.__version__, **meta})
        files.append(entry)
        print(f"{name}: {entry['rows']} rows")

    def attempt(chem, trace, fn):
        try:
            return fn()
        except Exception as e:                        # a combination PyBaMM cannot run is recorded, never faked
            msg = str(e).splitlines()[0].split("Best matches")[0].strip()
            reason = f"{type(e).__name__}: {msg[:200]}"
            skipped.append({"chemistry": chem, "trace": trace, "reason": reason})
            print(f"SKIPPED {chem} {trace}: {reason}")
            return None

    for chem, set_name in PARAMETER_SETS.items():
        pv = pybamm.ParameterValues(set_name)
        cap = float(pv["Nominal cell capacity [A.h]"])
        caps[chem] = cap
        v_min, v_max = float(pv["Lower voltage cut-off [V]"]), float(pv["Upper voltage cut-off [V]"])
        cutoffs[chem] = {"v_min": v_min, "v_max": v_max}
        ocv_diff[chem] = {"batterymodel_setup": regenerate_ocv(chem, set_name, cap, ambient=False),
                          "ambient_298p15_setup": regenerate_ocv(chem, set_name, cap, ambient=True)}
        print(f"{chem}: {set_name}, {cap} Ah, {v_min}..{v_max} V, OCV table max diff {ocv_diff[chem]}")

        for label, c in (("0p5C", 0.5), ("1C", 1.0), ("2C", 2.0)):
            cols = attempt(chem, f"cc_{label}_iso", lambda: constant_current(set_name, "SPMe", "isothermal", c, cap))
            if cols:
                add(chem, f"{chem.lower()}_cc_{label}_iso.csv", cols, trace="a", model="SPMe", c_rate=c,
                    thermal="isothermal", description="constant-current discharge to the lower cut-off")
        for label, c in (("1C", 1.0), ("2C", 2.0)):
            cols = attempt(chem, f"cc_{label}_thermal", lambda: constant_current(set_name, "SPMe", "lumped", c, cap))
            if cols:
                add(chem, f"{chem.lower()}_cc_{label}_thermal.csv", cols, trace="b", model="SPMe", c_rate=c,
                    thermal="lumped", description="constant-current discharge, lumped thermal model")
        cols = attempt(chem, "dfn_1C_iso", lambda: constant_current(set_name, "DFN", "isothermal", 1.0, cap))
        if cols:
            add(chem, f"{chem.lower()}_dfn_1C_iso.csv", cols, trace="c", model="DFN", c_rate=1.0,
                thermal="isothermal", description="DFN overlay, 1C discharge")
        cols = attempt(chem, "pulse_1C", lambda: pulse_test(set_name, cap))
        if cols:
            add(chem, f"{chem.lower()}_pulse_1C.csv", cols, trace="d", model="SPMe", profile="pulse_1C_6min_rest_20min",
                thermal="isothermal", description="1C for 6 min then rest 20 min, repeated until the cut-off, 1 s grid")
        cols = attempt(chem, "charge_0p5C", lambda: charge_test(set_name, cap, v_min, v_max))
        if cols:
            add(chem, f"{chem.lower()}_charge_0p5C.csv", cols, trace="e", model="SPMe", c_rate=-0.5,
                thermal="isothermal", description=f"0.5C charge after a 0.5C discharge and a {REST_HOURS_BEFORE_CHARGE} h rest; "
                "t_s starts at the start of the charge, soc_pct starts at the discharged state")
        res = attempt(chem, "benchmark", lambda: benchmark(chem, set_name, cap))
        if res:
            cols, rmse = res
            rmse_all[chem] = rmse
            add(chem, f"{chem.lower()}_benchmark.csv", cols, trace="f", model="SPMe", profile="soc_benchmark",
                thermal="isothermal", description="gaia.soc_benchmark load_profile(capacity, 2700), truth, noisy "
                "measurements (seed 0) and estimator traces (OCV tables from data\\ocv_*.csv)")

    manifest = {"pybamm_version": pybamm.__version__, "numpy_version": np.__version__,
                "parameter_sets": PARAMETER_SETS, "t_init_k": T_INIT, "cutoffs_v": cutoffs,
                "benchmark_conditions": BENCH, "benchmark_rmse_after_10min_pct": rmse_all,
                "ocv_regeneration_max_abs_diff": ocv_diff,
                "ocv_regeneration_note": ("C/25 SPMe pseudo-OCV regenerated into the scratch folder and compared with "
                                          "data/ocv_*.csv (soc [%] and volt [V] columns, largest absolute difference "
                                          "of either). batterymodel_setup = BatteryModel's own setup; ambient_298p15_setup "
                                          "= same with the ambient temperature also 298.15 K (differs only for Prada2013, "
                                          "which has 298 K)."),
                "files": files, "skipped": skipped}
    with open(os.path.join(OUT, "manifest.json"), "w", newline="") as f:
        json.dump(manifest, f, indent=1)
        f.write("\n")
    print("skipped:", skipped)
    print("benchmark RMSE after 10 min (% SOC):", json.dumps(rmse_all))
    return 0


if __name__ == "__main__":
    sys.exit(main())
