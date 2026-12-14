# OpenLJ1000

Print from Windows x64 applications to an **HP LaserJet 1000** using its original USB cable and the standard Windows print queue. The driver supports A4 and Letter, 300 and 600 dpi, toner saving and five density levels.

**[Download the Windows x64 driver](https://github.com/kosfango/openlj1000/releases/latest)** · [Русский](README.ru.md)

## Installation

Download and extract `OpenLJ1000-1.1.3-x64.zip` from the release assets. Connect the printer and turn it on. On a new PC, review **Signing** below. From an elevated 64-bit PowerShell in the extracted folder, run:

```powershell
powershell.exe -NoProfile -ExecutionPolicy RemoteSigned -File .\Install.ps1
```

Setup reuses a local firmware image, looks for the original `lj1000hostbased-en.exe` beside the installer or in Downloads, then tries HP's server. It extracts the image without running the old installer, checks its SHA-256 and places it in `%ProgramW6432%\OpenLJ1000`. To install offline, add `-Firmware 'C:\HP\sihp1000.img'` or pass the original English EXE.

In **Printers & scanners**, select **HP LaserJet 1000 (OpenLJ1000)** and print a test page. If you need to create the queue manually, use **Add a local printer → Use an existing port**, choose the LaserJet 1000 USB port and **Have Disk**, then browse to `package\ol1000.inf`. The first job after power-on loads the firmware.

### Signing

The release is signed with the project's own certificate. If local policy allows it, compare the SHA-256 of the supplied public certificate with the value in the release notes. Importing it into the root store grants machine-wide trust. The installer leaves this decision to the administrator.

```powershell
Get-FileHash .\OpenLJ1000.cer -Algorithm SHA256
# After checking the fingerprint and deciding to trust the certificate:
Import-Certificate -FilePath .\OpenLJ1000.cer -CertStoreLocation Cert:\LocalMachine\Root
Import-Certificate -FilePath .\OpenLJ1000.cer -CertStoreLocation Cert:\LocalMachine\TrustedPublisher
```

## Preferences and removal

Open **Printing preferences → Layout → Advanced** to change toner saving (default off) and print density (1–5, default 3). Remove the queue in **Printers & scanners**. For a full uninstall, disconnect the printer, remove its queues, remove the driver and package in `printui.exe /s /t2`, then delete the OpenLJ1000 firmware folder under Program Files.

## Build

Install Visual Studio 2022 or Build Tools with C++ x64 and CMake, the Windows SDK and WDK with Inf2Cat and SignTool. Use a trusted code-signing certificate with a private key in `Cert:\CurrentUser\My`.

```powershell
powershell.exe -NoProfile -ExecutionPolicy RemoteSigned -File .\scripts\Build.ps1 -SignerThumbprint '<certificate thumbprint>'
```

The build resolves the firmware for the USB tests automatically. You can place it in `firmware\sihp1000.img` or pass `-Firmware`. The script runs CTest, signs the modules and catalog, verifies the package and creates the distribution ZIP in `release\`. It can automatically select a single valid local certificate named `CN=HPLJ1000ZJS Test Signing`.

## Hardware and credits

Printing, Cyrillic text, graphics, density adjustment and queue completion were tested with a real HP LaserJet 1000, USB `03F0:0517`, on Windows 10 22H2 x64. Windows 11 has not been independently tested. Unidrv supplies raster data, the renderer encodes ZjStream/JBIG and the monitor waits for named PJL job completion.

Source is GPL-2.0-or-later. HP firmware is subject to the original HP package terms. The renderer and monitor derive from Project Benteveo (`d45aa971`). Protocol and compression work builds on foo2zjs and Markus Kuhn's JBIG-KIT. Hangyu's driver served as a reference for the LaserJet 1000. [License](LICENSE) · [Benteveo](https://github.com/hernandp/OpenHPZJS1005-x64-drv) · [foo2zjs](https://github.com/OpenPrinting/foo2zjs) · [Hangyu](https://github.com/hangyu1987/hplj1000x64)
