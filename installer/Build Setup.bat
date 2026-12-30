@echo off
rem Run after Pack.bat or let this script rebuild. Pass the WiX 3 bin folder as argument 1.
setlocal
cd /d "%~dp0.."
set "TOOLS=%~1"
if not defined TOOLS set "TOOLS=%WIX%bin"
if not exist "%TOOLS%\candle.exe" (
 echo Pass the folder containing WiX 3 candle.exe and light.exe as the first argument.
 exit /b 1
)
set "VERSION=%~2"
if not defined VERSION set "VERSION=1.0.0"
set "NOPAUSE=1"
call Pack.bat || exit /b 1
set "OBJ=%CD%\frontend\build"
"%TOOLS%\candle.exe" -nologo -arch x64 "-dVersion=%VERSION%" "-dSource=%CD%" "-dIconFile=%CD%\frontend\app.ico" -out "%OBJ%\Setup.wixobj" "installer\Setup.wxs" || exit /b 1
"%TOOLS%\light.exe" -nologo -ext WixUIExtension -ext WixUtilExtension -cultures:en-us -spdb -out "CV1 Redone Setup.msi" "%OBJ%\Setup.wixobj" || exit /b 1
echo Built CV1 Redone Setup.msi
