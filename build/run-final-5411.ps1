cd C:\src\cone-wt-5384\packages\actors
$r='C:\src\cone-wt-5384\build\x64-release'
$env:CONEC="$r\conec.exe"; $env:CONESTD="$r\conestd.lib"; $env:CONE_DEPS="C:\src\cone\deps"
$env:LIB="C:\libs\SDL3-3.4.16\lib\x64;C:\src\cone\deps\openssl;C:\src\cone\deps\ngtcp2;"+$env:LIB
$L='C:\src\factory\tools\loaded-run.ps1'; $B='C:\src\cone-wt-5384\build'
pwsh -NoProfile -File $L -LrLane 5411 -LrCores 2 python C:\src\cone-wt-5384\tools\congo\congo.py test 2>&1 | Tee-Object $B\actors-test-5411.log
pwsh -NoProfile -File $L -LrLane 5411 -LrCores 2 python C:\src\cone-wt-5384\tools\congo\congo.py test --release --no-run 2>&1 | Tee-Object $B\actors-relbuild-5411.log
$b='C:\src\cone-wt-5384\packages\actors\build\release'
pwsh -NoProfile -File $L -LrLane 5411 -LrCores 2 python C:\src\zz-lanes\5387\res\rt200.py 200 $b\tests\wakestress\wakestress.exe $b\tests\wakestress24\wakestress24.exe $b\tests\wakestressone\wakestressone.exe $b\tests\lostwake\lostwake.exe $b\tests\monitorstarve\monitorstarve.exe $b\tests\hookwakes\hookwakes.exe 2>&1 | Tee-Object $B\rt200-win-final-5411.log
