@echo off
rem Builds every StormFabric QoL mod in this repo.
rem Output layout: build\<mod_id>\ containing mod.json, sf_<mod_id>.dll and the license files.
setlocal

if not defined VCVARS (
  if exist "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" (
    set "VCVARS=C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
  ) else if exist "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" (
    set "VCVARS=C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
  ) else if exist "C:\Program Files\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvars64.bat" (
    set "VCVARS=C:\Program Files\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
  )
)

if not defined VCVARS (
  echo ERROR: vcvars64.bat not found.
  exit /b 1
)

call "%VCVARS%" >nul || exit /b 1
cd /d "%~dp0"

set "SF_INC=%~dp0..\StormFabric\include"
set "COMMON_INC=%~dp0common"

rem :build_mod <mod_id> <gpl|apache>
rem   gpl    = GPL-3.0-only (written by ahhhhhhhhh8)
rem   apache = Apache-2.0 OR MIT (ported from HvTcCore/swQolSuite or CircuitButKerbin/sw-qol-suite)

call :build_mod creature_zone_bypass gpl || exit /b 1
call :build_mod debug_physics_cycle gpl || exit /b 1
call :build_mod dev_mode apache || exit /b 1
call :build_mod editor_camera_speed apache || exit /b 1
call :build_mod editor_hooks apache || exit /b 1
call :build_mod editor_paint apache || exit /b 1
call :build_mod editor_placement apache || exit /b 1
call :build_mod editor_show_hidden apache || exit /b 1
call :build_mod fast_loading_animations apache || exit /b 1
call :build_mod freecam gpl || exit /b 1
call :build_mod fullscreen apache || exit /b 1
call :build_mod logic_tick gpl || exit /b 1
call :build_mod map_lag apache || exit /b 1
call :build_mod microcontroller_size apache || exit /b 1
call :build_mod mirror_fix apache || exit /b 1
call :build_mod multithreaded_loading apache || exit /b 1
call :build_mod no_overlays gpl || exit /b 1
call :build_mod pause_simulation gpl || exit /b 1
call :build_mod physics_tick gpl || exit /b 1
call :build_mod property_editor apache || exit /b 1
call :build_mod slider_multiplier gpl || exit /b 1
call :build_mod transform_edit apache || exit /b 1
call :build_mod tsunami_magnitude gpl || exit /b 1
call :build_mod vehicle_file apache || exit /b 1
call :build_mod weather_events gpl || exit /b 1

echo.
echo OK: Built all 25 mods in %~dp0build\
exit /b 0

:build_mod
set "ID=%~1"
set "LIC=%~2"
echo [build] %ID%
if not exist "build\%ID%" mkdir "build\%ID%"
del /Q "build\%ID%\*" >nul 2>&1
cl /nologo /O2 /MT /EHsc /std:c++17 /W4 /LD /I"%SF_INC%" /I"%COMMON_INC%" ^
   "src\%ID%\%ID%.cpp" ^
   /Fo:"build\%ID%\\" /Fe:"build\%ID%\sf_%ID%.dll" ^
   /link /DLL /MANIFEST:NO /DEBUG:NONE user32.lib || exit /b 1
copy /Y "src\%ID%\mod.json" "build\%ID%\mod.json" >nul || exit /b 1
if /I "%LIC%"=="gpl" (
  copy /Y "LICENSE" "build\%ID%\LICENSE" >nul || exit /b 1
) else (
  copy /Y "LICENSE-UPSTREAM-APACHE" "build\%ID%\LICENSE-APACHE" >nul || exit /b 1
  copy /Y "LICENSE-UPSTREAM-MIT" "build\%ID%\LICENSE-MIT" >nul || exit /b 1
  copy /Y "NOTICE-UPSTREAM.txt" "build\%ID%\NOTICE.txt" >nul || exit /b 1
)
del /Q "build\%ID%\*.obj" "build\%ID%\*.exp" "build\%ID%\*.lib" >nul 2>&1
exit /b 0
