# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Umut Can ÖZCAN
"""ESP32 Arduino cekirdegine BEKKEY yamalarini uygular (ozgun dosyalar .orig olarak saklanir).
  1) USBMSC.cpp: ortam yokken READ10/WRITE10 -> sense 02/3A/00 + hata (cevapsiz kalmaz)
  2) USBMSC.cpp / USBHID.cpp: host isteklerini sayan bek_hook() cagrilari (zayif tanim; main.cpp guclusunu verir)
"""
import re, sys, os, shutil

core = sys.argv[1]
msc = os.path.join(core, "cores", "esp32", "USBMSC.cpp")
hid = os.path.join(core, "libraries", "USB", "src", "USBHID.cpp")

def load(p):
    if not os.path.exists(p + ".orig"):
        shutil.copy(p, p + ".orig")
    return open(p + ".orig", encoding="utf-8").read().replace("\r\n", "\n")

def hook(src, fn, call):
    pat = re.compile(r"(^[^\n]*\b" + fn + r"\([^\n]*\)\s*\{\n)", re.M)
    assert len(pat.findall(src)) == 1, fn
    return pat.sub(lambda m: m.group(1) + "  " + call + "\n", src)

s = load(msc)
old = "  if (!msc_luns[lun].media_present) {\n    return 0;\n  }"
assert s.count(old) == 2
s = s.replace(old, "  if (!msc_luns[lun].media_present) {\n    tud_msc_set_sense(lun, SCSI_SENSE_NOT_READY, 0x3A, 0x00);\n    return -1;\n  }")
weak = 'extern "C" __attribute__((weak)) void bek_hook(uint8_t src, uint8_t code) { (void)src; (void)code; }\n\n'
s = s.replace("// Invoked when received GET_MAX_LUN request", weak + "// Invoked when received GET_MAX_LUN request", 1)
assert weak in s
for fn, code in [("tud_msc_inquiry_cb", "0x12"), ("tud_msc_test_unit_ready_cb", "0x00"), ("tud_msc_capacity_cb", "0x25"),
                 ("tud_msc_start_stop_cb", "0x1B"), ("tud_msc_read10_cb", "0x28"), ("tud_msc_write10_cb", "0x2A"),
                 ("tud_msc_scsi_cb", "scsi_cmd[0]"), ("tud_msc_is_writable_cb", "0x1A")]:
    s = hook(s, fn, "bek_hook(1, %s);" % code)
open(msc, "w", encoding="utf-8", newline="\n").write(s)

h = load(hid)
decl = 'extern "C" void bek_hook(uint8_t src, uint8_t code);\n\n'
h = h.replace("uint8_t const *tud_hid_descriptor_report_cb", decl + "uint8_t const *tud_hid_descriptor_report_cb", 1)
assert decl in h
for fn, code in [("tud_hid_descriptor_report_cb", "1"), ("tud_hid_set_idle_cb", "2"), ("tud_hid_set_report_cb", "3"),
                 ("tud_hid_get_report_cb", "4"), ("tud_hid_set_protocol_cb", "(uint8_t)(5 + protocol)")]:
    h = hook(h, fn, "bek_hook(2, %s);" % code)
open(hid, "w", encoding="utf-8", newline="\n").write(h)
print("yamalar uygulandi")
