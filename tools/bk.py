# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Umut Can ÖZCAN
"""BEK-key kartina seri komut gonderir.
  python bk.py COM5 STATUS | LOG | CLRLOG | "FORCE 1" | WIPE | REBOOT
  python bk.py COM5 PROVFILE <dosya>     dosyayi (adi korunarak) karta yazar; icerik ekrana basilmaz
"""
import sys, time, os, hashlib
import serial

def main():
    port, cmd = sys.argv[1], sys.argv[2]
    if cmd == "PROVFILE":
        path = sys.argv[3]
        data = open(path, "rb").read()
        print("yerel: ad=%s boyut=%d sha256=%s" % (os.path.basename(path), len(data), hashlib.sha256(data).hexdigest().upper()))
        cmd = "PROV %s %s" % (os.path.basename(path), data.hex())
    s = serial.Serial(port, 115200, timeout=0.3)
    s.dtr = True
    time.sleep(0.3)
    s.reset_input_buffer()
    s.write((cmd + "\n").encode())
    end = time.time() + (90 if cmd == "LOG" else 3)
    out = b""
    while time.time() < end:
        chunk = s.read(4096)
        if chunk:
            out += chunk
            if b"LOG-END" in out:
                break
    s.close()
    sys.stdout.buffer.write(out)

main()
