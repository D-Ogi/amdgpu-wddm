# Nagi (`amdgpu-wddm`) installation guide

This guide covers installing, updating, troubleshooting and removing the Nagi Windows 11 driver.

## Requirements

- **Board**: ASRock BC-250 (AMD Cyan Skillfish APU, `gfx1013`). Running `setup.exe` on another Windows PC never installs
  a driver there. It lets you create a Nagi Windows 11 USB stick instead.
- **Operating system**: Latest **Windows 11 Pro or Enterprise (x64)** (24H2 or newer, build `26100+`). Windows 11 Home
  does not support Custom Kernel Signers (CKS).
- **Security**: **Nagi EFI**, **Secure Boot**, **CKS** and **TPM 2.0** are used by default. Windows Test Mode is not
  supported.
- **Connection**: An internet connection is required during setup.

## Method 1: Clean install via Nagi USB (recommended)

This method builds a bootable Windows 11 USB stick that pre-stages Nagi EFI, the signed CKS policy and the driver setup
program. You do not need to run "Reset this PC".

### On any Windows PC

1. Download `setup.exe` from the [latest release](https://github.com/D-Ogi/amdgpu-wddm/releases/latest) and run it.
2. Select **Create Nagi Windows 11 USB**.
3. Pick your official Windows 11 Pro/Enterprise x64 ISO, or use the built-in official ISO helper inside the wizard:
   - Open Microsoft's official Windows 11 download page in your browser and let setup detect the finished download in
     `Downloads`.
   - Paste a direct official `microsoft.com` ISO link (with an optional verification checksum) to download with resume.
4. Select a USB flash drive (**12 GB to 128 GB**, all data on the drive will be erased) and write the USB stick.
5. Plug the USB stick into the target PC, press **`F11`** (Boot Menu) at power-on, boot the USB drive and install
   Windows 11.
6. Finish Windows first-run setup. Nagi setup starts automatically after login and completes the driver installation.

You can also open the same USB builder inside **Nagi Control App** (`Driver > Create Nagi Windows 11 USB`).

### On Linux or macOS

Use the pure Python 3.9+ USB creator in [tools/nagi-usb-creator](../../tools/nagi-usb-creator/README.md) (CLI or Tkinter
wizard, same built-in official ISO helper, byte-compatible USB layout).

## Method 2: Existing Windows 11 install

Use this method if Windows 11 Pro or Enterprise is already installed on the target PC.

1. Download and run `setup.exe` from the [latest release](https://github.com/D-Ogi/amdgpu-wddm/releases/latest). It
   checks the board, places Nagi EFI and the signed CKS policy on the EFI System Partition, and restarts the computer.
2. Open **Settings > System > Recovery > Reset this PC** once so Windows trusts the CKS policy under Secure Boot. Press
   **`F11`** (Boot Menu) on each restart during and after the reset and pick **Nagi EFI**.
3. After Windows boots through Nagi EFI, run `setup.exe` again and restart.
4. After login, **Nagi Control App** opens with driver status, clocks, temperature and fan control.

## Updating an existing installation

PCs that already completed CKS setup need no reset: open **Nagi Control App** and click **Install update**, or download
and run the latest `setup.exe` directly.

## Smart App Control and SmartScreen

Windows may block an unsigned or newly signed installer before it starts.

### Smart App Control

If Windows shows **Smart App Control blocked an app that may be unsafe**, turn Smart App Control off before running
`setup.exe`:

![Smart App Control blocked an app that may be unsafe, with the buttons Okay and Get apps from the Store](../media/sac-1-blocked.webp)

1. Open **Windows Security > App & browser control > Smart App Control settings**.
   ![Windows Security, the page App & browser control with the link Smart App Control settings](../media/sac-2-app-browser.webp)
2. Select **Off**.
   ![The Smart App Control page with the options On, Evaluation and Off](../media/sac-3-settings.webp)
3. Confirm **Yes, I'm sure** and approve the administrator prompt.
   ![The question Are you sure, with the buttons Close and Yes, I'm sure](../media/sac-4-confirm.webp)
4. Check that the setting shows **Off**, then run `setup.exe` again.
   ![The Smart App Control page with Off selected](../media/sac-5-off.webp)

### SmartScreen

If Microsoft Defender SmartScreen shows **Windows protected your PC**, select **More info** and then **Run anyway**:

![The SmartScreen message Windows protected your PC, with the link More info](../media/smartscreen-1-protected.webp)

![The same message after More info, with the buttons Run anyway and Don't run](../media/smartscreen-2-run-anyway.webp)

## Settings

- **Graphics cores: the driver uses 24 of the 40 compute units of the GPU** after a normal install. Switch between
  **Standard (24)** and **All (40)** in **Nagi Control App** on its Graphics page, or pass `install.cmd -CuMode 40` (or
  `24`) from an administrator command prompt. Details: [CU mode design](../archive/design/cu-mode.md).

## Troubleshooting

- **`state prepare failed (exit 13)` after Reset this PC**: open Command Prompt as administrator, run:
  ```
  sc delete bc250kmd
  ```
  Then run `setup.exe` again.
- **Code 52 (signature error)**: confirm the PC started through **Nagi EFI** (`F11` Boot Menu) and that Secure Boot is
  on (`Confirm-SecureBootUEFI` returns `True` in an administrator PowerShell). If you skipped the one-time **Reset this
  PC** after a fresh CKS setup on an existing install, run it once.
- **Driver fell back to the basic Windows adapter**: after two unconfirmed starts, the boot-loop guard stops loading the
  GPU driver so the desktop stays reachable. Open **Nagi Control App** to view the cause and re-enable or repair the
  driver.
- **Bring your own KEK / custom CKS policy (advanced)**: see [tools/win/cks-policy](../../tools/win/cks-policy/README.md).

## Uninstall

1. Open **Settings > Apps > Installed apps**, select **Nagi (amdgpu-wddm)** and click **Uninstall** (or run the
   uninstaller from the release folder).
2. Restart the computer when prompted. Windows returns to `Microsoft Basic Display Adapter`.

## Reporting a bug

Open an issue on [GitHub Issues](https://github.com/D-Ogi/amdgpu-wddm/issues) and attach the support bundle generated by
**Nagi Control App** (`Support > Create support file`) or by `setup.exe` on failure. The bundle collects driver logs and
hardware state without personal files or serial numbers.
