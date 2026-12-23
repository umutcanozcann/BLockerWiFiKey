# BLockerWiFiKey

**A BitLocker startup key that only works at home.** An ESP32-S2 board, plugged into the PC, holds the BitLocker startup key file (`.BEK`). It hands the file to the Windows Boot Manager as a USB drive, but only after it has found and joined one specific Wi-Fi network. Away from that network the drive stays empty and the PC asks for the recovery key as usual.

The board presents itself as a USB composite device:

* a **USB drive**: a virtual, read-only FAT16 disk generated on the fly, holding one file, the `.BEK`;
* a **keyboard**: it presses ENTER on the BitLocker screen when the key arrived too late, so that BitLocker looks for it again;
* a **serial port**: only in the service firmware, for maintenance (see [Two firmwares](#two-firmwares)).

> **Status:** a personal project, built and tested on one board and one PC (Windows 11, December 2026). The parts that were not tested are listed under [Not verified](#not-verified). Read them before you rely on it.

---

## Contents

- [How it works](#how-it-works)
- [Security model](#security-model)
- [Hardware](#hardware)
- [Building](#building)
- [Configuration](#configuration)
- [Update signing keys](#update-signing-keys)
- [Flashing and locking](#flashing-and-locking)
- [Two firmwares](#two-firmwares)
- [Serial commands](#serial-commands)
- [Measured](#measured)
- [Not verified](#not-verified)
- [Repository layout](#repository-layout)
- [Third-party software](#third-party-software)
- [License](#license)

---

## How it works

### Network check

The board scans for the configured network. `AUTHENTICATION_MODE` sets how strict the check is:

| Mode | Authorized when |
|---|---|
| 0 | the SSID is seen |
| 1 | the SSID is seen from the configured BSSID (the access point's MAC) |
| 2 (recommended) | the board joins that SSID on that BSSID with WPA2 and the password |

Once the network is verified, the key is copied from flash (NVS) into RAM and the USB drive reports a medium. If the network is gone for 15 s, authorization is withdrawn and the key in RAM is wiped. The LED is on while the network is verified and blinks fast while it is not.

### The virtual disk

[`src/vdisk.h`](src/vdisk.h) builds every sector on request: an MBR with one FAT16 partition (4 MB), two FATs, a root directory with one long-file-name entry and the key file. The file is marked read-only, hidden and system. Writes are refused with "write protected". With no authorization the drive answers "medium not present" for every read.

### Telling the boot screen from Windows

The board needs to know whether the PC is still in the boot environment or already running Windows: ENTER must never be sent to a running Windows.

* On the test PC the UEFI never switched the keyboard to the HID BOOT protocol, so that could not be used.
* What did work: Windows sends SCSI **MODE SENSE(6)** about 0.2 s after the drive connects; the boot environment never does. The board therefore counts a connection as **pre-boot** until it sees MODE SENSE(6).
* A software restart of the board (OTA, `REBOOT`) does not make Windows re-enumerate the drive, so no MODE SENSE arrives. The "Windows seen" flag is therefore kept in RTC memory across every reset except power-on.

The UEFI settings screen also counts as pre-boot: **unplug the board before you enter the BIOS setup**, or it will press ENTER there.

### ENTER on the BitLocker screen

ENTER is sent only during a pre-boot session in which the key file has not been read, and never in the first 8 s after the connection:

| Situation | ENTER |
|---|---|
| no authorization | 30 s after the connection, then every 30 s |
| authorization arrived in the middle of the session | when the medium is ready + 2 s, but not before 20 s into the session (ENTER at 8-10 s had no effect, at 30 s it worked) |
| authorized from the start, but the key was not read | 45 s after the connection, then every 10 s |

`RETRY_USE_CTRL_ALT_DEL` sends Ctrl+Alt+Del instead. `-DDRY_ENTER` builds a firmware that only logs instead of pressing keys.

### After the key was read

* **Eject:** 20 s after the key file was last read (`EJECT_AFTER_READ_MS`), the drive reports "medium not present". The USB connection stays; Windows shows an empty removable drive. The drive comes back by itself on the next boot.
* **Standby:** 5 minutes after the last USB connection (`SHUTDOWN_AFTER_MEDIA_MS`), and only once Windows was seen, the daily firmware wipes the key from RAM, turns Wi-Fi off and restarts as a **plain USB keyboard**: no drive, no network, LED off, and the code that presses keys does not run.
  * It goes back to drive mode when USB has been suspended for 3 s (the PC shut down or went to sleep), when a second USB connection arrives (the PC restarted), or when no USB connection came within 15 s. A power-up always starts in drive mode.
  * The Windows condition is there because standby at the boot screen would leave that boot without a key.
  * The first 5 minutes after the PC boots or the board is plugged in are the maintenance window for an OTA update; the board does not go to standby during an update.
  * In standby the board stays listed as a keyboard in Device Manager. After a wake from sleep the drive is expected to show up again for a few minutes (by design, not tested).
  * Up to 20 December 2026 the board went into deep sleep instead and needed its power cut to come back. On a PC that keeps USB powered while it is off, it did not wake up for the next boot and gave no key. **If you built that version, update.**

---

## Security model

What it protects against: someone who takes the PC, or the PC and the board, away from your network. Without the network the board never shows the key.

What it does **not** protect against:

* **Anyone in range who knows the Wi-Fi password.** The Wi-Fi password is the real secret. With the BSSID check, the board also accepts only your own access point, not another one with the same SSID.
* Someone with physical access can erase or break the board through the BOOT button and USB, but with flash encryption on they cannot read it. Download mode itself (`DIS_DOWNLOAD_MODE`) was left enabled.
* **There is no Secure Boot.** Someone who desolders the flash and writes a valid encrypted image is stopped only by the flash encryption key.
* Published lab-grade hardware attacks against the ESP32-S2.

**Keep your BitLocker recovery password.** The board is a convenience, not a backup. If it breaks, is wiped or loses its network, the recovery password is the only way in.

### Flash encryption (eFuses)

The `s2enc`, `s2day` and `s2lock` builds turn on ESP32-S2 flash encryption, and the key store (NVS) is encrypted with keys kept in an encrypted `nvs_key` partition. Without this the `.BEK`, the Wi-Fi password and the OTA password sit in flash as plain text.

**Burning eFuses is permanent.** The author's board was locked in two stages:

1. **Development mode** (`s2enc` written in plain text; its bootloader encrypts the flash on first boot). Burned: an on-chip-generated, read-protected `XTS_AES_128_KEY`, `SPI_BOOT_CRYPT_CNT = 0b001`, `DIS_DOWNLOAD_ICACHE`, `DIS_DOWNLOAD_DCACHE`, `HARD_DIS_JTAG`, `DIS_BOOT_REMAP`, `DIS_LEGACY_SPI_BOOT`. Encrypted re-flashing over USB still works (`esptool write-flash --encrypt`). This is not a safe end state: someone could have their own firmware encrypted and written from download mode and then read the key store.
2. **Release mode** (the `LOCK2 EVET-KALICI` serial command, which exists only in a build with `-DSTAGE2_CMD`; it calls `esp_flash_encryption_set_release_mode()`). Result read back on the board: `SPI_BOOT_CRYPT_CNT = 0b111`, `DIS_DOWNLOAD_MANUAL_ENCRYPT`, `ENABLE_SECURITY_DOWNLOAD`, `WR_DIS_DIS_ICACHE`. After this there is **no USB recovery**; the only way to change the firmware is a signed update over Wi-Fi.

On the encrypted board, a raw 4 MB dump showed an entropy of 7.95-8.00 for the bootloader, partition table, NVS and both app slots, and none of the network name, Wi-Fi password, OTA password or key file name in plain text. The key file name still appears in the log (LittleFS, not encrypted).

The partition table ([`partitions.csv`](partitions.csv)) is frozen once the board is locked:

```
nvs 0x9000/20K · otadata · app0 0x10000/1536K · app1 0x190000/1536K · spiffs 0x310000/892K · nvs_key 0x3EF000/4K (encrypted) · coredump
```

### Signed updates over Wi-Fi

* The board listens for updates (ArduinoOTA, port 3232) only while the network is verified. mDNS announcements are off; reach it by IP.
* An update needs both the OTA password and an **ECDSA-P256 signature** (SHA-256) made with your private key. Unsigned and wrongly signed images are rejected ("Signature Verification Failed").
* **Rollback:** a new firmware is confirmed only after it has joined the network and opened the update port. If it restarts before that, the bootloader goes back to the previous slot.
* **Keep the private key and the OTA password.** If either is lost, a locked board can never be updated again.

---

## Hardware

| Part | Notes |
|---|---|
| ESP32-S2 board | ESP32-S2FNR2, LOLIN S2 Mini compatible; LED on GPIO15 |
| PC | Windows 10/11 with BitLocker on the system drive and a **startup key** protector; the UEFI must boot with USB drives available |
| Wi-Fi | a 2.4 GHz network the board can join |

---

## Building

Requirements: [PlatformIO](https://platformio.org/) with the espressif32 platform, Python, git.

```powershell
git clone https://github.com/umutcanozcann/BLockerWiFiKey
cd BLockerWiFiKey
copy src\config.example.h src\config.h            # your network
copy src\ota_secret.example.h src\ota_secret.h    # a long random OTA password
.\tools\fetch_components.ps1                      # TinyUSB component for the ESP-IDF builds
```

Create the update signing key ([below](#update-signing-keys)), then:

```powershell
python -m platformio run -e s2idf                 # once, so the framework package is installed
python tools\patch_core.py "$env:USERPROFILE\.platformio\packages\framework-arduinoespressif32"
$env:BEK_CDC='0'; python -m platformio run -e s2day   # daily firmware
Remove-Item Env:BEK_CDC; python -m platformio run -e s2enc   # service firmware
```

* `tools/patch_core.py` patches the Arduino core (originals kept as `.orig`): with no medium, READ10/WRITE10 answer with sense 02/3A/00 instead of not answering, and every SCSI and HID request is counted through `bek_hook()`, which the pre-boot detection relies on.
* When settings change, delete `sdkconfig.<env>`; when bootloader settings change, also delete `.pio\build\<env>\bootloader*`, or the old bootloader stays.
* Building one environment deletes the other's `.pio\build` folder: copy the `firmware.bin` you want to keep.
* Each build is worth checking: `sdkconfig.s2day` equals `sdkconfig.s2enc`; `USBSerial` is not in the daily build's map file; `LOCK2` is not in either binary.

| Environment | What it is |
|---|---|
| `s2` | prebuilt Arduino framework, no security settings |
| `s2idf` | Arduino + ESP-IDF 6.1.1 combined, settings as stock, custom partition table |
| `s2enc` | `s2idf` + flash encryption, development mode: the **service** firmware (USB serial port) |
| `s2day` | `s2enc` without the USB serial port: the **daily** firmware |
| `s2lock` | flash encryption in release mode; its bootloader burns the eFuses by itself. Built and inspected, never run |

`pio run -t upload` is disabled in every environment on purpose.

---

## Configuration

Everything is in `src/config.h` (copied from [`src/config.example.h`](src/config.example.h)): network, BSSID, password, authentication mode, timings and the eject and standby times. `config.h` and `ota_secret.h` are ignored by git; never commit them, and never publish a built `.bin`: the network name, Wi-Fi password and OTA password are compiled into it.

---

## Update signing keys

The signing tool comes with the Arduino framework:

```powershell
$t = "$env:USERPROFILE\.platformio\packages\framework-arduinoespressif32\tools\bin_signing.py"
mkdir keys
python $t --generate-key ecdsa-p256 --out keys\ota_private_key.pem
python $t --extract-pubkey keys\ota_private_key.pem --out keys\ota_public_key.pem
copy keys\ota_public_key.h src\ota_public_key.h
```

`--extract-pubkey` also writes `keys\ota_public_key.h` (the `PUBLIC_KEY` byte array the firmware checks signatures with). `tools/ota.py` signs with `keys/ota_private_key.pem` before every upload. Back the private key up somewhere safe.

---

## Flashing and locking

**First flash, unlocked board** (hold BOOT while plugging in; the board appears in ROM download mode):

```
esptool --port COMx write-flash 0x1000 bootloader.bin 0x8000 partitions.bin 0xe000 boot_app0.bin 0x10000 firmware.bin
```

then press RESET. On the test PC Windows did not notice the software switch to download mode, so BOOT had to be held by hand.

**Writing the key file** (service firmware):

```
python tools\bk.py COMx PROVFILE <your .BEK file>
```

It prints the file's size and SHA-256 but never its content; `STATUS` shows the same SHA-256 from the board. With NVS encryption on, a key written before encryption can no longer be read and has to be written again.

**Updates over Wi-Fi:**

```
python tools\ota.py <board IP> .pio\build\s2day\firmware.bin
```

**Locking.** Read the [flash encryption](#flash-encryption-eFuses) section first.

* Stage 1 is irreversible but still recoverable over USB (`esptool --port COMx write-flash --encrypt 0x10000 firmware.bin`).
* Stage 2 is not recoverable.
* Before stage 2, check: a cold boot with the network off and then on, the BitLocker screen timing, that the `.BEK` matches the system drive's protector, and that the recovery password is backed up.
* On a locked board, never send write, erase or espefuse commands if it ever shows up in download mode: secure download mode accepts raw writes and the firmware cannot be restored.

---

## Two firmwares

| | Daily (`s2day`) | Service (`s2enc`) |
|---|---|---|
| USB | drive + keyboard (PID 0x80C3); in standby keyboard only (PID 0x80C4) | drive + keyboard + serial port (PID 0x80C2) |
| Serial commands | none | yes |
| Standby after 5 min | yes | no |

Maintenance: load the service firmware by OTA → do the work (`bk.py COMx LOG`, …) → load the daily firmware again. The log (LittleFS) is shared, so the service firmware reads what the daily one wrote. Without a serial port, find the board's IP from its MAC (`arp -a`).

---

## Serial commands

Service firmware only, 115200 baud, through `python tools\bk.py COMx <command>`:

| Command | Does |
|---|---|
| `STATUS` | network, authorization, medium, USB state, key name/size/SHA-256, eject state, slot and build, eFuses, configuration |
| `LOG` / `CLRLOG` | print / clear the log (`LOG` waits up to 90 s) |
| `FORCE 1` / `FORCE 0` | test only: show the medium under Windows too / back to normal |
| `PROVFILE <file>` | write the key file (sent as `PROV <name> <hex>`) |
| `WIPE` | delete the key from the board |
| `REBOOT` | restart |

Log and status messages are in Turkish.

---

## Measured

All on the author's board and PC, Windows 11, December 2026.

* **Enumeration under Windows:** USB drive "No Media" without the network; HID keyboard; the drive under Windows is FAT, 4,112,384 bytes, read-only, one file with the right name and attributes; `chkdsk` found no errors; writes refused as "write protected".
* **Boot Manager read the `.BEK` from the board** and the PC booted.
* **Cold boot after a power cut** (encrypted board, network coming up late): USB at 11 s, four ENTERs while there was no network (41/78/115/152 s), network at 179 s, ENTER at 181 s, key read at 198 s, Windows at 213 s, with no one at the keyboard.
* **Eject:** key read at 43.6 s → Windows took over at 57.5 s → "Windows seen" at 57.9 s → drive ejected at 63.6 s, exactly 20.0 s after the read.
* **Standby:** 5 minutes after the connection the board changed to keyboard only (PID 0x80C4) and left the network; it then stayed in standby for 56 minutes until the PC was restarted.
* **Windows "Restart" from standby:** the board saw USB suspend and went back to drive mode. From the board's log for that boot: network verified at 7.0 s, ENTER at 24.4 s, key read at 40.2 s, Windows seen at 58.9 s, drive ejected at 60.2 s, no ENTER under Windows.
* **Updates:** unsigned and wrongly signed images rejected; consecutive signed updates alternated app0/app1; a firmware that did not confirm itself rolled back to the previous slot after a restart; a wrong OTA password was rejected.
* **No ENTER under Windows:** in every run the ENTER count under Windows stayed 0. One bug of this kind was found and fixed: after a software restart the board took a running Windows for pre-boot and sent six ENTERs. The "Windows seen" flag now survives restarts.

---

## Not verified

* With the standby firmware: shutdown + power-on, sleep and wake, Fast Startup and resume from hibernation. Windows "Restart" was tested once.
* A restart of the board in the middle of the BitLocker screen (for example an OTA at that moment).
* The drive coming back after an eject without a power cut.
* The crash/watchdog path for the "Windows seen" flag.
* Other PCs and UEFIs: the MODE SENSE(6) signature and the timings were measured on one PC only.

---

## Repository layout

```
src/main.cpp              Wi-Fi check, USB drive and keyboard, boot session state machine, log, OTA, serial commands
src/vdisk.h               read-only FAT16 virtual disk built on request
src/config.example.h      settings template (copy to config.h)
src/ota_secret.example.h  OTA password template (copy to ota_secret.h)
partitions.csv            partition table (frozen after locking)
sdkcfg/                   ESP-IDF settings: stock, partitions, development (enc) and release (lock) encryption
platformio.ini            environments s2, s2idf, s2enc, s2day, s2lock
tools/bk.py               serial commands
tools/ota.py              sign and upload over Wi-Fi
tools/patch_core.py       Arduino core patches (MSC sense, request counters)
tools/fetch_components.ps1  fetch the TinyUSB component
```

---

## Third-party software

Not included in this repository; downloaded at build time or by `tools/fetch_components.ps1`, each under its own license:

| Component | License |
|---|---|
| [ESP-IDF](https://github.com/espressif/esp-idf) | Apache-2.0 |
| [Arduino core for ESP32](https://github.com/espressif/arduino-esp32) | LGPL-2.1 |
| [esp32-arduino-lib-builder](https://github.com/espressif/esp32-arduino-lib-builder) (`arduino_tinyusb` component) | no license file in its repository (checked December 2026) |
| [TinyUSB](https://github.com/hathach/tinyusb) | MIT |
| ESP-IDF managed components listed in `dependencies.lock` | their own licenses |

A firmware binary built from this repository contains these components. Whoever distributes one must ship their license notices with it; for the LGPL-2.1 part, they must also make the sources available so it can be rebuilt against a changed library.

---

## License

Copyright (C) 2026 Umut Can ÖZCAN

This program is free software: you can redistribute it and/or modify it under the terms of the **GNU General Public License** as published by the Free Software Foundation, either **version 3** of the License, or (at your option) any later version. The full text is in [LICENSE](LICENSE).

It is distributed in the hope that it will be useful, but **without any warranty**; without even the implied warranty of merchantability or fitness for a particular purpose. Burning eFuses is permanent and a mistake can lock you out of a board or delay a boot: use it at your own risk and keep your BitLocker recovery password.

Versions up to 20 December 2026 (commit `3a132b8`) were published under the Apache License 2.0.

`sdkcfg/stock_sdkconfig` is a copy of the configuration file generated by Espressif's Arduino library builder.

## Trademarks

Microsoft, Windows and BitLocker are trademarks of the Microsoft group of companies. BLockerWiFiKey is an independent project; it is not affiliated with, sponsored or endorsed by Microsoft. The project name does not use the BitLocker trademark; "BitLocker" in this text only describes the Windows feature the device works with.
