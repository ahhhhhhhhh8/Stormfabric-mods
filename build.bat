@echo off
rem Builds all individual swqolsuite2 -> StormFabric Tier-1 mods.
rem Output layout: build\<mod_id>\<mod_id>.json -> mod.json + sf_<mod_id>.dll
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

call :build_mod dev_mode || exit /b 1
call :build_mod editor_placement || exit /b 1
call :build_mod editor_show_hidden || exit /b 1
call :build_mod map_lag || exit /b 1
call :build_mod logic_tick || exit /b 1
call :build_mod freecam || exit /b 1
call :build_mod debug_physics_cycle || exit /b 1
call :build_mod fullscreen || exit /b 1
call :build_mod editor_camera_speed || exit /b 1
call :build_mod fast_loading_animations || exit /b 1
call :build_mod slider_multiplier || exit /b 1
call :build_mod physics_tick || exit /b 1
call :build_mod tsunami_magnitude || exit /b 1
call :build_mod microcontroller_size || exit /b 1
call :build_mod multithreaded_loading || exit /b 1
call :build_mod creature_zone_bypass || exit /b 1
call :build_mod pause_simulation || exit /b 1
call :build_mod weather_events || exit /b 1
call :build_mod transform_edit || exit /b 1
call :build_mod property_editor || exit /b 1

echo.
echo OK: Built all 20 mods in %~dp0build\
exit /b 0

:build_mod
set "ID=%~1"
echo [build] %ID%
if not exist "build\%ID%" mkdir "build\%ID%"
cl /nologo /O2 /MT /EHsc /std:c++17 /W4 /LD /I"%SF_INC%" /I"%COMMON_INC%" ^
   "src\%ID%\%ID%.cpp" ^
   /Fo:"build\%ID%\\" /Fe:"build\%ID%\sf_%ID%.dll" ^
   /link /DLL /MANIFEST:NO /DEBUG:NONE user32.lib || exit /b 1
copy /Y "src\%ID%\mod.json" "build\%ID%\mod.json" >nul || exit /b 1
del /Q "build\%ID%\*.obj" "build\%ID%\*.exp" "build\%ID%\*.lib" >nul 2>&1
exit /b 0
