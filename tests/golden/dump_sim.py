"""Golden reference for the C++ sim layer (sim/): runs the Python package and writes sim.json.

    python tests/golden/dump_sim.py      (from the repo root, with the Python of archive/README.md: PyBaMM 26.9.0.0)

tests/cpp/test_sim.cpp reads sim.json and replays every scenario through SimulationEngine, DataLogger
and PackSession, comparing every number with relative tolerance 1e-6 (absolute 1e-9 near zero), strings
and booleans exactly. An engine run records every field of the sample after every step.

Same noise rule as dump_model.py: sensor_noise False and no cell_variation in every scenario (NumPy's random
sequence cannot be reproduced in C++); per-cell differences go in through set_cell_state.
Importing dump_model points gaia.ocv.DATA at the top-level data/ folder before anything is loaded.
"""
import csv
import json
import os
import shutil
import tempfile

import dump_model as dm
from dump_model import HERE, J, np

from gaia import SimulationEngine  # noqa: E402
from gaia import api  # noqa: E402
from gaia.charging_discharging_simulation import ChargingMode, DischargingMode  # noqa: E402,F401
from gaia.data_logger import DataLogger  # noqa: E402
from gaia.fault_injection import FaultInjector  # noqa: E402
from gaia.hardware_interface import SimulationHardwareInterface  # noqa: E402
from gaia.battery_pack import BatteryPack  # noqa: E402

SCENARIOS = []
TMP = tempfile.mkdtemp(prefix="gaia_golden_")


def add(module, name, setup_fn, run_fn, setup, ops):
    body = dm.replay(setup_fn, run_fn, setup, ops)
    SCENARIOS.append({"module": module, "name": name, **body})


def with_leak(c):
    c = dict(c)
    c.setdefault("leak_current", 0.0)
    return c


# ====================================================================== engine
def engine_setup(s):
    pack = {"sensor_noise": False, "seed": 1, **s["pack"]}
    sim_cfg = s.get("simulation_config", {"logging": {"enabled": False}})
    if sim_cfg.get("logging", {}).get("enabled"):
        sim_cfg = json.loads(json.dumps(sim_cfg))
        sim_cfg["logging"]["log_directory"] = os.path.join(TMP, s["name_tag"])
    e = SimulationEngine(SimulationHardwareInterface(pack), pack, s.get("bms_config"), sim_cfg)
    cb = {"state": [], "fault": [], "status": 0}
    e.bms_controller.register_state_change_callback(lambda o, n: cb["state"].append([o.value, n.value]))
    e.register_fault_callback(lambda faults, level: cb["fault"].append([[f.value for f in faults], level.value]))
    e.register_status_callback(lambda st: cb.__setitem__("status", cb["status"] + 1))
    assert e.initialize()
    return {"e": e, "cb": cb, "count": 0}


def cell_full(c):
    return with_leak(c)


def extras(e):
    c = e.bms_controller
    return {"charge_contactor": e.hardware.charge_enabled, "discharge_contactor": e.hardware.discharge_enabled,
            "energy_in": c.total_energy_charged, "energy_out": c.total_energy_discharged,
            "latched": [f.value for f in c.latched_faults]}


def cells_snapshot(e, k):
    return {"k": k, "est": [x.soc for g in e.bms_controller.battery_pack.cells for x in g],
            "cells": [cell_full(c) for c in e.hardware.cell_states]}


FULL_STEPS = 300   # every field at every step for the first 300 steps of a run, then at every 10th step


def recorded(kg, k, n):
    """kg: step index counted over the whole scenario, k: index inside this steps op of length n."""
    return kg < FULL_STEPS or (kg + 1) % 10 == 0 or k == n - 1


def snap_at(kg, k, n):
    return (kg + 1) % (10 if kg < FULL_STEPS else 50) == 0 or k == n - 1


def record_steps(ctx, n, dt, before=None):
    """Step n times; record sample and extras at the steps `recorded` picks (k is the 0-based step index)."""
    e = ctx["e"]
    records, snaps = [], []
    for k in range(n):
        if before is not None:
            before(k)
        s = e.step(dt)
        kg = ctx["count"] + k
        if recorded(kg, k, n):
            records.append({"k": k, "sample": s, "extras": extras(e)})
        if snap_at(kg, k, n):
            snaps.append(cells_snapshot(e, k))
    ctx["count"] += n
    return {"records": records, "cells_every": snaps}


def status_dict(e):
    st = e.get_status()
    b = st["bms_status"]
    stats = st["statistics"]
    return {"simulation_time": st["simulation_time"], "simulation_running": st["simulation_running"],
            "simulation_paused": st["simulation_paused"],
            "bms_status": None if b is None else {k: v for k, v in J(b).items() if k != "timestamp"},
            "hardware_info": st["hardware_info"],
            "statistics": {k: v for k, v in stats.items() if not k.startswith("runtime")}}


def engine_run(ctx, op):
    e, cb = ctx["e"], ctx["cb"]
    n = op["op"]
    if n == "set_current":
        return e.set_pack_current(op["value"])
    if n == "set_target":
        e.target_pack_current = op["value"]
        return None
    if n == "steps":
        return record_steps(ctx, op["n"], op["dt"])
    if n == "run_for":
        s = e.run_for(op["duration"], op["dt"]) if "dt" in op else e.run_for(op["duration"])
        return {"count": len(s), "samples": s}
    if n == "set_cell":
        return e.hardware.set_cell_state(op["id"], op["state"])
    if n == "reset_fault":
        r = e.bms_controller.reset_fault()
        return {"result": r, "extras": extras(e), "state": e.bms_controller.state.value}
    if n == "set_ambient":
        e.hardware.ambient_temperature = op["value"]
        return None
    if n == "fault_steps":
        inj = FaultInjector()
        for f in op["faults"]:
            inj.inject_fault(dm.fault_from(f))
        cid = op["cell"]
        c0 = e.hardware.get_cell_state(cid)
        base = {k: c0[k] for k in ("voltage", "current", "temperature", "internal_resistance", "capacity")}

        def before(_k):
            e.hardware.set_cell_state(cid, inj.apply_faults(base, e.simulation_time))

        return record_steps(ctx, op["n"], op["dt"], before)
    if n == "charging_profile":
        return e.set_charging_profile(dm.mk_charge_profile(op["profile"]))
    if n == "discharging_profile":
        return e.set_discharging_profile(dm.mk_discharge_profile(op["profile"]))
    if n == "status":
        return status_dict(e)
    if n == "flags":
        if op["action"] == "start":
            # start_simulation() also starts the wall-clock thread, which would step the engine behind our back.
            # Only its state assignments are reproduced here; the C++ port keeps exactly that state.
            if not e.simulation_running:
                e.simulation_running, e.simulation_paused, e.simulation_time = True, False, 0.0
                e.start_time = 1.0
                e.control_loop_running = True
        else:
            getattr(e, op["action"] + "_simulation")()
        return {"running": e.simulation_running, "paused": e.simulation_paused, "time": e.simulation_time,
                "loop": e.control_loop_running, "start_time_set": e.start_time is not None}
    if n == "callbacks":
        out = {"state": cb["state"], "fault": cb["fault"], "status_called": cb["status"] > 0}
        cb["state"], cb["fault"], cb["status"] = [], [], 0
        return out
    if n == "close":
        e.close()
        return status_dict(e)
    if n == "attrs":
        return {"control_loop_frequency": e.control_loop_frequency, "time_step": e.time_step,
                "simulation_time": e.simulation_time, "target_pack_current": e.target_pack_current,
                "status_update_interval": e.status_update_interval, "has_logger": e.data_logger is not None,
                "has_simulator": e.charge_discharge_simulator is not None}
    if n == "log_rows":
        rows = [{k: v for k, v in r.items() if k != "timestamp"} for r in e.data_logger.get_log_data()]
        return rows
    raise KeyError(n)


def pk(series=4, parallel=1, cap=50.0, chem="NMC", soc=None, **kw):
    d = {"cells_in_series": series, "cells_in_parallel": parallel, "nominal_capacity": cap, "chemistry": chem}
    if soc is not None:
        d["initial_soc"] = soc
    d.update(kw)
    return d


def steps(n, dt=1.0):
    return {"op": "steps", "n": n, "dt": dt}


def gen_engine():
    add("engine", "half_hour_at_1c_8_cells", engine_setup, engine_run, {"pack": pk(8, soc=100.0)},
        [{"op": "set_current", "value": 50.0}, steps(1800), {"op": "status"}, {"op": "callbacks"}])
    add("engine", "charge_25A", engine_setup, engine_run, {"pack": pk(4, soc=50.0)},
        [{"op": "set_current", "value": -25.0}, steps(200, 3.0), {"op": "callbacks"}])
    add("engine", "over_current_discharge_150A", engine_setup, engine_run, {"pack": pk(4, soc=50.0)},
        [{"op": "set_current", "value": 150.0}, steps(30, 0.1), {"op": "callbacks"}, {"op": "reset_fault"},
         {"op": "set_current", "value": 0.0}, steps(3, 0.1), {"op": "reset_fault"}, steps(3, 0.1)])
    add("engine", "over_current_charge_80A", engine_setup, engine_run, {"pack": pk(4, soc=50.0)},
        [{"op": "set_current", "value": -80.0}, steps(30, 0.1), {"op": "callbacks"}])
    add("engine", "load_step_0_to_95A_is_not_a_short", engine_setup, engine_run, {"pack": pk(4, soc=100.0)},
        [{"op": "set_current", "value": 95.0}, steps(200, 0.01), {"op": "callbacks"}])
    add("engine", "load_step_to_101A_at_10ms_is_a_short", engine_setup, engine_run, {"pack": pk(4, soc=100.0)},
        [{"op": "set_current", "value": 101.0}, steps(10, 0.001), {"op": "callbacks"}])
    add("engine", "no_current_without_permission", engine_setup, engine_run, {"pack": pk(4, soc=100.0)},
        [{"op": "set_current", "value": 0.0}, {"op": "set_target", "value": 50.0}, steps(5)])
    add("engine", "overheat_trip_refused_then_accepted_reset", engine_setup, engine_run, {"pack": pk(4, soc=100.0)},
        [{"op": "set_current", "value": 25.0}, steps(5),
         {"op": "set_cell", "id": 3, "state": {"temperature": 273.15 + 65}}, steps(2), {"op": "reset_fault"},
         {"op": "set_cell", "id": 3, "state": {"temperature": 273.15 + 30}}, steps(2), {"op": "reset_fault"},
         {"op": "set_current", "value": 25.0}, steps(2), {"op": "callbacks"}, {"op": "status"}])
    add("engine", "discharge_past_empty", engine_setup, engine_run, {"pack": pk(4, soc=3.0)},
        [{"op": "set_current", "value": 50.0}, steps(200, 2.0), {"op": "callbacks"}])
    add("engine", "charge_past_full", engine_setup, engine_run, {"pack": pk(4, soc=99.0)},
        [{"op": "set_current", "value": -25.0}, steps(200, 3.0), {"op": "callbacks"}])
    spread = [68.5, 71.5, 70.0, 70.4]
    add("engine", "balancing_3_percent_spread_at_rest_6_hours", engine_setup, engine_run, {"pack": pk(4, soc=70.0)},
        [{"op": "set_cell", "id": i, "state": {"soc": s_}} for i, s_ in enumerate(spread)]
        + [{"op": "set_current", "value": 0.0}, steps(360, 60.0), {"op": "callbacks"}])
    add("engine", "internal_short_drains_one_cell", engine_setup, engine_run, {"pack": pk(4, soc=60.0)},
        [{"op": "set_cell", "id": 2, "state": {"leak_current": 10.0}}, {"op": "set_current", "value": 0.0}, steps(200, 6.0)])
    add("engine", "capacity_fade_on_one_cell", engine_setup, engine_run, {"pack": pk(4, soc=90.0)},
        [{"op": "set_cell", "id": 1, "state": {"capacity": 35.0}}, {"op": "set_current", "value": 40.0}, steps(200, 4.5)])
    for ft, sev, n in (("cell_short", 0.5, 60), ("cell_open", 1.0, 60), ("overvoltage", 1.0, 60),
                       ("undervoltage", 1.0, 60), ("overcurrent", 1.0, 60), ("overtemperature", 0.5, 60),
                       ("internal_resistance_increase", 0.5, 60), ("capacity_degradation", 0.5, 60),
                       ("thermal_runaway", 0.5, 20), ("connection_failure", 0.01, 60)):
        add("engine", f"fault_injector_{ft}", engine_setup, engine_run, {"pack": pk(4, soc=80.0)},
            [{"op": "set_current", "value": 25.0}, {"op": "fault_steps", "faults": [{"type": ft, "severity": sev}],
                                                    "cell": 1, "n": n, "dt": 1.0}, {"op": "callbacks"}])
    add("engine", "mixed_profile_lfp_4s2p", engine_setup, engine_run,
        {"pack": pk(4, 2, 20.0, "LFP", 60.0), "bms_config": {"soc_estimation": {"method": "KALMAN_FILTER"}}},
        [{"op": "set_current", "value": 0.0}, steps(60), {"op": "set_current", "value": 30.0}, steps(200),
         {"op": "set_current", "value": -20.0}, steps(200), {"op": "set_current", "value": 0.0}, steps(60),
         {"op": "set_current", "value": 60.0}, steps(120, 0.5), {"op": "set_ambient", "value": 313.15},
         {"op": "set_current", "value": 150.0}, steps(10, 0.1), {"op": "reset_fault"}, {"op": "set_current", "value": 0.0},
         steps(10), {"op": "reset_fault"}, {"op": "set_current", "value": -15.0}, steps(100), {"op": "callbacks"}, {"op": "status"}])
    add("engine", "coulomb_counting_nca_run", engine_setup, engine_run,
        {"pack": pk(3, 1, 40.0, "NCA", 85.0), "bms_config": {"soc_estimation": {"method": "COULOMB_COUNTING"},
                                                              "balancing": {"enabled": False}}},
        [{"op": "set_current", "value": 40.0}, steps(150), {"op": "set_current", "value": -10.0}, steps(100)])
    add("engine", "charging_profile_cc_cv", engine_setup, engine_run, {"pack": pk(4, soc=80.0)},
        [{"op": "charging_profile", "profile": {"mode": "cc_cv", "cc_current": 0.5, "cv_voltage": 4.2, "termination_current": 0.05}},
         {"op": "set_current", "value": -1.0}, steps(200, 3.0), {"op": "attrs"}, {"op": "callbacks"}])
    add("engine", "charging_profile_constant_current_hot_cell_stops", engine_setup, engine_run, {"pack": pk(4, soc=60.0)},
        [{"op": "charging_profile", "profile": {"mode": "constant_current", "cc_current": 0.4, "temperature_limit": 40.0}},
         steps(30), {"op": "set_cell", "id": 0, "state": {"temperature": 273.15 + 41.0}}, steps(5),
         {"op": "set_cell", "id": 0, "state": {"temperature": 273.15 + 25.0}}, steps(30)])
    add("engine", "discharging_profile_constant_power", engine_setup, engine_run, {"pack": pk(4, soc=90.0)},
        [{"op": "discharging_profile", "profile": {"mode": "constant_power", "power": 150.0}}, {"op": "set_current", "value": 1.0},
         steps(200, 3.0)])
    add("engine", "discharging_profile_pulse_quarter_second_steps", engine_setup, engine_run, {"pack": pk(4, soc=90.0)},
        [{"op": "discharging_profile", "profile": {"mode": "pulse_discharging", "current": 0.5}}, {"op": "set_current", "value": 1.0},
         steps(200, 0.25)])
    add("engine", "discharging_profile_load_profile_defaults_to_1c", engine_setup, engine_run, {"pack": pk(4, soc=90.0)},
        [{"op": "discharging_profile", "profile": {"mode": "load_profile"}}, {"op": "set_current", "value": 1.0}, steps(60)])
    add("engine", "discharging_profile_constant_current_stops_at_cutoff", engine_setup, engine_run, {"pack": pk(4, soc=12.0)},
        [{"op": "discharging_profile", "profile": {"mode": "constant_current", "current": 1.0, "min_voltage": 3.3}},
         {"op": "set_current", "value": 1.0}, steps(200, 1.5)])
    add("engine", "discharging_profile_after_charging_profile_raises", engine_setup, engine_run, {"pack": pk(4, soc=70.0)},
        [{"op": "charging_profile", "profile": {"mode": "constant_current", "cc_current": 0.2}}, steps(3),
         {"op": "discharging_profile", "profile": {"mode": "constant_current", "current": 0.2}}, steps(1), {"op": "attrs"}])
    add("engine", "run_for_rounds_the_step_count_half_to_even", engine_setup, engine_run, {"pack": pk(4, soc=90.0)},
        [{"op": "set_current", "value": 20.0}] + [{"op": "run_for", "duration": d, "dt": dt} for d, dt in
                                                   [(2.5, 1.0), (0.5, 1.0), (1.5, 1.0), (3.4999, 1.0), (1.0, 0.3), (0.0, 1.0), (-3.0, 1.0),
                                                    (10.0, 2.5), (5.0, 2.0)]] + [{"op": "run_for", "duration": 3}])
    add("engine", "flags_status_and_close", engine_setup, engine_run, {"pack": pk(4, soc=90.0)},
        [{"op": "attrs"}, {"op": "status"}, {"op": "flags", "action": "pause"}, {"op": "flags", "action": "start"}, steps(3),
         {"op": "flags", "action": "start"}, {"op": "flags", "action": "pause"}, steps(2), {"op": "flags", "action": "resume"},
         {"op": "status"}, {"op": "flags", "action": "stop"}, {"op": "close"}, steps(2), {"op": "status"}])
    add("engine", "simulation_config_loop_frequency", engine_setup, engine_run,
        {"pack": pk(4, soc=90.0), "simulation_config": {"control_loop_frequency": 25.0, "logging": {"enabled": False}}},
        [{"op": "attrs"}])
    add("engine", "logging_every_second_csv", engine_setup, engine_run,
        {"pack": pk(4, soc=90.0), "name_tag": "engine_csv",
         "simulation_config": {"logging": {"enabled": True, "log_format": "csv", "log_interval": 1.0}}},
        [{"op": "attrs"}, {"op": "set_current", "value": 30.0}, steps(10, 0.25), steps(6, 0.5), {"op": "log_rows"}])
    add("engine", "logging_every_two_and_a_half_seconds_json", engine_setup, engine_run,
        {"pack": pk(4, soc=90.0), "name_tag": "engine_json",
         "simulation_config": {"logging": {"enabled": True, "log_format": "JSON", "log_interval": 2.5}}},
        [{"op": "set_current", "value": 30.0}, steps(30, 0.5), {"op": "log_rows"}, {"op": "close"}])


# ====================================================================== data_logger
def logger_setup(s):
    d = os.path.join(TMP, s["tag"])
    return {"l": DataLogger(d, s["format"]), "dir": d}


def read_csv(path, strip=False):
    with open(path, newline="") as f:
        rows = list(csv.reader(f))
    if strip:   # wall-clock timestamps differ from run to run
        rows = [r[1:] for r in rows]
    return {"header": rows[0], "rows": [[float(x) for x in r] for r in rows[1:]]}


def read_json(path, strip=False):
    with open(path) as f:
        data = json.load(f)
    return [{k: v for k, v in r.items() if k != "timestamp"} for r in data] if strip else data


def logger_run(ctx, op):
    lg = ctx["l"]
    n = op["op"]
    if n == "log":
        return lg.log(op["data"], op["timestamp"]) if "timestamp" in op else lg.log(op["data"])
    if n == "log_batch":
        return lg.log_batch(op["data"])
    if n == "log_pack_data":
        p = BatteryPack(op["series"], 1)
        for i in range(op["series"]):
            p.update_cell_state(i, 0, 3.6 + 0.01 * i, 50 + i, 300.0 + i, 5.0)
        return lg.log_pack_data(p.get_pack_statistics(), op["time"])
    if n == "get":
        rows = lg.get_log_data()
        return [{k: v for k, v in r.items() if k != "timestamp"} for r in rows] if op.get("strip") else rows
    if n == "clear":
        return lg.clear()
    if n == "close":
        return lg.close()
    if n == "file_csv":
        return read_csv(lg.log_filename, op.get("strip"))
    if n == "file_json":
        return read_json(lg.log_filename, op.get("strip"))
    if n == "export_csv":
        path = os.path.join(ctx["dir"], "export.csv")
        lg.export_to_csv(path)
        return read_csv(path, op.get("strip"))
    if n == "export_json":
        path = os.path.join(ctx["dir"], "export.json")
        lg.export_to_json(path)
        return read_json(path, op.get("strip"))
    if n == "export_default_csv":
        lg.export_to_csv()
        path = lg.log_filename.replace(f".{lg.log_format}", ".csv")
        return {"same_file": path == lg.log_filename, "data": read_csv(path, op.get("strip"))}
    if n == "export_default_json":
        lg.export_to_json()
        path = lg.log_filename.replace(f".{lg.log_format}", ".json")
        return {"same_file": path == lg.log_filename, "data": read_json(path, op.get("strip"))}
    if n == "attrs":
        return {"log_format": lg.log_format, "fieldnames": lg.fieldnames, "ext": os.path.splitext(lg.log_filename)[1],
                "prefix_ok": os.path.basename(lg.log_filename).startswith("bms_simulation_")}
    raise KeyError(n)


def gen_logger():
    full = {"time": 1.0, "voltage": 48.5, "current": 12.25, "soc": 77.5, "soh": 99.0, "temperature": 301.5, "power": 594.125,
            "energy": 3.5}
    ts = lambda i: 1.7e9 + i * 0.5  # noqa: E731
    add("data_logger", "csv_log_defaults_for_missing_keys", logger_setup, logger_run, {"tag": "lg1", "format": "csv"},
        [{"op": "attrs"}, {"op": "file_csv"}, {"op": "log", "data": {}, "timestamp": ts(0)},
         {"op": "log", "data": {"time": 2.0, "voltage": 40.0}, "timestamp": ts(1)},
         {"op": "log", "data": full, "timestamp": ts(2)}, {"op": "get"}, {"op": "file_csv"}])
    add("data_logger", "json_log_rewrites_the_file", logger_setup, logger_run, {"tag": "lg2", "format": "json"},
        [{"op": "attrs"}, {"op": "log", "data": full, "timestamp": ts(0)}, {"op": "file_json"},
         {"op": "log", "data": {"time": 5.0}, "timestamp": ts(1)}, {"op": "file_json"}, {"op": "close"}, {"op": "file_json"}])
    add("data_logger", "log_batch_and_exports", logger_setup, logger_run, {"tag": "lg3", "format": "csv"},
        [{"op": "log", "data": full, "timestamp": ts(0)}, {"op": "log_batch", "data": [full, {"time": 9.0}, {}]},
         {"op": "export_csv", "strip": True}, {"op": "export_json", "strip": True},
         {"op": "export_default_csv", "strip": True}, {"op": "export_default_json", "strip": True}])
    add("data_logger", "log_pack_data_uses_the_statistics", logger_setup, logger_run, {"tag": "lg4", "format": "csv"},
        [{"op": "log_pack_data", "series": 4, "time": 12.5}, {"op": "log_pack_data", "series": 1, "time": 13.5},
         {"op": "get", "strip": True}, {"op": "file_csv", "strip": True}])
    add("data_logger", "clear_rewrites_the_csv_header", logger_setup, logger_run, {"tag": "lg5", "format": "csv"},
        [{"op": "log", "data": full, "timestamp": ts(0)}, {"op": "log", "data": full, "timestamp": ts(1)}, {"op": "file_csv"},
         {"op": "clear"}, {"op": "get"}, {"op": "file_csv"}, {"op": "log", "data": {"time": 3.0}, "timestamp": ts(2)}, {"op": "file_csv"}])
    add("data_logger", "clear_on_a_json_logger", logger_setup, logger_run, {"tag": "lg6", "format": "json"},
        [{"op": "log", "data": full, "timestamp": ts(0)}, {"op": "clear"}, {"op": "get"}, {"op": "export_json"}])
    add("data_logger", "upper_case_format_name", logger_setup, logger_run, {"tag": "lg7", "format": "CSV"},
        [{"op": "attrs"}, {"op": "log", "data": full, "timestamp": ts(0)}, {"op": "file_csv"}])
    add("data_logger", "file_is_created_at_once_and_empty_json_exports", logger_setup, logger_run, {"tag": "lg8", "format": "csv"},
        [{"op": "file_csv"}, {"op": "export_json"}, {"op": "export_csv"}])
    add("data_logger", "many_rows_keep_their_order", logger_setup, logger_run, {"tag": "lg9", "format": "csv"},
        [{"op": "log", "data": {"time": float(i), "voltage": 3.0 + i * 0.001, "soc": 100 - i / 3.0}, "timestamp": ts(i)}
         for i in range(60)] + [{"op": "get"}, {"op": "file_csv"}])
    add("data_logger", "unusual_numbers_survive_the_file", logger_setup, logger_run, {"tag": "lg10", "format": "csv"},
        [{"op": "log", "data": {"time": 1e-7, "voltage": 123456789.123456, "current": -0.0, "soc": 1e22, "power": 2.5e-300,
                                 "energy": 0.1 + 0.2}, "timestamp": 1700000000.123456}, {"op": "get"}, {"op": "file_csv"}])


# ====================================================================== PackSession (gaia.api)
BASE = {"sensor_noise": False, "cell_variation": {}}


def ps_setup(_s):
    api.STATE.clear()
    return {}


KEEP = {"time", "state", "pack_current", "pack_voltage", "soc_estimated", "soc_true"}


def ps_run(_ctx, op):
    n = op["op"]
    body = op.get("body", {})
    if n == "reset":
        r = api.pack_reset({**BASE, **body})
    elif n == "command":
        r = api.pack_command(body)
    elif n == "step":
        r = api.pack_step(body)
    elif n == "state":
        r = api.pack_state()
    elif n == "fault":
        r = api.pack_fault(body)
    elif n == "reset_fault":
        r = api.pack_reset_fault()
    elif n == "info":
        i = api.info()
        return {k: i[k] for k in ("chemistries", "models", "faults")}
    elif n == "events":
        return list(api.STATE["pack"]["events"])
    elif n == "history_len":
        return len(api.STATE["pack"]["history"])
    else:
        raise KeyError(n)
    if "keep" in op:
        r = {k: r[k] for k in op["keep"]}
    elif not op.get("history") and "history" in r:
        r = {k: v for k, v in r.items() if k != "history"}    # kept small: the history is compared where "history": True
    return r


def gen_pack_session():
    sec = lambda s_, **kw: {"op": "step", "body": {"seconds": s_}, **kw}  # noqa: E731
    cmd = lambda i_, **kw: {"op": "command", "body": {"current": i_}, **kw}  # noqa: E731
    add("pack_session", "info", ps_setup, ps_run, {}, [{"op": "info"}])
    add("pack_session", "reset_default_geometry_without_noise", ps_setup, ps_run, {},
        [{"op": "reset", "body": {}}, {"op": "state"}, cmd(0.0), sec(1.0)])
    add("pack_session", "readme_flow_trip_refused_reset_heal_accepted_reset", ps_setup, ps_run, {},
        [{"op": "reset", "body": {"cells_in_series": 6, "seed": 1}}, cmd(50), sec(60), sec(60), {"op": "state"},
         {"op": "fault", "body": {"cell": 2, "kind": "overheat"}}] + [sec(1.0) for _ in range(3)]
        + [{"op": "reset_fault"}, {"op": "fault", "body": {"cell": 2, "kind": "heal"}}] + [sec(1.0) for _ in range(3)]
        + [{"op": "reset_fault"}, cmd(0.0), sec(5.0), sec(5.0), {"op": "state", "history": True}])
    add("pack_session", "each_step_of_a_discharge_one_second_at_a_time", ps_setup, ps_run, {},
        [{"op": "reset", "body": {"cells_in_series": 4, "initial_soc": 90.0}}, cmd(50.0)] + [sec(1.0) for _ in range(39)] + [sec(1.0, history=True)])
    add("pack_session", "internal_short_drains_a_cell_and_shows_as_leak", ps_setup, ps_run, {},
        [{"op": "reset", "body": {"cells_in_series": 4, "initial_soc": 60.0}}, {"op": "fault", "body": {"cell": 1, "kind": "short"}},
         sec(300.0), sec(300.0), {"op": "state", "history": True}, {"op": "fault", "body": {"cell": 1, "kind": "heal"}}, sec(10.0)])
    add("pack_session", "capacity_fade_fault", ps_setup, ps_run, {},
        [{"op": "reset", "body": {"cells_in_series": 4, "initial_soc": 90.0}}, {"op": "fault", "body": {"cell": 3, "kind": "fade"}},
         {"op": "fault", "body": {"cell": 3, "kind": "fade"}}, cmd(40.0), sec(300.0), {"op": "state"}])
    add("pack_session", "ambient_changes_through_the_command", ps_setup, ps_run, {},
        [{"op": "reset", "body": {"cells_in_series": 4, "initial_soc": 70.0, "ambient_temperature": 285.0}},
         {"op": "command", "body": {"current": 20.0, "ambient": 313.15}}, sec(300.0), sec(300.0),
         {"op": "command", "body": {"ambient": 290.0}}, sec(120.0), {"op": "state"}])
    add("pack_session", "step_seconds_are_clipped_and_rounded_half_to_even", ps_setup, ps_run, {},
        [{"op": "reset", "body": {"cells_in_series": 3, "initial_soc": 80.0}}, cmd(10.0)]
        + [sec(s_) for s_ in (0.05, 0.1, 0.5, 1.5, 2.5, 3.5, 0.3, 0.75, 7.0, 1000.0, -5.0)] + [{"op": "history_len"}])
    add("pack_session", "history_is_thinned_to_600_points_and_capped_at_4000", ps_setup, ps_run, {},
        [{"op": "reset", "body": {"cells_in_series": 2, "initial_soc": 95.0}}, cmd(5.0)]
        + [sec(600.0, keep=["time"]) for _ in range(3)] + [{"op": "history_len"}]
        + [sec(600.0, keep=["time"]) for _ in range(3)] + [sec(600.0, keep=["time", "history"]), {"op": "history_len"},
                                                            sec(600.0, keep=["time", "history"]), {"op": "history_len"},
                                                            {"op": "state", "keep": ["time", "history", "events"]}])
    add("pack_session", "events_dedupe_and_keep_the_last_forty", ps_setup, ps_run, {},
        [{"op": "reset", "body": {"cells_in_series": 3, "initial_soc": 70.0}}]
        + sum([[cmd(c_, keep=["time", "state"]), sec(2.0, keep=["time", "state"]), cmd(-c_, keep=["time", "state"]),
                sec(2.0, keep=["time", "state", "events"])] for c_ in (20.0, 30.0, 40.0)] * 8, [])
        + [{"op": "reset_fault"}, {"op": "reset_fault"}, {"op": "reset_fault"}, {"op": "events"}, {"op": "state"}])
    add("pack_session", "overcurrent_trip_event_and_latched_faults", ps_setup, ps_run, {},
        [{"op": "reset", "body": {"cells_in_series": 4, "initial_soc": 50.0}}, cmd(150.0), sec(3.0), {"op": "events"},
         {"op": "state"}, {"op": "reset_fault"}, cmd(0.0), sec(1.0), {"op": "reset_fault"}, {"op": "events"}])
    add("pack_session", "overheat_during_a_discharge_request", ps_setup, ps_run, {},
        [{"op": "reset", "body": {"cells_in_series": 4, "initial_soc": 50.0}}, cmd(150.0),
         {"op": "fault", "body": {"cell": 0, "kind": "overheat"}}, sec(2.0), {"op": "events"}, {"op": "state"}])
    add("pack_session", "lfp_4s2p_charging", ps_setup, ps_run, {},
        [{"op": "reset", "body": {"cells_in_series": 4, "cells_in_parallel": 2, "chemistry": "LFP", "nominal_capacity": 20.0,
                                  "initial_soc": 30.0}}, cmd(-20.0), sec(60.0), sec(60.0), sec(60.0), {"op": "state"}])
    add("pack_session", "nca_with_initial_temperature_and_balance_current", ps_setup, ps_run, {},
        [{"op": "reset", "body": {"cells_in_series": 3, "chemistry": "NCA", "nominal_capacity": 40.0, "initial_temperature": 310.0,
                                  "balance_current": 0.3, "initial_soc": 55.0}}, sec(120.0), {"op": "state"}])
    add("pack_session", "reset_clips_cells_in_series", ps_setup, ps_run, {},
        [{"op": "reset", "body": {"cells_in_series": 0}, "keep": ["config", "cells"]},
         {"op": "reset", "body": {"cells_in_series": 30}, "keep": ["config", "cells"]},
         {"op": "reset", "body": {"cells_in_series": 24}, "keep": ["config", "cells"]},
         {"op": "reset", "body": {"cells_in_series": -4}, "keep": ["config", "cells"]}])
    add("pack_session", "unknown_fault_and_cell_out_of_range", ps_setup, ps_run, {},
        [{"op": "reset", "body": {"cells_in_series": 3}}, {"op": "fault", "body": {"cell": 0, "kind": "explode"}},
         {"op": "fault", "body": {"cell": 3, "kind": "overheat"}}, {"op": "fault", "body": {"cell": 99, "kind": "heal"}},
         {"op": "events"}, {"op": "state", "keep": ["faults", "latched", "events"]}])
    add("pack_session", "negative_cell_index_reads_the_last_cell_but_changes_nothing", ps_setup, ps_run, {},
        [{"op": "reset", "body": {"cells_in_series": 3}}, {"op": "fault", "body": {"cell": -1, "kind": "overheat"}},
         {"op": "state"}, {"op": "fault", "body": {"cell": -3, "kind": "short"}}, {"op": "fault", "body": {"cell": -4, "kind": "short"}},
         {"op": "events"}])
    add("pack_session", "reset_fault_on_a_healthy_pack_is_refused_and_deduplicated", ps_setup, ps_run, {},
        [{"op": "reset", "body": {"cells_in_series": 3}}, {"op": "reset_fault"}, {"op": "reset_fault"}, {"op": "events"},
         {"op": "state"}])
    add("pack_session", "a_new_reset_starts_from_scratch", ps_setup, ps_run, {},
        [{"op": "reset", "body": {"cells_in_series": 3, "initial_soc": 90.0}}, cmd(50.0), sec(30.0),
         {"op": "fault", "body": {"cell": 0, "kind": "short"}}, {"op": "history_len"},
         {"op": "reset", "body": {"cells_in_series": 5, "initial_soc": 40.0}}, {"op": "history_len"}, {"op": "events"},
         {"op": "state"}])
    add("pack_session", "command_without_current_means_rest", ps_setup, ps_run, {},
        [{"op": "reset", "body": {"cells_in_series": 3, "initial_soc": 90.0}}, cmd(50.0), sec(5.0),
         {"op": "command", "body": {"ambient": 300.0}}, sec(5.0), {"op": "state"}])
    add("pack_session", "balancing_through_the_session", ps_setup, ps_run, {},
        [{"op": "reset", "body": {"cells_in_series": 4, "initial_soc": 70.0}},
         {"op": "fault", "body": {"cell": 0, "kind": "short"}}, sec(600.0, keep=["time", "cells"]), {"op": "fault", "body": {"cell": 0, "kind": "heal"}},
         sec(600.0, keep=["time", "cells", "soc_true", "soc_estimated"]), sec(600.0, keep=["time", "cells"]), {"op": "state"}])


def main():
    try:
        gen_engine()
        gen_logger()
        gen_pack_session()
    finally:
        shutil.rmtree(TMP, ignore_errors=True)
    counts = {}
    for s in SCENARIOS:
        counts[s["module"]] = counts.get(s["module"], 0) + 1
    out = {"meta": {"generator": "tests/golden/dump_sim.py", "numpy": np.__version__, "scenarios": counts}, "scenarios": SCENARIOS}
    path = os.path.join(HERE, "sim.json")
    with open(path, "w") as f:
        json.dump(out, f, separators=(",", ":"), allow_nan=False)
    print("wrote", path, os.path.getsize(path), "bytes")
    print(counts)


if __name__ == "__main__":
    main()
