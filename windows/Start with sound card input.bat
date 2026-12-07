@echo off
title AirProc
cd /d "%~dp0"
echo AirProc - live input
echo.
echo WARNING: this takes your default recording input and plays the processed
echo audio on your default output. If the input is a microphone near the
echo speakers it WILL howl. Use a line input, or wear headphones.
echo.
echo To choose other devices, run "List sound devices.bat" and edit this file.
echo.
pause
airproc.exe --input device:default --output fm:default --open
echo.
echo The processor has stopped.
pause
