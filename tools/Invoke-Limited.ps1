# Run a program with a time limit, and kill its whole process tree when the limit expires (row 1499).
#   . "$PSScriptRoot\..\tools\Invoke-Limited.ps1"        (dot-source it)
#   $out = Invoke-Limited -Seconds 1800 -File '.\bench.exe' -Arguments 'a', 'b'          # stdout+stderr as one string
#   $out = Invoke-Limited -Seconds 1800 -File 'cmd' -Arguments '/c', "$vc >nul && python congo.py run x.cone"
# On expiry it throws "<command> did not finish in <n> s and was killed (with its children)".
# `python tools\Invoke-Limited.ps1`-style self-test: pwsh -NoProfile -File tools\Invoke-Limited.ps1 -SelfTest
param([switch]$SelfTest)

function Invoke-Limited {
  param([Parameter(Mandatory)][int]$Seconds, [Parameter(Mandatory)][string]$File, [string[]]$Arguments = @(), [string]$WorkingDirectory = (Get-Location).Path)
  if ($Seconds -le 0) { throw "Invoke-Limited: a time limit is required" }
  $info = [System.Diagnostics.ProcessStartInfo]::new($File)
  foreach ($a in $Arguments) { $info.ArgumentList.Add($a) }
  $info.WorkingDirectory = $WorkingDirectory
  $info.RedirectStandardOutput = $true
  $info.RedirectStandardError = $true
  $info.RedirectStandardInput = $true
  $info.UseShellExecute = $false
  $p = [System.Diagnostics.Process]::Start($info)
  $p.StandardInput.Close()
  $out = $p.StandardOutput.ReadToEndAsync()
  $err = $p.StandardError.ReadToEndAsync()
  if (-not $p.WaitForExit($Seconds * 1000)) {
    & taskkill /F /T /PID $p.Id *> $null
    try { $p.Kill($true) } catch { }
    $p.WaitForExit(30000) | Out-Null
    throw "$File $($Arguments -join ' ') did not finish in $Seconds s and was killed (with its children)"
  }
  $p.WaitForExit()
  $global:LASTEXITCODE = $p.ExitCode
  return $out.Result + $err.Result
}

if ($SelfTest) {
  $mark = Join-Path ([IO.Path]::GetTempPath()) "invoke-limited-$PID.mark"
  Remove-Item $mark -ErrorAction SilentlyContinue
  $grand = "Start-Sleep 6; New-Item -ItemType File '$mark' | Out-Null"
  $child = "Start-Process pwsh -ArgumentList '-NoProfile','-Command',`"$grand`" -WindowStyle Hidden; Start-Sleep 60"
  $t = Get-Date
  $msg = $null
  try { Invoke-Limited -Seconds 2 -File 'pwsh' -Arguments '-NoProfile', '-Command', $child | Out-Null } catch { $msg = $_.Exception.Message }
  $took = ((Get-Date) - $t).TotalSeconds
  Start-Sleep 7
  $bad = @()
  if (-not $msg -or $msg -notmatch 'did not finish in 2 s' -or $msg -notmatch 'pwsh') { $bad += "message: $msg" }
  if ($took -gt 15) { $bad += "took $took s" }
  if (Test-Path $mark) { $bad += 'the grandchild survived'; Remove-Item $mark }
  $ok = Invoke-Limited -Seconds 30 -File 'pwsh' -Arguments '-NoProfile', '-Command', 'echo hi'
  if ($ok.Trim() -ne 'hi') { $bad += "normal run returned '$ok'" }
  if ($bad) { $bad | ForEach-Object { "FAIL: $_" }; exit 1 }
  "ok: killed after $([math]::Round($took,1)) s with its child; message: $msg"
}
