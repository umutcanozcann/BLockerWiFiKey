// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Umut Can ÖZCAN
// ESP32-S2 Wi-Fi controlled BitLocker startup key - configuration
// Copy this file to config.h and fill in your own network. config.h is ignored by git.
#pragma once

// --- Wi-Fi ---
#define TARGET_SSID          "your-network-name"
#define TARGET_BSSID         "00:00:00:00:00:00"   // your access point's MAC; leave "" to skip the BSSID check
#define WIFI_PASSWORD        "your-wifi-password"
// 0: SSID seen  1: SSID + BSSID seen  2: SSID + BSSID + WPA2 connection with the password (recommended)
#define AUTHENTICATION_MODE  2

#define WIFI_SCAN_INTERVAL_MS   3000
#define WIFI_CONNECT_TIMEOUT_MS 12000
#define AUTH_LOSS_GRACE_MS      15000   // authorization is withdrawn after the network has been gone this long

// --- Retry (keyboard) ---
#define RETRY_INTERVAL_MS     30000
#define KEYBOARD_KEY_HOLD_MS  100
#define MSC_READY_DELAY_MS    2000
#define MAX_RETRY_COUNT       0        // 0 = unlimited
#define RETRY_USE_CTRL_ALT_DEL 0       // 1: send Ctrl+Alt+Del instead of ENTER
// Wait before ENTER when authorization was there from the start of the boot session but the key was not read
#define PREBOOT_SETTLE_MS     45000
#define BITLOCKER_SCREEN_MS   20000    // time after connection at which the BitLocker screen counts as shown (ENTER had no effect at 8-10 s, worked at 30 s - measured)
#define AUTH_RETRY_MS         10000    // ENTER repeat interval while authorized but the key has not been read
#define MIN_SESSION_AGE_MS    8000     // no ENTER within this time after connection

// --- Safety gates ---
// (unused) The test PC's UEFI never asked for the BOOT protocol. Pre-boot detection: MODE SENSE(6) not seen.
#define ENTER_REQUIRES_BOOT_PROTOCOL 1
// 1: the disk is shown only before boot; once Windows is up it reports "medium not present".
#define MEDIA_ONLY_PREBOOT    0

// --- Virtual disk ---
#define DISK_SECTORS   8192u    // 4 MB (smallest safe size for FAT16)
#define PART_START     63u
#define MAX_BEK_SIZE   2048u
#define MAX_NAME_LEN   100u

#define LED_PIN 15
#define USB_MANUFACTURER "HopeTech"
#define USB_PRODUCT      "ESP32-S2 BEK Key"

// --- Update over Wi-Fi (password: ota_secret.h) ---
#define OTA_PORT 3232

// The disk is ejected (medium not present) this many ms after the key file was read; 0 = off
#define EJECT_AFTER_READ_MS 20000

// This many ms after the last USB connection (the PC booting), and once the OS was seen, the board goes to standby
// (only a keyboard on USB; no disk, Wi-Fi off); 0 = off. This is also the update window.
#ifndef SHUTDOWN_AFTER_MEDIA_MS
#define SHUTDOWN_AFTER_MEDIA_MS 300000
#endif
static_assert(SHUTDOWN_AFTER_MEDIA_MS == 0 || SHUTDOWN_AFTER_MEDIA_MS >= 120000, "standby delay cannot be shorter than an OTA: a locked board could not be fixed");

// Standby: back to disk mode when USB has been suspended this long, or when no USB connection came within this time
#define KBD_SUSPEND_MS 3000
#define KBD_NO_MOUNT_MS 15000
