# build-cn.ps1: builds cn.lib, the cnmalloc link shim: the Cone package's release object plus shim\cn_shim.c.
#   powershell -File build-cn.ps1 [-Out C:\src\zz-cnmalloc\alloc]      (writes <Out>\cn.lib and <Out>\cn\cn.lib, and <Out>\cnd.lib)
# Then link a program with it: the C runtime's malloc family is replaced (shim\README.md, "Linking it").
# cnd.lib (row 454) is the same source built with -DCN_HOOKS -DCN_DEBUG: the second design's test hooks, and a
# double free that aborts (or calls a test's handler). Only the second design's tests link it.
# Congo runs it for every Windows program (row 1459): -CongoExe names the Cone Congo's executable, which builds the package in place
# of python congo.py; either builds cn.lib once per conec build, in a folder beside conestd.
param([string]$Out = 'C:\src\zz-cnmalloc\alloc', [string]$CongoExe = '')
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$pkg = Split-Path -Parent $here
$congo = Join-Path (Split-Path -Parent (Split-Path -Parent $pkg)) 'tools\congo\congo.py'
$work = Join-Path $pkg 'build\shim'
# Congo names the Python that runs it (an install has no python on the PATH); by hand, the python on the PATH.
$py = if ($env:CONGO_PYTHON) { $env:CONGO_PYTHON } else { 'python' }
New-Item -ItemType Directory -Force $work, (Join-Path $Out 'cn') | Out-Null
Push-Location $pkg
# --no-lto: cn.lib takes an object, and a release build optimised across packages writes bitcode
if ($CongoExe) { & $CongoExe build --release --no-lto --no-cnmalloc } else { & $py $congo build --release --no-lto --no-cnmalloc }
if ($LASTEXITCODE -ne 0) { Pop-Location; throw 'congo build failed' }
Pop-Location
$obj = Join-Path $pkg 'build\release-nolto\cnmalloc.obj'
$bat = Join-Path $work 'build-cn.bat'
Set-Content $bat @"
cd /d $work
cl /nologo /c /O2 /MD /D_ACRTIMP= /Gs999999 "$here\cn_shim.c" /Fo:cn_shim.obj || exit /b 1
lib /nologo /OUT:cn.lib cn_shim.obj "$obj" || exit /b 1
cl /nologo /c /O2 /MD /D_ACRTIMP= /Gs999999 /DCN_HOOKS /DCN_DEBUG "$here\cn_shim.c" /Fo:cn_shim_d.obj || exit /b 1
lib /nologo /OUT:cnd.lib cn_shim_d.obj "$obj" || exit /b 1
"@
cmd /c "`"C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat`" >nul 2>&1 && `"$bat`"" 2>&1 | Out-String
if ($LASTEXITCODE -ne 0) { throw 'cl or lib failed' }
Copy-Item (Join-Path $work 'cn.lib') (Join-Path $Out 'cn\cn.lib') -Force
Copy-Item (Join-Path $work 'cn.lib') (Join-Path $Out 'cn.lib') -Force
Copy-Item (Join-Path $work 'cnd.lib') (Join-Path $Out 'cnd.lib') -Force
Get-Item (Join-Path $Out 'cn.lib'), (Join-Path $Out 'cnd.lib') | Select-Object FullName, Length
