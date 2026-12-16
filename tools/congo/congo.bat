@echo off
rem Congo, the Cone build tool: the Cone Congo, built beside conec (README.md is the guide).
rem CONGO_PY=1 runs congo.py instead, the frozen Python version.
if defined CONGO_PY ( python "%~dp0congo.py" %* & exit /b %errorlevel% )
if defined CONGO_EXE if exist "%CONGO_EXE%" ( "%CONGO_EXE%" %* & exit /b %errorlevel% )
if exist "%~dp0build\debug\congo.exe" ( "%~dp0build\debug\congo.exe" %* & exit /b %errorlevel% )
for /d %%d in ("%~dp0..\..\build\*") do if exist "%%d\congo.exe" ( "%%d\congo.exe" %* & exit /b %errorlevel% )
echo congo: the Cone Congo is not built; build it with: cmake -S . -B build\x64-release ^&^& cmake --build build\x64-release (from the Cone folder) 1>&2
exit /b 1
