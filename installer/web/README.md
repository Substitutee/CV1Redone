# CV1 Redone web setup

Distribute CV1-Redone-Web-Setup.msi once. The MSI fetches CV1-Redone-Package.zip from the latest stable GitHub release at https://github.com/Substitutee/CV1Redone. Publish that ZIP as a release asset with the exact filename. GitHub's automatic source archive is separate.

## Release an app update

1. Build on Windows x64 with the Visual Studio C++ tools and the sensor package described in BUILD.md.
2. Run Make Package.bat in this folder. It rebuilds the app and writes CV1-Redone-Package.zip to the project root using the 15 paths in Files.txt. Alternatively, pass the path to a complete built app folder and an output directory to skip rebuilding.
3. Create a stable GitHub release with a new tag, attach the ZIP, and set it as the latest release. Test a clean install and a repair with the published asset before announcing the release.

Keep the MSI download link stable. Close CV1 Redone and SteamVR, run the same MSI and choose Repair to fetch the latest package. Uninstall works offline. Windows lists the web setup version separately from the app release tag. The installer follows the release marked latest, even if it is an older build.

## Build the web installer

Run Build Web Setup.bat with the path to the WiX 3.14 binary directory containing candle.exe, light.exe and the SDK. Use a Windows computer with .NET Framework 4.7.2 or newer. The original offline installer remains available through the parent directory.

No MSI rebuild is needed for app changes that keep the same files. If the package layout changes, update Files.txt and the matching directory and removal entries in WebSetup.wxs, then issue a new web MSI with a new ProductCode and a higher installer version. Keep the UpgradeCode.

Setup uses HTTPS, checks the public repository ID, compares the ZIP to GitHub's SHA-256 asset digest and accepts only the listed files. This trusts the maintainers of the repository. It does not verify an independent publisher signature. Restrict release write access. User data stays in the Data subfolder.
