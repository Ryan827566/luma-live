param([string]$BinaryDirectory = (Join-Path $PSScriptRoot '../../output/camera-preview/Release'))

$ErrorActionPreference = 'Stop'
$binaryRoot = (Resolve-Path -LiteralPath $BinaryDirectory).Path
# Use the same diagnostic renderer and loopback fixture handshake as verify_client.
$python = (Get-Command python.exe -CommandType Application -ErrorAction Stop | Select-Object -First 1).Source
& $python -B (Join-Path $PSScriptRoot 'test_meeting_ui.py') $binaryRoot
if ($LASTEXITCODE -ne 0) {
    throw "Meeting UI validation failed with exit code $LASTEXITCODE."
}
