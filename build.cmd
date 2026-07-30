@echo off
rem SLA Buddy - the one command that builds the app.
rem
rem   build.cmd              Release build  -> build\sla-buddy.exe
rem   build.cmd run          build it, then start it
rem   build.cmd debug        Debug build    -> build-debug\sla-buddy.exe
rem                          (keeps a console window and prints the log to it)
rem   build.cmd debug run    both of the above
rem   build.cmd clean        throw that build directory away first
rem
rem The first build downloads GLFW, Dear ImGui, imnodes and nlohmann/json and
rem takes a few minutes. Every build after that is seconds.

setlocal
set "ROOT=%~dp0"
set "CONFIG=Release"
set "DIR=build"
set "RUN=0"
set "CLEAN=0"

:args
if "%~1"=="" goto args_done
if /i "%~1"=="release" (set "CONFIG=Release" & set "DIR=build")
if /i "%~1"=="debug"   (set "CONFIG=Debug"   & set "DIR=build-debug")
if /i "%~1"=="run"     set "RUN=1"
if /i "%~1"=="clean"   set "CLEAN=1"
if /i "%~1"=="-h"      goto usage
if /i "%~1"=="/?"      goto usage
if /i "%~1"=="--help"  goto usage
shift
goto args
:args_done

where cmake >nul 2>nul
if errorlevel 1 (
    echo.
    echo   cmake was not found on PATH.
    echo   Install it from https://cmake.org/download/ or with: winget install Kitware.CMake
    echo.
    exit /b 1
)

if "%CLEAN%"=="1" (
    if exist "%ROOT%%DIR%" (
        echo Removing %DIR% ...
        rmdir /s /q "%ROOT%%DIR%"
    )
)

rem Ninja builds this project several times faster than the alternatives, but it
rem is optional - without it CMake picks whatever is installed.
set "GEN="
where ninja >nul 2>nul && set "GEN=-G Ninja"

if exist "%ROOT%%DIR%\CMakeCache.txt" goto compile
echo.
echo === Configuring %CONFIG% in %DIR% (first run downloads the dependencies) ===
cmake -S "%ROOT%." -B "%ROOT%%DIR%" %GEN% -DCMAKE_BUILD_TYPE=%CONFIG%
if errorlevel 1 goto failed_configure

:compile
echo.
echo === Building %CONFIG% ===
cmake --build "%ROOT%%DIR%" --config %CONFIG%
if errorlevel 1 goto failed_build

set "EXE=%ROOT%%DIR%\sla-buddy.exe"
if not exist "%EXE%" set "EXE=%ROOT%%DIR%\%CONFIG%\sla-buddy.exe"
if not exist "%EXE%" (
    echo.
    echo   The build reported success but no sla-buddy.exe was produced in %DIR%.
    exit /b 1
)

echo.
echo   Done: %EXE%
if "%RUN%"=="1" (
    echo   Starting it ...
    start "" "%EXE%"
) else (
    echo   Start it with: build.cmd run
)
echo.
exit /b 0

:failed_configure
echo.
echo   Configuring failed.
echo   Most often that means no C++ compiler was found. Install one of:
echo     - Visual Studio Build Tools (C++ workload), then run this from a
echo       "Developer Command Prompt", or
echo     - MinGW-w64, e.g. with: winget install BrechtSanders.WinLibs.POSIX.UCRT
echo   If the download of a dependency failed instead, check the proxy settings
echo   and run: build.cmd clean
echo.
exit /b 1

:failed_build
echo.
echo   The build failed - the first error above is the one that matters.
echo   If it complains about something that was fine yesterday, try: build.cmd clean
echo.
exit /b 1

:usage
echo.
echo   build.cmd              Release build  -^> build\sla-buddy.exe
echo   build.cmd run          build it, then start it
echo   build.cmd debug        Debug build with a console window and the log in it
echo   build.cmd debug run    both
echo   build.cmd clean        delete that build directory first
echo.
exit /b 0
