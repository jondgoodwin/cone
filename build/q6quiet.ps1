param([string]$Out="C:\src\zz-lane-checkpoints\4091-quiet.log", [switch]$Pre, [int]$UpRounds=3)
# Row 638 Q6 (lane 4091): the quiet-window rows owed on 11 Dec: uploadbench again (base and now, ABBA), then 1,000 connections
# idle/busy, handshakes a second, and the Initial flood. -Pre only builds the examples (no timing).
$w='C:\src\cone-wt-4091'
function Log($m){ $m | Add-Content $Out }
function Ex($ex,$a,$redir){ Start-Process pwsh -ArgumentList (@('-NoProfile','-File',"$w\build\env4091.ps1",'run','--release','--example',$ex,'DD')+$a) -RedirectStandardOutput $redir -RedirectStandardError "$redir.err" -PassThru -WindowStyle Hidden }
if($Pre){
  foreach($nm in 'h3load','h3loadb','h3loadc','h3loadd'){ $pp = Ex $nm @('1','1','idle','1') "$env:TEMP\q6pre-$nm.txt"; Wait-Process -Id $pp.Id -Timeout 400 }
  $pp = Ex 'h3floodtime' @('1') "$env:TEMP\q6pre-flood.txt"; Wait-Process -Id $pp.Id -Timeout 400
  & pwsh -NoProfile -File "$w\build\env4091.ps1" build --release --example uploadbench
  & pwsh -NoProfile -File "$w\build\env4091.ps1" build --release --example h3loadsrv
  return
}
# uploadbench: base tree (old compiler) and now, alternating
function Up($label,$tree){
  Push-Location "$tree\packages\h3driver"
  if($tree -like '*1106-base'){
    $env:CONEC='C:\src\cone-wt-1106\build\x64-release\conec.exe'; $env:CONESTD='C:\src\cone-wt-1106\build\x64-release\conestd.lib'
    $o = python "$tree\tools\congo\congo.py" run --release "examples\uploadbench.cone" 2>&1
  } else {
    $env:CONEC='C:\src\cone\build\x64-release\conec.exe'; $env:CONESTD='C:\src\cone\build\x64-release\conestd.lib'
    $o = python "$tree\tools\congo\congo.py" run --release --example uploadbench 2>&1
  }
  Pop-Location
  Log "## $label uploadbench $(Get-Date -f HH:mm:ss)"; $o | ? { $_ -notmatch '^\s+(Compiling|Linking|Copying|Finished|Running)|^Warning|^ *-->|\^---' } | % { Log $_ }
}
$env:CONE_DEPS='C:\src\cone\deps'; $env:LIB="C:\src\cone\deps\openssl;C:\src\cone\deps\ngtcp2;"+$env:LIB
for($r=1;$r -le $UpRounds;$r++){ $order = if($r % 2){'base','now'}else{'now','base'}; foreach($t in $order){ Up "r$r $t" $(if($t -eq 'base'){'C:\src\cone-wt-1106-base'}else{$w}) } }
function Scen($name,$procs,$conns,$mode,$secs){
  Log "### $name procs $procs conns/proc $conns mode $mode secs $secs  $(Get-Date -f HH:mm:ss)"
  $so="$env:TEMP\q6srv-$name.txt"; Remove-Item $so -ErrorAction SilentlyContinue
  $srv = Ex 'h3loadsrv' @(($secs+30),'load') $so
  $port=$null; for($i=0;$i -lt 90 -and !$port;$i++){ Start-Sleep 1; if(Test-Path $so){ $m=Select-String -Path $so -Pattern 'SRV port (\d+)'; if($m){$port=$m.Matches[0].Groups[1].Value} } }
  if(!$port){ Log "no port"; Stop-Process -Id $srv.Id -ErrorAction SilentlyContinue; return }
  $cl=@(); for($p=0;$p -lt $procs;$p++){ $co="$env:TEMP\q6cli-$name-$p.txt"; Remove-Item $co -ErrorAction SilentlyContinue; $nm = 'h3load' + @('','b','c','d')[$p]; $cl += ,@((Ex $nm @($port,$conns,$mode,$secs) $co),$co) }
  $peak=0; $t0=Get-Date
  while(($cl | ? { !$_[0].HasExited }).Count -gt 0 -and ((Get-Date)-$t0).TotalSeconds -lt ($secs+120)){
    Start-Sleep 2
    $sp=Get-Process h3loadsrv -ErrorAction SilentlyContinue | select -First 1
    if($sp){ $pm=$sp.PrivateMemorySize64; if($pm -gt $peak){$peak=$pm}; Log ("mem t={0:N0}s private={1:N1}MB cpu={2:N1}s" -f ((Get-Date)-$t0).TotalSeconds,($pm/1MB),$sp.CPU) }
  }
  foreach($c in $cl){ if(!$c[0].HasExited){ Stop-Process -Id $c[0].Id -ErrorAction SilentlyContinue }; Log "-- client"; Get-Content $c[1] -ErrorAction SilentlyContinue | ? { $_ -match '^CLI' } | % { Log $_ } }
  $srv.WaitForExit(60000) | Out-Null
  Log "-- server (private peak $([math]::Round($peak/1MB,1)) MB)"
  Get-Content $so | ? { $_ -match '^SRV' } | select -Last 8 | % { Log $_ }
}
Scen 'idle1000' 4 250 'idle' 10
Scen 'busy1000' 4 250 'busy' 10
Scen 'hs16' 1 16 'hs' 10
Scen 'hs64' 1 64 'hs' 10
foreach($n in 150,2000){ for($r=1;$r -le 3;$r++){ Log "### flood $n run $r"; $o="$env:TEMP\q6flood.txt"; $p = Ex 'h3floodtime' @("$n") $o; Wait-Process -Id $p.Id -Timeout 180; Start-Sleep 2; Get-Content $o | ? { $_ -match '^FLOOD' } | % { Log $_ } } }
Log "### done"
