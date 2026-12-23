// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Umut Can ÖZCAN
// Password for updates over Wi-Fi. Copy this file to ota_secret.h and put in a long random value,
// e.g. python -c "import secrets; print(secrets.token_hex(24))". ota_secret.h is ignored by git.
#pragma once
#define OTA_PASSWORD "change-me"
