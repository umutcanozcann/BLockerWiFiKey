// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Umut Can ÖZCAN
// Sanal salt-okunur FAT16 disk: sektorler istek aninda uretilir, tek dosya icerir.
#pragma once
#include <Arduino.h>
#include "config.h"

namespace vdisk {

static const uint32_t FAT_SECTORS  = 32;
static const uint32_t ROOT_ENTRIES = 512;
static const uint32_t ROOT_SECTORS = ROOT_ENTRIES * 32 / 512;
static const uint32_t PART_SECTORS = DISK_SECTORS - PART_START;
static const uint32_t LBA_BOOT = PART_START;
static const uint32_t LBA_FAT1 = LBA_BOOT + 1;
static const uint32_t LBA_FAT2 = LBA_FAT1 + FAT_SECTORS;
static const uint32_t LBA_ROOT = LBA_FAT2 + FAT_SECTORS;
static const uint32_t LBA_DATA = LBA_ROOT + ROOT_SECTORS;   // kume 2

static uint8_t  g_data[MAX_BEK_SIZE];
static uint32_t g_size = 0;
static char     g_name[MAX_NAME_LEN + 1] = {0};

inline uint32_t clusters() { return (g_size + 511) / 512; }
inline uint32_t dataLbaFirst() { return LBA_DATA; }
inline uint32_t dataLbaLast()  { return LBA_DATA + (clusters() ? clusters() - 1 : 0); }

inline void clear() {
  memset(g_data, 0, sizeof(g_data));
  g_size = 0;
  g_name[0] = 0;
}

inline bool set(const char *name, const uint8_t *data, uint32_t size) {
  if (!size || size > MAX_BEK_SIZE || !name || !*name || strlen(name) > MAX_NAME_LEN) return false;
  clear();
  memcpy(g_data, data, size);
  g_size = size;
  strcpy(g_name, name);
  return true;
}

static void put16(uint8_t *p, uint16_t v) { p[0] = v; p[1] = v >> 8; }
static void put32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

static void chs(uint8_t *p, uint32_t lba) {
  uint32_t c = lba / (255 * 63), h = (lba / 63) % 255, s = lba % 63 + 1;
  p[0] = h; p[1] = (s & 0x3F) | ((c >> 2) & 0xC0); p[2] = c;
}

// 8.3 kisa ad: taban ilk 6 gecerli karakter + "~1", uzanti ilk 3
static void shortName(uint8_t out[11]) {
  memset(out, ' ', 11);
  const char *dot = strrchr(g_name, '.');
  size_t baseLen = dot ? (size_t)(dot - g_name) : strlen(g_name);
  int n = 0;
  for (size_t i = 0; i < baseLen && n < 6; i++) {
    char ch = g_name[i];
    if (ch == ' ' || ch == '.') continue;
    out[n++] = toupper((unsigned char)ch);
  }
  out[n++] = '~'; out[n++] = '1';
  if (dot) {
    int e = 0;
    for (const char *q = dot + 1; *q && e < 3; q++) out[8 + e++] = toupper((unsigned char)*q);
  }
}

static uint8_t lfnChecksum(const uint8_t sn[11]) {
  uint8_t s = 0;
  for (int i = 0; i < 11; i++) s = ((s & 1) << 7) + (s >> 1) + sn[i];
  return s;
}

static void genRoot0(uint8_t *b) {
  uint8_t sn[11];
  shortName(sn);
  uint8_t sum = lfnChecksum(sn);
  size_t len = strlen(g_name);
  int nLfn = (len + 12) / 13;
  uint8_t *e = b;
  static const uint8_t pos[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
  for (int seq = nLfn; seq >= 1; seq--, e += 32) {
    memset(e, 0, 32);
    e[0] = seq | (seq == nLfn ? 0x40 : 0);
    e[11] = 0x0F;
    e[13] = sum;
    for (int k = 0; k < 13; k++) {
      size_t idx = (seq - 1) * 13 + k;
      uint16_t ch = idx < len ? (uint8_t)g_name[idx] : (idx == len ? 0x0000 : 0xFFFF);
      put16(e + pos[k], ch);
    }
  }
  memset(e, 0, 32);
  memcpy(e, sn, 11);
  e[11] = 0x27;                       // salt okunur | gizli | sistem | arsiv
  uint16_t t = (12 << 11), d = ((2026 - 1980) << 9) | (11 << 5) | 14;
  put16(e + 14, t); put16(e + 16, d); put16(e + 18, d);
  put16(e + 22, t); put16(e + 24, d);
  put16(e + 26, 2);                   // ilk kume
  put32(e + 28, g_size);
}

static void genFat(uint8_t *b, uint32_t idx) {
  uint32_t n = clusters();
  for (uint32_t i = 0; i < 256; i++) {
    uint32_t c = idx * 256 + i;
    uint16_t v = 0;
    if (c == 0) v = 0xFFF8;
    else if (c == 1) v = 0xFFFF;
    else if (c >= 2 && c < 2 + n) v = (c == 1 + n) ? 0xFFFF : c + 1;
    put16(b + i * 2, v);
  }
}

// Bir sektoru uretir (512 bayt).
inline void sector(uint32_t lba, uint8_t *b) {
  memset(b, 0, 512);
  if (lba == 0) {                                    // MBR
    uint8_t *p = b + 446;
    p[0] = 0x00; chs(p + 1, PART_START);
    p[4] = 0x04;                                     // FAT16 < 32 MB
    chs(p + 5, DISK_SECTORS - 1);
    put32(p + 8, PART_START); put32(p + 12, PART_SECTORS);
    b[510] = 0x55; b[511] = 0xAA;
  } else if (lba == LBA_BOOT) {                      // BPB
    b[0] = 0xEB; b[1] = 0x3C; b[2] = 0x90;
    memcpy(b + 3, "MSDOS5.0", 8);
    put16(b + 11, 512); b[13] = 1; put16(b + 14, 1); b[16] = 2;
    put16(b + 17, ROOT_ENTRIES); put16(b + 19, PART_SECTORS); b[21] = 0xF8;
    put16(b + 22, FAT_SECTORS); put16(b + 24, 63); put16(b + 26, 255);
    put32(b + 28, PART_START); put32(b + 32, 0);
    b[36] = 0x80; b[38] = 0x29; put32(b + 39, 0x4B455931);
    memcpy(b + 43, "NO NAME    ", 11); memcpy(b + 54, "FAT16   ", 8);
    b[510] = 0x55; b[511] = 0xAA;
  } else if (lba >= LBA_FAT1 && lba < LBA_FAT2) {
    genFat(b, lba - LBA_FAT1);
  } else if (lba >= LBA_FAT2 && lba < LBA_ROOT) {
    genFat(b, lba - LBA_FAT2);
  } else if (lba == LBA_ROOT) {
    if (g_size) genRoot0(b);
  } else if (lba >= LBA_DATA && lba < LBA_DATA + clusters()) {
    uint32_t off = (lba - LBA_DATA) * 512;
    uint32_t n = g_size - off; if (n > 512) n = 512;
    memcpy(b, g_data + off, n);
  }
}

}  // namespace vdisk
