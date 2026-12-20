@echo off
rem Builds AirProc for Windows and its installer.
rem
rem   packaging\windows\package.cmd <commit> <ffmpeg.exe> [path to ISCC.exe]
rem
rem Run from the top of the source, in a shell where cmake can find Visual
rem Studio 2022.  Leaves dist\AirProc\ (the files) and
rem dist\AirProc-<version>-windows-x64-setup.exe.
setlocal
set COMMIT=%~1
set FFMPEG=%~2
set ISCC=%~3
if "%ISCC%"=="" set ISCC=C:\Program Files (x86)\Inno Setup 6\ISCC.exe
if "%FFMPEG%"=="" (echo usage: package.cmd ^<commit^> ^<ffmpeg.exe^> [ISCC.exe] & exit /b 1)
for /f "tokens=3" %%v in ('findstr /c:"#define AIRPROC_VERSION" app\version.h') do set VER=%%~v
echo == AirProc %VER% (%COMMIT%)
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DAIRPROC_WEB_DIR=web -DAIRPROC_COMMIT=%COMMIT% > cfg.log 2>&1 || (type cfg.log & exit /b 1)
cmake --build build --config Release --parallel > build.log 2>&1
findstr /c:" error " /c:"warning C" build.log
if not exist build\Release\airproc.exe (echo build failed: see build.log & exit /b 1)
echo == selftest
build\Release\airproc_selftest.exe > selftest.log 2>&1
if not %errorlevel%==0 (type selftest.log & echo selftest FAILED or stopped: no package made & exit /b 1)
findstr /c:"all checks passed" selftest.log || (echo selftest did not finish: no package made & exit /b 1)
echo == nettest
build\Release\airproc_nettest.exe 127.0.0.1 | findstr /c:"all checks" /c:"FAIL"
if exist dist\AirProc (echo dist\AirProc is already there: use a fresh folder & exit /b 1)
mkdir dist\AirProc
copy /y build\Release\airproc.exe dist\AirProc\ >nul
copy /y "%FFMPEG%" dist\AirProc\ffmpeg.exe >nul
copy /y LICENSE dist\AirProc\LICENSE.txt >nul
powershell -NoProfile -Command "(Get-Content docs\https.md) | Set-Content -Encoding ascii dist\AirProc\HTTPS.txt"
robocopy web dist\AirProc\web /e /xf "._*" /njh /njs /ndl /nfl >nul
robocopy windows dist\AirProc /xf "._*" "Start AirProc.bat" /njh /njs /ndl /nfl >nul
robocopy packaging\ffmpeg dist\AirProc\ffmpeg-licence /xf "._*" /njh /njs /ndl /nfl >nul
echo == installer
"%ISCC%" /Q /DAppVersion=%VER% /DStage=%CD%\dist\AirProc /O%CD%\dist packaging\windows\airproc.iss || exit /b 1
dir dist\*.exe | findstr setup
endlocal
