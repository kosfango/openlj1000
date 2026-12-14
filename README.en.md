# OpenLJ1000

A Windows x64 USB printer driver for the **HP LaserJet 1000**. It uses the original HP USB cable and the standard Windows printer queue. Version 1.1.2 was tested on Windows 10 22H2 x64 with physical hardware.

[Русский](README.md) · [License](LICENSE)

## Build a driver package

This repository contains source code. Supply the original HP LaserJet 1000 firmware file `sihp1000.img` and a code-signing certificate trusted by the target machine. The build verifies the firmware SHA-256 against `6ef9ee2c414dbb3b790f62122b16e952ea7d59b31f82d8699de80f007865677e` and embeds it in the language monitor.

Install Visual Studio 2022 or Build Tools with x64 C++ tools and CMake, the Windows SDK, and WDK tools including Inf2Cat and SignTool. The build uses the signing certificate and private key from `Cert:\CurrentUser\My`. From the repository root, run:

```powershell
.\scripts\Build.ps1 -Firmware 'C:\HP\sihp1000.img' -SignerThumbprint '<certificate thumbprint>'
```

The script runs CTest, signs the DLLs, builds the catalog and verifies the package. The resulting INF, catalog, GPD, INI and two DLLs are in `package\`.

## Install and print

Connect the printer, turn it on and run this command from an elevated PowerShell window:

```powershell
pnputil /add-driver ".\package\ol1000.inf" /install
```

Open **Settings → Devices → Printers & scanners** and select **HP LaserJet 1000 (OpenLJ1000)**. If you need to create the queue manually, use **Add a local printer → Use an existing port**, select the LaserJet 1000 USB port and choose **Have Disk**. Browse to `ol1000.inf` and print a test page.

The driver supports A4 and Letter, portrait and landscape, and 300 or 600 dpi monochrome printing. Under **Printing preferences → Layout → Advanced**, you can turn on **Toner saving (EconoMode)** or select **Print density** from 1 (lightest) to 5 (darkest). The defaults are EconoMode off and density 3.

Remove the queue in **Printers & scanners**. To remove the package too, disconnect the printer, remove its queues and open `printui.exe /s /t2`. Select the OpenLJ1000 driver and **Remove driver and driver package**.

## Hardware and verification

The USB cable uses Microsoft's inbox USB printer driver (`03F0:0517`). The INF matches the child device `USBPRINT\Hewlett-Packardhp_La85C5`. Unidrv supplies the raster, which the renderer encodes as ZjStream/JBIG. The language monitor uploads volatile firmware on the first job after power-on and waits for the printer's named PJL job-end report before acknowledging completion.

Hardware checks covered firmware upload, text and graphics, queue completion, printer removal and reinstallation, and visible density changes. All ten density/EconoMode combinations were checked against captured print data. [Tests](tests/)

## Credits

The renderer, protocol code and language monitor derive from Project Benteveo at revision `d45aa971e718b806e19f23627201d17309df9588`. Protocol work builds on foo2zjs and Markus Kuhn's JBIG-KIT. Hangyu's driver served as a reference for the LaserJet 1000. Source is licensed under GPL-2.0-or-later. Supply HP firmware separately. [Project Benteveo](https://github.com/hernandp/OpenHPZJS1005-x64-drv) · [foo2zjs](https://github.com/OpenPrinting/foo2zjs) · [hplj1000x64](https://github.com/hangyu1987/hplj1000x64)
