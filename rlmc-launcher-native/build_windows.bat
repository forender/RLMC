@echo off
setlocal EnableExtensions EnableDelayedExpansion
cd /d "%~dp0"
if not exist logs mkdir logs
for /f %%I in ('powershell -NoProfile -Command "Get-Date -Format yyyyMMdd_HHmmss"') do set "STAMP=%%I"
if not defined STAMP set "STAMP=%RANDOM%_%RANDOM%"
set "LOGFILE=%~dp0logs\build_%STAMP%.log"

rem Capture the complete build output, then print it to the console as well.
call :Build > "%LOGFILE%" 2>&1
set "BUILD_RESULT=%ERRORLEVEL%"
type "%LOGFILE%"
echo.
echo Build log saved to: "%LOGFILE%"
if not "%BUILD_RESULT%"=="0" (
  echo Build failed with exit code %BUILD_RESULT%.
  exit /b %BUILD_RESULT%
)
echo Build completed successfully.
exit /b 0

:Build
where cmake >nul 2>nul || (echo CMake 3.24 or newer was not found.& exit /b 1)

rem Build the helper first so CMake can embed it into the single launcher EXE.
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set "MSBUILD="
if exist "%VSWHERE%" (
  for /f "usebackq tokens=*" %%I in (`"%VSWHERE%" -latest -products * -requires Microsoft.Component.MSBuild -property installationPath`) do set "VSINSTALL=%%I"
  if defined VSINSTALL set "MSBUILD=!VSINSTALL!\MSBuild\Current\Bin\MSBuild.exe"
)
if not defined MSBUILD (
  for /f "delims=" %%I in ('where msbuild.exe 2^>nul') do if not defined MSBUILD set "MSBUILD=%%I"
)
if not defined MSBUILD (echo Visual Studio MSBuild was not found. Install the C++ workload.& exit /b 1)
if not exist "%MSBUILD%" (echo Visual Studio MSBuild path is invalid: "%MSBUILD%".& exit /b 1)

echo [1/2] Building RLMC Input Router...
"%MSBUILD%" "%~dp0..\rlmc_input_router\RLMCInputRouter.sln" /nologo /m /p:Configuration=Release /p:Platform=x64 /v:minimal || exit /b 1
if not exist "%~dp0..\rlmc_input_router\bin\Release\RLMCInputRouter.exe" (echo Input Router build did not produce its EXE.& exit /b 1)

echo [2/2] Building native RLMC Launcher...
cmake -S . -B build -A x64 || exit /b 1
cmake --build build --config Release || exit /b 1
echo.
echo Build finished. Look for build\Release\RLMCLauncher.exe
echo.
exit /b 0
