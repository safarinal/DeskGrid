@echo off
setlocal

rem ---------------------------------------------------------------------------
rem DeskGrid build script (MSVC + CMake + NMake). Run from any directory.
rem
rem Optional environment variables:
rem   VCVARS64   full path to vcvars64.bat (auto-detected through vswhere if unset)
rem   CMAKE_EXE  full path to cmake.exe     (defaults to the one on PATH)
rem   BUILD_DIR  output directory           (defaults to <repo>\build)
rem ---------------------------------------------------------------------------

set "ROOT=%~dp0"
if "%ROOT:~-1%"=="\" set "ROOT=%ROOT:~0,-1%"
if not defined BUILD_DIR set "BUILD_DIR=%ROOT%\build"
if not defined CMAKE_EXE set "CMAKE_EXE=cmake"

rem 1. Set up the MSVC x64 environment unless cl.exe is already available
where cl >nul 2>nul
if not errorlevel 1 goto have_cl

if defined VCVARS64 goto run_vcvars
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" goto no_vs
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSROOT=%%i"
if not defined VSROOT goto no_vs
set "VCVARS64=%VSROOT%\VC\Auxiliary\Build\vcvars64.bat"

:run_vcvars
call "%VCVARS64%"
if errorlevel 1 exit /b 1
goto have_cl

:no_vs
echo Could not find the MSVC toolchain. Open an "x64 Native Tools Command Prompt"
echo or set VCVARS64 to the full path of vcvars64.bat.
exit /b 1

:have_cl
rem 2. Configure and build (DeskGrid.exe, test_physics.exe, test_storage.exe)
"%CMAKE_EXE%" -S "%ROOT%" -B "%BUILD_DIR%" -G "NMake Makefiles" -DCMAKE_BUILD_TYPE=Release
if errorlevel 1 exit /b 1

"%CMAKE_EXE%" --build "%BUILD_DIR%"
if errorlevel 1 exit /b 1

echo.
echo === Running Physics Unit Tests ===
"%BUILD_DIR%\test_physics.exe"
if errorlevel 1 exit /b 1

echo.
echo === Running Folder/File Storage Preservation Tests ===
"%BUILD_DIR%\test_storage.exe"
exit /b %errorlevel%
