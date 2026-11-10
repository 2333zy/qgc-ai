param([string]$OutputDirectory = '')
$ErrorActionPreference = 'Stop'
$venvPython = Join-Path $PSScriptRoot '.venv/Scripts/python.exe'
if (!(Test-Path -LiteralPath $venvPython)) { throw 'Run setup-windows.ps1 first.' }
& $venvPython -m pip install -r (Join-Path $PSScriptRoot 'requirements-build-windows.txt')
if ($LASTEXITCODE -ne 0) { throw 'Packaging dependencies could not be installed.' }
$bundleArguments = @((Join-Path $PSScriptRoot 'bundle-windows.py'))
if ($OutputDirectory) { $bundleArguments += @('--output', $OutputDirectory) }
& $venvPython @bundleArguments
if ($LASTEXITCODE -ne 0) { throw 'Flight Review packaging failed.' }
