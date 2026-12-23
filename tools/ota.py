# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Umut Can ÖZCAN
# Update the board over Wi-Fi: python ota.py <board_ip> [--key private_key.pem | --unsigned] [firmware.bin]
# Signs the firmware with keys/ota_private_key.pem and reads the password from src/ota_secret.h (never printed).
# The board connects back to the PC on TCP 43210: the firewall must allow it.
import os, re, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
PROJ = os.path.dirname(HERE)
PIO_CORE = os.environ.get("PLATFORMIO_CORE_DIR") or os.path.join(os.path.expanduser("~"), ".platformio")
FWTOOLS = os.path.join(PIO_CORE, "packages", "framework-arduinoespressif32", "tools")
ESPOTA = os.path.join(FWTOOLS, "espota.py")
SIGNER = os.path.join(FWTOOLS, "bin_signing.py")
HOST_PORT = "43210"

def main():
    a = sys.argv[1:]
    key = os.path.join(PROJ, "keys", "ota_private_key.pem")
    unsigned = False
    if "--unsigned" in a:
        unsigned = True; a.remove("--unsigned")
    if "--key" in a:
        i = a.index("--key"); key = a[i + 1]; del a[i:i + 2]
    if not a:
        print("kullanim: python ota.py <kart_ip> [--key ozel.pem | --unsigned] [firmware.bin]")
        return 2
    ip = a[0]
    fw = a[1] if len(a) > 1 else os.path.join(PROJ, ".pio", "build", "s2day", "firmware.bin")
    if not unsigned:
        out = os.path.splitext(fw)[0] + "_signed.bin"
        r = subprocess.run([sys.executable, SIGNER, "--bin", fw, "--key", key, "--out", out], capture_output=True, text=True)
        if r.returncode or not os.path.exists(out):
            print("HATA: imzalama basarisiz\n" + r.stdout[-400:] + r.stderr[-400:])
            return 2
        fw = out
    with open(os.path.join(PROJ, "src", "ota_secret.h"), encoding="utf-8") as f:
        m = re.search(r'#define\s+OTA_PASSWORD\s+"([^"]+)"', f.read())
    if not m:
        print("HATA: ota_secret.h icinde OTA_PASSWORD yok")
        return 2
    print("yukleniyor: %s (%d bayt, %s) -> %s" % (os.path.basename(fw), os.path.getsize(fw), "IMZASIZ" if unsigned else "imzali", ip), flush=True)
    return subprocess.call([sys.executable, ESPOTA, "-i", ip, "-p", "3232", "-P", HOST_PORT, "-a", m.group(1), "-f", fw, "-r", "-t", "20"])

if __name__ == "__main__":
    sys.exit(main())
