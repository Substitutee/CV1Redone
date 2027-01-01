# CV1 Redone web installer

Distribute CV1-Redone-Web-Setup.msi version 1.2.1 once. It reads the packages branch of [Substitutee/CV1Redone](https://github.com/Substitutee/CV1Redone). Older installers that use GitHub Releases must be replaced once.

## Upload an update

1. Create a branch named **packages** from main the first time. Keep it separate from main.
2. Increase **CV1_BUILD** in **frontend/src/updates.h** for each new package (maximum 65535). Run **Make Package.bat** in this directory on the build PC. The script builds the app with Pack.bat and writes three files into **frontend/build/package-upload**. The build requires the sensor files described in BUILD.md. To package an existing build, pass the built app directory and the output directory as arguments.
3. Open the [packages upload page](https://github.com/Substitutee/CV1Redone/upload/packages). Drag all three files from the output folder into the root of that branch. Upload **version.txt**, **CV1-Redone-Package.zip** and **CV1-Redone-Package.zip.sha256** together, without extracting or renaming them.
4. Commit all three files together to packages. The branch is public. Grant write access only to trusted maintainers. No tag, release or merge to main is required.
5. Close CV1 Redone and SteamVR. Run the MSI to install, or choose **Repair** to pull the current package again. Uninstall works offline. User data stays in Data.

The MSI checks the repository identity, resolves a single commit, fetches both files over HTTPS, verifies the SHA-256 checksum, and accepts only the paths in Files.txt. This protects against a mismatched download. Anyone who can change both files can distribute a new build. The checksum is not a publisher signature. To roll back, restore all three files together from a known good commit and run Repair.

The GUI checks version.txt once at startup. A higher build enables Install update on web MSI installations. Close SteamVR first. After installation, reopen CV1 Redone. Esc dismisses the notice and the Driver tab lets you reopen it.

## Rebuild the installer

Run **Build Web Setup.bat** with the WiX 3.14 tools directory containing candle.exe and light.exe. Restore the NuGet packages WixToolset.Dtf.CustomAction and WixToolset.Dtf.WindowsInstaller at version 5.0.2 to the default NuGet global packages directory. The optional fourth argument overrides that directory. The second and third arguments override the icon path and output directory. Use Windows x64 and .NET Framework 4.7.2 or newer. The offline installer remains available via the parent directory.

The same web MSI works for app updates with the same file layout. A different layout requires updating Files.txt and the corresponding directory and removal entries in WebSetup.wxs, then building an MSI with a higher installer version and a new ProductCode. Keep the UpgradeCode.
