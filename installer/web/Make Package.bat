@echo off
setlocal
cd /d "%~dp0"
set "ROOT=%~1"
if not defined ROOT set "ROOT=%~dp0..\.."
set "OUT=%~2"
if not defined OUT set "OUT=%ROOT%\frontend\build\package-upload"
if "%~1"=="" (
 pushd "%ROOT%"
 set "NOPAUSE=1"
 call Pack.bat || exit /b 1
 popd
)
if not exist "%OUT%" mkdir "%OUT%" || exit /b 1
set "TMPAPP=%TEMP%\CV1Package-%RANDOM%-%RANDOM%.exe"
"%windir%\Microsoft.NET\Framework64\v4.0.30319\csc.exe" /nologo /out:"%TMPAPP%" /r:System.IO.Compression.dll /r:System.IO.Compression.FileSystem.dll Package.cs || exit /b 1
"%TMPAPP%" "%ROOT%" "%OUT%" || exit /b 1
