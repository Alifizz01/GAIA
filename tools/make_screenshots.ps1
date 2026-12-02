# Regenerates every screenshot of GAIA Studio (1440 x 900 PNG) with the --script / --screenshot options.
# Usage: powershell -File tools\make_screenshots.ps1 [-Exe <gaia_studio.exe>] [-OutDir <folder>]
# Without -Exe the script looks for build\app\gaia_studio.exe under the repo root.
# Exit code 0 when every shot was written, 1 otherwise.
param(
    [string]$Exe = "",
    [string]$OutDir = (Join-Path $PSScriptRoot "..\docs\img")
)

# name, extra arguments (already quoted where they hold a space), script
$shots = @(
    @("studio_system",         "",                  "current=50;run=600"),
    @("studio_drive",          "",                  "profile=drive;run=900"),
    @("studio_pack",           "--centre Pack",     "current=50;run=600"),
    @("studio_trip",           "--centre Pack",     "current=50;run=300;fault=7:overheat;run=120"),
    @("studio_short",          "--centre Pack",     "current=0;fault=4:short;run=3600"),
    @("cell_lab_rates",        '--tab "CELL LAB"',  "cell=NMC:0.5:discharge;cell=NMC:1:discharge;cell=NMC:2:discharge"),
    @("cell_lab_chemistries",  '--tab "CELL LAB"',  "cellx=dod;cell=NMC:1:discharge;cell=LFP:1:discharge;cell=NCA:1:discharge"),
    @("soc_lab_nmc",           '--tab "SOC LAB"',   "socbench=NMC:recorded:datasheet"),
    @("soc_lab_lfp",           '--tab "SOC LAB"',   "socbench=LFP:recorded:datasheet"),
    # Pack and BMS
    @("studio_pulsed",         "",                  "profile=pulsed;run=905"),
    @("studio_charge",         "",                  "current=-25;run=600"),
    @("studio_trip_system",    "",                  "current=50;run=300;fault=7:overheat;run=120"),
    @("studio_overcurrent",    "",                  "current=150;run=60"),
    @("studio_reset_refused",  "--centre Pack --bottom Diagnostics", "current=50;run=300;fault=7:overheat;run=120;resetfault;run=5;resetfault"),
    @("studio_events",         "--bottom Diagnostics", "current=50;run=100;fault=7:overheat;run=120;resetfault;fault=7:heal;run=600;resetfault;run=30"),
    @("studio_fade",           "--centre Pack",     "current=50;fault=3:fade;run=1800"),
    @("studio_cold",           "--centre Pack",     "ambient=-10;current=50;run=900"),
    @("studio_lfp_pack",       "--centre Pack",     "pack=16:LFP;current=50;run=900"),
    # Property Inspector
    @("inspector_cell",        "--centre Pack",     "current=50;run=300;select=cell5"),
    @("inspector_soc_estimator", "",                "current=50;run=300;select=soc"),
    @("inspector_protection",  "",                  "current=50;run=300;select=protection"),
    @("inspector_balancing",   "",                  "current=50;run=300;select=balancing"),
    @("inspector_contactors",  "",                  "current=50;run=300;select=contactors"),
    @("inspector_load",        "",                  "current=50;run=300;select=load"),
    @("inspector_environment", "",                  "current=50;run=300;select=environment"),
    # Cell Lab
    @("cell_lab_charge",       '--tab "CELL LAB"',  "cell=NMC:1:charge;cell=LFP:1:charge;cell=NCA:1:charge"),
    @("cell_lab_thermal",      '--tab "CELL LAB"',  "cell=NMC:1:discharge:thermal;cell=NMC:2:discharge:thermal"),
    @("cell_lab_lfp_rates",    '--tab "CELL LAB"',  "cell=LFP:0.5:discharge;cell=LFP:1:discharge;cell=LFP:2:discharge"),
    # SOC Lab
    @("soc_lab_nca",           '--tab "SOC LAB"',   "socbench=NCA:recorded:datasheet"),
    @("soc_lab_nmc_default",   '--tab "SOC LAB"',   "socbench=NMC:recorded:default"),
    @("soc_lab_nmc_fitted",    '--tab "SOC LAB"',   "socbench=NMC:fitted:datasheet"),
    # Toolstrip tabs
    @("tab_cell_lab",          '--tab "CELL LAB"',  ""),
    @("tab_soc_lab",           '--tab "SOC LAB"',   ""),
    @("tab_view",              "--tab VIEW",        "")
)

# Qt and the C++ runtime DLLs of the MSYS2 build live here.
if (Test-Path "C:\msys64\ucrt64\bin") { $env:PATH = "C:\msys64\ucrt64\bin;" + $env:PATH }
if (-not $Exe) {
    $Exe = Join-Path $PSScriptRoot "..\build\app\gaia_studio.exe"
    if (-not (Test-Path $Exe)) { Write-Host "FAIL: build\app\gaia_studio.exe not found under the repo root, pass -Exe <gaia_studio.exe>"; exit 1 }
}
if (-not (Test-Path $Exe)) { Write-Host "FAIL: $Exe does not exist"; exit 1 }
New-Item -ItemType Directory -Force $OutDir | Out-Null
$OutDir = (Resolve-Path $OutDir).Path

$failed = 0
foreach ($s in $shots) {
    $png = Join-Path $OutDir ($s[0] + ".png")
    if (Test-Path $png) { Remove-Item $png }
    $scr = ""
    if ($s[2]) { $scr = "--script `"$($s[2])`"" }
    $line = "$($s[1]) $scr --screenshot `"$png`"".Trim()
    $p = Start-Process -FilePath $Exe -ArgumentList $line -Wait -PassThru
    if ($p.ExitCode -eq 0 -and (Test-Path $png)) {
        "{0,-24} ok    {1} bytes" -f $s[0], (Get-Item $png).Length
    } else {
        "{0,-24} FAIL  exit code {1}, file exists: {2}" -f $s[0], $p.ExitCode, (Test-Path $png)
        $failed++
    }
}
if ($failed -gt 0) { Write-Host "$failed shot(s) failed"; exit 1 }
exit 0
