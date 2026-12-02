"""Equivalent-circuit cell model (OCV + R0 + two RC pairs + solid-diffusion lag + lumped thermal): the Python prototype.

The C++ cell must reproduce this module (voltage and SOC to 1e-9 on data/reference/<chem>_ecm_*.csv).
Everything below is the complete definition, nothing is left to interpretation.

Symbols and units
    t[k]      s       sample times, strictly increasing, dt[k] = t[k+1] - t[k] (may differ from step to step)
    I[k]      A       current at sample k, positive = discharge. Held constant over the step k -> k+1
                      (zero-order hold: the value at sample k drives the step to sample k+1)
    Q         Ah      capacity_ah of the parameter file (nominal capacity, also the SOC reference)
    soc       1       fraction of nominal capacity, NOT clamped (it may leave 0..1, for example below 0 when
                      a cell delivers more than its nominal capacity)
    v1, v2    V       voltages over the two RC pairs;  R1, R2 in ohm, C1, C2 in farad
    x         A       filtered current (the "diffusion lag" state);  K_lag_h in hours, tau_lag_s in s
    T         K       cell temperature (only when thermal is switched on)

State update (k = 0 .. n-2) and output (k = 0 .. n-1)
    soc[k+1] = soc[k] - I[k] * dt[k] / (3600 * Q)
    a1       = exp(-dt[k] / (R1 * C1))
    v1[k+1]  = v1[k] * a1 + R1 * (1 - a1) * I[k]          (v2 the same with R2, C2)
    a3       = exp(-dt[k] / tau_lag_s)
    x[k+1]   = x[k] * a3 + (1 - a3) * I[k]                (x[0] = 0)
    soc_s[k] = soc[k] - K_lag_h * x[k] / Q                   (surface SOC: lags behind soc while current flows;
                                                           K_lag_h = 0 switches the lag off)
    V[k]     = OCV(soc_s[k]) - I[k] * R0(soc[k]) - v1[k] - v2[k]
    thermal: T[k+1] = T[k] + dt[k] * (I[k] * (OCV(soc[k]) - V[k]) - (T[k] - T_amb) / R_th) / C_th
             (heat = I * (OCV(soc) - V) with the UNLAGGED OCV, so every loss is counted: ohmic, RC and the lag;
              no reversible/entropic heat, no feedback of T on any resistance)

Why the lag: a constant-resistance circuit cannot reproduce the rate-dependent voltage collapse near empty that solid
diffusion causes (the cell hits its cut-off at a higher SOC at a higher current). With one extra state the OCV is read
at the surface SOC soc_s instead of soc; this fixed the Prada2013 (LFP) fit (see fit_report.json, "structure_notes").

Initial state: soc[0] = soc_pct[0] / 100 of the reference trace being replayed (100 % for discharges), v1[0] = v2[0] = 0
(relaxed cell), T[0] = T_amb unless a start temperature is given.

Lookups, both by linear interpolation and clamped at the ends (x below the first node gives the first value, x above
the last node gives the last value; between nodes i and i+1: y_i + (y_{i+1} - y_i) * (x - x_i) / (x_{i+1} - x_i)).
    OCV(soc)  table data/ocv_<chemistry>.csv, columns soc_percent, ocv_volt, argument 100 * soc_s (used as stored, the
              monotone fix of gaia.ocv.OCVCurve is NOT applied)
    R0(soc)   table of 11 nodes at 0, 10, ..., 100 % SOC (r0_soc_pct, r0_ohm in the parameter file), argument 100 * soc
R1, C1, R2, C2, K_lag_h, tau_lag_s, R_th, C_th and T_amb are constants per chemistry. R_th (K/W) and C_th (J/K) are null when the
parameter set has no thermal model (then thermal must not be used).

# simplification: resistances do not depend on temperature or on current, so the fit holds near 25 degC and
# degrades towards 2C and near empty (the numbers are in data/ecm/fit_report.json).
# simplification: the RC pairs and R0 are the same for charge and discharge.
Calibration knobs: every parameter (the R0 table, R1, C1, R2, C2, R_th, C_th, T_amb, capacity) is a plain input of
simulate(), none is hard coded. Dependencies: numpy only.

    python reference/ecm.py        runs a self-check (analytic constant-current step response)
"""
from __future__ import annotations

import json
import math

import numpy as np

R0_NODES_PCT = tuple(range(0, 101, 10))
SCALARS = ("capacity_ah", "R1", "C1", "R2", "C2", "K_lag_h", "tau_lag_s", "R_th", "C_th", "T_amb")


def load_ocv(path: str) -> tuple[np.ndarray, np.ndarray]:
    d = np.loadtxt(path, delimiter=",", skiprows=1)
    return d[:, 0], d[:, 1]


def load_params(json_path: str, ocv_csv_path: str) -> dict:
    """Parameter dictionary for simulate(): the json file of data/ecm plus the OCV table."""
    with open(json_path) as f:
        p = json.load(f)
    p["ocv_soc_pct"], p["ocv_v"] = load_ocv(ocv_csv_path)
    return p


def rc_states(t, current, r, c) -> np.ndarray:
    """Voltage over one RC pair at every sample, started relaxed (0 V)."""
    v = [0.0] * len(t)
    tau = r * c
    for k in range(len(t) - 1):
        a = math.exp(-(t[k + 1] - t[k]) / tau)
        v[k + 1] = v[k] * a + r * (1.0 - a) * current[k]
    return np.asarray(v)


def soc_path(t, current, capacity_ah: float, soc0_pct: float) -> np.ndarray:
    """SOC fraction at every sample (not clamped)."""
    s = [soc0_pct / 100.0] * len(t)
    for k in range(len(t) - 1):
        s[k + 1] = s[k] - current[k] * (t[k + 1] - t[k]) / (3600.0 * capacity_ah)
    return np.asarray(s)


def simulate(p: dict, t, current, soc0_pct: float = 100.0, thermal: bool = False, t0_k: float | None = None) -> dict:
    """Replay `current` (A) on sample times `t` (s). Returns arrays soc_pct, voltage_v and, with thermal, temperature_k."""
    t = np.asarray(t, dtype=float)
    i = np.asarray(current, dtype=float)
    soc = soc_path(t, i, p["capacity_ah"], soc0_pct)
    v1 = rc_states(t, i, p["R1"], p["C1"])
    v2 = rc_states(t, i, p["R2"], p["C2"])
    x = rc_states(t, i, 1.0, p["tau_lag_s"])              # R = 1 gives x[k+1] = x[k] * a3 + (1 - a3) * I[k]
    soc_s = soc - p["K_lag_h"] * x / p["capacity_ah"]
    ocv = np.interp(100.0 * soc, p["ocv_soc_pct"], p["ocv_v"])
    r0 = np.interp(100.0 * soc, p["r0_soc_pct"], p["r0_ohm"])
    v = np.interp(100.0 * soc_s, p["ocv_soc_pct"], p["ocv_v"]) - i * r0 - v1 - v2
    out = {"soc_pct": 100.0 * soc, "voltage_v": v}
    if thermal:
        if p["R_th"] is None or p["C_th"] is None:
            raise ValueError("this parameter file has no thermal constants")
        heat = i * (ocv - v)
        temp = [p["T_amb"] if t0_k is None else t0_k] * len(t)
        for k in range(len(t) - 1):
            temp[k + 1] = temp[k] + (t[k + 1] - t[k]) * (heat[k] - (temp[k] - p["T_amb"]) / p["R_th"]) / p["C_th"]
        out["temperature_k"] = np.asarray(temp)
    return out


def error_summary(v_model, v_ref, soc_ref_pct, t_model=None, t_ref=None) -> dict:
    """Voltage error (model minus reference) in mV: RMS and maximum absolute value over the reference SOC range
    10 % to 100 % ("10_100"), over the full trace ("full") and over the bands 10-30, 30-60 and 60-100 % (None when a
    band has no points). With temperatures: RMS and maximum in K over the full trace."""
    e = (np.asarray(v_model) - np.asarray(v_ref)) * 1000.0
    soc = np.asarray(soc_ref_pct)
    band = (soc >= 10.0) & (soc <= 100.0)
    out = {"points_10_100": int(band.sum()), "points_full": int(len(e))}
    bands = {"10_100": band, "full": np.ones(len(e), dtype=bool), "10_30": (soc >= 10) & (soc < 30),
             "30_60": (soc >= 30) & (soc < 60), "60_100": (soc >= 60) & (soc <= 100)}
    for name, m in bands.items():
        x = e[m]
        out[f"rms_mv_{name}"] = float(np.sqrt(np.mean(x ** 2))) if len(x) else None
        out[f"max_mv_{name}"] = float(np.max(np.abs(x))) if len(x) else None
    if t_model is not None:
        d = np.asarray(t_model) - np.asarray(t_ref)
        out["temp_rms_k"] = float(np.sqrt(np.mean(d ** 2)))
        out["temp_max_k"] = float(np.max(np.abs(d)))
    return out


def dc_resistance(p: dict, soc_pct: float = 50.0, seconds: float = 10.0) -> float:
    """Datasheet-style DC resistance in ohm: R0 + the RC voltages and the lag voltage reached after `seconds` of constant
    current from rest, per ampere. The change of the true OCV during those seconds (the SOC really drawn) is not counted.
    The lag term is the OCV slope at soc_pct (central difference over +-0.5 %, from the table) times K_lag_h / Q * (1 - exp(-s / tau_lag_s))."""
    r0 = float(np.interp(soc_pct, p["r0_soc_pct"], p["r0_ohm"]))
    rc = sum(p[r] * (1.0 - math.exp(-seconds / (p[r] * p[c]))) for r, c in (("R1", "C1"), ("R2", "C2")))
    slope = float((np.interp(soc_pct + 0.5, p["ocv_soc_pct"], p["ocv_v"]) - np.interp(soc_pct - 0.5, p["ocv_soc_pct"], p["ocv_v"])) / 0.01)
    return r0 + rc + slope * p["K_lag_h"] / p["capacity_ah"] * (1.0 - math.exp(-seconds / p["tau_lag_s"]))


if __name__ == "__main__":
    # self-check: constant 1 A from rest on a flat 3.7 V OCV, R0 = 10 mOhm everywhere, large capacity (soc almost constant)
    ref = {"capacity_ah": 1e6, "R1": 0.02, "C1": 1000.0, "R2": 0.05, "C2": 10000.0, "K_lag_h": 0.0, "tau_lag_s": 100.0, "R_th": 5.0, "C_th": 100.0, "T_amb": 298.15,
           "ocv_soc_pct": np.array([0.0, 100.0]), "ocv_v": np.array([3.7, 3.7]),
           "r0_soc_pct": np.array(R0_NODES_PCT, dtype=float), "r0_ohm": np.full(11, 0.01)}
    tt = np.arange(0.0, 601.0, 1.0)
    out = simulate(ref, tt, np.ones_like(tt), thermal=True)
    exact = 3.7 - 0.01 - 0.02 * (1 - math.exp(-600 / 20.0)) - 0.05 * (1 - math.exp(-600 / 500.0))
    assert abs(out["voltage_v"][600] - exact) < 1e-9, (out["voltage_v"][600], exact)   # constant current: zero-order hold is exact
    assert abs(dc_resistance(ref) - (0.01 + 0.02 * (1 - math.exp(-0.5)) + 0.05 * (1 - math.exp(-0.02)))) < 1e-12
    steady = 1.0 ** 2 * (0.01 + 0.02 + 0.05) * 5.0                  # steady-state rise = I^2 * (R0+R1+R2) * R_th, reached after many tau_th
    long_t = np.arange(0.0, 20001.0, 1.0)
    assert abs(simulate(ref, long_t, np.ones_like(long_t), thermal=True)["temperature_k"][-1] - 298.15 - steady) < 5e-3
    # lag + RC check: 10 s step at 50 % SOC on a linear OCV (1 V per unit SOC); the drawn charge changes the OCV by slope * dsoc, remove it
    lag = dict(ref, capacity_ah=10.0, K_lag_h=0.5, tau_lag_s=100.0, ocv_soc_pct=np.array([0.0, 100.0]), ocv_v=np.array([3.0, 4.0]))
    t10 = np.arange(0.0, 11.0, 1.0)
    o = simulate(lag, t10, np.ones_like(t10), soc0_pct=50.0)
    r_num = (3.5 - o["voltage_v"][10] - 1.0 * (0.5 - o["soc_pct"][10] / 100.0)) / 1.0
    assert abs(r_num - dc_resistance(lag, 50.0, 10.0)) < 1e-9, (r_num, dc_resistance(lag, 50.0, 10.0))
    print("ecm self-check passed")
