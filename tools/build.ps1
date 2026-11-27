<#
.SYNOPSIS
  Compila (y opcionalmente flashea) el firmware desde una PowerShell normal,
  con el entorno del toolchain de nRF Connect SDK (sin abrir la terminal de
  la extension de VS Code).

.EXAMPLE
  .\tools\build.ps1                       # compila para xiao_ble/nrf52840/sense
  .\tools\build.ps1 -Pristine             # desde cero
  .\tools\build.ps1 -Board xiao_ble/nrf52840
  .\tools\build.ps1 -Flash                # y copia el .uf2 (unidad montada)
#>
param(
    [string]$Board = "xiao_ble/nrf52840/sense",
    [string]$BuildDir = "build",
    [string]$Ncs = "C:\ncs\v3.4.0",
    [string]$Toolchain = "",
    [switch]$Pristine,
    [switch]$Flash,
    [string[]]$Extra = @()
)

$ErrorActionPreference = "Stop"
$repo = Split-Path -Parent $PSScriptRoot

if (-not $Toolchain) {
    $Toolchain = Get-ChildItem "C:\ncs\toolchains" -Directory |
        Where-Object { Test-Path (Join-Path $_.FullName "environment.json") } |
        Select-Object -First 1 -ExpandProperty FullName
}
if (-not $Toolchain) { throw "No encuentro el toolchain en C:\ncs\toolchains" }

# Mismo entorno que environment.json del toolchain.
$envSpec = Get-Content (Join-Path $Toolchain "environment.json") -Raw | ConvertFrom-Json
foreach ($v in $envSpec.env_vars) {
    if ($v.type -eq "string") {
        $value = $v.value
    } else {
        $value = ($v.values | ForEach-Object { Join-Path $Toolchain $_ }) -join ";"
    }
    if ($v.existing_value_treatment -eq "prepend_to") {
        $value = $value + ";" + [Environment]::GetEnvironmentVariable($v.key)
    }
    [Environment]::SetEnvironmentVariable($v.key, $value)
}
$env:ZEPHYR_BASE = Join-Path $Ncs "zephyr"

# west escribe el progreso por stderr: no es un error.
$ErrorActionPreference = "Continue"
Push-Location $Ncs
try {
    $westArgs = @("build", "--build-dir", (Join-Path $repo $BuildDir), "--board", $Board, $repo)
    if ($Pristine) { $westArgs += @("--pristine", "always") }
    if ($Extra.Count) { $westArgs += @("--") + $Extra }
    & west @westArgs
    if ($LASTEXITCODE) { exit $LASTEXITCODE }

    if ($Flash) {
        & west flash --build-dir (Join-Path $repo $BuildDir) -r uf2
        if ($LASTEXITCODE) { exit $LASTEXITCODE }
    }
} finally {
    Pop-Location
}
