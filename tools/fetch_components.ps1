# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Umut Can ÖZCAN
# Fetches the USB stack the ESP-IDF builds use into components/arduino_tinyusb (not kept in this repository).
# Same sources the board was built with: esp32-arduino-lib-builder a1b049d and TinyUSB db48be663, both unmodified.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$tmp = Join-Path $env:TEMP ("bekkey-lib-builder-" + [guid]::NewGuid())
git clone --filter=blob:none https://github.com/espressif/esp32-arduino-lib-builder $tmp
git -C $tmp checkout a1b049d
$dst = Join-Path $root 'components\arduino_tinyusb'
New-Item -ItemType Directory -Force (Split-Path $dst) | Out-Null
Copy-Item -Recurse (Join-Path $tmp 'components\arduino_tinyusb') $dst
git clone --filter=blob:none https://github.com/hathach/tinyusb (Join-Path $dst 'tinyusb')
git -C (Join-Path $dst 'tinyusb') checkout db48be663
Remove-Item -Recurse -Force $tmp
Write-Host "components\arduino_tinyusb ready"
