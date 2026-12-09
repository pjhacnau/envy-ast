@echo off
rem ============================================================================
rem  build_win.bat - envy-ast on Windows: the analyser, its rule corpus and the
rem  viewer, built the way Release\Build-WindowsRelease.ps1 builds them.
rem
rem      build_win.bat              everything: analyser, rule corpus, viewer
rem      build_win.bat cli          the analyser and its rule corpus
rem      build_win.bat gui          the viewer
rem      build_win.bat clean        remove both build trees and their outputs
rem
rem  Options, in any order after the target:
rem      Release                    instead of the default RelWithDebInfo
rem      notest                     skip the rule corpus (ctest)
rem
rem  Needs Visual Studio 2022 with the C++ workload, and CMake 3.28 or later:
rem  the CMake Visual Studio installs is used when there is none on PATH. The
rem  analyser also needs the prebuilt Clang/LLVM 22.1.8 for Windows
rem  (clang+llvm-22.1.8-x86_64-pc-windows-msvc) unpacked into
rem  Development\third_party\clang\. Everything else comes from
rem  Release\third_party.zip, which the first configure unpacks.
rem
rem  Results:
rem      Development\cli\build\windows\envy-ast.exe
rem      Development\gui\build\windows\envy-ast-ui.exe
rem ----------------------------------------------------------------------------
rem  История изменений:
rem  Дата        | Автор              | Описание изменения     | Issue, PR |
rem  09.12.2026    Iaroslav Zaikin      Draft
rem ============================================================================
setlocal

set "ROOT=%~dp0"
if "%ROOT:~-1%"=="\" set "ROOT=%ROOT:~0,-1%"

set "TARGET=all"
set "CONFIG=RelWithDebInfo"
set "TESTS=1"

:args
if "%~1"=="" goto args_done
if /i "%~1"=="all"            ( set "TARGET=all"            & goto next )
if /i "%~1"=="cli"            ( set "TARGET=cli"            & goto next )
if /i "%~1"=="gui"            ( set "TARGET=gui"            & goto next )
if /i "%~1"=="clean"          ( set "TARGET=clean"          & goto next )
if /i "%~1"=="Release"        ( set "CONFIG=Release"        & goto next )
if /i "%~1"=="RelWithDebInfo" ( set "CONFIG=RelWithDebInfo" & goto next )
if /i "%~1"=="notest"         ( set "TESTS=0"               & goto next )
if /i "%~1"=="help"           goto usage
if /i "%~1"=="-h"             goto usage
if /i "%~1"=="/?"             goto usage
echo ERROR: unknown argument "%~1".
echo.
goto usage_failed
:next
shift
goto args
:args_done

if /i "%TARGET%"=="clean" goto clean

call :find_cmake
if errorlevel 1 (
    echo ERROR: CMake was not found on PATH, and no Visual Studio 2022 with the
    echo        C++ workload was found to take its CMake from.
    exit /b 1
)

if /i not "%TARGET%"=="gui" (
    call :build_cli
    if errorlevel 1 goto failed
)

if /i not "%TARGET%"=="cli" (
    call :build_gui
    if errorlevel 1 goto failed
)

echo.
echo === Success (%CONFIG%) ===
if /i not "%TARGET%"=="gui" echo   Development\cli\build\windows\envy-ast.exe
if /i not "%TARGET%"=="cli" echo   Development\gui\build\windows\envy-ast-ui.exe
exit /b 0

rem ----------------------------------------------------------------------------
:build_cli
if not exist "%ROOT%\Development\third_party\clang\lib\cmake\clang\ClangConfig.cmake" (
    echo ERROR: the prebuilt Clang/LLVM 22.1.8 is not in Development\third_party\clang\.
    echo        Download clang+llvm-22.1.8-x86_64-pc-windows-msvc from the LLVM
    echo        project's GitHub releases and unpack it there, so that
    echo        Development\third_party\clang\lib\cmake\clang\ClangConfig.cmake exists.
    exit /b 1
)

echo === Analyser: configure ===
cmake -S "%ROOT%\Development\cli" -B "%ROOT%\Development\cli\out"
if errorlevel 1 exit /b 1

echo.
echo === Analyser: build (%CONFIG%) ===
cmake --build "%ROOT%\Development\cli\out" --config %CONFIG% --parallel
if errorlevel 1 exit /b 1

if "%TESTS%"=="0" exit /b 0

echo.
echo === Analyser: rule corpus ===
ctest --test-dir "%ROOT%\Development\cli\out" -C %CONFIG% --output-on-failure --parallel %NUMBER_OF_PROCESSORS%
exit /b %errorlevel%

rem ----------------------------------------------------------------------------
:build_gui
echo.
echo === Viewer: configure ===
cmake -S "%ROOT%\Development\gui" -B "%ROOT%\Development\gui\out"
if errorlevel 1 exit /b 1

echo.
echo === Viewer: build (%CONFIG%) ===
cmake --build "%ROOT%\Development\gui\out" --config %CONFIG% --parallel
exit /b %errorlevel%

rem ----------------------------------------------------------------------------
rem  CMake from PATH, or else the one Visual Studio installs beside itself.
:find_cmake
where cmake >nul 2>nul
if not errorlevel 1 exit /b 0

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" exit /b 1

set "CMAKE_EXE="
for /f "usebackq delims=" %%P in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -find Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe`) do set "CMAKE_EXE=%%P"
if not defined CMAKE_EXE exit /b 1

for %%D in ("%CMAKE_EXE%") do set "PATH=%%~dpD;%PATH%"
exit /b 0

rem ----------------------------------------------------------------------------
:clean
echo === Cleaning ===
for %%D in (cli gui) do (
    if exist "%ROOT%\Development\%%D\out"           rmdir /s /q "%ROOT%\Development\%%D\out"
    if exist "%ROOT%\Development\%%D\build\windows" rmdir /s /q "%ROOT%\Development\%%D\build\windows"
)
echo Done.
exit /b 0

rem ----------------------------------------------------------------------------
:failed
echo.
echo === FAILED: see the messages above ===
exit /b 1

:usage
echo Usage: build_win.bat [all ^| cli ^| gui ^| clean] [Release ^| RelWithDebInfo] [notest]
exit /b 0

:usage_failed
echo Usage: build_win.bat [all ^| cli ^| gui ^| clean] [Release ^| RelWithDebInfo] [notest]
exit /b 2
