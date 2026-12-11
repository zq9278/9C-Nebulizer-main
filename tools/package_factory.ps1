param(
    [ValidateSet('upgrade-release', 'upgrade-debug')][string]$Preset = 'upgrade-release',
    [string]$OutputDirectory
)
$ErrorActionPreference = 'Stop'
$scriptArgs = @((Join-Path $PSScriptRoot 'release.py'), 'factory', '--preset', $Preset)
if ($OutputDirectory) { $scriptArgs += @('--output', $OutputDirectory) }
& python @scriptArgs
if ($LASTEXITCODE -ne 0) { throw 'Factory build/validation failed; do not use incomplete output.' }
