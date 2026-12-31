<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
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

## Online games with anti-cheat

**Do not play online games with a kernel anti-cheat on a system with Nagi. You can lose the account of the game.** A tester
got a permanent League of Legends ban on 2026-12-14, with the reason "third party tools". The tester had first
tried the game on a BC-250 with this driver about three days before. The cause is not confirmed.

An anti-cheat can judge these parts of the installation:

- The user mode part of the driver runs inside the game, as with each graphics driver. Its signature is not from AMD or
  Microsoft.
- The TPM 2.0 is software. It is not a hardware TPM.
- With the stock BIOS, Nagi EFI reports Secure Boot to Windows as enabled, although the BIOS does not enforce it.
- The platform keys of Secure Boot and the signature of the kernel driver belong to this project, not to Microsoft or
  AMD. The list of accepted signers also has the Microsoft authorities, because Windows must start.

The TPM and Secure Boot state apply to the whole computer, also when the game uses a different adapter. Ask the publisher
of the game before you play. This project does not help to get around an anti-cheat.

## Check the file first

Download Nagi only from the [releases of this repository](https://github.com/D-Ogi/amdgpu-wddm/releases/latest). An
unofficial copy can contain a virus. Before you run `setup.exe`, compare its SHA-256 with the table on the release page:

```powershell
Get-FileHash .\setup.exe
```

Use the name of your file in the command. If the two values are different, or the table does not name your file, stop
here and do not run the file.

## Method 1: Clean install via Nagi USB (recommended)

This method builds a bootable Windows 11 USB stick that pre-stages Nagi EFI, the signed CKS policy and the driver setup
program. You do not need to run "Reset this PC".

### On any Windows PC

1. Download `setup.exe` from the [latest release](https://github.com/D-Ogi/amdgpu-wddm/releases/latest), check the file and run it.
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

1. Download `setup.exe` from the [latest release](https://github.com/D-Ogi/amdgpu-wddm/releases/latest), check the
   file and run it. It checks the board, places Nagi EFI and the signed CKS policy on the EFI System Partition, and restarts the computer.
2. Open **Settings > System > Recovery > Reset this PC** once so Windows trusts the CKS policy under Secure Boot. Press
   **`F11`** (Boot Menu) on each restart during and after the reset and pick **Nagi EFI**.
3. After Windows boots through Nagi EFI, run `setup.exe` again and restart.
4. After login, **Nagi Control App** opens with driver status, clocks, temperature and fan control.

## Updating an existing installation

PCs that already completed CKS setup need no reset: open **Nagi Control App** and click **Install update**, or download
the latest `setup.exe`, check the file and run it.

## Smart App Control and SmartScreen

Windows may block an unsigned or newly signed installer before it starts.

Do the steps below only for a file that passed the check in [Check the file first](#check-the-file-first).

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
  `24`) from an administrator command prompt. Details: [CU mode design](../design/cu-mode.md).

## GPU firmware

The release does not contain the AMD GPU firmware. At each installation and update, the installer downloads the
firmware files for the detected GPU family and the AMD licence text `LICENSE.amdgpu` from the linux-firmware project
at commit `2b8daaf611fbade74f26a5b58ec1defe6a02f5e0`. It checks the SHA256 of each file before it stages the driver.
A missing or changed file stops the installation before any change.

The installer tries the first address of each file, then the second (3 tries each):

- `https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain/<path>?id=2b8daaf611fbade74f26a5b58ec1defe6a02f5e0`
- `https://gitlab.com/kernel-firmware/linux-firmware/-/raw/2b8daaf611fbade74f26a5b58ec1defe6a02f5e0/<path>`

### Cyan Skillfish (ASRock BC-250 and AMD Oberon)

| File | `<path>` | SHA256 |
|---|---|---|
| `cyan_skillfish2_ce.bin` | `amdgpu/cyan_skillfish2_ce.bin` | `5946efbf7e46ccfe7e9f965da56c35b1187469d1c1a49c8a9eff433eb3ab4723` |
| `cyan_skillfish2_me.bin` | `amdgpu/cyan_skillfish2_me.bin` | `d4ed4d968de0d7720f7c8215d42fdae727bf99cdf43cee6f8f864dc2584b17e2` |
| `cyan_skillfish2_mec.bin` | `amdgpu/cyan_skillfish2_mec.bin` | `b1c1f843a8faaa2de537d6ba05052a3776b5a1b73f8a3c3f5ed9d568489776a4` |
| `cyan_skillfish2_mec2.bin` | `amdgpu/cyan_skillfish2_mec2.bin` | `b1c1f843a8faaa2de537d6ba05052a3776b5a1b73f8a3c3f5ed9d568489776a4` |
| `cyan_skillfish2_pfp.bin` | `amdgpu/cyan_skillfish2_pfp.bin` | `50e56dc1913571ff589425d2b059bddfc5e8a2b4bc22d3eb78cac75d1e0479a1` |
| `cyan_skillfish2_rlc.bin` | `amdgpu/cyan_skillfish2_rlc.bin` | `20acefdb6128a36275f4382425a109a7c9927f6053eab685bb51164ff1d18cfb` |
| `cyan_skillfish2_sdma.bin` | `amdgpu/cyan_skillfish2_sdma.bin` | `15d0d3626da7f2513f03b13bb7e02eeeeccab276276ae27d0b6067b5f25e9e95` |
| `cyan_skillfish2_sdma1.bin` | `amdgpu/cyan_skillfish2_sdma1.bin` | `bd1c0b0f6a6a4f17ede034f2c844b6553fc444e08915c7bb500c09fde59d6255` |
| `LICENSE.amdgpu` | `LICENSES/LICENSE.amdgpu` | `572872598565dc3513470de971a32bf9db301f47afeef3636345eadae33b2eee` |

### Phoenix (Lenovo Legion Go)

| File | `<path>` | SHA256 |
|---|---|---|
| `psp_13_0_4_toc.bin` | `amdgpu/psp_13_0_4_toc.bin` | `11e3529d748e2b6b204681183360a6ead80665b8deda996dfcf35973f789fc3d` |
| `psp_13_0_4_ta.bin` | `amdgpu/psp_13_0_4_ta.bin` | `d54846f099aaa5f4f93c024cc64ce476ff569a2eacc033bee022f25391f9b19c` |
| `gc_11_0_1_imu.bin` | `amdgpu/gc_11_0_1_imu.bin` | `ac71f4eec713fc35b4a1fe27531e3eb04edd81eeac2cef64df01ac50d8510805` |
| `gc_11_0_1_rlc.bin` | `amdgpu/gc_11_0_1_rlc.bin` | `5f07dc1f0a75ecd9cb56d805ea869184a50ed9e43d811ebf833b8906534650ef` |
| `gc_11_0_1_pfp.bin` | `amdgpu/gc_11_0_1_pfp.bin` | `fb1ee527c05c55679c80a8bcf60fbb533724891baeb0eabc2917fc44e63a45dc` |
| `gc_11_0_1_me.bin` | `amdgpu/gc_11_0_1_me.bin` | `476db2ec7e33d1e126b1736649208443e3ccc68aa60e4978574cdbced2b26543` |
| `gc_11_0_1_mec.bin` | `amdgpu/gc_11_0_1_mec.bin` | `505ae64eccb2e4b4751fe18ec1b584e1f6b4c81d0f5ec089afbcf378cad59711` |
| `gc_11_0_1_mes_2.bin` | `amdgpu/gc_11_0_1_mes_2.bin` | `061f8820d6a06e80fe0def43cafb5d0a201810463ec86f38b99b6f63ad7b5cbb` |
| `gc_11_0_1_mes1.bin` | `amdgpu/gc_11_0_1_mes1.bin` | `3a8b60ea88b7adbbc71da0ddee0370d5d65c1d66186fd4f4ba9d16a854b24db8` |
| `sdma_6_0_1.bin` | `amdgpu/sdma_6_0_1.bin` | `708c2c2c45262c98ebe8e34e32c3f1ce8eb5b007bab560c9ea9b576a8e4d6768` |
| `dcn_3_1_4_dmcub.bin` | `amdgpu/dcn_3_1_4_dmcub.bin` | `41b8891cf59ee8f8d2fbb81d406308b3432c19d6e05c827e3439d615a79dbf32` |
| `LICENSE.amdgpu` | `LICENSES/LICENSE.amdgpu` | `572872598565dc3513470de971a32bf9db301f47afeef3636345eadae33b2eee` |

The same lists are in `manifest.json` (section `firmware`). `install.cmd -DryRun` shows the addresses and the SHA256
values and downloads nothing.

If the target computer has no internet connection:

1. On a computer with internet, download the files for your GPU family (9 files for Cyan Skillfish, 12 files for
   Phoenix, or all 20 unique files for an offline folder) from the addresses above (replace `<path>`). Keep the file
   names of the first column.
2. Copy the files to one folder on the target computer, for example `C:\amdgpu-wddm-firmware`.
3. From an administrator command prompt, run `install.cmd -FirmwareDir C:\amdgpu-wddm-firmware`. The installer checks
   the SHA256 of each file in the same way.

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
