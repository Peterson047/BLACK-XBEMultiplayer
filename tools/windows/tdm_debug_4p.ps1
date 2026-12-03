# tools\windows\tdm_debug_4p.ps1
# Launch 4 BLACK Team Deathmatch (TDM) instances connected to the same host in a 2x2 grid.
# Windows port of tools/tdm_debug_4p.sh.
#
# Usage:
#   tools\windows\tdm_debug_4p.ps1 [-Port 15161]
#   tools\windows\tdm_debug_4p.ps1 -Stop <session-dir>     # kill the 4 instances and collect their logs
#
# Grid Layout:
#   - [Top-Left]     Slot 1 (Host):    Team Black Ops    (Street Base)
#   - [Top-Right]    Slot 2 (Guest 1): Team Seventh Wave (Bank Base)
#   - [Bottom-Left]  Slot 3 (Guest 2): Team Black Ops    (Street Base)
#   - [Bottom-Right] Slot 4 (Guest 3): Team Seventh Wave (Bank Base)

param(
    [int]$Port = 15161,
    [string]$Stop = ""
)

$ErrorActionPreference = "Stop"
$Root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path

# ---------------------------------------------------------------- stop mode
if ($Stop) {
    $sessionDir = (Resolve-Path $Stop).Path
    $pidFile = Join-Path $sessionDir "pids.txt"
    $metaFile = Join-Path $sessionDir "meta.txt"
    if (-not (Test-Path $pidFile)) {
        Write-Error "No pids.txt found in $sessionDir (not a tdm_debug_4p session directory?)"
        exit 1
    }
    Write-Host "== Shutting down 4-player TDM session =="
    foreach ($line in Get-Content $pidFile) {
        $procId = 0
        if ([int]::TryParse($line, [ref]$procId)) {
            $p = Get-Process -Id $procId -ErrorAction SilentlyContinue
            if ($p) {
                Write-Host "   stopping PID $procId ($($p.ProcessName))"
                Stop-Process -Id $procId -Force -ErrorAction SilentlyContinue
            }
        }
    }
    Start-Sleep -Seconds 1

    $blackDir = $null
    if (Test-Path $metaFile) {
        $blackDir = (Get-Content $metaFile | Where-Object { $_ -like "BLACK_DIR=*" }) -replace "^BLACK_DIR=", ""
    }
    if ($blackDir -and (Test-Path (Join-Path $blackDir "logs"))) {
        $since = [DateTime]::MinValue
        if (Test-Path $metaFile) {
            $startLine = (Get-Content $metaFile | Where-Object { $_ -like "STARTED=*" }) -replace "^STARTED=", ""
            if ($startLine) { $since = [DateTime]::Parse($startLine) }
        }
        Get-ChildItem (Join-Path $blackDir "logs") -Filter "black_*.log" |
            Where-Object { $_.LastWriteTime -ge $since.AddSeconds(-2) } |
            Copy-Item -Destination $sessionDir -Force
        Write-Host "Logs collected in: $sessionDir"
    } else {
        Write-Host "Could not locate BLACK_DIR/logs; nothing collected automatically."
    }
    exit 0
}

# ---------------------------------------------------------------- launch mode
Set-Location $Root

# Find binary: $env:BLACK_EXE, else the first build that exists
$blackExe = $env:BLACK_EXE
if (-not $blackExe) {
    foreach ($candidate in @("out\build\win-release\BLACK.exe", "out\build\win-debug\BLACK.exe")) {
        $full = Join-Path $Root $candidate
        if (Test-Path $full) { $blackExe = $full; break }
    }
}
if (-not $blackExe -or -not (Test-Path $blackExe)) {
    Write-Error "BLACK.exe not found (set `$env:BLACK_EXE or build with build.bat first)"
    exit 1
}
$blackExe = (Resolve-Path $blackExe).Path
$blackDir = Split-Path $blackExe -Parent

# 1. Prepare weapon models and 3D spatial audio banks (silences the
# "pvp: audio_bank result=invalid" warning seen without this step).
Write-Host "== Preparing TDM weapon models and spatial audio banks =="
$python = Get-Command python -ErrorAction SilentlyContinue
if (-not $python) { $python = Get-Command py -ErrorAction SilentlyContinue }
if (-not $python) {
    Write-Error "python not found in PATH; install Python 3 to run tools\prepare_pvp_weapons.py / prepare_pvp_audio.py"
    exit 1
}
$isoArgs = @()
if (-not (Test-Path (Join-Path $Root "assets\Black.iso"))) {
    $isoCandidate = Get-ChildItem (Join-Path $Root "assets") -Filter "*.iso" -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($isoCandidate) { $isoArgs = @("--iso", $isoCandidate.FullName) }
}
& $python.Source (Join-Path $Root "tools\prepare_pvp_weapons.py") @isoArgs
if ($LASTEXITCODE -ne 0) { exit 1 }
& $python.Source (Join-Path $Root "tools\prepare_pvp_audio.py") @isoArgs
if ($LASTEXITCODE -ne 0) { exit 1 }

$stamp = Get-Date -Format "yyyyMMdd-HHmmss"
$keep = Join-Path $Root "out\tdm-sessions\4p-$stamp"
New-Item -ItemType Directory -Force -Path $keep | Out-Null
$started = Get-Date

Write-Host ""
Write-Host "=========================================================="
Write-Host "         BLACK - TDM 4-Player Local Debug Session         "
Write-Host "=========================================================="
Write-Host "Port:          $Port"
Write-Host "Binary:        $blackExe"
Write-Host "Session dir:   $keep"
Write-Host ""
Write-Host "Tiled 2x2 Grid (4 Instances):"
Write-Host "   - Slot 1 [Top-Left]:     Host    -> BlackOps_Alpha    (Team Black Ops)"
Write-Host "   - Slot 2 [Top-Right]:    Guest 1 -> SeventhWave_Bravo (Team Seventh Wave)"
Write-Host "   - Slot 3 [Bottom-Left]:  Guest 2 -> BlackOps_Charlie  (Team Black Ops)"
Write-Host "   - Slot 4 [Bottom-Right]: Guest 3 -> SeventhWave_Delta (Team Seventh Wave)"
Write-Host ""
Write-Host "Stop this session and collect its logs with:"
Write-Host "   tools\windows\tdm_debug_4p.ps1 -Stop `"$keep`""
Write-Host "=========================================================="
Write-Host ""

# Env vars that would interfere with a real gameplay test, in case the
# launching shell has any of them set (mirrors the bash script's unset list).
$blockedPrefixes = @("BLACK_COOP_TEST_", "BLACK_PVP_TEST_", "BLACK_TDM_TEST_")
$blockedExact = @(
    "BLACK_COOP_WARP", "BLACK_COOP_WARP2", "BLACK_COOP_WARP_FRAME",
    "BLACK_COOP_LOOK_AT_PARTNER", "BLACK_COOP_LOOK_AT", "BLACK_COOP_LOOK_AT_POINT",
    "BLACK_COOP_GUEST_SIM", "BLACK_COOP_BODY_PHYSICS",
    "BLACK_PVP_TEST_REMATCH", "BLACK_PVP_TEST_LOADOUT", "BLACK_PVP_TEST_EQUIP", "BLACK_PVP_PROBE_WEAPONS"
)

function Start-BlackInstance {
    param(
        [string]$Label,
        [string[]]$Args,
        [hashtable]$ExtraEnv,
        [string]$LogFile
    )
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $blackExe
    foreach ($a in $Args) { $psi.ArgumentList.Add($a) }
    $psi.WorkingDirectory = $blackDir
    $psi.UseShellExecute = $false

    foreach ($key in @($psi.EnvironmentVariables.Keys)) {
        foreach ($prefix in $blockedPrefixes) {
            if ($key.StartsWith($prefix)) { $psi.EnvironmentVariables.Remove($key); break }
        }
    }
    foreach ($key in $blockedExact) { $psi.EnvironmentVariables.Remove($key) }
    foreach ($key in $ExtraEnv.Keys) { $psi.EnvironmentVariables[$key] = $ExtraEnv[$key] }

    Write-Host "-> Starting $Label ..."
    $proc = [System.Diagnostics.Process]::Start($psi)
    "$($proc.Id) # $Label" | Out-File -FilePath (Join-Path $keep "pids.txt") -Append -Encoding utf8
    return $proc
}

$commonEnv = @{
    "BLACK_COOP_4WAY"       = "1"
    "BLACK_PVP_AUDIO_AUDIT" = "1"
    "BLACK_AUDIO_SPATIAL_TRACE" = "1"
}

"BLACK_DIR=$blackDir" | Out-File -FilePath (Join-Path $keep "meta.txt") -Encoding utf8
"STARTED=$($started.ToString("o"))" | Out-File -FilePath (Join-Path $keep "meta.txt") -Append -Encoding utf8

# 1. Host (Top-Left, Slot 1)
$env1 = $commonEnv.Clone(); $env1["BLACK_COOP_WINDOW_SLOT"] = "1"
Start-BlackInstance -Label "Host (Slot 1: BlackOps_Alpha)" `
    -Args @("--tdm", "--host", "$Port", "--name", "BlackOps_Alpha") -ExtraEnv $env1 | Out-Null

Write-Host "Waiting 2s for server initialization..."
Start-Sleep -Seconds 2

# 2. Guest 1 (Top-Right, Slot 2)
$env2 = $commonEnv.Clone(); $env2["BLACK_COOP_WINDOW_SLOT"] = "2"
Start-BlackInstance -Label "Guest 1 (Slot 2: SeventhWave_Bravo)" `
    -Args @("--tdm", "--connect", "127.0.0.1:$Port", "--name", "SeventhWave_Bravo") -ExtraEnv $env2 | Out-Null

Start-Sleep -Milliseconds 500

# 3. Guest 2 (Bottom-Left, Slot 3)
$env3 = $commonEnv.Clone(); $env3["BLACK_COOP_WINDOW_SLOT"] = "3"
Start-BlackInstance -Label "Guest 2 (Slot 3: BlackOps_Charlie)" `
    -Args @("--tdm", "--connect", "127.0.0.1:$Port", "--name", "BlackOps_Charlie") -ExtraEnv $env3 | Out-Null

Start-Sleep -Milliseconds 500

# 4. Guest 3 (Bottom-Right, Slot 4)
$env4 = $commonEnv.Clone(); $env4["BLACK_COOP_WINDOW_SLOT"] = "4"
Start-BlackInstance -Label "Guest 3 (Slot 4: SeventhWave_Delta)" `
    -Args @("--tdm", "--connect", "127.0.0.1:$Port", "--name", "SeventhWave_Delta") -ExtraEnv $env4 | Out-Null

Write-Host ""
Write-Host "All 4 instances launched (PIDs in $keep\pids.txt)."
Write-Host "Play the match, then stop and collect logs with:"
Write-Host "   tools\windows\tdm_debug_4p.ps1 -Stop `"$keep`""
