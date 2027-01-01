@echo off
setlocal
cd /d "%~dp0"
set "W=%~1"
if not defined W set "W=%WIX%bin"
set "DTF=%~4"
if not defined DTF set "DTF=%USERPROFILE%\.nuget\packages"
set "TOOLS=%DTF%\wixtoolset.dtf.customaction\5.0.2\tools"
set "API=%DTF%\wixtoolset.dtf.windowsinstaller\5.0.2\lib\net20\WixToolset.Dtf.WindowsInstaller.dll"
if not exist "%TOOLS%\WixToolset.Dtf.MakeSfxCA.exe" (
 echo Restore WiX DTF 5.0.2 packages as described in README.md.
 exit /b 1
)
set "ICON=%~2"
if not defined ICON set "ICON=%~dp0..\..\frontend\app.ico"
set "OUT=%~3"
if not defined OUT set "OUT=%~dp0..\.."
set "B=%TEMP%\CV1Web-%RANDOM%-%RANDOM%"
mkdir "%B%" || exit /b 1
"%windir%\Microsoft.NET\Framework64\v4.0.30319\csc.exe" /nologo /target:library /optimize /out:"%B%\WebSetup.dll" /resource:Files.txt,Files.txt /r:"%API%" /r:System.IO.Compression.dll /r:System.Web.Extensions.dll WebSetup.cs || exit /b 1
"%TOOLS%\WixToolset.Dtf.MakeSfxCA.exe" "%B%\WebSetup.CA.dll" "%TOOLS%\x64\sfxca.dll" "%B%\WebSetup.dll" "%API%" "%CD%\CustomAction.config" || exit /b 1
"%W%\candle.exe" -nologo -arch x64 "-dActions=%B%\WebSetup.CA.dll" "-dIconFile=%ICON%" -out "%B%\WebSetup.wixobj" WebSetup.wxs || exit /b 1
"%W%\light.exe" -nologo -ext WixUIExtension -ext WixUtilExtension -cultures:en-us -spdb -out "%OUT%\CV1-Redone-Web-Setup.msi" "%B%\WebSetup.wixobj" || exit /b 1
