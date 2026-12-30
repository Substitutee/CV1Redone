@echo off
rem Builds what changed and packs all of it into one file. The same as building "Pack" in "CV1 Redone.sln".
setlocal
cd /d "%~dp0"
set "PATH=%PATH%;%ProgramFiles(x86)%\Microsoft Visual Studio\Installer"
for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -find MSBuild\**\Bin\amd64\MSBuild.exe`) do set "MSB=%%i"
if not defined MSB goto fail
"%MSB%" "frontend\pack\Pack.vcxproj" /m /nologo /v:minimal /p:Configuration=Release /p:Platform=x64 || goto fail
echo.
echo Done: "CV1 Redone (one file).exe"
if not defined NOPAUSE pause
exit /b 0
:fail
echo.
echo Packing failed. It needs Visual Studio with C++.
if not defined NOPAUSE pause
exit /b 1
