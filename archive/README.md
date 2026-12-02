# Archive

The Python implementation of GAIA, its browser studio and its MATLAB bridge, as they were before
the C++ rewrite in December 2026. It stays here as the reference: the numbers the C++ tests
compare against (`tests/golden/*.json`) are generated from this code.

| Folder | Content |
|---|---|
| `python/gaia` | the package: PyBaMM cell model, pack, BMS, engine, REST API and the browser studio |
| `python/tests` | its pytest suite (29 tests, one more needs XiLoop) |
| `python/examples` | the pack demo and the XiLoop charger test plan |
| `python/tools` | the scripts that made the earlier README figures and studio screenshots |
| `matlab` | `GaiaPack`, the `GaiaBMS` Simulink block and their setup, which call the Python package |

The earlier logo, README figures and studio screenshots were removed from the repository,
including the logo of the browser studio. They remain in the git history before the C++ rewrite.

Run the reference tests. They need Python 3.9 to 3.12 with numpy, scipy, pandas, pytest and
PyBaMM. Use PyBaMM 26.9.0.0: the pinned test limits were set with it, and with 26.11.0.1 the NMC
benchmark test fails.

    cd archive/python
    python -m pytest -q

Regenerate the golden numbers, from the repository root:

    python tests/golden/dump_model.py
    python tests/golden/dump_sim.py

Both files are reproduced byte for byte.

## Known defect in this code: the chemistry labels

`gaia/battery_model.py` takes the first PyBaMM parameter set that loads for a chemistry label.
For "NMC" that is Ai2020 and for "LFP" it is Marquis2019, and both are LiCoO2 cells. The OCV
tables in `python/gaia/data` were generated that way, so the "LFP" table runs from 3.47 V to
3.85 V. The package is left as it was. The corrected data lives in the top-level `data` folder
(Chen2020 for NMC, Prada2013 for LFP, NCA_Kim2011 for NCA) and is what the C++ program reads.

The MATLAB bridge and the XiLoop plant work only with this Python package. They have no C++
counterpart yet.
