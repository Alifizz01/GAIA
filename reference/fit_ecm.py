r"""Fit the equivalent-circuit model of reference/ecm.py to the recorded PyBaMM traces.

    python reference/fit_ecm.py        (run from the repo root, after make_reference.py; needs numpy and scipy, not PyBaMM)

Fit:        constant-current discharges at 0.5C, 1C, 2C (isothermal) and the 1C pulse test, all SPMe.
Thermal:    R_th and C_th from the lumped-thermal 1C and 2C discharges, with the electrical parameters held fixed.
Validation: the 0.5C charge and the SOC benchmark (never seen by the fit), plus the DFN overlay and the thermal
            runs' voltage as extra checks.
Writes:     data/ecm/<chem>.json, data/ecm/fit_report.json, data/reference/<chem>_ecm_benchmark.csv and
            <chem>_ecm_1c.csv (the prototype's own output, the targets of the C++ cell), and the "ecm_files" entry
            of data/reference/manifest.json.

Calibration knobs (all in KNOBS below): bounds of every parameter, the smoothness weight of the R0 table, the optimizer
tolerances, the start points. Nothing else is tuned.
"""
from __future__ import annotations

import hashlib
import json
import os
import sys
import time

import numpy as np
from scipy.optimize import least_squares
from scipy.signal import lfilter

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
sys.path.insert(0, HERE)
import ecm  # noqa: E402

REF = os.path.join(REPO, "data", "reference")
OUT = os.path.join(REPO, "data", "ecm")

FIT_TRACES = ("cc_0p5C_iso", "cc_1C_iso", "cc_2C_iso", "pulse_1C")
THERMAL_TRACES = ("cc_1C_thermal", "cc_2C_thermal")
ROLE = {"cc_0p5C_iso": "fit", "cc_1C_iso": "fit", "cc_2C_iso": "fit", "pulse_1C": "fit",
        "cc_1C_thermal": "thermal fit (temperature); voltage is an extra check, the electrical part never saw it",
        "cc_2C_thermal": "thermal fit (temperature); voltage is an extra check, the electrical part never saw it",
        "dfn_1C_iso": "overlay (DFN, never fitted)", "charge_0p5C": "validation", "benchmark": "validation"}

KNOBS = {
    # bounds as (low, high); R in ohm, tau in s, K_lag in hours
    "r0_bounds_ohm": (1e-4, 10.0), "r_rc_bounds_ohm": (1e-5, 10.0),
    "tau1_bounds_s": (2.0, 200.0), "tau2_bounds_s": (100.0, 6000.0),
    "k_lag_bounds_h": (1e-4, 5.0), "tau_lag_bounds_s": (10.0, 5000.0),
    "r_th_bounds_k_per_w": (1e-3, 1e3), "c_th_bounds_j_per_k": (1e-1, 1e5),
    # weight of the second difference of log(R0 table), against volt residuals weighted by 1/sqrt(points per trace)
    "r0_smoothness": 0.002,
    "starts": [  # (tau1, tau2, K_lag_h, tau_lag): three start points, the best result is kept
        (10.0, 300.0, 0.1, 200.0), (30.0, 1000.0, 0.02, 600.0), (5.0, 2000.0, 0.3, 100.0)],
    "start_r_per_ah": 0.03,              # R0 start = 0.03 / capacity, R1, R2 start = a third / a half of it
    "max_nfev": 400, "ftol": 1e-10, "xtol": 1e-10,
}
NODES = np.arange(0.0, 101.0, 10.0)


def fmt(x: float, decimals: int) -> str:
    s = f"{x:.{decimals}f}"
    return s[1:] if s.startswith("-") and float(s) == 0.0 else s


def read_trace(chem: str, stem: str) -> dict:
    path = os.path.join(REF, f"{chem}_{stem}.csv")
    with open(path) as f:
        header = f.readline().strip().split(",")
    return dict(zip(header, np.loadtxt(path, delimiter=",", skiprows=1, ndmin=2).T))


def rc_fast(i: np.ndarray, dt: float, r: float, tau: float) -> np.ndarray:
    """Same recurrence as ecm.rc_states for a constant step dt (used inside the fit only; reported numbers use ecm.simulate)."""
    a = np.exp(-dt / tau)
    return lfilter([0.0, r * (1.0 - a)], [1.0, -a], i)


class Problem:
    """Voltage residuals on the fit traces for a parameter vector x = log of [R0 x11, R1, tau1, R2, tau2, K_lag, tau_lag]."""

    def __init__(self, chem: str, capacity: float, ocv_s, ocv_v):
        self.cap, self.ocv_s, self.ocv_v = capacity, ocv_s, ocv_v
        self.traces = []
        for stem in FIT_TRACES:
            d = read_trace(chem, stem)
            soc = ecm.soc_path(d["t_s"], d["current_a"], capacity, d["soc_pct"][0])
            self.traces.append({"i": d["current_a"], "v": d["voltage_v"], "soc": soc, "dt": float(np.median(np.diff(d["t_s"]))),
                                "w": 1.0 / np.sqrt(len(d["t_s"])), "r0_idx": 100.0 * soc})

    @staticmethod
    def unpack(x):
        return np.exp(x[:11]), np.exp(x[11]), np.exp(x[12]), np.exp(x[13]), np.exp(x[14]), np.exp(x[15]), np.exp(x[16])

    def voltage(self, x, tr):
        r0, r1, tau1, r2, tau2, k, tau_l = self.unpack(x)
        v1, v2, lag = rc_fast(tr["i"], tr["dt"], r1, tau1), rc_fast(tr["i"], tr["dt"], r2, tau2), rc_fast(tr["i"], tr["dt"], 1.0, tau_l)
        soc_s = tr["soc"] - k * lag / self.cap
        return np.interp(100.0 * soc_s, self.ocv_s, self.ocv_v) - tr["i"] * np.interp(tr["r0_idx"], NODES, r0) - v1 - v2

    def residual(self, x):
        res = [(self.voltage(x, tr) - tr["v"]) * tr["w"] for tr in self.traces]
        return np.concatenate(res + [KNOBS["r0_smoothness"] * np.diff(x[:11], 2)])

    def bounds(self):
        lo, hi = [], []
        for b in (KNOBS["r0_bounds_ohm"],) * 11 + (KNOBS["r_rc_bounds_ohm"], KNOBS["tau1_bounds_s"], KNOBS["r_rc_bounds_ohm"],
                                                     KNOBS["tau2_bounds_s"], KNOBS["k_lag_bounds_h"], KNOBS["tau_lag_bounds_s"]):
            lo.append(np.log(b[0]))
            hi.append(np.log(b[1]))
        return np.array(lo), np.array(hi)

    def start(self, tau1, tau2, k, tau_l):
        r = KNOBS["start_r_per_ah"] / self.cap
        return np.log(np.r_[np.full(11, r), r / 3, tau1, r / 2, tau2, k, tau_l])


def fit_electrical(prob: Problem) -> tuple[np.ndarray, dict]:
    lo, hi = prob.bounds()
    best, info = None, []
    for s in KNOBS["starts"]:
        r = least_squares(prob.residual, np.clip(prob.start(*s), lo + 1e-9, hi - 1e-9), bounds=(lo, hi),
                          max_nfev=KNOBS["max_nfev"], ftol=KNOBS["ftol"], xtol=KNOBS["xtol"])
        info.append({"start": list(s), "cost": float(r.cost), "nfev": int(r.nfev), "status": int(r.status)})
        if best is None or r.cost < best.cost:
            best = r
    names = [f"R0_{int(n)}pct" for n in NODES] + ["R1", "tau1", "R2", "tau2", "K_lag_h", "tau_lag_s"]
    at_bound = [n for n, xv, a, b in zip(names, best.x, lo, hi) if min(xv - a, b - xv) < 1e-3]
    return best.x, {"starts": info, "best_cost": float(best.cost), "parameters_at_a_bound": at_bound}


def params_from_x(x, chem_info: dict, ocv_s, ocv_v) -> dict:
    r0, r1, tau1, r2, tau2, k, tau_l = Problem.unpack(x)
    return {"capacity_ah": chem_info["capacity_ah"], "r0_soc_pct": [float(n) for n in NODES], "r0_ohm": [float(v) for v in r0],
            "R1": float(r1), "C1": float(tau1 / r1), "R2": float(r2), "C2": float(tau2 / r2),
            "K_lag_h": float(k), "tau_lag_s": float(tau_l), "R_th": None, "C_th": None, "T_amb": chem_info["t_amb"],
            "ocv_soc_pct": ocv_s, "ocv_v": ocv_v}


def fit_thermal(p: dict, chem: str) -> tuple[dict | None, dict]:
    """R_th, C_th from the lumped-thermal discharges, electrical parameters fixed."""
    runs = []
    for stem in THERMAL_TRACES:
        if not os.path.exists(os.path.join(REF, f"{chem}_{stem}.csv")):
            continue
        d = read_trace(chem, stem)
        runs.append(d)
    if not runs:
        return None, {"note": "no thermal trace for this chemistry, R_th and C_th are null"}

    def temps(x):
        q = dict(p, R_th=float(np.exp(x[0])), C_th=float(np.exp(x[1])))
        return [ecm.simulate(q, d["t_s"], d["current_a"], soc0_pct=d["soc_pct"][0], thermal=True, t0_k=d["temperature_k"][0])["temperature_k"]
                for d in runs]

    def resid(x):
        return np.concatenate([t - d["temperature_k"] for t, d in zip(temps(x), runs)])

    lo = np.log([KNOBS["r_th_bounds_k_per_w"][0], KNOBS["c_th_bounds_j_per_k"][0]])
    hi = np.log([KNOBS["r_th_bounds_k_per_w"][1], KNOBS["c_th_bounds_j_per_k"][1]])
    best = None
    for r_th in (1.0, 10.0, 30.0):                      # K/W
        for c_th in (10.0, 100.0, 1000.0):              # J/K
            r = least_squares(resid, np.log([r_th, c_th]), bounds=(lo, hi), max_nfev=200)
            if best is None or r.cost < best.cost:
                best = r
    return {"R_th": float(np.exp(best.x[0])), "C_th": float(np.exp(best.x[1]))}, {
        "traces": [s for s in THERMAL_TRACES if os.path.exists(os.path.join(REF, f"{chem}_{s}.csv"))],
        "best_cost": float(best.cost), "at_bound": [n for n, xv, a, b in zip(("R_th", "C_th"), best.x, lo, hi) if min(xv - a, b - xv) < 1e-3]}


def pulse_dc_check(p: dict, chem: str, target_pct: float = 50.0, seconds: int = 10) -> dict:
    """Independent cross-check of the DC resistance straight from the pulse trace: for the pulse that starts closest to
    target_pct SOC (not the first one), (voltage just before the pulse - voltage `seconds` after the current is full) / current,
    for PyBaMM and for the ECM replay of the same trace."""
    d = read_trace(chem, "pulse_1C")
    i = d["current_a"]
    on = i > 0.5 * i.max()
    starts = np.flatnonzero(on[1:] & ~on[:-1]) + 1
    k = int(starts[np.argmin(np.abs(d["soc_pct"][starts] - target_pct))])
    out = ecm.simulate(p, d["t_s"], i, soc0_pct=d["soc_pct"][0])
    r = lambda v: float((v[k - 1] - v[k + seconds]) / i[k + seconds] * 1000.0)
    return {"soc_at_pulse_start_pct": float(d["soc_pct"][k]), "pybamm_mohm": r(d["voltage_v"]), "ecm_mohm": r(out["voltage_v"]),
            "note": "(V before the pulse - V 10 s after the current is full) / I on the stored pulse trace; includes the OCV change of those 10 s and an unrelaxed rest voltage"}


def write_csv(path: str, columns: dict, decimals: dict) -> dict:
    n = len(next(iter(columns.values())))
    with open(path, "w", newline="") as f:
        f.write(",".join(columns) + "\n")
        for k in range(n):
            f.write(",".join(fmt(float(columns[c][k]), decimals[c]) for c in columns) + "\n")
    with open(path, "rb") as f:
        return {"file": os.path.basename(path), "rows": n, "columns": list(columns), "sha256": hashlib.sha256(f.read()).hexdigest()}


def main() -> int:
    with open(os.path.join(REF, "manifest.json")) as f:
        man = json.load(f)
    os.makedirs(OUT, exist_ok=True)
    report = {"pybamm_version_of_reference": man["pybamm_version"], "numpy_version": np.__version__,
              "model": "see the header of reference/ecm.py (OCV + R0(soc) + 2 RC + solid-diffusion lag + lumped thermal)",
              "knobs": KNOBS, "chemistries": {}, "skipped_reference_traces": man["skipped"],
              "benchmark_rmse_after_10min_pct_pybamm_truth": man["benchmark_rmse_after_10min_pct"],
              "structure_notes": [
                  "Structure change against the first definition: one extra state, the solid-diffusion lag (K_lag_h, tau_lag_s), "
                  "reads the OCV at soc - K_lag_h * x / Q with x the first-order filtered current. Without it the Prada2013 (LFP) "
                  "fit had 44 to 80 mV RMS on the 10 to 100 % range (single start, same optimizer, R0 table and two RC pairs only: "
                  "an exploratory run in a scratch folder, no script kept) because the voltage collapse near empty starts at a different SOC for every "
                  "current, which no constant or SOC-only resistance can reproduce."]}
    ecm_files = []
    for chem, info in man["parameter_sets"].items():
        c = chem.lower()
        caps = {e["capacity_ah"] for e in man["files"] if e["chemistry"] == chem}
        assert len(caps) == 1, caps
        chem_info = {"capacity_ah": caps.pop(), "t_amb": man["t_init_k"]}
        ocv_path = os.path.join(REPO, "data", f"ocv_{c}.csv")
        ocv_s, ocv_v = ecm.load_ocv(ocv_path)
        t0 = time.time()
        prob = Problem(c, chem_info["capacity_ah"], ocv_s, ocv_v)
        x, opt = fit_electrical(prob)
        p = params_from_x(x, chem_info, ocv_s, ocv_v)
        thermal, thermal_info = fit_thermal(p, c)
        if thermal:
            p.update(thermal)

        traces = {}
        for e in man["files"]:
            if e["chemistry"] != chem:
                continue
            stem = e["file"][len(c) + 1:-4]
            ref = read_trace(c, stem)
            is_thermal = stem in THERMAL_TRACES
            out = ecm.simulate(p, ref["t_s"], ref["current_a"], soc0_pct=ref["soc_pct"][0], thermal=is_thermal, t0_k=ref["temperature_k"][0])
            summ = ecm.error_summary(out["voltage_v"], ref["voltage_v"], ref["soc_pct"], out.get("temperature_k"),
                                     ref["temperature_k"] if is_thermal else None)
            traces[stem] = {"role": ROLE[stem], **summ}

        dc = ecm.dc_resistance(p, 50.0, 10.0)
        default_guess = 0.06 / chem_info["capacity_ah"]
        rec = {"chemistry": chem, "parameter_set": info, "capacity_ah": chem_info["capacity_ah"],
               "v_min": man["cutoffs_v"][chem]["v_min"], "v_max": man["cutoffs_v"][chem]["v_max"],
               "ocv_file": f"data/ocv_{c}.csv", "r0_soc_pct": p["r0_soc_pct"], "r0_ohm": p["r0_ohm"],
               "R1": p["R1"], "C1": p["C1"], "R2": p["R2"], "C2": p["C2"], "K_lag_h": p["K_lag_h"], "tau_lag_s": p["tau_lag_s"],
               "R_th": p["R_th"], "C_th": p["C_th"], "T_amb": p["T_amb"],
               "dc_resistance_10s_50pct_mohm": dc * 1000.0, "errors": traces}
        with open(os.path.join(OUT, f"{c}.json"), "w", newline="") as f:
            json.dump(rec, f, indent=1)
            f.write("\n")
        report["chemistries"][chem] = {
            "parameter_set": info, "capacity_ah": chem_info["capacity_ah"],
            "optimizer": opt, "thermal": thermal_info, "traces": traces,
            "r0_mohm_at_nodes": {str(int(n)): v * 1000.0 for n, v in zip(NODES, p["r0_ohm"])},
            "rc": {"R1_mohm": p["R1"] * 1000, "tau1_s": p["R1"] * p["C1"], "R2_mohm": p["R2"] * 1000, "tau2_s": p["R2"] * p["C2"],
                   "K_lag_h": p["K_lag_h"], "tau_lag_s": p["tau_lag_s"], "R_th_k_per_w": p["R_th"], "C_th_j_per_k": p["C_th"]},
            "dc_resistance": {"fitted_model_10s_50pct_mohm": dc * 1000.0, "r0_at_50pct_mohm": float(np.interp(50.0, NODES, p["r0_ohm"])) * 1000.0,
                              "estimator_default_guess_0p06_over_capacity_mohm": default_guess * 1000.0,
                              "ratio_fitted_to_default": dc / default_guess,
                              "pulse_cross_check": pulse_dc_check(p, c),
                              "note": "10 s step from rest at 50 % SOC: R0 + RC voltages + lag voltage per ampere, OCV change from the drawn charge excluded"}}

        # prototype output the C++ cell is tested against: replay the CSV currents exactly as written
        for stem, name, label in (("benchmark", f"{c}_ecm_benchmark.csv", "ECM prototype on the benchmark load"),
                                  ("cc_1C_iso", f"{c}_ecm_1c.csv", "ECM prototype on the 1C discharge")):
            ref = read_trace(c, stem)
            out = ecm.simulate(p, ref["t_s"], ref["current_a"], soc0_pct=ref["soc_pct"][0])
            entry = write_csv(os.path.join(REF, name), {"t_s": ref["t_s"], "current_a": ref["current_a"], "voltage_v": out["voltage_v"],
                                                         "soc_pct": out["soc_pct"]},
                              {"t_s": 4, "current_a": 6, "voltage_v": 9, "soc_pct": 9})
            entry.update({"chemistry": chem, "parameter_set": info, "trace": "ecm", "model": "ECM prototype (reference/ecm.py)",
                          "capacity_ah": chem_info["capacity_ah"], "description": f"{label}, input = {c}_{stem}.csv, parameters = data/ecm/{c}.json"})
            ecm_files.append(entry)
        print(f"{chem}: fitted in {time.time() - t0:.0f} s, at bound: {opt['parameters_at_a_bound']}, dc10s50 = {dc * 1000:.2f} mOhm")
        for stem, v in traces.items():
            extra = f" T rms {v['temp_rms_k']:.3f} K max {v['temp_max_k']:.3f} K" if "temp_rms_k" in v else ""
            print(f"  {stem:15s} 10-100%: rms {v['rms_mv_10_100']:.1f} max {v['max_mv_10_100']:.1f} mV | full: rms {v['rms_mv_full']:.1f} max {v['max_mv_full']:.1f} mV{extra}")

    with open(os.path.join(OUT, "fit_report.json"), "w", newline="") as f:
        json.dump(report, f, indent=1)
        f.write("\n")
    man["ecm_files"] = ecm_files
    with open(os.path.join(REF, "manifest.json"), "w", newline="") as f:
        json.dump(man, f, indent=1)
        f.write("\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
