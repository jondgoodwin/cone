$w='C:\src\cone-wt-4091'; $c='C:\src\cone\build\x64-release'
$env:CONEC="$c\conec.exe"; $env:CONESTD="$c\conestd.lib"; $env:CONE_DEPS="C:\src\cone\deps"
$env:LIB="C:\src\cone\deps\openssl;C:\src\cone\deps\ngtcp2;C:\libs\SDL3-3.4.16\lib\x64;"+$env:LIB
Set-Location "$w\packages\h3driver"
$a = $args | % { if($_ -eq "DD"){"--"}else{$_} }
python ..\..\tools\congo\congo.py @a
