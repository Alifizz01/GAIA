"""Golden reference for the C++ model layer (model/): runs the Python package and writes model.json.

    python tests/golden/dump_model.py      (from the repo root, with the Python of archive/README.md: PyBaMM 26.9.0.0)

tests/cpp/test_model.cpp reads model.json, replays every scenario through the C++ classes and compares
every number with relative tolerance 1e-6 (absolute 1e-9 near zero), strings and booleans exactly.

A scenario is {"module", "name", "setup", "ops": [{"op": ..., <arguments>, "out": <result>}]}.
An op that raises in Python carries "error": <exception class name> instead of "out".

Noise: the simulated hardware owns numpy.random.default_rng(seed) and C++ cannot reproduce NumPy's
sequence. Every scenario here therefore runs with sensor_noise False and no cell_variation, where the
Python draws only zeros and is deterministic. Per-cell differences are set through set_cell_state.

The OCV tables in the top-level data/ folder are newer than the copies in gaia/data/. The package is
pointed at the top-level folder before anything is loaded (gaia.ocv.DATA), so Python and C++ read the same numbers.
"""
import dataclasses
import json
import math
import os
import sys
from enum import Enum

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, os.path.join(REPO, "archive", "python"))

import numpy as np  # noqa: E402

import gaia.ocv as gaia_ocv  # noqa: E402

gaia_ocv.DATA = os.path.join(REPO, "data")   # must come before the first ocv_curve() call (it is lru_cached)

from gaia.ocv import CHEMISTRIES, OCVCurve, ocv_curve  # noqa: E402
from gaia.battery_pack import BatteryPack  # noqa: E402
from gaia.soc_estimation import (AdaptiveExtendedKalmanFilterSOC, CoulombCountingSOC, KalmanFilterSOC,  # noqa: E402
                                 SOCEstimationMethod, SOCEstimator)
from gaia.protection_system import ProtectionSystem  # noqa: E402
from gaia.battery_balancing import ActiveBalancing, BalancingMethod, BatteryBalancer, PassiveBalancing  # noqa: E402
from gaia.fault_injection import Fault, FaultInjector, FaultType  # noqa: E402
from gaia.charging_discharging_simulation import (ChargeDischargeSimulator, ChargingController,  # noqa: E402
                                                  ChargingMode, ChargingProfile, DischargingController,
                                                  DischargingMode, DischargingProfile)
from gaia.hardware_interface import HardwareInterface, SimulationHardwareInterface  # noqa: E402
from gaia.bms_controller import BMSController  # noqa: E402

assert os.path.abspath(gaia_ocv.DATA) == os.path.join(REPO, "data")


def J(x):
    """Plain JSON form of a result: enums by value, dataclasses and dicts by key, numpy scalars as numbers."""
    if isinstance(x, Enum):
        return x.value
    if dataclasses.is_dataclass(x) and not isinstance(x, type):
        return {f.name: J(getattr(x, f.name)) for f in dataclasses.fields(x)}
    if isinstance(x, np.bool_):
        return bool(x)
    if isinstance(x, np.integer):
        return int(x)
    if isinstance(x, np.floating):
        return float(x)
    if isinstance(x, np.ndarray):
        return [J(v) for v in x.tolist()]
    if isinstance(x, dict):
        return {(k.value if isinstance(k, Enum) else str(k)): J(v) for k, v in x.items()}
    if isinstance(x, (list, tuple)):
        return [J(v) for v in x]
    if isinstance(x, (set, frozenset)):
        return sorted(J(v) for v in x)
    return x


def replay(setup_fn, run_fn, setup, ops):
    """Run the ops on the Python reference and return the scenario body."""
    body = {"setup": setup}
    try:
        ctx = setup_fn(setup)
    except Exception as e:  # noqa: BLE001 - the exception class is the recorded result
        body["error"] = type(e).__name__
        body["ops"] = []
        return body
    out_ops = []
    for op in ops:
        entry = dict(op)
        try:
            entry["out"] = J(run_fn(ctx, op))
        except Exception as e:  # noqa: BLE001
            entry["error"] = type(e).__name__
        out_ops.append(entry)
    body["ops"] = out_ops
    return body


SCENARIOS = []


def add(module, name, setup_fn, run_fn, setup, ops):
    body = replay(setup_fn, run_fn, setup, ops)
    SCENARIOS.append({"module": module, "name": name, **body})


def lin(a, b, n):
    return [float(v) for v in np.linspace(a, b, n)]


# ====================================================================== ocv
def ocv_setup(s):
    if "chemistry" in s:
        return ocv_curve(s["chemistry"])
    syn = s["synthetic"]
    return OCVCurve(np.array(syn["soc"], dtype=float), np.array(syn["ocv"], dtype=float), syn.get("chemistry", ""))


def ocv_run(c, op):
    n = op["op"]
    if n == "ocv":
        return c.ocv(op["x"])
    if n == "soc_from_ocv":
        return c.soc_from_ocv(op["x"])
    if n == "slope":
        return c.slope(op["x"]) if "h" not in op else c.slope(op["x"], op["h"])
    if n == "v_min":
        return c.v_min
    if n == "v_max":
        return c.v_max
    if n == "table":
        return {"soc": c.soc, "v": c.v, "chemistry": c.chemistry}
    raise KeyError(n)


def gen_ocv():
    xs = [-10, -0.001, 0, 0.25, 0.5, 1, 10, 33.3, 49.999, 50, 75.5, 99.5, 99.9999, 100, 100.001, 150]
    for chem in CHEMISTRIES:
        c = ocv_curve(chem)
        table_soc = [float(v) for v in c.soc[::13]]
        ops = [{"op": "ocv", "x": x} for x in xs + table_soc]
        add("ocv", f"ocv_{chem.lower()}", ocv_setup, ocv_run, {"chemistry": chem}, ops)
        vs = [2.0, c.v_min - 0.1, c.v_min, c.v_min + 1e-9, 3.0, 3.3, 3.6, 3.9, c.v_max - 1e-9, c.v_max, c.v_max + 0.2, 5.0]
        vs += [float(v) for v in c.v[::17]]
        add("ocv", f"soc_from_ocv_{chem.lower()}", ocv_setup, ocv_run, {"chemistry": chem},
            [{"op": "soc_from_ocv", "x": v} for v in vs])
        ops = [{"op": "slope", "x": x} for x in [-3, 0, 0.2, 0.5, 5, 25, 50, 70, 95, 99.7, 100, 120]]
        ops += [{"op": "slope", "x": x, "h": h} for x in [0, 10, 50, 100] for h in [0.1, 0.25, 1.0, 5.0]]
        add("ocv", f"slope_{chem.lower()}", ocv_setup, ocv_run, {"chemistry": chem}, ops)
        add("ocv", f"table_{chem.lower()}", ocv_setup, ocv_run, {"chemistry": chem},
            [{"op": "table"}, {"op": "v_min"}, {"op": "v_max"}])
    syn = {"soc": [50, 0, 100, 25, 75], "ocv": [3.7, 3.0, 4.2, 3.5, 3.4], "chemistry": "synthetic"}
    add("ocv", "synthetic_unsorted_nonmonotonic", ocv_setup, ocv_run, {"synthetic": syn},
        [{"op": "table"}, {"op": "v_min"}, {"op": "v_max"}]
        + [{"op": "ocv", "x": x} for x in [0, 10, 25, 40, 50, 60, 75, 90, 100]]
        + [{"op": "soc_from_ocv", "x": v} for v in [2.9, 3.0, 3.2, 3.5, 3.6, 3.7, 4.0, 4.3]]
        + [{"op": "slope", "x": x} for x in [0, 30, 70, 100]])
    syn2 = {"soc": [0, 100], "ocv": [3.0, 4.0]}
    add("ocv", "synthetic_two_points", ocv_setup, ocv_run, {"synthetic": syn2},
        [{"op": "table"}] + [{"op": "ocv", "x": x} for x in [-1, 0, 33.3, 100, 101]]
        + [{"op": "soc_from_ocv", "x": v} for v in [2.9, 3.0, 3.5, 4.0, 4.1]] + [{"op": "slope", "x": 50}])
    add("ocv", "lowercase_chemistry_name", ocv_setup, ocv_run, {"chemistry": "nmc"},
        [{"op": "table"}, {"op": "ocv", "x": 42.5}])
    add("ocv", "unknown_chemistry", ocv_setup, ocv_run, {"chemistry": "XYZ"}, [])


# ====================================================================== battery_pack
def pack_setup(s):
    kw = {"cells_in_series": s["series"], "cells_in_parallel": s["parallel"]}
    if "initial_temperature" in s:
        kw["initial_temperature"] = s["initial_temperature"]
    return BatteryPack(**kw)


def pack_run(p, op):
    n = op["op"]
    if n == "update":
        kw = {k: op[k] for k in ("voltage", "soc", "temperature", "current", "soh") if k in op}
        return p.update_cell_state(op["s"], op["p"], **kw)
    if n == "voltage":
        return p.get_pack_voltage()
    if n == "current":
        return p.get_pack_current()
    if n == "soc":
        return p.get_pack_soc()
    if n == "soh":
        return p.get_pack_soh()
    if n == "imbalance":
        return p.get_cell_imbalance()
    if n == "faulty":
        return p.detect_faulty_cells(**{k: op[k] for k in ("voltage_threshold", "temp_threshold") if k in op})
    if n == "stats":
        return p.get_pack_statistics()
    if n == "cells":
        return p.cells
    if n == "attrs":
        return {"cells_in_series": p.cells_in_series, "cells_in_parallel": p.cells_in_parallel,
                "total_cells": p.total_cells, "nominal_voltage_per_cell": p.nominal_voltage_per_cell,
                "nominal_capacity_per_cell": p.nominal_capacity_per_cell, "pack_voltage": p.pack_voltage,
                "pack_capacity": p.pack_capacity, "balancing_enabled": p.balancing_enabled,
                "balancing_threshold": p.balancing_threshold}
    raise KeyError(n)


def fill_ops(series, parallel, base_v=3.7, seed=0):
    rng = np.random.default_rng(seed)
    ops = []
    for s in range(series):
        for q in range(parallel):
            ops.append({"op": "update", "s": s, "p": q, "voltage": base_v + 0.01 * s - 0.02 * q + float(rng.normal(0, 0.003)),
                        "soc": 50 + 3.0 * s + 1.5 * q, "temperature": 298.15 + 0.5 * s + 0.2 * q,
                        "current": 10.0 - 0.1 * s})
    return ops


def all_reads():
    return [{"op": k} for k in ("voltage", "current", "soc", "soh", "imbalance", "faulty", "stats")]


def gen_pack():
    add("battery_pack", "defaults_1s1p", pack_setup, pack_run, {"series": 1, "parallel": 1},
        [{"op": "attrs"}, {"op": "cells"}] + all_reads())
    add("battery_pack", "defaults_12s1p", pack_setup, pack_run, {"series": 12, "parallel": 1},
        [{"op": "attrs"}, {"op": "cells"}] + all_reads())
    add("battery_pack", "initial_temperature", pack_setup, pack_run,
        {"series": 3, "parallel": 2, "initial_temperature": 280.0}, [{"op": "cells"}, {"op": "faulty"}])
    add("battery_pack", "parallel_4s3p_averages", pack_setup, pack_run, {"series": 4, "parallel": 3},
        fill_ops(4, 3) + [{"op": "cells"}] + all_reads())
    add("battery_pack", "update_out_of_range_is_ignored", pack_setup, pack_run, {"series": 4, "parallel": 3},
        [{"op": "update", "s": -1, "p": 0, "voltage": 9.0, "soc": 1.0, "temperature": 1.0, "current": 1.0},
         {"op": "update", "s": 4, "p": 0, "voltage": 9.0, "soc": 1.0, "temperature": 1.0, "current": 1.0},
         {"op": "update", "s": 0, "p": 3, "voltage": 9.0, "soc": 1.0, "temperature": 1.0, "current": 1.0},
         {"op": "update", "s": 0, "p": -1, "voltage": 9.0, "soc": 1.0, "temperature": 1.0, "current": 1.0},
         {"op": "cells"}, {"op": "stats"}])
    add("battery_pack", "update_with_soh", pack_setup, pack_run, {"series": 3, "parallel": 1},
        [{"op": "update", "s": 0, "p": 0, "voltage": 3.6, "soc": 40.0, "temperature": 300.0, "current": 5.0, "soh": 92.5},
         {"op": "update", "s": 1, "p": 0, "voltage": 3.7, "soc": 50.0, "temperature": 301.0, "current": 5.0, "soh": 81.0},
         {"op": "update", "s": 2, "p": 0, "voltage": 3.8, "soc": 60.0, "temperature": 302.0, "current": 5.0},
         {"op": "soh"}, {"op": "cells"}])
    add("battery_pack", "imbalance_varied", pack_setup, pack_run, {"series": 6, "parallel": 1},
        [{"op": "update", "s": i, "p": 0, "voltage": v, "soc": s_, "temperature": t, "current": 1.0}
         for i, (v, s_, t) in enumerate([(3.60, 55.0, 295.0), (3.72, 61.5, 301.2), (3.65, 48.0, 310.0),
                                         (3.90, 70.0, 299.0), (3.10, 20.0, 288.0), (3.70, 52.5, 297.5)])]
        + [{"op": "imbalance"}, {"op": "stats"}])
    add("battery_pack", "imbalance_single_cell", pack_setup, pack_run, {"series": 1, "parallel": 1},
        [{"op": "update", "s": 0, "p": 0, "voltage": 3.33, "soc": 12.5, "temperature": 305.5, "current": -2.0},
         {"op": "imbalance"}, {"op": "stats"}])
    add("battery_pack", "faulty_voltage_outlier", pack_setup, pack_run, {"series": 5, "parallel": 1},
        [{"op": "update", "s": i, "p": 0, "voltage": v, "soc": 50.0, "temperature": 298.15, "current": 0.0}
         for i, v in enumerate([3.7, 3.7, 4.6, 3.7, 3.1])] + [{"op": "faulty"}, {"op": "faulty", "voltage_threshold": 0.2},
                                                               {"op": "faulty", "voltage_threshold": 2.0}, {"op": "stats"}])
    temps = [333.15, 333.1500001, 333.16, 333.14, 298.15, 340.0]
    add("battery_pack", "faulty_temperature_boundary", pack_setup, pack_run, {"series": 6, "parallel": 1},
        [{"op": "update", "s": i, "p": 0, "voltage": 3.7, "soc": 50.0, "temperature": t, "current": 0.0}
         for i, t in enumerate(temps)]
        + [{"op": "faulty"}, {"op": "faulty", "temp_threshold": 30.0}, {"op": "faulty", "temp_threshold": 67.0},
           {"op": "faulty", "voltage_threshold": 0.0, "temp_threshold": 100.0}])
    add("battery_pack", "faulty_voltage_and_temperature_counted_once", pack_setup, pack_run, {"series": 3, "parallel": 1},
        [{"op": "update", "s": 1, "p": 0, "voltage": 4.9, "soc": 50.0, "temperature": 350.0, "current": 0.0},
         {"op": "update", "s": 0, "p": 0, "voltage": 3.7, "soc": 50.0, "temperature": 350.0, "current": 0.0},
         {"op": "faulty"}, {"op": "stats"}])
    add("battery_pack", "empty_pack", pack_setup, pack_run, {"series": 0, "parallel": 1},
        [{"op": "attrs"}] + all_reads())
    add("battery_pack", "pack_current_uses_first_cell", pack_setup, pack_run, {"series": 3, "parallel": 4},
        [{"op": "update", "s": 0, "p": 0, "voltage": 3.7, "soc": 50.0, "temperature": 298.15, "current": 7.5},
         {"op": "update", "s": 1, "p": 0, "voltage": 3.7, "soc": 50.0, "temperature": 298.15, "current": 99.0},
         {"op": "current"}, {"op": "stats"}])


# ====================================================================== soc_estimation
def soc_setup(s):
    t = s["type"]
    a = s.get("args", {})
    if t == "cc":
        return CoulombCountingSOC(**a)
    if t == "kf":
        return KalmanFilterSOC(**a)
    if t == "aekf":
        return AdaptiveExtendedKalmanFilterSOC(**a)
    if t == "estimator":
        kw = {k: s[k] for k in ("nominal_capacity", "initial_soc") if k in s}
        return SOCEstimator(method=SOCEstimationMethod[s["method"]], **kw, **s.get("model", {}))
    if t == "estimator_default":
        return SOCEstimator()
    raise KeyError(t)


def kf_of(c):
    return c.estimator if isinstance(c, SOCEstimator) else c


def soc_state(c):
    e = kf_of(c)
    if isinstance(e, CoulombCountingSOC):
        return {"nominal_capacity": e.nominal_capacity, "current_soc": e.current_soc,
                "coulombic_efficiency": e.coulombic_efficiency, "total_charge": e.total_charge}
    d = {"nominal_capacity": e.nominal_capacity, "r0": e.r0, "r1": e.r1, "tau": e.tau, "x": e.x, "P": e.P, "Q": e.Q,
         "R": e.R, "last_innovation": e.last_innovation, "state": e.state}
    if isinstance(e, AdaptiveExtendedKalmanFilterSOC):
        d.update({"adaptive_factor": e.adaptive_factor, "window_size": e.window_size, "innovation_window": e.innovation_window})
    return d


def soc_run(c, op):
    n = op["op"]
    if n == "update":
        kw = {k: op[k] for k in ("voltage", "dt") if k in op}
        if isinstance(c, CoulombCountingSOC):
            return c.update(op["current"], **{k: v for k, v in kw.items() if k == "dt"})
        if isinstance(c, SOCEstimator):
            return c.update(op["current"], **kw)
        return c.update(op["current"], op["voltage"], op["dt"])
    if n == "get_soc":
        return c.get_soc()
    if n == "reset":
        return c.reset(op["initial_soc"]) if "initial_soc" in op else c.reset()
    if n == "state":
        return soc_state(c)
    if n == "set_x0":
        kf_of(c).x[0] = op["value"]
        return None
    if n == "ocv_from_soc":
        return c.ocv_from_soc(op["x"])
    if n == "sequence":
        socs, innov, rr = [], [], []
        e = kf_of(c)
        for i_, v_ in zip(op["currents"], op["voltages"]):
            socs.append(c.update(i_, v_, op["dt"]) if not isinstance(c, CoulombCountingSOC) else c.update(i_, op["dt"]))
            if not isinstance(e, CoulombCountingSOC):
                innov.append(e.last_innovation)
                rr.append(e.R)
        out = {"soc": socs}
        if innov:
            out["innovation"] = innov
            out["R"] = rr
        return out
    raise KeyError(n)


def synth(n, chem, soc0, seed, cap=50.0, v_noise=0.005, bias=0.01):
    """Current and voltage a cell would show: a pulsed 0..2C load on an OCV + R0 + RC cell, noisy sensors."""
    rng = np.random.default_rng(seed)
    curve = ocv_curve(chem)
    r0, r1, tau = 0.06 / cap * 1.1, 0.03 / cap * 1.3, 30.0
    soc, vrc = soc0, 0.0
    cur, volt = [], []
    for k in range(n):
        ph = (k // 100) % 6
        base = [0.3, 1.0, 2.0, 0.0, -0.5, 0.6][ph] * cap
        i_true = base * (1.0 + 0.1 * math.sin(k / 17.0))
        soc = float(np.clip(soc - i_true / 3600.0 / cap * 100.0, 0.0, 100.0))
        d = math.exp(-1.0 / tau)
        vrc = i_true * r1 + (vrc - i_true * r1) * d
        v = float(curve.ocv(soc)) - i_true * r0 - vrc + float(rng.normal(0, v_noise))
        cur.append(i_true + bias * cap * 0.1 + float(rng.normal(0, 0.02 * cap * 0.1)))
        volt.append(v)
    return cur, volt


def gen_soc():
    cur, volt = synth(60, "NMC", 80.0, 1)
    seq = lambda n_, c_, v_, dt=1.0: {"op": "sequence", "currents": c_[:n_], "voltages": v_[:n_], "dt": dt}  # noqa: E731
    add("soc_estimation", "coulomb_default_ctor", soc_setup, soc_run, {"type": "cc", "args": {}},
        [{"op": "get_soc"}, {"op": "state"}]
        + [{"op": "update", "current": c, "dt": 1.0} for c in [50, 50, 0, -30, -30, 0.0, 120, 7.5]]
        + [{"op": "update", "current": -1e4, "dt": 3600.0}, {"op": "state"}, {"op": "update", "current": 1e4, "dt": 3600.0},
           {"op": "state"}, {"op": "reset"}, {"op": "state"}, {"op": "reset", "initial_soc": 40.0}, {"op": "get_soc"}])
    add("soc_estimation", "coulomb_args_small_cell", soc_setup, soc_run,
        {"type": "cc", "args": {"nominal_capacity": 5.0, "initial_soc": 30.0, "coulombic_efficiency": 0.9}},
        [{"op": "update", "current": c, "dt": d} for c, d in [(5, 60), (-5, 60), (2.5, 600), (-2.5, 900), (0, 10)]]
        + [{"op": "state"}, {"op": "update", "current": 50.0, "dt": 3600.0}, {"op": "state"},
           {"op": "update", "current": -50.0, "dt": 3600.0}, {"op": "state"}])
    add("soc_estimation", "kalman_linear_default_ctor", soc_setup, soc_run, {"type": "kf", "args": {}},
        [{"op": "state"}, {"op": "ocv_from_soc", "x": 0.5}, seq(60, cur, volt), {"op": "state"}, {"op": "get_soc"}])
    add("soc_estimation", "kalman_nmc_explicit_parameters", soc_setup, soc_run,
        {"type": "kf", "args": {"nominal_capacity": 50.0, "initial_soc": 60.0, "initial_covariance": 0.05,
                                "process_noise": 1e-6, "measurement_noise": 1e-4, "chemistry": "NMC",
                                "r0": 0.002, "r1": 0.001, "tau": 20.0}},
        [{"op": "state"}, {"op": "ocv_from_soc", "x": 0.5}, seq(60, cur, volt), {"op": "state"}])
    add("soc_estimation", "kalman_lfp_default_resistances", soc_setup, soc_run,
        {"type": "kf", "args": {"nominal_capacity": 20.0, "initial_soc": 90.0, "chemistry": "LFP"}},
        [{"op": "state"}, seq(60, cur, volt), {"op": "state"}])
    add("soc_estimation", "kalman_clip_extremes", soc_setup, soc_run,
        {"type": "kf", "args": {"nominal_capacity": 1.0, "initial_soc": 2.0, "chemistry": "NCA"}},
        [{"op": "update", "current": c, "voltage": v, "dt": d} for c, v, d in
         [(5000.0, 2.0, 10.0), (5000.0, 9.0, 10.0), (0.0, 3.7, 1.0), (-5000.0, 4.1, 100.0), (-5000.0, 0.0, 100.0),
          (0.0, 3.5, 1.0), (30.0, 3.5, 0.0), (30.0, 3.5, 1e-9)]] + [{"op": "state"}])
    add("soc_estimation", "aekf_default_nmc", soc_setup, soc_run, {"type": "aekf", "args": {"chemistry": "NMC"}},
        [{"op": "state"}, seq(60, cur, volt), {"op": "state"}])
    add("soc_estimation", "aekf_small_window_clips_noise", soc_setup, soc_run,
        {"type": "aekf", "args": {"nominal_capacity": 50.0, "initial_soc": 30.0, "initial_covariance": 0.01,
                                  "adaptive_factor": 0.5, "window_size": 5, "chemistry": "NMC"}},
        [{"op": "update", "current": 20.0, "voltage": 5.0, "dt": 1.0} for _ in range(8)]       # huge innovations: R to 1e-2
        + [{"op": "state"}]
        + [{"op": "update", "current": 0.0, "voltage": float(ocv_curve("NMC").ocv(30.0)), "dt": 1.0} for _ in range(40)]
        + [{"op": "state"}])
    add("soc_estimation", "aekf_linear_ocv_window_overflow", soc_setup, soc_run,
        {"type": "aekf", "args": {"window_size": 8, "adaptive_factor": 0.9}},
        [seq(60, cur, volt), {"op": "state"}])
    add("soc_estimation", "kalman_state_override_like_the_python_test", soc_setup, soc_run,
        {"type": "estimator", "method": "AEKF", "nominal_capacity": 50.0, "initial_soc": 100.0, "model": {"chemistry": "NMC"}},
        [{"op": "set_x0", "value": 0.8}, {"op": "get_soc"}, seq(60, cur, volt), {"op": "state"}])
    add("soc_estimation", "estimator_defaults", soc_setup, soc_run, {"type": "estimator_default"},
        [{"op": "get_soc"}, {"op": "update", "current": 10.0, "voltage": 4.0}, {"op": "update", "current": 10.0, "voltage": 4.0, "dt": 5.0},
         {"op": "update", "current": 10.0}, {"op": "state"}])
    add("soc_estimation", "estimator_coulomb_reset", soc_setup, soc_run,
        {"type": "estimator", "method": "COULOMB_COUNTING", "nominal_capacity": 40.0, "initial_soc": 70.0},
        [{"op": "update", "current": 40.0, "dt": 900.0}, {"op": "update", "current": 40.0, "voltage": 3.3, "dt": 900.0},
         {"op": "get_soc"}, {"op": "reset", "initial_soc": 50.0}, {"op": "get_soc"}, {"op": "reset"}, {"op": "state"}])
    for method in ("KALMAN_FILTER", "AEKF"):
        add("soc_estimation", f"estimator_{method.lower()}_reset_rebuilds", soc_setup, soc_run,
            {"type": "estimator", "method": method, "nominal_capacity": 30.0, "initial_soc": 90.0,
             "model": {"chemistry": "LFP", "r0": 0.003, "r1": 0.002, "tau": 12.0}},
            [seq(40, cur, volt), {"op": "state"}, {"op": "reset", "initial_soc": 55.0}, {"op": "state"},
             {"op": "get_soc"}, seq(40, cur, volt), {"op": "reset"}, {"op": "state"}])
    add("soc_estimation", "estimator_voltage_required", soc_setup, soc_run,
        {"type": "estimator", "method": "AEKF", "nominal_capacity": 50.0, "initial_soc": 100.0, "model": {"chemistry": "NMC"}},
        [{"op": "update", "current": 5.0}, {"op": "update", "current": 5.0, "voltage": 3.9}, {"op": "state"}])
    add("soc_estimation", "estimator_kalman_model_covariances", soc_setup, soc_run,
        {"type": "estimator", "method": "KALMAN_FILTER", "nominal_capacity": 50.0, "initial_soc": 40.0,
         "model": {"chemistry": "NMC", "initial_covariance": 0.2, "process_noise": 1e-5, "measurement_noise": 1e-3}},
        [seq(60, cur, volt), {"op": "state"}])
    # long sequences, wrong initial SOC, every method on every chemistry
    n = 2000
    for ci, chem in enumerate(CHEMISTRIES):
        cur_l, volt_l = synth(n, chem, 80.0, 40 + ci)
        for method in ("COULOMB_COUNTING", "KALMAN_FILTER", "AEKF"):
            wrong = 60.0 if method != "KALMAN_FILTER" else 95.0
            add("soc_estimation", f"long_{n}_{method.lower()}_{chem.lower()}", soc_setup, soc_run,
                {"type": "estimator", "method": method, "nominal_capacity": 50.0, "initial_soc": wrong,
                 "model": {} if method == "COULOMB_COUNTING" else {"chemistry": chem}},
                [seq(n, cur_l, volt_l), {"op": "state"}, {"op": "get_soc"}])


# ====================================================================== protection_system
def build_pack(spec):
    groups = spec["cells"]
    p = BatteryPack(len(groups), len(groups[0]) if groups else 1)
    for s, g in enumerate(groups):
        for q, c in enumerate(g):
            p.update_cell_state(s, q, c["voltage"], c["soc"], c["temperature"], c["current"])
    return p


def prot_setup(s):
    return ProtectionSystem(s["config"])


def prot_run(ps, op):
    n = op["op"]
    if n == "check":
        pack = build_pack(op["pack"]) if op.get("pack") else None
        kw = {"dt": op["dt"]} if "dt" in op else {}
        return ps.check_protections(op["cell_voltages"], op["pack_current"], op["temperatures"], pack, **kw)
    if n == "state":
        return {"active_faults": ps.get_active_faults(), "short_circuit_detected": ps.short_circuit_detected,
                "last_current": ps.last_current, "fault_history": ps.fault_history}
    if n == "clear":
        return ps.clear_faults()
    if n == "priority":
        from gaia.protection_system import ProtectionLevel
        return ps._get_level_priority(ProtectionLevel(op["level"]))
    if n == "thresholds":
        return {k: getattr(ps, k) for k in ("overvoltage_threshold", "undervoltage_threshold", "overvoltage_warning",
                                            "undervoltage_warning", "overcurrent_charge_threshold",
                                            "overcurrent_discharge_threshold", "short_circuit_threshold",
                                            "short_circuit_time", "short_circuit_rise_rate", "overtemperature_threshold",
                                            "undertemperature_threshold", "overtemperature_warning",
                                            "undertemperature_warning", "imbalance_threshold")}
    raise KeyError(n)


def chk(v, i=0.0, t=None, pack=None, dt=None):
    t = [298.15] * max(len(v), 1) if t is None else t
    d = {"op": "check", "cell_voltages": v, "pack_current": i, "temperatures": t}
    if pack is not None:
        d["pack"] = pack
    if dt is not None:
        d["dt"] = dt
    return d


def cell_(v=3.7, soc=50.0, t=298.15, i=0.0):
    return {"voltage": v, "soc": soc, "temperature": t, "current": i}


def gen_protection():
    K = 273.15
    add("protection_system", "nominal_all_ok", prot_setup, prot_run, {"config": {}},
        [{"op": "thresholds"}, chk([3.7] * 8, 20.0), chk([3.7] * 8, 0.0), {"op": "state"}])
    add("protection_system", "overvoltage_boundaries", prot_setup, prot_run, {"config": {}},
        [chk([4.25] * 3), chk([4.2500001, 3.7]), chk([4.15, 3.7]), chk([4.1500001, 3.7]), chk([4.2, 4.3, 3.7]),
         chk([4.3, 2.0]), {"op": "state"}])
    add("protection_system", "undervoltage_boundaries", prot_setup, prot_run, {"config": {}},
        [chk([2.5, 3.7]), chk([2.4999999, 3.7]), chk([3.0, 3.7]), chk([2.9999999, 3.7]), chk([2.8, 2.2, 3.7]),
         chk([]), chk([2.0, 4.4, 2.1]), chk([4.4, 2.0])])
    add("protection_system", "overcurrent_boundaries", prot_setup, prot_run, {"config": {}},
        [chk([3.7], 100.0, dt=1.0), chk([3.7], 100.0001, dt=1.0), chk([3.7], 0.0, dt=1.0), chk([3.7], -50.0, dt=1.0),
         chk([3.7], -50.0001, dt=1.0), chk([3.7], 0.0, dt=1.0), chk([3.7], 499.0, dt=10.0), chk([3.7], -499.0, dt=10.0),
         {"op": "state"}])
    add("protection_system", "short_circuit_threshold_both_signs", prot_setup, prot_run, {"config": {}},
        [chk([3.7], 500.0, dt=1.0), chk([3.7], 500.0001, dt=1.0), {"op": "state"}, chk([3.7], 0.0, dt=1.0),
         chk([3.7], -500.0001, dt=1.0), {"op": "state"}, {"op": "clear"}, {"op": "state"}])
    add("protection_system", "rise_rate_uses_the_real_time_step", prot_setup, prot_run, {"config": {}},
        [chk([3.7], 0.0, dt=0.01), chk([3.7], 95.0, dt=0.01),    # 9500 A/s and below the overcurrent limit: not a short
         chk([3.7], 101.0, dt=0.0001), chk([3.7], 0.0, dt=0.0001), chk([3.7], 101.0, dt=1.0),
         chk([3.7], 0.0, dt=0.0), chk([3.7], 150.0, dt=0.0), chk([3.7], 150.0), chk([3.7], 0.0, dt=-5.0),
         chk([3.7], 101.0, dt=1e-6), {"op": "state"}])
    add("protection_system", "temperature_boundaries", prot_setup, prot_run, {"config": {}},
        [chk([3.7] * 4, t=[K + 60, 298.15, 298.15, 298.15]), chk([3.7] * 4, t=[K + 60.001, 298.15, 298.15, 298.15]),
         chk([3.7] * 4, t=[K + 45, 298.15, 298.15, 298.15]), chk([3.7] * 4, t=[K + 45.001, 298.15, 298.15, 298.15]),
         chk([3.7] * 4, t=[K - 20, 298.15, 298.15, 298.15]), chk([3.7] * 4, t=[K - 20.001, 298.15, 298.15, 298.15]),
         chk([3.7] * 4, t=[K + 0.0, 298.15, 298.15, 298.15]), chk([3.7] * 4, t=[K - 0.001, 298.15, 298.15, 298.15]),
         chk([3.7] * 4, t=[K + 70, K - 30, K + 50, K - 5]), chk([3.7] * 2, t=[K - 30, K + 50]), chk([3.7], t=[])])
    add("protection_system", "levels_combined_across_checks", prot_setup, prot_run, {"config": {}},
        [chk([4.2, 3.7], 60.0, [K + 50, K + 20], dt=1.0),        # warning voltage, pre-alarm temperature: no fault
         chk([2.0, 3.7], 120.0, [K + 25, K + 20], dt=1.0),      # undervoltage ALARM + overcurrent ALARM
         chk([4.4, 2.0], 120.0, [K + 25, K + 20], dt=1.0),      # emergency voltage
         chk([3.7, 3.7], 120.0, [K + 70, K + 20], dt=1.0),      # emergency temperature
         chk([3.7, 3.7], -60.0, [K + 25, K - 25], dt=1.0),      # charge overcurrent + undertemperature
         {"op": "state"}, {"op": "clear"}, {"op": "state"}])
    add("protection_system", "imbalance_voltage_and_soc", prot_setup, prot_run, {"config": {}},
        [chk([3.7, 3.7], pack={"cells": [[cell_(3.7, 50.0)], [cell_(3.9, 50.0)]]}),
         chk([3.7, 3.7], pack={"cells": [[cell_(3.7, 50.0)], [cell_(3.9000001, 50.0)]]}),
         chk([3.7, 3.7], pack={"cells": [[cell_(3.7, 50.0)], [cell_(3.7, 60.5)]]}),
         chk([3.7, 3.7], pack={"cells": [[cell_(3.7, 50.0)], [cell_(3.7, 60.0)]]}),
         chk([3.7, 3.7], pack={"cells": [[cell_(3.7, 50.0)], [cell_(3.2, 90.0)]]}),
         chk([4.4, 3.7], 120.0, [K + 70, K + 20], pack={"cells": [[cell_(4.4, 50.0, K + 70)], [cell_(3.7, 90.0)]]}, dt=1.0)])
    add("protection_system", "custom_thresholds", prot_setup, prot_run,
        {"config": {"overvoltage_threshold": 4.0, "undervoltage_threshold": 3.2, "overvoltage_warning": 3.9,
                    "undervoltage_warning": 3.4, "overcurrent_charge_threshold": -10.0,
                    "overcurrent_discharge_threshold": 20.0, "short_circuit_threshold": 60.0,
                    "short_circuit_rise_rate": 100.0, "overtemperature_threshold": 40.0,
                    "undertemperature_threshold": 5.0, "overtemperature_warning": 30.0,
                    "undertemperature_warning": 10.0, "imbalance_threshold": 0.05}},
        [{"op": "thresholds"}, chk([4.1, 3.3, 3.95, 3.5], 25.0, [K + 41, K + 4, K + 35, K + 8], dt=1.0),
         chk([3.5] * 2, -12.0, [K + 20] * 2, dt=1.0), chk([3.5] * 2, 61.0, [K + 20] * 2, dt=1.0),
         chk([3.5] * 2, 0.0, [K + 20] * 2, dt=1.0), chk([3.5] * 2, 30.0, [K + 20] * 2, dt=0.1),
         chk([3.5, 3.6], pack={"cells": [[cell_(3.5)], [cell_(3.6)]]})])
    add("protection_system", "active_faults_follow_the_last_check_and_copy", prot_setup, prot_run, {"config": {}},
        [chk([4.4, 2.0], dt=1.0), {"op": "state"}, chk([3.7, 3.7], dt=1.0), {"op": "state"}, chk([2.0], 150.0, dt=1.0),
         {"op": "state"}, {"op": "clear"}, {"op": "state"}])
    add("protection_system", "level_priorities", prot_setup, prot_run, {"config": {}},
        [{"op": "priority", "level": lv} for lv in ("ok", "warning", "pre_alarm", "alarm", "emergency")])
    add("protection_system", "empty_inputs", prot_setup, prot_run, {"config": {}},
        [chk([], 0.0, []), chk([], 600.0, [], dt=1.0), chk([], 0.0, [])])


# ====================================================================== battery_balancing
def bal_setup(s):
    k = s["kind"]
    a = s.get("args", {})
    if k == "passive":
        c = PassiveBalancing(**a)
    elif k == "active":
        c = ActiveBalancing(**a)
    else:
        c = BatteryBalancer(method=BalancingMethod[s["method"]], **a)
    return {"b": c, "pack": build_pack(s["pack"]) if "pack" in s else None}


def socs_of(p):
    return [c.soc for g in p.cells for c in g]


def bal_run(ctx, op):
    b, p = ctx["b"], ctx["pack"]
    n = op["op"]
    if n == "calc":
        r = b.calculate_balancing_action(p)
        if isinstance(r, dict):
            return [[list(k), v] for k, v in r.items()]
        return [[list(a), list(t), c] for a, t, c in r]
    if n == "apply":
        r = b.apply_balancing(p, op["dt"])
        return {"result": r, "socs": socs_of(p)}
    if n == "balance":
        return {"result": b.balance(p, op["dt"]), "socs": socs_of(p)}
    if n == "needed":
        return b.is_balancing_needed(p)
    if n == "active_cells":
        return sorted(list(c) for c in b.active_cells)
    if n == "socs":
        return socs_of(p)
    if n == "set_capacity":
        p.nominal_capacity_per_cell = op["value"]
        return None
    if n == "set_soc":
        p.cells[op["s"]][op["p"]].soc = op["value"]
        return None
    if n == "attrs":
        o = b if not isinstance(b, BatteryBalancer) else b.balancer
        d = {k: getattr(o, k) for k in ("balancing_threshold", "balancing_current", "resistor_value", "balancing_efficiency",
                                        "max_balancing_current") if hasattr(o, k)}
        d["method"] = b.method.value if isinstance(b, BatteryBalancer) else None
        d["balancer"] = type(o).__name__ if isinstance(b, BatteryBalancer) else None
        return d
    raise KeyError(n)


def pack_of_socs(socs, v=3.7, parallel=1):
    n = len(socs) // parallel
    groups = []
    for s in range(n):
        groups.append([cell_(v + 0.001 * (s * parallel + q), socs[s * parallel + q]) for q in range(parallel)])
    return {"cells": groups}


def gen_balancing():
    P = lambda socs, **kw: pack_of_socs(socs, **kw)  # noqa: E731
    one_low = [92.0, 92.0, 92.0, 70.0, 92.0, 92.0, 92.0, 92.0]
    add("battery_balancing", "passive_defaults_one_low_cell", bal_setup, bal_run,
        {"kind": "passive", "pack": P(one_low)},
        [{"op": "attrs"}, {"op": "calc"}, {"op": "apply", "dt": 1.0}, {"op": "active_cells"}, {"op": "apply", "dt": 600.0},
         {"op": "apply", "dt": 3600.0}, {"op": "active_cells"}])
    add("battery_balancing", "passive_one_high_cell_threshold_edge", bal_setup, bal_run,
        {"kind": "passive", "pack": P([50.0, 50.0, 52.0, 50.0, 52.0000001, 51.9])},
        [{"op": "calc"}, {"op": "apply", "dt": 10.0}, {"op": "active_cells"}])
    add("battery_balancing", "passive_custom_current_and_capacity", bal_setup, bal_run,
        {"kind": "passive", "args": {"balancing_current": 0.5, "balancing_threshold": 0.01, "resistor_value": 4.0},
         "pack": P([60.0, 63.0, 61.0, 64.5])},
        [{"op": "attrs"}, {"op": "set_capacity", "value": 5.0}, {"op": "calc"}, {"op": "apply", "dt": 120.0},
         {"op": "apply", "dt": 120.0}, {"op": "active_cells"}])
    add("battery_balancing", "passive_soc_clamps_at_zero", bal_setup, bal_run,
        {"kind": "passive", "args": {"balancing_current": 50.0}, "pack": P([0.0, 3.0, 0.1, 50.0])},
        [{"op": "calc"}, {"op": "apply", "dt": 3600.0}, {"op": "socs"}])
    add("battery_balancing", "passive_balanced_pack_does_nothing", bal_setup, bal_run,
        {"kind": "passive", "pack": P([55.0] * 6)},
        [{"op": "calc"}, {"op": "apply", "dt": 100.0}, {"op": "active_cells"}, {"op": "socs"}])
    add("battery_balancing", "passive_converges_over_many_steps", bal_setup, bal_run,
        {"kind": "passive", "args": {"balancing_current": 2.0}, "pack": P([70.0, 74.0, 72.0, 78.0, 71.0, 70.5])},
        [{"op": "apply", "dt": 60.0} for _ in range(40)] + [{"op": "active_cells"}, {"op": "socs"}])
    add("battery_balancing", "passive_parallel_pack_4s2p", bal_setup, bal_run,
        {"kind": "passive", "pack": P([60, 66, 61, 70, 59, 62, 60, 80], parallel=2)},
        [{"op": "calc"}, {"op": "apply", "dt": 30.0}, {"op": "active_cells"}])
    add("battery_balancing", "active_defaults_pairs_high_with_low", bal_setup, bal_run,
        {"kind": "active", "pack": P([90.0, 70.0, 80.0, 60.0, 85.0, 50.0, 75.0, 74.0])},
        [{"op": "attrs"}, {"op": "calc"}, {"op": "apply", "dt": 60.0}, {"op": "calc"}, {"op": "apply", "dt": 3600.0}, {"op": "socs"}])
    add("battery_balancing", "active_current_limit_and_minimum", bal_setup, bal_run,
        {"kind": "active", "args": {"balancing_efficiency": 0.5, "balancing_threshold": 0.001, "max_balancing_current": 0.4},
         "pack": P([50.2, 50.0, 49.8, 50.0])},
        [{"op": "calc"}, {"op": "apply", "dt": 600.0}, {"op": "socs"}])
    add("battery_balancing", "active_clamps_at_zero_and_hundred", bal_setup, bal_run,
        {"kind": "active", "args": {"max_balancing_current": 1000.0}, "pack": P([100.0, 99.9, 0.0, 0.05, 100.0, 0.0])},
        [{"op": "calc"}, {"op": "apply", "dt": 36000.0}, {"op": "socs"}])
    add("battery_balancing", "active_single_cell_has_no_transfers", bal_setup, bal_run,
        {"kind": "active", "pack": P([77.0])}, [{"op": "calc"}, {"op": "apply", "dt": 10.0}, {"op": "socs"}])
    add("battery_balancing", "active_ties_keep_their_order", bal_setup, bal_run,
        {"kind": "active", "pack": P([80.0, 80.0, 40.0, 40.0, 60.0, 80.0, 40.0])},
        [{"op": "calc"}, {"op": "apply", "dt": 30.0}])
    add("battery_balancing", "balancer_passive_result", bal_setup, bal_run,
        {"kind": "balancer", "method": "PASSIVE", "pack": P(one_low)},
        [{"op": "attrs"}, {"op": "needed"}, {"op": "balance", "dt": 1.0}, {"op": "balance", "dt": 600.0}, {"op": "needed"}])
    add("battery_balancing", "balancer_active_inductive_result", bal_setup, bal_run,
        {"kind": "balancer", "method": "ACTIVE_INDUCTIVE", "args": {"balancing_threshold": 0.03},
         "pack": P([90.0, 60.0, 75.0, 70.0])},
        [{"op": "attrs"}, {"op": "needed"}, {"op": "balance", "dt": 60.0}, {"op": "balance", "dt": 3600.0}, {"op": "needed"}])
    add("battery_balancing", "balancer_active_capacitive_result", bal_setup, bal_run,
        {"kind": "balancer", "method": "ACTIVE_CAPACITIVE", "pack": P([50.0, 50.5, 51.0, 49.0])},
        [{"op": "attrs"}, {"op": "needed"}, {"op": "balance", "dt": 60.0}])
    add("battery_balancing", "balancer_threshold_edge_for_is_balancing_needed", bal_setup, bal_run,
        {"kind": "balancer", "method": "PASSIVE", "args": {"balancing_threshold": 0.05}, "pack": P([50.0, 55.0])},
        [{"op": "needed"}, {"op": "set_soc", "s": 1, "p": 0, "value": 55.0001}, {"op": "needed"}])


# ====================================================================== fault_injection
def fault_setup(s):
    return FaultInjector()


def fault_from(d):
    return Fault(FaultType(d["type"]), cell_position=tuple(d["cell_position"]) if d.get("cell_position") else None,
                 severity=d.get("severity", 1.0), start_time=d.get("start_time", 0.0), duration=d.get("duration"))


def fault_run(fi, op):
    n = op["op"]
    if n == "inject":
        f = fault_from(op["fault"])
        fi.inject_fault(f)
        return f
    if n == "remove":
        return fi.remove_fault(FaultType(op["type"]), tuple(op["cell_position"]) if op.get("cell_position") else None)
    if n == "clear":
        return fi.clear_all_faults()
    if n == "apply":
        return fi.apply_faults(op["state"], op["time"])
    if n == "active":
        return fi.get_active_faults()
    if n == "history":
        return fi.fault_history
    if n == "stats":
        return fi.get_fault_statistics()
    if n == "scenario":
        return fi.create_fault_scenario(op["name"])
    if n == "params":
        return fi.fault_parameters
    raise KeyError(n)


def gen_faults():
    full = {"voltage": 3.7, "current": 20.0, "temperature": 300.0, "internal_resistance": 0.002, "capacity": 50.0}
    add("fault_injection", "default_parameters", fault_setup, fault_run, {}, [{"op": "params"}, {"op": "stats"}, {"op": "active"}])
    for ft in FaultType:
        ops = [{"op": "inject", "fault": {"type": ft.value, "severity": 1.0}},
               {"op": "apply", "state": full, "time": 0.0}, {"op": "apply", "state": full, "time": 12.5},
               {"op": "apply", "state": {}, "time": 3.0}, {"op": "apply", "state": {"voltage": 0.2}, "time": 3.0}]
        add("fault_injection", f"apply_{ft.value}_full_severity", fault_setup, fault_run, {}, ops)
    for sev in (0.0, 0.3, 0.5):
        ops = [{"op": "inject", "fault": {"type": ft.value, "severity": sev}} for ft in FaultType]
        ops += [{"op": "apply", "state": full, "time": t_} for t_ in (0.0, 4.0, 22.0, 100.0)] + [{"op": "stats"}]
        add("fault_injection", f"all_types_stacked_severity_{sev}", fault_setup, fault_run, {}, ops)
    add("fault_injection", "time_window_and_duration", fault_setup, fault_run, {},
        [{"op": "inject", "fault": {"type": "overtemperature", "severity": 1.0, "start_time": 10.0, "duration": 5.0}},
         {"op": "inject", "fault": {"type": "capacity_degradation", "severity": 0.5, "start_time": 0.0}}]
        + [{"op": "apply", "state": full, "time": t_} for t_ in (0.0, 9.999, 10.0, 12.0, 15.0, 15.0000001, 100.0)])
    add("fault_injection", "thermal_runaway_reaches_critical_temperature", fault_setup, fault_run, {},
        [{"op": "inject", "fault": {"type": "thermal_runaway", "severity": 0.5, "start_time": 10.0}}]
        + [{"op": "apply", "state": full, "time": t_} for t_ in (9.0, 10.0, 20.0, 31.0, 31.4, 31.5, 60.0)]
        + [{"op": "apply", "state": {"temperature": 350.0}, "time": 12.0}, {"op": "apply", "state": {}, "time": 50.0}])
    add("fault_injection", "remove_by_type_and_position", fault_setup, fault_run, {},
        [{"op": "inject", "fault": {"type": "cell_short", "cell_position": [0, 0], "severity": 0.5}},
         {"op": "inject", "fault": {"type": "cell_short", "cell_position": [1, 0], "severity": 0.5}},
         {"op": "inject", "fault": {"type": "overvoltage", "cell_position": [1, 0], "severity": 0.5}},
         {"op": "remove", "type": "cell_short", "cell_position": [1, 0]}, {"op": "active"},
         {"op": "remove", "type": "overvoltage"}, {"op": "active"},
         {"op": "remove", "type": "cell_open"}, {"op": "remove", "type": "cell_short"}, {"op": "active"}, {"op": "history"},
         {"op": "stats"}])
    add("fault_injection", "clear_all_keeps_history_and_statistics", fault_setup, fault_run, {},
        [{"op": "inject", "fault": {"type": "cell_open"}}, {"op": "inject", "fault": {"type": "cell_open"}},
         {"op": "inject", "fault": {"type": "connection_failure", "severity": 0.4}}, {"op": "stats"},
         {"op": "clear"}, {"op": "active"}, {"op": "stats"}, {"op": "apply", "state": full, "time": 1.0}])
    for name in ("single_cell_failure", "thermal_event", "voltage_imbalance", "aging_simulation",
                 "connection_problems", "no_such_scenario"):
        add("fault_injection", f"scenario_{name}", fault_setup, fault_run, {}, [{"op": "scenario", "name": name}])
    add("fault_injection", "cell_position_is_ignored_when_applying", fault_setup, fault_run, {},
        [{"op": "inject", "fault": {"type": "undervoltage", "cell_position": [7, 7], "severity": 1.0}},
         {"op": "apply", "state": full, "time": 0.0}, {"op": "apply", "state": {"voltage": 0.05}, "time": 0.0}])


# ====================================================================== charging_discharging_simulation
def mk_charge_profile(d):
    kw = {k: v for k, v in d.items() if k != "mode"}
    return ChargingProfile(mode=ChargingMode(d["mode"]), **kw)


def mk_discharge_profile(d):
    kw = {k: v for k, v in d.items() if k != "mode"}
    return DischargingProfile(mode=DischargingMode(d["mode"]), **kw)


def load_fn(spec):
    if spec is None:
        return None
    return lambda t: spec["a"] + spec["b"] * t


def cd_setup(s):
    k = s["kind"]
    if k == "charging":
        return ChargingController(mk_charge_profile(s["profile"]))
    if k == "discharging":
        return DischargingController(mk_discharge_profile(s["profile"]), load_fn(s.get("load")))
    if k == "simulator":
        return ChargeDischargeSimulator(mk_charge_profile(s["charging"]) if "charging" in s else None,
                                        mk_discharge_profile(s["discharging"]) if "discharging" in s else None)
    raise KeyError(k)


def cd_run(c, op):
    n = op["op"]
    kw = {k: op[k] for k in ("nominal_capacity",) if k in op}
    if n == "charge_current":
        return c.calculate_current(op["voltage"], op["soc"], op["temperature"], **kw)
    if n == "discharge_current":
        return c.calculate_current(op["voltage"], op["soc"], **{k: op[k] for k in ("time", "nominal_capacity") if k in op})
    if n == "state":
        if isinstance(c, ChargingController):
            return {"charging_phase": c.charging_phase, "is_complete": c.is_complete, "done": c.is_charging_complete()}
        return {"is_complete": c.is_complete, "done": c.is_discharging_complete()}
    if n == "charge_step":
        return c.simulate_charging_step(op["voltage"], op["soc"], op["temperature"], op["dt"], **kw)
    if n == "discharge_step":
        return c.simulate_discharging_step(op["voltage"], op["soc"], op["time"], op["dt"], **kw)
    if n == "profile":
        f = {"standard_charging": c.create_standard_charging_profile, "fast_charging": c.create_fast_charging_profile,
             "standard_discharging": c.create_standard_discharging_profile}[op["which"]]
        return f(op["c_rate"]) if "c_rate" in op else f()
    raise KeyError(n)


def cc(v, soc=50.0, t=298.15, **kw):
    return {"op": "charge_current", "voltage": v, "soc": soc, "temperature": t, **kw}


def dc(v, soc=50.0, time=None, **kw):
    d = {"op": "discharge_current", "voltage": v, "soc": soc, **kw}
    if time is not None:
        d["time"] = time
    return d


def gen_cd():
    add("charging_discharging", "charge_constant_current_c_rate_vs_amps", cd_setup, cd_run,
        {"kind": "charging", "profile": {"mode": "constant_current", "cc_current": 0.5}},
        [cc(3.8), cc(3.8, nominal_capacity=100.0), {"op": "state"}])
    add("charging_discharging", "charge_current_ten_is_amps_nine_point_nine_is_c_rate", cd_setup, cd_run,
        {"kind": "charging", "profile": {"mode": "constant_current", "cc_current": 10.0}},
        [cc(3.8), cc(3.8, nominal_capacity=5.0)])
    add("charging_discharging", "charge_c_rate_just_below_ten", cd_setup, cd_run,
        {"kind": "charging", "profile": {"mode": "constant_current", "cc_current": 9.999}}, [cc(3.8), cc(3.8, nominal_capacity=2.0)])
    add("charging_discharging", "charge_temperature_limit_kelvin_and_celsius", cd_setup, cd_run,
        {"kind": "charging", "profile": {"mode": "constant_current", "cc_current": 1.0, "temperature_limit": 40.0}},
        [cc(3.8, t=40.0), cc(3.8, t=40.0001), cc(3.8, t=313.15), cc(3.8, t=313.16), cc(3.8, t=100.0), cc(3.8, t=100.0001),
         cc(3.8, t=-10.0), cc(3.8, t=300.0)])
    add("charging_discharging", "charge_constant_voltage", cd_setup, cd_run,
        {"kind": "charging", "profile": {"mode": "constant_voltage", "cc_current": 0.2, "cv_voltage": 4.1}},
        [cc(3.0), cc(4.0999), cc(4.1), cc(4.2)])
    add("charging_discharging", "charge_cc_cv_phase_transitions_and_termination", cd_setup, cd_run,
        {"kind": "charging", "profile": {"mode": "cc_cv", "cc_current": 1.0, "cv_voltage": 4.2, "termination_current": 0.05}},
        [{"op": "state"}, cc(3.9), cc(4.19), {"op": "state"}, cc(4.2), {"op": "state"}, cc(4.2001), cc(4.19), {"op": "state"},
         cc(4.2), cc(4.2), cc(4.2000001), {"op": "state"}, cc(4.3), cc(4.31), {"op": "state"}, cc(3.0), cc(4.2)])
    add("charging_discharging", "charge_cc_cv_sign_bug_current_above_cv_is_positive", cd_setup, cd_run,
        {"kind": "charging", "profile": {"mode": "cc_cv", "cc_current": 1.0, "cv_voltage": 4.2, "termination_current": 0.5}},
        [cc(4.2), cc(4.25), cc(4.3), cc(4.5), {"op": "state"}, cc(4.2), {"op": "state"}, cc(3.0)])
    add("charging_discharging", "charge_cc_cv_termination_in_amps", cd_setup, cd_run,
        {"kind": "charging", "profile": {"mode": "cc_cv", "cc_current": 20.0, "cv_voltage": 4.1, "termination_current": 3.0}},
        [cc(4.1), cc(4.1), cc(4.1), cc(4.13), cc(4.13), {"op": "state"}, cc(4.1)])
    add("charging_discharging", "charge_fast_and_trickle_and_pulse", cd_setup, cd_run,
        {"kind": "charging", "profile": {"mode": "fast_charging", "cc_current": 1.5, "cv_voltage": 4.15, "termination_current": 0.1}},
        [cc(4.0), cc(4.15), cc(4.2), cc(4.0, t=330.0)])
    add("charging_discharging", "charge_trickle", cd_setup, cd_run,
        {"kind": "charging", "profile": {"mode": "trickle_charging", "cc_current": 1.0}},
        [cc(3.9, soc=99.9), cc(3.9, soc=100.0), cc(3.9, soc=100.1), cc(3.9, soc=0.0)])
    add("charging_discharging", "charge_pulse_mode_is_not_implemented_returns_zero", cd_setup, cd_run,
        {"kind": "charging", "profile": {"mode": "pulse_charging", "cc_current": 1.0}}, [cc(3.9), {"op": "state"}])
    add("charging_discharging", "discharge_constant_current", cd_setup, cd_run,
        {"kind": "discharging", "profile": {"mode": "constant_current", "current": 0.5}},
        [dc(3.7), dc(3.7, nominal_capacity=10.0), dc(3.7, soc=0.5), dc(2.49), {"op": "state"}, dc(3.7), dc(3.7, soc=0.0)])
    add("charging_discharging", "discharge_current_amps_and_missing_current", cd_setup, cd_run,
        {"kind": "discharging", "profile": {"mode": "constant_current", "current": 25.0}},
        [dc(3.7), dc(2.5), dc(2.4999), {"op": "state"}])
    add("charging_discharging", "discharge_constant_current_without_current_is_an_error", cd_setup, cd_run,
        {"kind": "discharging", "profile": {"mode": "constant_current"}}, [dc(3.7), {"op": "state"}])
    add("charging_discharging", "discharge_soc_cutoff_latches", cd_setup, cd_run,
        {"kind": "discharging", "profile": {"mode": "constant_current", "current": 1.0, "min_voltage": 3.0}},
        [dc(3.5, soc=0.0001), dc(3.5, soc=0.0), {"op": "state"}, dc(3.5, soc=50.0), dc(3.5, soc=-1.0)])
    add("charging_discharging", "discharge_constant_power", cd_setup, cd_run,
        {"kind": "discharging", "profile": {"mode": "constant_power", "power": 1500.0}},
        [dc(3.7), dc(3.0), dc(2.6), dc(0.0), dc(4.2)])
    add("charging_discharging", "discharge_constant_power_without_power_is_an_error", cd_setup, cd_run,
        {"kind": "discharging", "profile": {"mode": "constant_power"}}, [dc(3.7)])
    add("charging_discharging", "discharge_constant_resistance", cd_setup, cd_run,
        {"kind": "discharging", "profile": {"mode": "constant_resistance", "resistance": 0.5}},
        [dc(3.7), dc(2.6), dc(4.2)])
    add("charging_discharging", "discharge_constant_resistance_zero_and_missing", cd_setup, cd_run,
        {"kind": "discharging", "profile": {"mode": "constant_resistance", "resistance": 0.0}}, [dc(3.7)])
    add("charging_discharging", "discharge_resistance_missing_is_an_error", cd_setup, cd_run,
        {"kind": "discharging", "profile": {"mode": "constant_resistance"}}, [dc(3.7)])
    add("charging_discharging", "discharge_load_profile_function", cd_setup, cd_run,
        {"kind": "discharging", "profile": {"mode": "load_profile"}, "load": {"a": 5.0, "b": 0.25}},
        [dc(3.7, time=0.0), dc(3.7, time=10.0), dc(3.7, time=-4.0), dc(3.7), dc(3.7, nominal_capacity=7.0, time=8.0)])
    add("charging_discharging", "discharge_load_profile_default_is_1c", cd_setup, cd_run,
        {"kind": "discharging", "profile": {"mode": "load_profile"}},
        [dc(3.7, time=5.0), dc(3.7, time=5.0, nominal_capacity=12.0)])
    add("charging_discharging", "discharge_pulse_phase_and_negative_time", cd_setup, cd_run,
        {"kind": "discharging", "profile": {"mode": "pulse_discharging", "current": 2.0}},
        [dc(3.7, time=t_) for t_ in (0.0, 0.25, 0.4999999, 0.5, 0.75, 0.9999, 1.0, 1.2, 7.3, -0.25, -0.6, -1.5, 1e6 + 0.3)])
    add("charging_discharging", "discharge_pulse_current_zero_falls_back_to_nominal", cd_setup, cd_run,
        {"kind": "discharging", "profile": {"mode": "pulse_discharging", "current": 0.0}},
        [dc(3.7, time=0.1), dc(3.7, time=0.1, nominal_capacity=8.0), dc(3.7, time=0.7)])
    add("charging_discharging", "discharge_pulse_current_unset_amps", cd_setup, cd_run,
        {"kind": "discharging", "profile": {"mode": "pulse_discharging", "current": 30.0}},
        [dc(3.7, time=0.2), dc(3.7, time=0.8)])
    add("charging_discharging", "simulator_charging_steps_and_energy", cd_setup, cd_run,
        {"kind": "simulator", "charging": {"mode": "cc_cv", "cc_current": 1.0, "cv_voltage": 4.2, "termination_current": 0.05}},
        [{"op": "charge_step", "voltage": v, "soc": 60.0, "temperature": 298.15, "dt": d}
         for v, d in [(3.8, 1.0), (4.0, 60.0), (4.2, 1.0), (4.2, 1.0), (4.21, 1.0), (4.19, 3600.0)]]
        + [{"op": "charge_step", "voltage": 4.2, "soc": 99.0, "temperature": 330.0, "dt": 10.0, "nominal_capacity": 20.0},
           {"op": "discharge_step", "voltage": 3.7, "soc": 50.0, "time": 0.0, "dt": 1.0}])
    add("charging_discharging", "simulator_discharging_steps_and_energy", cd_setup, cd_run,
        {"kind": "simulator", "discharging": {"mode": "constant_current", "current": 1.0, "min_voltage": 3.0}},
        [{"op": "discharge_step", "voltage": v, "soc": 50.0, "time": 0.0, "dt": d} for v, d in [(3.7, 1.0), (3.2, 3600.0), (2.9, 1.0), (3.7, 1.0)]]
        + [{"op": "charge_step", "voltage": 3.8, "soc": 50.0, "temperature": 298.15, "dt": 1.0}])
    add("charging_discharging", "simulator_with_both_profiles", cd_setup, cd_run,
        {"kind": "simulator", "charging": {"mode": "constant_current", "cc_current": 0.5},
         "discharging": {"mode": "constant_power", "power": 1000.0}},
        [{"op": "charge_step", "voltage": 3.9, "soc": 40.0, "temperature": 20.0, "dt": 30.0},
         {"op": "discharge_step", "voltage": 3.9, "soc": 40.0, "time": 5.0, "dt": 30.0}])
    add("charging_discharging", "simulator_profile_factories", cd_setup, cd_run, {"kind": "simulator"},
        [{"op": "profile", "which": "standard_charging"}, {"op": "profile", "which": "standard_charging", "c_rate": 0.3},
         {"op": "profile", "which": "fast_charging"}, {"op": "profile", "which": "fast_charging", "c_rate": 3.0},
         {"op": "profile", "which": "standard_discharging"}, {"op": "profile", "which": "standard_discharging", "c_rate": 2.0},
         {"op": "charge_step", "voltage": 3.9, "soc": 40.0, "temperature": 20.0, "dt": 30.0},
         {"op": "discharge_step", "voltage": 3.9, "soc": 40.0, "time": 5.0, "dt": 30.0}])


# ====================================================================== hardware_interface
def hw_setup(s):
    cfg = {"sensor_noise": False, "seed": 1, **s["config"]}
    hw = SimulationHardwareInterface(cfg)
    if s.get("initialize", True):
        hw.initialize()
    return hw


def cell_dict(c):
    return dict(c)


def with_leak(c):
    """The Python adds the key leak_current on demand and reads it with get(key, 0.0): list it as 0.0 when absent."""
    if c:
        c.setdefault("leak_current", 0.0)
    return c


def hw_attrs(h):
    return {"total_cells": h.total_cells, "cells_in_series": h.cells_in_series, "cells_in_parallel": h.cells_in_parallel,
            "chemistry": h.chemistry, "ambient_temperature": h.ambient_temperature, "balance_current": h.balance_current,
            "charge_enabled": h.charge_enabled, "discharge_enabled": h.discharge_enabled,
            "balancing_enabled": [bool(h.balancing_enabled[i]) for i in range(h.total_cells)],
            "pack_current": h.pack_current, "requested_current": h.requested_current, "current_time": h.current_time,
            "time_step": h.time_step, "connected": h.connected, "voltage_noise_std": h.voltage_noise_std,
            "current_noise_std": h.current_noise_std, "temperature_noise_std": h.temperature_noise_std}


def hw_run(h, op):
    n = op["op"]
    if n == "initialize":
        return h.initialize()
    if n == "close":
        return h.close()
    if n == "connected":
        return h.is_connected()
    if n == "read_v":
        return h.read_cell_voltage(op["id"])
    if n == "read_all_v":
        return h.read_all_cell_voltages()
    if n == "read_i":
        return h.read_pack_current()
    if n == "read_t":
        return h.read_temperature(op["id"])
    if n == "read_all_t":
        return h.read_all_temperatures()
    if n == "enable_charge":
        return h.enable_charge(op["value"])
    if n == "enable_discharge":
        return h.enable_discharge(op["value"])
    if n == "enable_balance":
        return h.enable_balance(op["id"], op["value"])
    if n == "update":
        if "current" in op:
            return h.update_simulation(op["dt"], op["current"])
        return h.update_simulation(op["dt"])
    if n == "set_cell":
        return h.set_cell_state(op["id"], op["state"])
    if n == "get_cell":
        return with_leak(h.get_cell_state(op["id"]))
    if n == "get_all":
        return [with_leak(c) for c in h.get_all_cell_states()]
    if n == "info":
        return h.get_hardware_info()
    if n == "attrs":
        return hw_attrs(h)
    if n == "set_ambient":
        h.ambient_temperature = op["value"]
        return None
    if n == "run":
        rec = []
        for k in range(op["steps"]):
            if "current" in op:
                h.update_simulation(op["dt"], op["current"])
            else:
                h.update_simulation(op["dt"])
            if (k + 1) % op.get("every", 1) == 0:
                rec.append({"pack_current": h.pack_current, "cells": [[c["soc"], c["voltage"], c["temperature"], c["v_rc"], c["current"]]
                                                                      for c in h.cell_states]})
        return rec
    raise KeyError(n)


def gen_hw():
    base = {"cells_in_series": 4, "cells_in_parallel": 1, "nominal_capacity": 50.0, "chemistry": "NMC"}
    for chem in CHEMISTRIES:
        add("hardware_interface", f"construct_{chem.lower()}", hw_setup, hw_run,
            {"config": {**base, "chemistry": chem, "initial_soc": 65.0}},
            [{"op": "attrs"}, {"op": "info"}, {"op": "get_all"}, {"op": "read_all_v"}, {"op": "read_all_t"}, {"op": "read_i"}])
    add("hardware_interface", "defaults_of_an_empty_config", hw_setup, hw_run, {"config": {}},
        [{"op": "attrs"}, {"op": "get_all"}, {"op": "info"}, {"op": "connected"}])
    add("hardware_interface", "contactors_gate_the_current", hw_setup, hw_run, {"config": {**base, "initial_soc": 80.0}},
        [{"op": "update", "dt": 1.0, "current": 30.0}, {"op": "attrs"}, {"op": "enable_discharge", "value": True},
         {"op": "update", "dt": 1.0, "current": 30.0}, {"op": "attrs"},
         {"op": "update", "dt": 1.0, "current": -30.0}, {"op": "attrs"}, {"op": "enable_charge", "value": True},
         {"op": "update", "dt": 1.0, "current": -30.0}, {"op": "attrs"}, {"op": "update", "dt": 1.0},
         {"op": "update", "dt": 1.0, "current": 0.0}, {"op": "attrs"}, {"op": "read_i"}, {"op": "get_all"}])
    add("hardware_interface", "discharge_one_c_for_half_an_hour", hw_setup, hw_run, {"config": {**base, "initial_soc": 90.0}},
        [{"op": "enable_discharge", "value": True}, {"op": "run", "dt": 1.0, "steps": 1800, "current": 50.0, "every": 20},
         {"op": "get_all"}])
    add("hardware_interface", "charge_and_rest_relaxation", hw_setup, hw_run, {"config": {**base, "initial_soc": 20.0}},
        [{"op": "enable_charge", "value": True}, {"op": "run", "dt": 2.0, "steps": 300, "current": -50.0, "every": 25},
         {"op": "run", "dt": 2.0, "steps": 100, "current": 0.0, "every": 10}, {"op": "get_all"}])
    add("hardware_interface", "heating_under_overload_and_cooling", hw_setup, hw_run,
        {"config": {**base, "initial_soc": 90.0, "ambient_temperature": 290.0}},
        [{"op": "enable_discharge", "value": True}, {"op": "run", "dt": 1.0, "steps": 300, "current": 180.0, "every": 30},
         {"op": "run", "dt": 10.0, "steps": 60, "current": 0.0, "every": 6}, {"op": "set_ambient", "value": 310.0},
         {"op": "run", "dt": 10.0, "steps": 60, "current": 0.0, "every": 6}])
    add("hardware_interface", "balancing_bleeds_a_fixed_current", hw_setup, hw_run,
        {"config": {**base, "initial_soc": 70.0, "balance_current": 0.5}},
        [{"op": "enable_balance", "id": 1, "value": True}, {"op": "enable_balance", "id": 3, "value": True},
         {"op": "enable_balance", "id": 4, "value": True}, {"op": "enable_balance", "id": -1, "value": True},
         {"op": "run", "dt": 60.0, "steps": 30, "every": 5}, {"op": "enable_balance", "id": 1, "value": False},
         {"op": "run", "dt": 60.0, "steps": 5, "every": 5}, {"op": "attrs"}])
    add("hardware_interface", "ocv_extension_beyond_empty_and_full", hw_setup, hw_run, {"config": {**base}},
        [{"op": "set_cell", "id": 0, "state": {"soc": -3.0}}, {"op": "set_cell", "id": 1, "state": {"soc": 103.5}},
         {"op": "set_cell", "id": 2, "state": {"soc": 0.0}}, {"op": "set_cell", "id": 3, "state": {"soc": 100.0}},
         {"op": "update", "dt": 0.0}, {"op": "update", "dt": 1e-9}, {"op": "get_all"},
         {"op": "set_cell", "id": 0, "state": {"soc": -4.9999}}, {"op": "set_cell", "id": 1, "state": {"soc": 104.9999}},
         {"op": "update", "dt": 1.0}, {"op": "get_all"}])
    add("hardware_interface", "soc_clamps_at_minus_five_and_plus_105", hw_setup, hw_run,
        {"config": {**base, "initial_soc": 1.0}},
        [{"op": "enable_discharge", "value": True}, {"op": "run", "dt": 60.0, "steps": 60, "current": 200.0, "every": 10},
         {"op": "enable_charge", "value": True}, {"op": "set_cell", "id": 0, "state": {"soc": 99.0}},
         {"op": "run", "dt": 60.0, "steps": 90, "current": -200.0, "every": 10}])
    add("hardware_interface", "invalid_cell_ids", hw_setup, hw_run, {"config": {**base}},
        [{"op": "read_v", "id": -1}, {"op": "read_v", "id": 4}, {"op": "read_v", "id": 3}, {"op": "read_t", "id": 4},
         {"op": "read_t", "id": -1}, {"op": "read_t", "id": 0}, {"op": "set_cell", "id": 9, "state": {"soc": 5.0}},
         {"op": "get_cell", "id": 9}, {"op": "get_cell", "id": -1}, {"op": "get_cell", "id": 2},
         {"op": "enable_balance", "id": 4, "value": True}, {"op": "enable_balance", "id": 0, "value": True}])
    add("hardware_interface", "unknown_temperature_sensor_returns_the_average", hw_setup, hw_run, {"config": {**base}},
        [{"op": "set_cell", "id": 0, "state": {"temperature": 300.0}}, {"op": "set_cell", "id": 1, "state": {"temperature": 310.0}},
         {"op": "set_cell", "id": 2, "state": {"temperature": 320.0}}, {"op": "set_cell", "id": 3, "state": {"temperature": 290.0}},
         {"op": "read_t", "id": 7}, {"op": "read_t", "id": 1}])
    add("hardware_interface", "set_cell_state_every_key_and_internal_short", hw_setup, hw_run,
        {"config": {**base, "initial_soc": 60.0}},
        [{"op": "set_cell", "id": 2, "state": {"leak_current": 10.0}}, {"op": "run", "dt": 10.0, "steps": 180, "current": 0.0, "every": 30},
         {"op": "set_cell", "id": 1, "state": {"capacity": 35.0, "internal_resistance": 0.004, "r1": 0.002, "tau": 45.0,
                                                "thermal_mass": 900.0, "h_a": 0.2, "soc": 55.0, "v_rc": 0.01,
                                                "temperature": 305.0, "current": 0.5, "soh": 88.0, "voltage": 3.65}},
         {"op": "get_cell", "id": 1}, {"op": "get_cell", "id": 2},
         {"op": "run", "dt": 10.0, "steps": 30, "current": 0.0, "every": 10}, {"op": "get_all"}])
    add("hardware_interface", "capacity_fade_changes_only_the_capacity", hw_setup, hw_run,
        {"config": {**base, "initial_soc": 80.0}},
        [{"op": "set_cell", "id": 0, "state": {"capacity": 35.0}}, {"op": "enable_discharge", "value": True},
         {"op": "run", "dt": 1.0, "steps": 600, "current": 50.0, "every": 100}, {"op": "get_all"}])
    add("hardware_interface", "parallel_pack_3s2p_splits_the_current", hw_setup, hw_run,
        {"config": {"cells_in_series": 3, "cells_in_parallel": 2, "nominal_capacity": 5.0, "chemistry": "LFP", "initial_soc": 50.0,
                    "initial_temperature": 285.0}},
        [{"op": "attrs"}, {"op": "enable_discharge", "value": True}, {"op": "run", "dt": 1.0, "steps": 120, "current": 10.0, "every": 20},
         {"op": "info"}, {"op": "get_all"}])
    add("hardware_interface", "update_before_initialize_and_after_close_does_nothing", hw_setup, hw_run,
        {"config": {**base}, "initialize": False},
        [{"op": "connected"}, {"op": "enable_discharge", "value": True}, {"op": "update", "dt": 5.0, "current": 40.0}, {"op": "attrs"},
         {"op": "initialize"}, {"op": "update", "dt": 5.0, "current": 40.0}, {"op": "attrs"}, {"op": "close"}, {"op": "attrs"},
         {"op": "update", "dt": 5.0, "current": 40.0}, {"op": "attrs"}, {"op": "info"}])
    add("hardware_interface", "requested_current_is_remembered", hw_setup, hw_run, {"config": {**base}},
        [{"op": "enable_discharge", "value": True}, {"op": "update", "dt": 1.0, "current": 20.0}, {"op": "update", "dt": 1.0},
         {"op": "attrs"}, {"op": "update", "dt": 1.0, "current": 0.0}, {"op": "attrs"}])
    add("hardware_interface", "initial_soc_clamped_and_initial_temperature", hw_setup, hw_run,
        {"config": {**base, "initial_soc": 130.0, "initial_temperature": 275.0, "ambient_temperature": 285.0}},
        [{"op": "get_all"}, {"op": "run", "dt": 60.0, "steps": 20, "current": 0.0, "every": 5}])
    add("hardware_interface", "noise_amplitudes_with_sensor_noise_off", hw_setup, hw_run, {"config": {**base}},
        [{"op": "attrs"}])


# ====================================================================== bms_controller
class ScriptedHW(HardwareInterface):
    """Hardware that returns what the script says and records every command the BMS gives."""

    def __init__(self, n, init_ok=True):
        self.n, self.init_ok = n, init_ok
        self.voltages, self.current, self.temps = [3.7] * n, 0.0, [298.15] * n
        self.calls = []

    def initialize(self):
        self.calls.append(["initialize"])
        return self.init_ok

    def close(self):
        self.calls.append(["close"])

    def is_connected(self):
        return True

    def read_cell_voltage(self, cell_id):
        return self.voltages[cell_id]

    def read_all_cell_voltages(self):
        return list(self.voltages)

    def read_pack_current(self):
        return self.current

    def read_temperature(self, sensor_id):
        return self.temps[sensor_id]

    def read_all_temperatures(self):
        return list(self.temps)

    def enable_charge(self, enable):
        self.calls.append(["enable_charge", bool(enable)])
        return True

    def enable_discharge(self, enable):
        self.calls.append(["enable_discharge", bool(enable)])
        return True

    def enable_balance(self, cell_id, enable):
        self.calls.append(["enable_balance", cell_id, bool(enable)])
        return True

    def get_hardware_info(self):
        return {}


def bms_setup(s):
    pc = s["pack_config"]
    n = pc.get("cells_in_series", 1) * pc.get("cells_in_parallel", 1)
    hw = ScriptedHW(n, s.get("init_ok", True))
    ctrl = BMSController(hw, pc, s.get("bms_config"))
    cb = {"state": [], "fault": []}
    ctrl.register_state_change_callback(lambda o, nw: cb["state"].append([o.value, nw.value]))
    ctrl.register_fault_callback(lambda faults, level: cb["fault"].append([[f.value for f in faults], level.value]))
    return {"c": ctrl, "hw": hw, "cb": cb}


def bms_snapshot(ctx):
    c, hw, cb = ctx["c"], ctx["hw"], ctx["cb"]
    st = c.get_status()
    status = None if st is None else {
        "state": st.state.value, "pack_voltage": st.pack_voltage, "pack_current": st.pack_current, "pack_soc": st.pack_soc,
        "pack_soh": st.pack_soh, "pack_temperature": st.pack_temperature, "active_faults": [f.value for f in st.active_faults],
        "balancing_active": st.balancing_active, "charge_enabled": st.charge_enabled, "discharge_enabled": st.discharge_enabled}
    res = c.last_protection_result
    d = {"state": c.state.value, "status": status, "latched": [f.value for f in c.latched_faults],
         "charge_enabled": c.charge_enabled, "discharge_enabled": c.discharge_enabled, "balancing_active": c.balancing_active,
         "energy_charged": c.total_energy_charged, "energy_discharged": c.total_energy_discharged,
         "pack_cells": [[x.voltage, x.soc, x.temperature, x.current] for g in c.battery_pack.cells for x in g],
         "estimators": [e.get_soc() for e in c.soc_estimators],
         "state_history": [s.value for _, s in c.state_history], "history_len": len(c.status_history),
         "last_level": None if res is None else res.level.value,
         "last_faults": None if res is None else [f.value for f in res.faults],
         "hw_calls": hw.calls, "cb_state": cb["state"], "cb_fault": cb["fault"]}
    out = J(d)
    hw.calls, cb["state"], cb["fault"] = [], [], []
    ctx["hw"].calls = []
    ctx["cb"]["state"], ctx["cb"]["fault"] = [], []
    return out


def bms_run(ctx, op):
    c, hw = ctx["c"], ctx["hw"]
    n = op["op"]
    if n == "initialize":
        r = c.initialize()
        return {"result": r, "snap": bms_snapshot(ctx)}
    if n == "update":
        hw.voltages, hw.current, hw.temps = op["voltages"], op["current"], op["temperatures"]
        c.update(op["dt"])
        return bms_snapshot(ctx)
    if n == "enable_charging":
        return {"result": c.enable_charging(op["value"]), "snap": bms_snapshot(ctx)}
    if n == "enable_discharging":
        return {"result": c.enable_discharging(op["value"]), "snap": bms_snapshot(ctx)}
    if n == "reset_fault":
        return {"result": c.reset_fault(), "snap": bms_snapshot(ctx)}
    if n == "close":
        c.close()
        return {"loop": c.control_loop_running, "snap": bms_snapshot(ctx)}
    if n == "stats":
        s = c.get_statistics()
        return {k: s[k] for k in ("cycle_count", "total_energy_charged_wh", "total_energy_discharged_wh", "current_state",
                                  "state_transitions")}
    if n == "loop":
        c.start_control_loop()
        a = c.control_loop_running
        c.stop_control_loop()
        return [a, c.control_loop_running]
    if n == "attrs":
        return {"cells_in_parallel": c.cells_in_parallel, "balancing_enabled": c.balancing_enabled,
                "control_loop_frequency": c.control_loop_frequency, "estimators": len(c.soc_estimators),
                "balancer_method": c.balancer.method.value, "balancer_threshold": c.balancer.balancing_threshold,
                "get_status_is_none": c.get_status() is None,
                "estimator_method": c.soc_estimators[0].method.value}
    raise KeyError(n)


def upd(v, i, t=None, dt=1.0):
    return {"op": "update", "dt": dt, "voltages": v, "current": i, "temperatures": [298.15] * len(v) if t is None else t}


def gen_bms():
    pc8 = {"cells_in_series": 4, "cells_in_parallel": 1, "nominal_capacity": 50.0, "chemistry": "NMC", "initial_soc": 50.0}
    v50 = float(ocv_curve("NMC").ocv(50.0))
    V = [v50] * 4
    add("bms_controller", "defaults_and_initialize", bms_setup, bms_run, {"pack_config": pc8},
        [{"op": "attrs"}, {"op": "initialize"}, upd(V, 0.0), upd(V, 0.0), {"op": "stats"}, {"op": "loop"}])
    add("bms_controller", "initialize_fails_when_the_hardware_does", bms_setup, bms_run, {"pack_config": pc8, "init_ok": False},
        [{"op": "initialize"}, {"op": "enable_charging", "value": True}])
    add("bms_controller", "discharge_only_with_permission", bms_setup, bms_run, {"pack_config": pc8},
        [{"op": "initialize"}, upd(V, 30.0), {"op": "enable_discharging", "value": True}, upd(V, 30.0), upd(V, 30.0),
         upd(V, 0.05), upd(V, 0.0), {"op": "stats"}])
    add("bms_controller", "charge_only_with_permission", bms_setup, bms_run, {"pack_config": pc8},
        [{"op": "initialize"}, upd(V, -20.0), {"op": "enable_charging", "value": True}, upd(V, -20.0), upd(V, -20.0),
         upd(V, -0.2), upd(V, 0.0), {"op": "enable_charging", "value": False}, upd(V, -20.0), {"op": "stats"}])
    add("bms_controller", "overcurrent_latches_fault_and_reset_needs_the_condition_gone", bms_setup, bms_run, {"pack_config": pc8},
        [{"op": "initialize"}, {"op": "enable_discharging", "value": True}, upd(V, 60.0), upd(V, 150.0, dt=0.1),
         {"op": "enable_discharging", "value": True}, {"op": "enable_charging", "value": True}, upd(V, 150.0, dt=0.1),
         {"op": "reset_fault"}, upd(V, 0.0), {"op": "reset_fault"}, {"op": "reset_fault"}, upd(V, 0.0),
         {"op": "enable_discharging", "value": True}, upd(V, 40.0), {"op": "stats"}])
    add("bms_controller", "charge_overcurrent_alarm", bms_setup, bms_run, {"pack_config": pc8},
        [{"op": "initialize"}, {"op": "enable_charging", "value": True}, upd(V, -80.0), upd(V, 0.0), {"op": "reset_fault"}])
    hot = [298.15, 298.15, 338.15, 298.15]
    add("bms_controller", "overtemperature_emergency_latch_and_reset", bms_setup, bms_run, {"pack_config": pc8},
        [{"op": "initialize"}, {"op": "enable_discharging", "value": True}, upd(V, 25.0), upd(V, 25.0, hot), upd(V, 25.0, hot),
         {"op": "reset_fault"}, upd(V, 25.0, [303.15] * 4), {"op": "reset_fault"}, upd(V, 0.0, [303.15] * 4), {"op": "reset_fault"},
         {"op": "enable_discharging", "value": True}, upd(V, 25.0, [303.15] * 4), {"op": "stats"}])
    add("bms_controller", "undervoltage_alarm_and_overvoltage_emergency", bms_setup, bms_run, {"pack_config": pc8},
        [{"op": "initialize"}, {"op": "enable_discharging", "value": True}, upd([3.7, 3.7, 2.4, 3.7], 20.0), {"op": "reset_fault"},
         upd(V, 0.0), {"op": "reset_fault"}, {"op": "enable_charging", "value": True}, upd([4.3, 3.7, 3.7, 3.7], -20.0),
         upd([4.3, 3.7, 3.7, 2.0], -20.0), upd(V, 0.0), {"op": "reset_fault"}, {"op": "stats"}])
    add("bms_controller", "short_circuit_by_threshold_and_by_rise_rate", bms_setup, bms_run, {"pack_config": pc8},
        [{"op": "initialize"}, {"op": "enable_discharging", "value": True}, upd(V, 0.0, dt=0.001), upd(V, 120.0, dt=0.001),
         upd(V, 120.0, dt=0.001), upd(V, 0.0), {"op": "reset_fault"}, upd(V, 0.0), {"op": "reset_fault"},
         upd(V, 600.0, dt=1.0), upd(V, 0.0), upd(V, 0.0), {"op": "reset_fault"}])
    add("bms_controller", "pre_alarm_and_warning_only_call_the_callbacks", bms_setup, bms_run, {"pack_config": pc8},
        [{"op": "initialize"}, upd([v50, v50 + 0.3, v50, v50], 0.0), upd([v50, v50 + 0.1, v50, v50], 0.0),
         upd([4.2, 4.2, 4.2, 4.2], 0.0), upd(V, 0.0, [320.0] * 4), {"op": "stats"}])
    add("bms_controller", "load_step_is_not_a_short", bms_setup, bms_run, {"pack_config": pc8},
        [{"op": "initialize"}, {"op": "enable_discharging", "value": True}, upd(V, 0.0, dt=0.01), upd(V, 95.0, dt=0.01),
         upd(V, 95.0, dt=0.01), {"op": "stats"}])
    pc32 = {"cells_in_series": 3, "cells_in_parallel": 2, "nominal_capacity": 20.0, "chemistry": "LFP", "initial_soc": 60.0}
    c_lfp = ocv_curve("LFP")
    V6 = [float(c_lfp.ocv(s)) for s in (60, 62, 58, 60, 61, 59)]
    add("bms_controller", "parallel_3s2p_maps_cells_and_shares_current", bms_setup, bms_run, {"pack_config": pc32},
        [{"op": "attrs"}, {"op": "initialize"}, {"op": "enable_discharging", "value": True}, upd(V6, 40.0), upd(V6, 40.0),
         upd(V6, -10.0), {"op": "enable_discharging", "value": False}, {"op": "enable_charging", "value": True}, upd(V6, -10.0),
         upd(V6, -10.0), {"op": "stats"}])
    spread = [float(ocv_curve("NMC").ocv(s)) for s in (45.0, 52.0, 58.0, 50.0)]
    add("bms_controller", "balancing_switches_the_resistors_of_the_high_cells", bms_setup, bms_run,
        {"pack_config": {**pc8, "initial_soc": 50.0},
         "bms_config": {"soc_estimation": {"method": "KALMAN_FILTER"}, "balancing": {"threshold": 0.02}}},
        [{"op": "attrs"}, {"op": "initialize"}] + [upd(spread, 0.0, dt=10.0) for _ in range(40)] + [{"op": "stats"}])
    add("bms_controller", "balancing_disabled_and_fault_blocks_balancing", bms_setup, bms_run,
        {"pack_config": pc8, "bms_config": {"soc_estimation": {"method": "kalman_filter"},
                                            "balancing": {"enabled": False, "method": "passive"}}},
        [{"op": "attrs"}, {"op": "initialize"}] + [upd(spread, 0.0, dt=10.0) for _ in range(30)])
    add("bms_controller", "balancing_stops_while_in_fault", bms_setup, bms_run,
        {"pack_config": pc8, "bms_config": {"soc_estimation": {"method": "kalman_filter"}}},
        [{"op": "initialize"}] + [upd(spread, 0.0, dt=10.0) for _ in range(25)] + [{"op": "enable_discharging", "value": True},
                                                                                   upd(spread, 150.0, dt=1.0), upd(spread, 0.0, dt=1.0),
                                                                                   upd(spread, 0.0, dt=1.0), {"op": "reset_fault"},
                                                                                   upd(spread, 0.0, dt=10.0)])
    add("bms_controller", "coulomb_counting_config_active_balancing_and_custom_protection", bms_setup, bms_run,
        {"pack_config": {**pc8, "initial_soc": 80.0},
         "bms_config": {"protection": {"overcurrent_discharge_threshold": 40.0, "overvoltage_threshold": 4.1,
                                       "overtemperature_threshold": 50.0},
                        "soc_estimation": {"method": "COULOMB_COUNTING"},
                        "balancing": {"method": "ACTIVE_INDUCTIVE", "threshold": 0.05}, "control_loop_frequency": 20.0}},
        [{"op": "attrs"}, {"op": "initialize"}, {"op": "enable_discharging", "value": True}, upd(V, 30.0, dt=60.0),
         upd(V, 30.0, dt=60.0), upd(V, 45.0, dt=1.0), upd(V, 0.0, dt=1.0), {"op": "reset_fault"}, {"op": "stats"}])
    add("bms_controller", "estimator_method_names_are_case_insensitive", bms_setup, bms_run,
        {"pack_config": pc8, "bms_config": {"soc_estimation": {"method": "Coulomb_Counting"}, "balancing": {"method": "Active_Capacitive"}}},
        [{"op": "attrs"}, upd(V, 5.0), upd(V, 5.0)])
    add("bms_controller", "unknown_soc_method_is_a_key_error", bms_setup, bms_run,
        {"pack_config": pc8, "bms_config": {"soc_estimation": {"method": "magic"}}}, [])
    add("bms_controller", "unknown_balancing_method_is_a_key_error", bms_setup, bms_run,
        {"pack_config": pc8, "bms_config": {"balancing": {"method": "magic"}}}, [])
    add("bms_controller", "close_resets_state_and_stops_the_loop", bms_setup, bms_run, {"pack_config": pc8},
        [{"op": "initialize"}, {"op": "enable_discharging", "value": True}, upd(V, 30.0), upd(V, 30.0), {"op": "close"},
         {"op": "stats"}])
    add("bms_controller", "status_history_is_capped_at_1000", bms_setup, bms_run, {"pack_config": {**pc8, "initial_soc": 50.0}},
        [{"op": "initialize"}] + [upd(V, 0.0, dt=1.0) for _ in range(5)] + [{"op": "stats"}])


# ====================================================================== battery_specs (Python never reads the file; the raw JSON is the reference)
def gen_specs():
    with open(os.path.join(REPO, "data", "battery_specs.json")) as f:
        raw = json.load(f)
    SCENARIOS.append({"module": "battery_specs", "name": "battery_specs_json", "setup": {}, "ops": [{"op": "load", "out": raw}]})


def main():
    gen_ocv()
    gen_pack()
    gen_soc()
    gen_protection()
    gen_balancing()
    gen_faults()
    gen_cd()
    gen_hw()
    gen_bms()
    gen_specs()
    counts = {}
    for s in SCENARIOS:
        counts[s["module"]] = counts.get(s["module"], 0) + 1
    out = {"meta": {"generator": "tests/golden/dump_model.py", "numpy": np.__version__, "scenarios": counts}, "scenarios": SCENARIOS}
    path = os.path.join(HERE, "model.json")
    with open(path, "w") as f:
        json.dump(out, f, separators=(",", ":"), allow_nan=False)
    print("wrote", path, os.path.getsize(path), "bytes")
    print(counts)


if __name__ == "__main__":
    main()
