param([string]$Python = 'python')
$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
& git -C $repoRoot submodule update --init --recursive -- flight_review
if ($LASTEXITCODE -ne 0) { throw 'Flight Review submodule setup failed.' }
$venvPython = Join-Path $PSScriptRoot '.venv/Scripts/python.exe'
if (!(Test-Path -LiteralPath $venvPython)) {
    & $Python -m venv (Join-Path $PSScriptRoot '.venv')
    if ($LASTEXITCODE -ne 0) { throw 'Python virtual environment setup failed.' }
}
& $venvPython -m pip install -r (Join-Path $PSScriptRoot 'requirements-windows.txt')
if ($LASTEXITCODE -ne 0) { throw 'Flight Review dependency installation failed.' }
Write-Host 'Flight Review runtime is ready. QGC will start it when needed.'
