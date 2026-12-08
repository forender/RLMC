@echo off
setlocal EnableExtensions
set "GRADLE_VERSION=9.7.1"
set "BOOT_DIR=%USERPROFILE%\.gradle\rlmc-bootstrap"
set "GRADLE_HOME=%BOOT_DIR%\gradle-%GRADLE_VERSION%"

where java >nul 2>nul
if errorlevel 1 (
  echo ERROR: Java was not found in PATH. Install a 64-bit Java 21 JDK and try again.
  pause
  exit /b 1
)

echo Checking Java version...
java -version

if not exist "%GRADLE_HOME%\bin\gradle.bat" (
  echo Gradle %GRADLE_VERSION% is not cached. Downloading it now...
  powershell -NoProfile -ExecutionPolicy Bypass -Command "$ErrorActionPreference='Stop'; $root='%BOOT_DIR%'; New-Item -ItemType Directory -Force -Path $root | Out-Null; $zip=Join-Path $root 'gradle-%GRADLE_VERSION%-bin.zip'; Invoke-WebRequest -Uri 'https://services.gradle.org/distributions/gradle-%GRADLE_VERSION%-bin.zip' -OutFile $zip; Expand-Archive -LiteralPath $zip -DestinationPath $root -Force; Remove-Item -LiteralPath $zip -Force"
  if errorlevel 1 (
    echo ERROR: Could not download Gradle. Check your internet connection or install Gradle %GRADLE_VERSION% manually.
    pause
    exit /b 1
  )
)

call "%GRADLE_HOME%\bin\gradle.bat" --no-daemon build %*
if errorlevel 1 (
  echo.
  echo Build failed. Copy the first error above so we can fix it.
  pause
  exit /b 1
)

echo.
echo BUILD SUCCESSFUL. Look in build\libs for the remapped mod JAR.
pause
