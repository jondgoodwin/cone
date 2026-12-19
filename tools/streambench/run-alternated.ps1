# Alternates Cone stream, Cone ad hoc, C#, and Rust, N times (default 5), and prints the rows.
# Run on a quiet machine, from PowerShell:
#   $env:CARGO_TARGET_DIR = "C:\src\zz-rusttwin-target"
#   .\tools\streambench\run-alternated.ps1 [-Mib 128] [-Rounds 5] [-SkipCone]
# Needs: cargo (C:\Users\jondg\.cargo\bin), dotnet 9, and for the Cone rows the built
# compiler (vcvars64 + LLVM as in CLAUDE.md; congo is run through cmd with vcvars).
param([int]$Mib = 128, [int]$Rounds = 5, [switch]$SkipCone)
$ErrorActionPreference = "Stop"
$root = Resolve-Path "$PSScriptRoot\..\.."
$env:Path = "C:\Users\jondg\.cargo\bin;$env:Path"
if (-not $env:CARGO_TARGET_DIR) { $env:CARGO_TARGET_DIR = "C:\src\zz-rusttwin-target" }
$rs = Join-Path $env:CARGO_TARGET_DIR "release\streambench.exe"
. "$PSScriptRoot\..\Invoke-Limited.ps1"   # every program below has a limit (builds 1800 s, runs 900 s); its tree is killed on expiry
(Invoke-Limited -Seconds 1800 -File cargo -WorkingDirectory "$PSScriptRoot\rust" -Arguments 'build', '--release') -split "`r?`n" | Where-Object { $_ } | Select-Object -Last 1
(Invoke-Limited -Seconds 1800 -File dotnet -WorkingDirectory "$PSScriptRoot\csharp" -Arguments 'build', '-c', 'Release', '-o', "$env:TEMP\streambench-cs") -split "`r?`n" | Where-Object { $_ } | Select-Object -Last 1
$cs = "$env:TEMP\streambench-cs\streambench.dll"
$vc = '"C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"'
$env:LIB = "C:\libs\SDL3-3.4.16\lib\x64;" + $env:LIB
function ConeRun($mode) {
  $o = Invoke-Limited -Seconds 1800 -File cmd -WorkingDirectory "$root" -Arguments '/c', "$vc >nul && python tools\congo\congo.py run --release packages/stageio/examples/streamsample.cone -- $mode $Mib"
  ($o -split "`r?`n" | Select-String "MiB: " | Select-Object -Last 1).Line
}
function Run-Limited([string]$File, [Parameter(ValueFromRemainingArguments)][string[]]$Rest) { Invoke-Limited -Seconds 900 -File $File -Arguments ($Rest | ForEach-Object { "$_" }) }
function Last($o) { ($o | Select-String "MiB: " | Select-Object -Last 1).Line }
$rows = @()
if (-not $SkipCone) { $null = ConeRun "pipeline" }   # warm-up: compiles the sample once
for ($i = 1; $i -le $Rounds; $i++) {
  if (-not $SkipCone) {
    $rows += "round $i  Cone  " + (ConeRun "pipeline")
    $rows += "round $i  Cone  " + (ConeRun "adhoc")
  }
  $rows += "round $i  C#    " + (Last (Run-Limited 'dotnet' $cs 'pipeline' $Mib))
  $rows += "round $i  C#    " + (Last (Run-Limited 'dotnet' $cs 'adhoc' $Mib))
  $rows += "round $i  Rust  " + (Last (Run-Limited $rs 'pipeline' $Mib))
  $rows += "round $i  Rust  " + (Last (Run-Limited $rs 'adhoc' $Mib))
  $rows | Select-Object -Last 6
}
"`n=== all rows ==="; $rows
"`n=== each stage alone (one pass each) ==="
if (-not $SkipCone) {
  "Cone"; Invoke-Limited -Seconds 1800 -File cmd -WorkingDirectory "$root" -Arguments '/c', "$vc >nul && python tools\congo\congo.py run --release packages/stages/examples/streamrates.cone -- $Mib"
}
"C#"; Run-Limited 'dotnet' $cs 'rates' $Mib
"Rust"; Run-Limited $rs 'rates' $Mib
