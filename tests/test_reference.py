"""Checks the recorded PyBaMM reference traces and the equivalent-circuit prototype. Needs only numpy (and pytest):
PyBaMM is not imported, the ECM is replayed from the CSV files.

    python -m pytest -q -p no:cacheprovider tests/test_reference.py
"""
import hashlib
import json
import os
import sys

import numpy as np
import pytest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "reference"))
import ecm  # noqa: E402

REF = os.path.join(ROOT, "data", "reference")
ECM_DIR = os.path.join(ROOT, "data", "ecm")
CHEMS = ("nmc", "lfp", "nca")
GAIA_COLUMNS = ["t_s", "current_a", "voltage_v", "soc_pct", "temperature_k"]


def manifest():
    with open(os.path.join(REF, "manifest.json")) as f:
        return json.load(f)


def read_csv(path):
    with open(path) as f:
        header = f.readline().strip().split(",")
    return header, np.loadtxt(path, delimiter=",", skiprows=1, ndmin=2)


def trace(chem, stem):
    header, data = read_csv(os.path.join(REF, f"{chem}_{stem}.csv"))
    return dict(zip(header, data.T))


def test_manifest_matches_files():
    m = manifest()
    entries = m["files"] + m.get("ecm_files", [])
    assert entries, "empty manifest"
    names = {e["file"] for e in entries}
    on_disk = {f for f in os.listdir(REF) if f.endswith(".csv")}
    assert names == on_disk, (names ^ on_disk)
    for e in entries:
        path = os.path.join(REF, e["file"])
        header, data = read_csv(path)
        assert header == e["columns"], e["file"]
        assert len(data) == e["rows"], e["file"]
        assert np.all(np.diff(data[:, 0]) > 0), f"time not increasing in {e['file']}"
        assert np.all(np.isfinite(data)), e["file"]
        with open(path, "rb") as f:
            assert hashlib.sha256(f.read()).hexdigest() == e["sha256"], e["file"]
        if e.get("trace") in ("a", "b", "c", "e"):
            assert e["rows"] <= 1000, e["file"]
    for chem in ("NMC", "LFP", "NCA"):               # every wanted trace exists or is listed as skipped
        have = {e["file"] for e in m["files"] if e["chemistry"] == chem}
        skipped = {s["trace"] for s in m["skipped"] if s["chemistry"] == chem}
        wanted = {"cc_0p5C_iso", "cc_1C_iso", "cc_2C_iso", "cc_1C_thermal", "cc_2C_thermal", "dfn_1C_iso",
                  "pulse_1C", "charge_0p5C", "benchmark"}
        for stem in wanted:
            assert (f"{chem.lower()}_{stem}.csv" in have) != (stem in skipped), (chem, stem)
    for s in m["skipped"]:
        assert s["reason"], s


def test_trace_physics():
    """Cheap sanity of the recorded data: discharge ends at the cut-off voltage, current sign, SOC falls."""
    p = {"nmc": 2.5, "lfp": 2.0, "nca": 2.7}
    for chem in CHEMS:
        t = trace(chem, "cc_1C_iso")
        assert abs(t["voltage_v"][-1] - p[chem]) < 1e-3
        assert np.all(t["current_a"] > 0) and np.all(np.diff(t["soc_pct"]) < 0)
        assert t["soc_pct"][0] == pytest.approx(100.0, abs=1e-4)
        c = trace(chem, "charge_0p5C")
        assert np.all(c["current_a"] < 0) and c["t_s"][0] == 0.0
        b = trace(chem, "benchmark")
        assert len(b["t_s"]) == 2700 and {"meas_current_a", "est_aekf_pct"} <= set(b)


def ecm_params(chem):
    return ecm.load_params(os.path.join(ECM_DIR, f"{chem}.json"), os.path.join(ROOT, "data", f"ocv_{chem}.csv"))


@pytest.mark.parametrize("chem", CHEMS)
def test_ecm_prototype_reproduces_stored_traces(chem):
    p = ecm_params(chem)
    assert len(p["r0_ohm"]) == 11 and list(p["r0_soc_pct"]) == list(range(0, 101, 10))
    for stem, ecm_name in (("benchmark", "ecm_benchmark"), ("cc_1C_iso", "ecm_1c")):
        ref = trace(chem, stem)
        out = ecm.simulate(p, ref["t_s"], ref["current_a"], soc0_pct=ref["soc_pct"][0])
        stored = trace(chem, ecm_name)
        assert np.allclose(stored["t_s"], ref["t_s"], atol=0) and np.allclose(stored["current_a"], ref["current_a"], atol=0)
        assert np.max(np.abs(stored["voltage_v"] - out["voltage_v"])) < 1e-9
        assert np.max(np.abs(stored["soc_pct"] - out["soc_pct"])) < 1e-9


@pytest.mark.parametrize("chem", CHEMS)
def test_stated_errors_are_reproduced(chem):
    """Replay every recorded trace with the stored parameters and compare with data/ecm/fit_report.json."""
    with open(os.path.join(ECM_DIR, "fit_report.json")) as f:
        rep = json.load(f)["chemistries"][chem.upper()]["traces"]
    p = ecm_params(chem)
    assert rep, "no traces in the report"
    for stem, stated in rep.items():
        ref = trace(chem, stem)
        thermal = stated.get("temp_rms_k") is not None
        out = ecm.simulate(p, ref["t_s"], ref["current_a"], soc0_pct=ref["soc_pct"][0], thermal=thermal,
                           t0_k=ref["temperature_k"][0])
        got = ecm.error_summary(out["voltage_v"], ref["voltage_v"], ref["soc_pct"],
                                out.get("temperature_k"), ref["temperature_k"] if thermal else None)
        for key, value in got.items():
            assert value == pytest.approx(stated[key], abs=1e-6), (chem, stem, key)
    # the ECM json carries the same error summary as the report
    with open(os.path.join(ECM_DIR, f"{chem}.json")) as f:
        assert json.load(f)["errors"] == rep


def test_ecm_prototype_self_check():
    import subprocess
    out = subprocess.run([sys.executable, os.path.join(ROOT, "reference", "ecm.py")], capture_output=True, text=True)
    assert out.returncode == 0 and "passed" in out.stdout, out.stderr
