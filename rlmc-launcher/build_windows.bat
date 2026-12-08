@echo off
setlocal EnableExtensions DisableDelayedExpansion
title RLMC Launcher - Single EXE Build

rem RLMC Launcher 0.1.43 - persistent language storage and compressed self-contained single-file publish.
set "APP=%~dp0"
for %%I in ("%APP%..") do set "ROOT=%%~fI"
set "DIST=%APP%dist"
set "PUBLISH=%DIST%\publish"
set "ROUTER_STAGE="
set "FINAL_EXE=%DIST%\RLMCLauncher.exe"
set "ROUTER_OUT=%ROOT%\rlmc_input_router\bin\Release"
set "ROUTER_INT=%ROOT%\rlmc_input_router\obj\Release"
set "LOG=%DIST%\build_windows.log"
set "MSBUILD="
set "DOTNET="
set "FAIL_CODE=1"
set "FAIL_TEXT=Build failed."
set "DOTNET_CLI_TELEMETRY_OPTOUT=1"
set "DOTNET_NOLOGO=1"
set "DOTNET_SKIP_FIRST_TIME_EXPERIENCE=1"

if exist "%DIST%" goto DIST_READY
mkdir "%DIST%" >nul 2>nul
if exist "%DIST%" goto DIST_READY
echo [FATAL] Cannot create output folder: "%DIST%"
echo Check folder permissions and extract RLMC into a writable directory.
pause
exit /b 90

:DIST_READY
>"%LOG%" echo RLMC Launcher Windows build log
>>"%LOG%" echo Build tooling: 0.1.43
>>"%LOG%" echo Started: %DATE% %TIME%
>>"%LOG%" echo Script:  %~f0
>>"%LOG%" echo Root:    %ROOT%
>>"%LOG%" echo.

echo.
echo ============================================================
echo          RLMC LAUNCHER SINGLE-EXE BUILD 0.1.43
echo ============================================================
echo.
echo Project: "%ROOT%"
echo Log:     "%LOG%"
echo.
echo The final application will be one self-contained RLMCLauncher.exe file.
echo .NET 8 runtime is bundled; target PCs do not need .NET installed.
echo.

>>"%LOG%" echo [CHECK] Project files...
if exist "%ROOT%\rlmc_input_router\RLMCInputRouter.sln" goto PROJECT_ROUTER_OK
set "FAIL_CODE=10"
set "FAIL_TEXT=Input Router solution is missing. Extract the complete source archive."
goto FAILURE

:PROJECT_ROUTER_OK
if exist "%APP%RLMCLauncher.csproj" goto PROJECT_LAUNCHER_OK
set "FAIL_CODE=11"
set "FAIL_TEXT=RLMCLauncher.csproj is missing."
goto FAILURE

:PROJECT_LAUNCHER_OK
rem Resolve Visual Studio 2022 MSBuild from common installation paths.
>>"%LOG%" echo [CHECK] Resolving Visual Studio 2022 MSBuild...
set "MSBUILD=%ProgramFiles%\Microsoft Visual Studio\2022\Community\MSBuild\Current\Bin\MSBuild.exe"
if exist "%MSBUILD%" goto MSBUILD_FOUND
set "MSBUILD=%ProgramFiles%\Microsoft Visual Studio\2022\Professional\MSBuild\Current\Bin\MSBuild.exe"
if exist "%MSBUILD%" goto MSBUILD_FOUND
set "MSBUILD=%ProgramFiles%\Microsoft Visual Studio\2022\Enterprise\MSBuild\Current\Bin\MSBuild.exe"
if exist "%MSBUILD%" goto MSBUILD_FOUND
set "MSBUILD=%ProgramFiles%\Microsoft Visual Studio\2022\BuildTools\MSBuild\Current\Bin\MSBuild.exe"
if exist "%MSBUILD%" goto MSBUILD_FOUND
set "MSBUILD=%ProgramFiles(x86)%\Microsoft Visual Studio\2022\BuildTools\MSBuild\Current\Bin\MSBuild.exe"
if exist "%MSBUILD%" goto MSBUILD_FOUND
set "MSBUILD="
for %%M in (msbuild.exe) do if exist "%%~$PATH:M" set "MSBUILD=%%~$PATH:M"
if defined MSBUILD goto MSBUILD_FOUND
set "FAIL_CODE=12"
set "FAIL_TEXT=Visual Studio 2022 MSBuild was not found. Install Desktop development with C++, MSVC v143, and Windows SDK."
goto FAILURE

:MSBUILD_FOUND
echo [OK] MSBuild: "%MSBUILD%"
>>"%LOG%" echo [OK] MSBuild: %MSBUILD%

rem Resolve dotnet. The publish command itself validates the installed SDK.
>>"%LOG%" echo [CHECK] .NET CLI path; SDK validation is deferred to dotnet publish.
set "DOTNET=%ProgramFiles%\dotnet\dotnet.exe"
if exist "%DOTNET%" goto DOTNET_FOUND
set "DOTNET=%ProgramFiles(x86)%\dotnet\dotnet.exe"
if exist "%DOTNET%" goto DOTNET_FOUND
set "FAIL_CODE=13"
set "FAIL_TEXT=dotnet.exe was not found. Install .NET SDK 8 or newer."
goto FAILURE

:DOTNET_FOUND
echo [OK] .NET CLI: "%DOTNET%"
>>"%LOG%" echo [OK] .NET CLI: %DOTNET%

rem Stage 1: build the native Router. It will be embedded into the launcher assembly.
echo.
echo [1/2] Building native Input Router - Release x64...
>>"%LOG%" echo.
>>"%LOG%" echo [RUN] MSBuild Input Router - Release x64...
"%MSBUILD%" "%ROOT%\rlmc_input_router\RLMCInputRouter.sln" /nologo /m /p:Configuration=Release /p:Platform=x64 /p:OutDir="%ROUTER_OUT%/" /p:IntDir="%ROUTER_INT%/" /v:minimal >>"%LOG%" 2>&1
set "BUILD_RC=%ERRORLEVEL%"
>>"%LOG%" echo [RETURN] MSBuild exit code: %BUILD_RC%
if "%BUILD_RC%"=="0" goto MSBUILD_OK
set "FAIL_CODE=20"
set "FAIL_TEXT=Input Router compilation failed. See the first MSBuild error in build_windows.log."
goto FAILURE

:MSBUILD_OK
if exist "%ROUTER_OUT%\RLMCInputRouter.exe" goto ROUTER_OUTPUT_OK
set "FAIL_CODE=21"
set "FAIL_TEXT=MSBuild returned success but RLMCInputRouter.exe is missing from the explicitly configured output folder. Check the MSBuild log and antivirus quarantine."
goto FAILURE

:ROUTER_OUTPUT_OK
rem Stage the native EXE outside the project tree to avoid project-folder ACL/lock issues.
if defined TEMP goto ROUTER_STAGE_BASE_READY
set "TEMP=%DIST%"

:ROUTER_STAGE_BASE_READY
set "ROUTER_STAGE=%TEMP%\RLMCLauncherBuild_%RANDOM%_%RANDOM%"
mkdir "%ROUTER_STAGE%" >nul 2>nul
if exist "%ROUTER_STAGE%" goto ROUTER_STAGE_DIR_OK
set "FAIL_CODE=22"
set "FAIL_TEXT=Could not create an isolated temporary folder for the Router resource."
goto FAILURE

:ROUTER_STAGE_DIR_OK
>>"%LOG%" echo [INFO] Router staging path: %ROUTER_STAGE%\RLMCInputRouter.exe
copy /b /y "%ROUTER_OUT%\RLMCInputRouter.exe" "%ROUTER_STAGE%\RLMCInputRouter.exe" >>"%LOG%" 2>&1
if errorlevel 1 goto ROUTER_COPY_FAILED
if exist "%ROUTER_STAGE%\RLMCInputRouter.exe" goto ROUTER_COPY_VERIFY

:ROUTER_COPY_FAILED
set "FAIL_CODE=23"
set "FAIL_TEXT=Could not stage RLMCInputRouter.exe in the temporary build folder."
goto FAILURE

:ROUTER_COPY_VERIFY
fc /b "%ROUTER_OUT%\RLMCInputRouter.exe" "%ROUTER_STAGE%\RLMCInputRouter.exe" >nul
if errorlevel 1 goto ROUTER_COPY_VERIFY_FAILED
>>"%LOG%" echo [OK] Router staging copy is byte-for-byte identical.
goto ROUTER_COPY_OK

:ROUTER_COPY_VERIFY_FAILED
set "FAIL_CODE=26"
set "FAIL_TEXT=The staged Router does not match the MSBuild output."
goto FAILURE

:ROUTER_COPY_OK
rem Clean previous publish output only after Router is built and staged.
if not exist "%PUBLISH%" goto PUBLISH_DIR_READY
rmdir /s /q "%PUBLISH%"
if exist "%PUBLISH%" goto PUBLISH_DIR_CLEAN_FAILED

:PUBLISH_DIR_READY
mkdir "%PUBLISH%" >nul 2>nul
if exist "%PUBLISH%" goto PUBLISH_DIR_CREATED
set "FAIL_CODE=24"
set "FAIL_TEXT=Could not create the publish output folder."
goto FAILURE

:PUBLISH_DIR_CREATED
echo.
echo [2/2] Publishing compressed self-contained single-file launcher for win-x64...
>>"%LOG%" echo.
>>"%LOG%" echo [RUN] dotnet publish - single-file self-contained compressed win-x64...
"%DOTNET%" publish "%APP%RLMCLauncher.csproj" -c Release -r win-x64 --self-contained true -p:SelfContained=true -p:IncludeNativeLibrariesForSelfExtract=true -p:EnableCompressionInSingleFile=true -p:PublishReadyToRun=false -p:RouterBinaryPath="%ROUTER_STAGE%\RLMCInputRouter.exe" -p:PublishSingleFile=true -p:DebugType=None -p:DebugSymbols=false -o "%PUBLISH%" >>"%LOG%" 2>&1
set "PUBLISH_RC=%ERRORLEVEL%"
>>"%LOG%" echo [RETURN] dotnet publish exit code: %PUBLISH_RC%
if "%PUBLISH_RC%"=="0" goto PUBLISH_OK
set "FAIL_CODE=30"
set "FAIL_TEXT=Launcher publish failed. See the first dotnet or NuGet error in build_windows.log."
goto FAILURE

:PUBLISH_OK
if exist "%PUBLISH%\RLMCLauncher.exe" goto PUBLISH_EXE_OK
set "FAIL_CODE=31"
set "FAIL_TEXT=RLMCLauncher.exe was not created by dotnet publish."
goto FAILURE

:PUBLISH_EXE_OK
rem Exactly one file may remain in publish output.
for %%F in ("%PUBLISH%\*") do if /i not "%%~nxF"=="RLMCLauncher.exe" goto PUBLISH_HAS_SIDECARS
goto PUBLISH_SINGLE_FILE_OK

:PUBLISH_HAS_SIDECARS
set "FAIL_CODE=32"
set "FAIL_TEXT=Publish output contains loose runtime files; the single-file requirement was not met."
goto FAILURE

:PUBLISH_SINGLE_FILE_OK
if exist "%FINAL_EXE%" del /q "%FINAL_EXE%"
copy /y "%PUBLISH%\RLMCLauncher.exe" "%FINAL_EXE%" >>"%LOG%" 2>&1
if errorlevel 1 goto FINAL_COPY_FAILED
if exist "%FINAL_EXE%" goto FINAL_COPY_OK

:FINAL_COPY_FAILED
set "FAIL_CODE=33"
set "FAIL_TEXT=Could not copy the final single-file launcher into the dist folder."
goto FAILURE

:FINAL_COPY_OK
for %%F in ("%FINAL_EXE%") do set "FINAL_SIZE=%%~zF"
>>"%LOG%" echo [INFO] Final EXE size: %FINAL_SIZE% bytes
>>"%LOG%" echo [OK] Router and BalanceDefaults are embedded resources; no sidecar files are required.

rem Clean the temporary build-only Router staging directory; it is not part of distribution.
if defined ROUTER_STAGE rmdir /s /q "%ROUTER_STAGE%" >nul 2>nul
if defined ROUTER_STAGE if exist "%ROUTER_STAGE%" >>"%LOG%" echo [WARN] Temporary Router staging folder could not be removed: %ROUTER_STAGE%

rem Remove intermediate publish directory: dist now contains only the distributable EXE and log.
rmdir /s /q "%PUBLISH%"
if exist "%PUBLISH%" goto PUBLISH_CLEAN_FAILED

:SUCCESS
echo.
echo ============================================================
echo BUILD SUCCESS - SINGLE EXE
echo ============================================================
echo.
echo Application: "%FINAL_EXE%"
echo Log:         "%LOG%"
echo.
echo Copy only RLMCLauncher.exe to another folder or computer.
echo Router is extracted automatically to %%LocalAppData%%\RLMC\Launcher at runtime.
echo.
type "%LOG%"
echo.
echo Press any key to close this window...
pause >nul
exit /b 0

:PUBLISH_DIR_CLEAN_FAILED
set "FAIL_CODE=25"
set "FAIL_TEXT=Could not remove the previous publish folder. Close files using it and retry."
goto FAILURE

:PUBLISH_CLEAN_FAILED
set "FAIL_CODE=34"
set "FAIL_TEXT=The EXE was created, but the intermediate publish folder could not be removed."
goto FAILURE

:FAILURE
>>"%LOG%" echo [BUILD FAILED] Code %FAIL_CODE% - %FAIL_TEXT%
echo.
echo ============================================================
echo BUILD FAILED - code %FAIL_CODE%
echo ============================================================
echo %FAIL_TEXT%
echo.
echo Full build log:
type "%LOG%"
echo.
echo Press any key to close this window...
pause >nul
exit /b %FAIL_CODE%


def test_launcher_install_wizard_has_exclusive_minecraft_route_and_manual_paths():
    main = (APP / "MainWindow.xaml.cs").read_text(encoding="utf-8")
    assert "if (hiddenAlternative) continue;" in main
    assert ' _minecraftInstallRoute = "Prism"' in main
    assert ' _minecraftInstallRoute = "Manual"' in main
    assert "OpenFolderDialog" in main and "ChooseFolder(" in main
    assert "_rocketLeaguePathInput" in main and "_bakkesPluginsPathInput" in main
    assert 'File.Exists(Path.Combine(_rocketLeagueBinPath, "RocketLeague.exe"))' in main
    assert "Directory.Exists(_bakkesPluginsPath)" in main


def test_single_exe_embeds_all_available_loose_distribution_assets():
    project = (APP / "RLMCLauncher.csproj").read_text(encoding="utf-8")
    assert "IncludeAllContentForSelfExtract" in project
    assert "PublishSingleFile" in project and "SelfContained" in project
    assert "rlmc-arena-invisible-boundary-v0.7.0.zip" in project
    assert "RLMCLauncher.Resources.rlmc-arena-invisible-boundary-v0.7.0.zip" in project
