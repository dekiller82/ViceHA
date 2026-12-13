# Long MQTT test (about 2 x 1-2 minutes): the fake game changes speed every frame, like driving, so ViceHA sends an
# update on every read. The connection must stay up well past 45 s, with keep-alive pings answered by the broker.
# Usage: long-test.ps1 <plugin.asi> <frames>
param([Parameter(Mandatory)][string]$Asi, [int]$Frames = 3500)
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot
$env:FAKEVH_LONG = '1'
$broker = Start-Process python -ArgumentList '-I', 'fakebroker.py' -RedirectStandardOutput broker-long.out -PassThru -WindowStyle Hidden
Start-Sleep -Seconds 1
$t = [Diagnostics.Stopwatch]::StartNew()
& .\host.exe $Asi $Frames | Out-Null
$secs = [int]$t.Elapsed.TotalSeconds
$broker.WaitForExit(15000) | Out-Null
$out = Get-Content broker-long.out
"ran $secs s with $Asi"
$out | Select-String -Pattern 'CONNECT flags|PINGREQ|closed|DISCONNECT|publishes:' | ForEach-Object { "  $_" }
