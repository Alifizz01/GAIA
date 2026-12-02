# GAIA Studio: every view

This page shows the views of GAIA Studio, one image per view. Every image is made by the program itself (the program saves its own window, nothing is drawn or retouched) through `tools\make_screenshots.ps1`. To regenerate all of them, run `powershell -NoProfile -ExecutionPolicy Bypass -File tools\make_screenshots.ps1`, and add `-Exe <path to gaia_studio.exe>` if the program is not at `build\app\gaia_studio.exe`. The pack in the System and Pack views is the BMS engine's own pack model (12 cells in series, 50 Ah cells by default). The load profiles are test inputs, not a standard drive cycle.

## Pack and BMS

![System view after a 50 A discharge](img/studio_system.png)

System view: the block diagram of load, contactors, pack, SOC estimator, balancing, protection and environment, with the four scopes below it. Result of a 50 A discharge for 600 s on the default 12s1p NMC pack: pack voltage 45.19 V, SOC 62.8 %, energy out 384.6 Wh.

![System view during the drive profile](img/studio_drive.png)

System view with the drive load profile for 900 s. The current scope axis spans -100 A to 100 A, and at the end of the run the pack voltage is 46.27 V, SOC 63.9 % and the energy counters read 411.3 Wh out and 51.8 Wh in.

![System view during the pulsed profile](img/studio_pulsed.png)

System view with the pulsed load profile for 905 s. The current scope shows a regular pulse train, and at the end of the run the load is drawing 90.0 A, the pack voltage is 45.15 V, SOC is 65.7 % and the energy out is 315.0 Wh.

![System view while charging](img/studio_charge.png)

System view while charging: a current of -25 A (negative means charge) for 600 s. The charge contactor is closed, the discharge contactor is open, the BMS state is charging, the pack voltage is 49.48 V and SOC is 87.8 %.

![Pack view after a 50 A discharge](img/studio_pack.png)

Pack view, the per-cell table, after the same 50 A discharge for 600 s. Cell voltages run from 3.739 V (cell 1) to 3.798 V (cell 2), and the pack voltage is 45.19 V.

![Pack view with capacity fade on cell 3](img/studio_fade.png)

Pack view after capacity fade was injected on cell 3 and the pack was discharged at 50 A for 1800 s. Cell 3 shows a capacity of 34.64 Ah, a cell voltage of 3.126 V and a true SOC of 6.6 %, while the other cells show 48.64 Ah to 51.03 Ah.

![Pack view at an ambient temperature of -10 degC](img/studio_cold.png)

Pack view with the ambient temperature set to -10 degC and a 50 A discharge for 900 s. The cell temperatures are between 19.2 degC and 20.1 degC, the pack voltage is 44.33 V and SOC is 54.5 %.

![Pack view of a 16 cell LFP pack](img/studio_lfp_pack.png)

Pack view of a 16 cell LFP pack (16s1p, 50 Ah per cell, the default) after a 50 A discharge for 900 s. The pack voltage is 50.78 V, the cell voltages lie between 3.166 V and 3.185 V, and SOC is 54.7 %.

## Fault injection

![Pack view after an internal short on cell 4](img/studio_short.png)

An internal short on cell 4 with no load current, simulated for 3600 s. Cell 4 is marked red with leak "yes", a cell voltage of 3.801 V against about 4.0 V for the others, a true SOC of 58.6 % and an estimated SOC of 56.9 %. The status bar reads "protection alarm active".

![Pack view after an over-temperature trip](img/studio_trip.png)

A 50 A discharge for 300 s, then an overheat fault on cell 7, then 120 s more. Cell 7 is marked red at 63.5 degC, the status bar reads "TRIP: overtemperature", both contactors are open and the BMS state is emergency.

![System view after the same over-temperature trip](img/studio_trip_system.png)

The same over-temperature trip as above, shown on the System tab. The contactors block and the protection block are outlined red, the protection block reads "over-temp", the status bar reads "TRIP: overtemperature", and the hottest cell is 63.5 degC.

![System view after an over-current trip](img/studio_overcurrent.png)

A discharge of 150 A for 60 s, above the discharge limit of the BMS (100.0 A in the Property Inspector below). The contactors block and the protection block are outlined red, the protection block reads "over-current dsg", both contactors are open, the pack current is 0.0 A against 150.0 A requested, and the status bar reads "TRIP: overcurrent_discharge".

![Pack view with two refused fault resets in the Diagnostic Viewer](img/studio_reset_refused.png)

The over-temperature trip of cell 7 (63.4 degC, marked red), followed by Reset Fault twice while the cell is still hot, with the Diagnostic Viewer in front. It lists "fault reset refused: condition still present" at t = 420.1 s and again at t = 425.1 s, and the status bar reads "reset refused: condition still present".

![System view with the Diagnostic Viewer after a full fault cycle](img/studio_events.png)

A 50 A discharge with an over-temperature fault injected on cell 7 at t = 100.1 s, a refused reset at t = 220.1 s, the fault healed at t = 220.1 s and a second reset after 600 s more. The Diagnostic Viewer lists the state change idle to discharging (t = 2.1 s), the injected fault (Warning), the state change to emergency, the TRIP, the refused reset, the heal, and at t = 820.1 s "fault reset accepted" followed by emergency to idle and idle to discharging (t = 822.1 s).

## Property Inspector

![Inspector showing one cell](img/inspector_cell.png)

Property Inspector with Cell 5 selected after a 50 A discharge for 300 s. It lists a voltage of 3.874 V, a true SOC of 73.2 %, an estimated SOC of 73.3 %, a temperature of 26.3 degC and a capacity of 50.83 Ah.

![Inspector showing the SOC estimator](img/inspector_soc_estimator.png)

Property Inspector with the SOC estimator selected after a 50 A discharge for 300 s. The method is aekf, the mean SOC estimate is 71.2 % against a true mean of 71.1 %, and the largest cell error is 1.12 %.

![Inspector showing the contactors](img/inspector_contactors.png)

Property Inspector with the contactors selected during a 50 A discharge. The charge contactor reads open, the discharge contactor reads closed and the BMS state reads discharging.

![Inspector showing the load](img/inspector_load.png)

Property Inspector with the load selected during a 50 A discharge. The requested current and the pack current both read 50.0 A, and the profile base capacity reads 50.0 Ah.

![Inspector showing the environment](img/inspector_environment.png)

Property Inspector with the environment selected. It lists one value, the ambient temperature, which reads 25.0 degC.

![Inspector showing the protection thresholds](img/inspector_protection.png)

Property Inspector with the protection block selected after a 50 A discharge for 300 s. The thresholds include an overvoltage trip of 4.250 V, a discharge limit of 100.0 A, a charge limit of -50.0 A and an over-temp trip of 60.0 degC, and the live values read alarm level ok, 0 active faults and 0 latched faults.

![Inspector showing the balancing block](img/inspector_balancing.png)

Property Inspector with the balancing block selected after a 50 A discharge for 300 s. The method is passive with a SOC threshold of 2.0 % and a bleed current of 0.10 A, and the live values read 7 cells bleeding and an estimate spread of 5.70 %.

## Cell Lab

The Cell Lab runs a single cell, an equivalent-circuit model fitted to PyBaMM. The dashed curves are recorded PyBaMM reference traces. NMC is PyBaMM Chen2020 (5 Ah), LFP is Prada2013 (2.3 Ah) and NCA is NCA_Kim2011 (0.43 Ah).

![Cell Lab, NMC at three discharge rates](img/cell_lab_rates.png)

Cell Lab with NMC discharged at 0.5C, 1C and 2C against the recorded PyBaMM reference. The cell delivers 5.000 Ah, 5.000 Ah and 4.761 Ah, and the RMS error over 10 to 100 % is 8.8 mV, 8.8 mV and 6.9 mV.

![Cell Lab, three chemistries at 1C against depth of discharge](img/cell_lab_chemistries.png)

Cell Lab with NMC, LFP and NCA discharged at 1C, plotted against depth of discharge. The cells deliver 5.000 Ah (NMC), 1.942 Ah (LFP) and 0.430 Ah (NCA).

![Cell Lab, NMC at 1C and 2C with the thermal model](img/cell_lab_thermal.png)

Cell Lab with NMC discharged at 1C and 2C with the thermal model on, which adds a temperature plot under the voltage plot. The solid fitted curves follow the dashed recorded PyBaMM reference, the 2C temperature rises above 60 degC, and the RMS voltage error over 10 to 100 % is 19.8 mV at 1C and 60.1 mV at 2C.

![Cell Lab, three chemistries charged at 1C](img/cell_lab_charge.png)

Cell Lab with NMC, LFP and NCA charged at 1C. The table reads "no recorded reference for this rate" for all three, so there are no dashed curves. NMC stops at the 4.2 V cut-off after 2641.0 s with 3.668 Ah, and LFP stops at 3.6 V after 3063.0 s with 1.957 Ah.

![Cell Lab, LFP at three discharge rates](img/cell_lab_lfp_rates.png)

Cell Lab with LFP discharged at 0.5C, 1C and 2C against the recorded PyBaMM reference. The cell delivers 2.116 Ah, 1.942 Ah and 1.601 Ah, and the RMS error over 10 to 100 % is 8.2 mV, 9.4 mV and 7.0 mV. The Thermal box is greyed out, because the program refuses the thermal model for LFP.

## SOC Lab

The SOC Lab compares Coulomb counting, a Kalman filter and an adaptive EKF on a 2700 s test, starting from an initial guess of 80 %. The truth is either the recorded PyBaMM reference or the fitted cell.

![SOC Lab, NMC with recorded truth](img/soc_lab_nmc.png)

SOC Lab with NMC, recorded PyBaMM truth and the datasheet resistance (28.47 mOhm). The RMSE after 10 min is 21.42 % SOC for Coulomb counting, 5.33 % for the Kalman filter and 5.47 % for the adaptive EKF.

![SOC Lab, NMC with the old default resistance](img/soc_lab_nmc_default.png)

SOC Lab with NMC and recorded truth, but with the old default resistance of 12.00 mOhm assumed in the filters. The RMSE after 10 min rises to 14.44 % SOC for the Kalman filter and 14.12 % for the adaptive EKF, with final errors of 13.62 % and 12.05 %.

![SOC Lab, NMC with the fitted cell as truth](img/soc_lab_nmc_fitted.png)

SOC Lab with NMC and the fitted cell as truth, with the datasheet resistance. The RMSE after 10 min is 5.74 % SOC for the Kalman filter and 5.76 % for the adaptive EKF, with final errors of 3.70 % and 3.74 %.

![SOC Lab, LFP with recorded truth](img/soc_lab_lfp.png)

SOC Lab with LFP (2.3 Ah), recorded truth and the datasheet resistance (23.82 mOhm). The Kalman filter ends 15.49 % SOC from the truth and the adaptive EKF 14.68 %.

![SOC Lab, NCA with recorded truth](img/soc_lab_nca.png)

SOC Lab with NCA (0.43 Ah), recorded truth and the datasheet resistance (40.32 mOhm). The RMSE after 10 min is 2.27 % SOC for the Kalman filter and 2.25 % for the adaptive EKF, and the final errors are 2.03 % and 2.01 %.

## Toolstrip

![Cell Lab toolstrip tab with an empty page](img/tab_cell_lab.png)

The CELL LAB toolstrip tab on a fresh start. The controls show NMC, discharge, 1.00 C, thermal off and an ambient temperature of 25.0 degC, and the plot and the run table are empty.

![SOC Lab toolstrip tab with an empty page](img/tab_soc_lab.png)

The SOC LAB toolstrip tab on a fresh start. The controls show NMC, a duration of 2700 s, a voltage noise of 5.0 mV, a current noise of 2.0 % C and an initial guess of 80 %, and the status line reads "No run yet. Press Run."

![View toolstrip tab](img/tab_view.png)

The VIEW toolstrip tab on a fresh start. It holds the panel buttons (Model Browser, Property Inspector, Scopes, Diagnostic Viewer), the diagram buttons (Fit View, Zoom In, Zoom Out, Signal Values) and Reset Layout, and the four scopes are empty.
