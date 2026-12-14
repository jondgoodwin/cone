# run by dispatcher inside its quiet window (no loaded-run wrapper needed)
$env:CONEC='C:\src\cone-wt-4358\build\x64-release\conec.exe'; $env:CONESTD='C:\src\cone-wt-4358\build\x64-release\conestd.lib'; $env:CONE_DEPS='C:\src\cone\deps'; $env:LIB='C:\libs\SDL3-3.4.16\lib\x64;C:\src\cone\deps\openssl;C:\src\cone\deps\ngtcp2;'+$env:LIB
foreach ($p in 'iocore','aio','netmsg','http','actorhttp') { Set-Location C:\src\cone-wt-4358\packages\$p; python C:\src\cone-wt-4358\tools\congo\congo.py test 2>&1 | Tee-Object C:\src\cone-wt-4358\build\$p-4422.log | Select-String 'Result|FAILED' }
