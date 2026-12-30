@echo off
rem place.bat <built file> <where it belongs>. Part of the Visual Studio project. A running app or SteamVR keeps the old one
rem open, so that is moved out of the way; it goes the next time.
if not exist "%~dp2" mkdir "%~dp2"
del "%~dpn2 (old)%~x2" >nul 2>nul
if exist "%~2" move /y "%~2" "%~dpn2 (old)%~x2" >nul
copy /y "%~1" "%~2" >nul || (echo error : could not write "%~2" & exit /b 1)
del "%~dpn2 (old)%~x2" >nul 2>nul
exit /b 0
