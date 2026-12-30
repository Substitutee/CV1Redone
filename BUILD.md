# Building CV1 Redone

Open **CV1 Redone.sln** with Visual Studio and the Desktop development with C++ workload. Select **Release** and **x64**.

Build the CV1 Redone, SteamVR driver and Show tracking projects for the application and DLLs. The Pack project and the installer also require the Meta sensor driver files. Those third-party binaries are excluded from this source tree.

Before building the full solution or running Pack.bat, supply the following files from your own CV1 sensor driver package under `driver/meta/sensor/`.

- OCUSBVID.cat
- OCUSBVID.inf
- ocusbvid109.sys
- ocusbvid111.sys

To build the Windows installer, run `installer\Build Setup.bat` with the WiX 3 tools directory as the first argument and the release version as the second. Use a higher MSI version for each new release.
