param([switch]$PrepareOnly, [switch]$RecordSpawns)
$ErrorActionPreference = 'Stop'
$projectRoot = Split-Path $PSScriptRoot -Parent
$binary = Join-Path $projectRoot 'out/build/win-release/BLACK.exe'
$iso = Get-ChildItem -LiteralPath (Join-Path $projectRoot 'assets') -Filter '*.iso' | Select-Object -First 1
if (!$iso) { throw 'ISO nao encontrada em assets.' }
if (!(Test-Path -LiteralPath $binary)) { throw 'Execute build.bat primeiro.' }
Push-Location $projectRoot
try {
    python tools/prepare_pvp_weapons.py --iso $iso.FullName --package assets/levels/level_05
    if ($LASTEXITCODE -ne 0) { throw 'Falha preparando o arsenal do cemiterio.' }
    if ($PrepareOnly) { return }
    $settings = @{
        BLACK_TDM_TEST_LEVEL = '5'
        BLACK_SPAWN_RECORDER = $(if ($RecordSpawns) { '1' } else { '0' })
        BLACK_TDM_MODE = '1'
        BLACK_SOLO_HOST = '1'
        BLACK_DIRECT_MAP = '1'
    }
    $previous = @{}
    foreach ($key in $settings.Keys) {
        $previous[$key] = [Environment]::GetEnvironmentVariable($key, 'Process')
        [Environment]::SetEnvironmentVariable($key, $settings[$key], 'Process')
    }
    try {
        Write-Host 'Teste experimental: cemiterio com os spawns gravados por equipe.'
        if ($RecordSpawns) {
            Write-Host 'F5 grava ponto; F7 troca equipe do gravador; F6 retorna ao ponto inicial.'
            Write-Host 'Pontos: out/build/win-release/out/recorded_spawns.txt'
        }
        Set-Location (Split-Path $binary -Parent)
        & $binary --tdm --host 15161 --name CemeteryMapper
    } finally {
        foreach ($key in $settings.Keys) {
            [Environment]::SetEnvironmentVariable($key, $previous[$key], 'Process')
        }
    }
} finally { Pop-Location }
