// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Umut Can ÖZCAN
// ESP32-S2 Wi-Fi Controlled BitLocker Startup Key
// USB bilesik aygit: MSC (sanal FAT16, salt okunur) + HID Boot Keyboard; servis derlemesinde ayrica CDC (tanilama)
#include <Arduino.h>
#include <WiFi.h>
#include <Preferences.h>
#include <LittleFS.h>
#include <stdarg.h>
#include "USB.h"
#include "USBMSC.h"
#include "USBHIDKeyboard.h"
#include "tusb.h"
#include <FS.h>
#include <SHA2Builder.h>
#include <ArduinoOTA.h>
#include <esp_ota_ops.h>
#include <esp_flash_encrypt.h>
#include <esp_efuse.h>
#include <esp_efuse_table.h>
#include <esp_sleep.h>
#include "config.h"
#include "ota_secret.h"
#include "ota_public_key.h"
#ifndef UPDATE_SIGN
#error "UPDATE_SIGN tanimli olmali (imzasiz guncelleme kabul edilmez)"
#endif
#if defined(BEK_NO_CDC) && ARDUINO_USB_CDC_ON_BOOT
#error "BEK_NO_CDC derlemesinde ARDUINO_USB_CDC_ON_BOOT 0 olmali (BEK_CDC=0 ortam degiskeni)"
#endif
#if !defined(BEK_NO_CDC) && !ARDUINO_USB_CDC_ON_BOOT
#error "servis derlemesinde ARDUINO_USB_CDC_ON_BOOT 1 olmali"
#endif
#include "vdisk.h"

#define BUILD_TAG __DATE__ " " __TIME__

static USBMSC *g_msc = nullptr;              // yalniz disk kipinde olusturulur (kurucusu MSC arayuzunu USB'ye ekler)
#define MSC (*g_msc)
// Bekleme kipi: disk etkinlestikten SHUTDOWN_AFTER_MEDIA_MS sonra kart kendini yeniden baslatir ve USB'ye yalniz klavye
// olarak baglanir (disk yok, Wi-Fi kapali, tus gonderilmez). Bu bilgisayar kapaliyken de USB'ye guc verdigi icin derin uyku
// kullanilamaz (15.12.2026: kapat-ac sonrasi kart uyanmadi). Kart bilgisayarin kapandigini/yeniden basladigini USB'den gorur
// (askiya alinma ya da yeni baglanti) ve disk kipine doner.
#define KBD_MODE_MAGIC 0x4B424D31u
RTC_NOINIT_ATTR static uint32_t g_rtcMode;
static bool g_kbdMode = false;
static volatile uint32_t g_kbdStarted = 0, g_kbdSuspendAt = 0;
USBHIDKeyboard Keyboard;
Preferences prefs;

// ---------- durum ----------
static volatile bool     g_authorized = false;   // Wi-Fi dogrulandi VE anahtar RAM'de
static volatile bool     g_mediaOn = false;
static volatile uint32_t g_readCount = 0;
static volatile bool     g_bekReadFlag = false;
static volatile uint32_t g_deniedReads = 0;
static volatile uint32_t g_writeAttempts = 0;
static volatile int      g_setProtoEvt = -1;     // SET_PROTOCOL olayi (gunluk icin)
static volatile uint32_t g_usbEvtMask = 0;

static bool     g_wifiVerified = false;
static bool     g_forceMedia = false;            // yalniz test: Windows'ta da ortami goster
static bool     g_preboot = false;
static uint32_t g_sessionStart = 0, g_lastEnter = 0, g_mediaSince = 0, g_enterCount = 0;
static bool     g_sessionKeyRead = false;
static bool     g_keyEverRead = false, g_keyTimeUp = false, g_ejected = false;   // okumadan sonra diski cikarma
static uint32_t g_keyReadAt = 0, g_keyReadGen = 0;
static bool     g_mediaEver = false, g_shutdownDue = false;                       // disk etkinlestikten sonra karti kapatma
static uint32_t g_mediaFirstAt = 0;
static uint32_t g_bootNo = 0;
static uint8_t  g_bssid[6]; static bool g_haveBssid = false;

// ---------- host imzasi (olcum): acilis ortami ile Windows'un karta ne sordugunu sayar ----------
static volatile uint16_t g_mscCnt[256];
static volatile uint16_t g_hidCnt[8];
static volatile bool     g_hookDirty = false;
static volatile bool     g_osSeen = false;      // bu baglantida MODE SENSE(6) goruldu: isletim sistemi (UEFI gondermiyor - olculdu)
static volatile uint32_t g_mountGen = 0;
// Yazilim kaynakli yeniden baslatmada (OTA, REBOOT) Windows aygiti yeniden tanimiyor, MODE SENSE gondermiyor (b23'te olculdu:
// Windows acikken ENTER gitti). Bu yuzden "isletim sistemi goruldu" bilgisi yeniden baslatmanin otesine tasinir.
#define OS_CARRY_MAGIC 0x05EE4B1Du
RTC_NOINIT_ATTR static uint32_t g_rtcOsCarry;
static volatile bool     g_osCarry = false;
static inline void setOsSeen(bool v) { g_osSeen = v; g_rtcOsCarry = v ? OS_CARRY_MAGIC : 0; }   // cokme/watchdog sifirlamasinda da korunur
extern "C" void bek_hook(uint8_t src, uint8_t code) {
  if (src == 1 && code == 0x1A && !g_osSeen) setOsSeen(true);
  if (src == 1) { if (g_mscCnt[code] < 0xFFFF) g_mscCnt[code] = g_mscCnt[code] + 1; }
  else if (code < 8) { if (g_hidCnt[code] < 0xFFFF) g_hidCnt[code] = g_hidCnt[code] + 1; }
  g_hookDirty = true;
}
static void logf(const char *fmt, ...);
static void dumpHostSig(const char *why) {
  if (!g_hookDirty) return;
  g_hookDirty = false;
  char s[180]; int n = 0;
  n += snprintf(s + n, sizeof(s) - n, "msc");
  for (int i = 0; i < 256 && n < 120; i++) if (g_mscCnt[i]) { n += snprintf(s + n, sizeof(s) - n, " %02X:%u", i, (unsigned)g_mscCnt[i]); g_mscCnt[i] = 0; }
  n += snprintf(s + n, sizeof(s) - n, " | hid");
  static const char *hn[8] = {"?", "rdesc", "idle", "setrep", "getrep", "protoBOOT", "protoREPORT", "?"};
  for (int i = 0; i < 8 && n < 170; i++) if (g_hidCnt[i]) { n += snprintf(s + n, sizeof(s) - n, " %s:%u", hn[i], (unsigned)g_hidCnt[i]); g_hidCnt[i] = 0; }
  logf("HOST imza (%s): %s", why, s);
}

// ---------- gunluk ----------
static void logf(const char *fmt, ...) {
  char msg[200];
  va_list ap; va_start(ap, fmt); vsnprintf(msg, sizeof(msg), fmt, ap); va_end(ap);
  char line[240];
  snprintf(line, sizeof(line), "b%lu %8lu %s\n", (unsigned long)g_bootNo, (unsigned long)millis(), msg);
#if ARDUINO_USB_CDC_ON_BOOT
  Serial.print(line);
#endif
  File f = LittleFS.open("/log.txt", FILE_APPEND);
  if (f) {
    if (f.size() > 48 * 1024) { f.close(); LittleFS.remove("/log.old"); LittleFS.rename("/log.txt", "/log.old"); f = LittleFS.open("/log.txt", FILE_APPEND); }
    if (f) { f.print(line); f.close(); }
  }
}

// ---------- MSC geri cagirmalari ----------
static int32_t onRead(uint32_t lba, uint32_t offset, void *buffer, uint32_t bufsize) {
  if (!g_authorized || !g_mediaOn) {            // yetkisiz: hicbir sektor verilmez
    g_deniedReads++;
    tud_msc_set_sense(0, SCSI_SENSE_NOT_READY, 0x3A, 0x00);
    return -1;
  }
  if (offset != 0 || (bufsize % 512) != 0) {
    tud_msc_set_sense(0, SCSI_SENSE_ILLEGAL_REQUEST, 0x24, 0x00);
    return -1;
  }
  uint32_t n = bufsize / 512;
  if (lba + n > DISK_SECTORS) {
    tud_msc_set_sense(0, SCSI_SENSE_ILLEGAL_REQUEST, 0x21, 0x00);   // LBA out of range
    return -1;
  }
  for (uint32_t i = 0; i < n; i++) {
    vdisk::sector(lba + i, (uint8_t *)buffer + i * 512);
    if (lba + i >= vdisk::dataLbaFirst() && lba + i <= vdisk::dataLbaLast()) g_bekReadFlag = true;
  }
  g_readCount += n;
  return bufsize;
}

static int32_t onWrite(uint32_t lba, uint32_t offset, uint8_t *buffer, uint32_t bufsize) {
  g_writeAttempts++;
  tud_msc_set_sense(0, SCSI_SENSE_DATA_PROTECT, 0x27, 0x00);        // write protected
  return -1;
}

static bool onStartStop(uint8_t power_condition, bool start, bool load_eject) { return true; }

static void usbEvent(void *arg, esp_event_base_t base, int32_t id, void *data) {
  if (g_kbdMode) {
    if (base == ARDUINO_USB_EVENTS) {
      if (id == ARDUINO_USB_STARTED_EVENT) { g_kbdStarted = g_kbdStarted + 1; g_kbdSuspendAt = 0; }
      else if (id == ARDUINO_USB_SUSPEND_EVENT) g_kbdSuspendAt = millis() | 1;
      else if (id == ARDUINO_USB_RESUME_EVENT) g_kbdSuspendAt = 0;
    }
    return;
  }
  if (base == ARDUINO_USB_EVENTS) { g_usbEvtMask |= (1u << id); if (id == ARDUINO_USB_STARTED_EVENT) { if (g_osCarry) { g_osCarry = false; setOsSeen(true); } else setOsSeen(false); g_mountGen = g_mountGen + 1; } }
  else if (base == ARDUINO_USB_HID_EVENTS && id == ARDUINO_USB_HID_SET_PROTOCOL_EVENT)
    g_setProtoEvt = ((arduino_usb_hid_event_data_t *)data)->set_protocol.protocol;
}

// ---------- klavye ----------
bool IsKeyboardReady() { return tud_mounted() && !tud_suspended() && tud_hid_n_ready(0); }
void ReleaseAllKeys() { Keyboard.releaseAll(); }
void SendEnter() {
  Keyboard.pressRaw(HID_KEY_ENTER);
  delay(KEYBOARD_KEY_HOLD_MS);
  ReleaseAllKeys();
}
void SendCtrlAltDelete() {
  Keyboard.pressRaw(HID_KEY_CONTROL_LEFT);
  Keyboard.pressRaw(HID_KEY_ALT_LEFT);
  Keyboard.pressRaw(HID_KEY_DELETE);
  delay(KEYBOARD_KEY_HOLD_MS);
  ReleaseAllKeys();
}

// ---------- anahtar deposu (NVS) ----------
static bool loadKey() {
  prefs.begin("bek", true);
  String name = prefs.getString("name", "");
  size_t len = prefs.getBytesLength("data");
  uint8_t tmp[MAX_BEK_SIZE];
  bool ok = false;
  if (name.length() && len && len <= MAX_BEK_SIZE && prefs.getBytes("data", tmp, len) == len)
    ok = vdisk::set(name.c_str(), tmp, len);
  prefs.end();
  memset(tmp, 0, sizeof(tmp));
  return ok;
}

static String keyInfo() {
  prefs.begin("bek", true);
  String name = prefs.getString("name", "");
  size_t len = prefs.getBytesLength("data");
  uint8_t tmp[MAX_BEK_SIZE]; uint8_t h[32]; char hex[65] = "";
  if (len && len <= MAX_BEK_SIZE && prefs.getBytes("data", tmp, len) == len) {
    SHA256Builder sb; sb.begin(); sb.add(tmp, len); sb.calculate(); sb.getBytes(h);
    for (int i = 0; i < 32; i++) sprintf(hex + i * 2, "%02X", h[i]);
  }
  prefs.end();
  memset(tmp, 0, sizeof(tmp));
  if (!name.length()) return "anahtar: YOK";
  return "anahtar: " + name + " boyut=" + String((unsigned)len) + " sha256=" + hex;
}

// ---------- Wi-Fi dogrulama ----------
enum WState { W_IDLE, W_SCANNING, W_CONNECTING, W_VERIFIED };
static WState g_ws = W_IDLE;
static uint32_t g_wT = 0, g_lossSince = 0, g_lastSeen = 0;

static bool parseBssid(const char *s, uint8_t out[6]) {
  unsigned v[6];
  if (sscanf(s, "%x:%x:%x:%x:%x:%x", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6) return false;
  for (int i = 0; i < 6; i++) out[i] = v[i];
  return true;
}

static void setVerified(bool v, const char *why) {
  if (v == g_wifiVerified) return;
  g_wifiVerified = v;
  if (v) {
    bool ok = loadKey();
    g_authorized = ok;
    logf("WIFI dogrulandi (%s) anahtar=%s", why, ok ? "yuklendi" : "YOK");
  } else {
    g_authorized = false;
    MSC.mediaPresent(false); g_mediaOn = false;
    vdisk::clear();
    logf("WIFI yetki geri alindi (%s)", why);
  }
}

static void wifiTask() {
  uint32_t now = millis();
  switch (g_ws) {
    case W_IDLE:
      if (now - g_wT >= WIFI_SCAN_INTERVAL_MS || g_wT == 0) {
        WiFi.scanDelete();
        WiFi.scanNetworks(true, false);
        g_ws = W_SCANNING; g_wT = now;
      }
      if (AUTHENTICATION_MODE < 2 && g_wifiVerified && now - g_lastSeen > AUTH_LOSS_GRACE_MS) setVerified(false, "tarama kaybi");
      break;
    case W_SCANNING: {
      int n = WiFi.scanComplete();
      if (n == WIFI_SCAN_RUNNING) { if (now - g_wT > 15000) { g_ws = W_IDLE; g_wT = now; } break; }
      int found = -1;
      for (int i = 0; i < n; i++) {
        if (WiFi.SSID(i) != TARGET_SSID) continue;
        if (AUTHENTICATION_MODE >= 1 && g_haveBssid && memcmp(WiFi.BSSID(i), g_bssid, 6) != 0) continue;
        found = i; break;
      }
      if (found < 0) { g_ws = W_IDLE; g_wT = now; break; }
      g_lastSeen = now;
      if (AUTHENTICATION_MODE < 2) {
        setVerified(true, AUTHENTICATION_MODE == 0 ? "SSID" : "SSID+BSSID");
        g_ws = W_IDLE; g_wT = now;
      } else {
        int ch = WiFi.channel(found);
        WiFi.begin(TARGET_SSID, WIFI_PASSWORD, ch, g_haveBssid ? g_bssid : NULL, true);
        g_ws = W_CONNECTING; g_wT = now;
      }
      break;
    }
    case W_CONNECTING:
      if (WiFi.status() == WL_CONNECTED) {
        if (g_haveBssid && memcmp(WiFi.BSSID(), g_bssid, 6) != 0) {
          logf("WIFI baglandi ama BSSID farkli, reddedildi");
          WiFi.disconnect(); g_ws = W_IDLE; g_wT = now; break;
        }
        setVerified(true, "SSID+BSSID+WPA");
        g_ws = W_VERIFIED; g_lossSince = 0;
      } else if (now - g_wT > WIFI_CONNECT_TIMEOUT_MS) {
        WiFi.disconnect(); g_ws = W_IDLE; g_wT = now;
      }
      break;
    case W_VERIFIED:
      if (WiFi.status() == WL_CONNECTED && (!g_haveBssid || memcmp(WiFi.BSSID(), g_bssid, 6) == 0)) {
        g_lossSince = 0;
      } else {
        if (!g_lossSince) g_lossSince = now ? now : 1;
        if (now - g_lossSince > AUTH_LOSS_GRACE_MS) {
          setVerified(false, "baglanti kaybi");
          WiFi.disconnect(); g_ws = W_IDLE; g_wT = now;
        }
      }
      break;
  }
}

extern "C" bool verifyRollbackLater() { return true; }   // cekirdek acilista otomatik onaylamasin; onay otaTask'ta

// ---------- Wi-Fi uzerinden guncelleme (yalniz ag dogrulanmisken dinler) ----------
static bool g_otaStarted = false;
static volatile bool g_otaBusy = false;
static void otaTask() {
  if (!g_wifiVerified || WiFi.status() != WL_CONNECTED) return;
  if (!g_otaStarted) {
    g_otaStarted = true;
    ArduinoOTA.setPort(OTA_PORT);
    ArduinoOTA.setMdnsEnabled(false);              // aga duyuru yapilmaz; IP ile erisilir
    ArduinoOTA.setPassword(OTA_PASSWORD);
    static UpdaterECDSAVerifier *sign = new UpdaterECDSAVerifier(PUBLIC_KEY, PUBLIC_KEY_LEN, HASH_SHA256);
    ArduinoOTA.setSignature(sign);                 // yalniz ozel anahtarla imzalanmis yazilim kabul edilir
    ArduinoOTA.setRebootOnSuccess(true);
    ArduinoOTA.onStart([]() { g_otaBusy = true; logf("OTA basladi (tur=%d)", ArduinoOTA.getCommand()); });
    ArduinoOTA.onEnd([]() { ReleaseAllKeys(); logf("OTA bitti, yeniden baslatiliyor"); });
    ArduinoOTA.onError([](ota_error_t e) { g_otaBusy = false; logf("OTA HATA %d (0=parola 1=baslama 2=baglanti 3=alma 4=bitis)", (int)e); });
    ArduinoOTA.begin();
    logf("OTA dinliyor port=%d (imza zorunlu)", OTA_PORT);
#ifndef TEST_NO_CONFIRM
    // Yeni yazilim ancak ag dogrulanip guncelleme kapisi acilinca onaylanir; onaylanmadan yeniden baslarsa onyukleyici eski yuvaya doner
    esp_ota_img_states_t st;
    if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY) {
      esp_err_t e = esp_ota_mark_app_valid_cancel_rollback();
      logf("YAZILIM onaylandi (geri donus iptal, sonuc=%d)", (int)e);
    }
#endif
  }
  ArduinoOTA.handle();
}

// ---------- USB / acilis oturumu durum makinesi ----------
static void usbTask() {
  uint32_t now = millis();

  static uint32_t sigT0 = 0; static uint8_t sigStage = 0;
  static const uint32_t sigAt[] = {3000, 10000, 30000, 90000};
  if (g_usbEvtMask) { dumpHostSig("olay oncesi"); sigT0 = now; sigStage = 0; }
  if (sigStage < 4 && now - sigT0 >= sigAt[sigStage]) { sigStage++; dumpHostSig("zaman"); }
  if (g_usbEvtMask) { uint32_t m = g_usbEvtMask; g_usbEvtMask = 0; logf("USB olay maskesi=0x%lx (1=basladi 2=durdu 4=askida 8=devam)", (unsigned long)m); }
  if (g_setProtoEvt >= 0) { int p = g_setProtoEvt; g_setProtoEvt = -1; logf("HID SET_PROTOCOL=%d (%s)", p, p == 0 ? "BOOT" : "REPORT"); }

  bool mounted = tud_mounted();
  // Acilis oncesi = bagli, askida degil ve bu baglantida isletim sistemi imzasi (MODE SENSE) gorulmedi
  bool preboot = mounted && !tud_suspended() && !g_osSeen;
  static uint32_t lastGen = 0;
  if (g_mountGen != lastGen) { lastGen = g_mountGen; g_mediaFirstAt = now; g_shutdownDue = false;   /* bekleme suresi her yeni USB baglantisinda (bilgisayar acilisi) yeniden baslar */ if (g_preboot) { g_preboot = false; logf("ACILIS OTURUMU bitti (yeniden baglanti, anahtar_okundu=%d enter=%lu)", (int)g_sessionKeyRead, (unsigned long)g_enterCount); } }

  if (preboot != g_preboot) {
    g_preboot = preboot;
    if (preboot) {
      g_sessionStart = now; g_sessionKeyRead = false; g_enterCount = 0;
      logf("ACILIS OTURUMU adayi basladi (yetki=%d)", (int)g_authorized);
    } else {
      logf("ACILIS OTURUMU bitti (isletim_sistemi=%d okunan_sektor=%lu anahtar_okundu=%d enter=%lu)", (int)g_osSeen,
           (unsigned long)g_readCount, (int)g_sessionKeyRead, (unsigned long)g_enterCount);
      ReleaseAllKeys();
    }
  }

  // Anahtar her okundugunda sayac yeniden baslar (yarida kesilen okuma olmasin)
  if (g_bekReadFlag) {
    g_bekReadFlag = false;
    g_keyEverRead = true; g_keyReadAt = now; g_keyReadGen = g_mountGen; g_keyTimeUp = false;
    if (!g_sessionKeyRead) { g_sessionKeyRead = true; logf("ANAHTAR dosyasi okundu (toplam sektor=%lu)", (unsigned long)g_readCount); }
  }
  // Okumadan EJECT_AFTER_READ_MS sonra disk cikarilir. Windows devralirken karti yeniden tanir (b10: okumadan 14,7 sn sonra),
  // bu yuzden sayac baglanti degisiminde sifirlanmaz. Cikarma yalniz su iki durumda gecerlidir:
  //  - isletim sistemi goruldu (Windows acik), ya da
  //  - okuma bu baglantida ve bu acilis oturumunda yapildi (ENTER zaten gonderilmez).
  // Bilgisayar yeniden baslayinca (yeni baglanti, isletim sistemi yok) disk kendiliginden geri gelir.
  if (EJECT_AFTER_READ_MS && g_keyEverRead && !g_keyTimeUp && now - g_keyReadAt >= EJECT_AFTER_READ_MS) g_keyTimeUp = true;
  bool ejected = EJECT_AFTER_READ_MS && g_keyEverRead && g_keyTimeUp &&
                 (g_osSeen || (g_keyReadGen == g_mountGen && g_sessionKeyRead));
  if (ejected != g_ejected) {
    g_ejected = ejected;
    logf(ejected ? "DISK cikariliyor (anahtar okunali %lu ms, isletim_sistemi=%d)" : "DISK cikarma kalkti (yeni acilis, okumadan %lu ms sonra, isletim_sistemi=%d)",
         (unsigned long)(now - g_keyReadAt), (int)g_osSeen);
  }

  // ortam durumu
  bool wantMedia = g_authorized && (g_forceMedia || (!ejected && (!MEDIA_ONLY_PREBOOT || preboot)));
  if (wantMedia != g_mediaOn) {
    g_mediaOn = wantMedia;
    MSC.mediaPresent(wantMedia);
    g_mediaSince = now;
    logf("MSC ortam %s", wantMedia ? "HAZIR" : "YOK (medium not present)");
    if (wantMedia && !g_mediaEver) { g_mediaEver = true; g_mediaFirstAt = now; }
  }

  // Son USB baglantisindan SHUTDOWN_AFTER_MEDIA_MS sonra kart bekleme kipine gecer (yeniden baslar; USB'de yalniz klavye).
  // Yalniz isletim sistemi gorulduyse: acilis ekranindayken gecmek o acilisi anahtarsiz birakir. Yalniz COM'suz gunluk yazilimda.
#if SHUTDOWN_AFTER_MEDIA_MS && !ARDUINO_USB_CDC_ON_BOOT
  if (g_mediaEver && !g_shutdownDue && now - g_mediaFirstAt >= SHUTDOWN_AFTER_MEDIA_MS) g_shutdownDue = true;
  if (g_shutdownDue && g_osSeen && !g_otaBusy) {
    logf("BEKLEMEYE GECIYOR: disk etkinlesmesinden %lu ms sonra (anahtar_okundu=%d cikarildi=%d enter=%lu)", (unsigned long)(now - g_mediaFirstAt),
         (int)g_keyEverRead, (int)g_ejected, (unsigned long)g_enterCount);
    ReleaseAllKeys();
    g_authorized = false; g_mediaOn = false; MSC.mediaPresent(false);
    vdisk::clear();                              // anahtar RAM'den silinir
    ArduinoOTA.end();
    WiFi.disconnect(true); WiFi.mode(WIFI_OFF);
    digitalWrite(LED_PIN, LOW);
    g_rtcMode = KBD_MODE_MAGIC;                  // yeniden baslayinca bekleme kipi (yalniz klavye)
    delay(200);
    ESP.restart();
  }
#endif

  static uint32_t lastDenied = 0, lastWrite = 0;
  if (g_deniedReads != lastDenied) { lastDenied = g_deniedReads; logf("yetkisiz okuma reddedildi (toplam=%lu)", (unsigned long)lastDenied); }
  if (g_writeAttempts != lastWrite) { lastWrite = g_writeAttempts; logf("yazma reddedildi (toplam=%lu)", (unsigned long)lastWrite); }

  // ENTER karari: yalniz acilis oturumunda, anahtar okunmadiysa
  if (!g_preboot || g_sessionKeyRead || !IsKeyboardReady()) return;
  if (MAX_RETRY_COUNT && g_enterCount >= MAX_RETRY_COUNT) return;
  if (now - g_sessionStart < MIN_SESSION_AGE_MS) return;      // Windows imzasi icin bekleme payi

  uint32_t due;
  bool sentThisSession = g_lastEnter >= g_sessionStart && g_enterCount > 0;
  if (g_authorized && g_mediaOn) {
    bool mediaMidSession = g_mediaSince > g_sessionStart + 1000;
    if (mediaMidSession && !(sentThisSession && g_lastEnter >= g_mediaSince)) {
      due = g_mediaSince + MSC_READY_DELAY_MS;                      // ag oturum ortasinda geldi: son bir yeniden baslatma
      uint32_t scr = g_sessionStart + BITLOCKER_SCREEN_MS;          // BitLocker ekrani gelmeden basilan ENTER yok sayiliyor (olculdu)
      if ((int32_t)(scr - due) > 0) due = scr;
    }
    else if (!sentThisSession) due = g_sessionStart + PREBOOT_SETTLE_MS;
    else due = g_lastEnter + AUTH_RETRY_MS;
  } else {
    due = (sentThisSession ? g_lastEnter : g_sessionStart) + RETRY_INTERVAL_MS;
  }
  if ((int32_t)(now - due) < 0) return;

  g_lastEnter = now; g_enterCount++;
  logf("%s gonderiliyor (#%lu, yetki=%d ortam=%d)", RETRY_USE_CTRL_ALT_DEL ? "CTRL+ALT+DEL" : "ENTER",
       (unsigned long)g_enterCount, (int)g_authorized, (int)g_mediaOn);
#ifdef DRY_ENTER
  logf("KURU SINAMA: tus GONDERILMEDI");
#else
  if (RETRY_USE_CTRL_ALT_DEL) SendCtrlAltDelete(); else SendEnter();
#endif
}

// ---------- seri komutlar ----------
static int hexv(char c) { if (c >= '0' && c <= '9') return c - '0'; c |= 0x20; if (c >= 'a' && c <= 'f') return c - 'a' + 10; return -1; }

static void printFuses() {
  uint8_t cnt = 0; esp_efuse_read_field_blob(ESP_EFUSE_SPI_BOOT_CRYPT_CNT, &cnt, 3);
  Serial.printf("SIGORTA kip=%d (0=kapali 1=gelistirme 2=kalici) crypt_cnt=0x%x manual_encrypt_kapali=%d guvenli_yukleme=%d wr_dis_icache=%d dl_icache=%d dl_dcache=%d jtag_kapali=%d dis_usb=%d dis_download_mode=%d\n",
                (int)esp_get_flash_encryption_mode(), (unsigned)cnt,
                (int)esp_efuse_read_field_bit(ESP_EFUSE_DIS_DOWNLOAD_MANUAL_ENCRYPT), (int)esp_efuse_read_field_bit(ESP_EFUSE_ENABLE_SECURITY_DOWNLOAD),
                (int)esp_efuse_read_field_bit(ESP_EFUSE_WR_DIS_DIS_ICACHE), (int)esp_efuse_read_field_bit(ESP_EFUSE_DIS_DOWNLOAD_ICACHE),
                (int)esp_efuse_read_field_bit(ESP_EFUSE_DIS_DOWNLOAD_DCACHE), (int)esp_efuse_read_field_bit(ESP_EFUSE_HARD_DIS_JTAG),
                (int)esp_efuse_read_field_bit(ESP_EFUSE_DIS_USB), (int)esp_efuse_read_field_bit(ESP_EFUSE_DIS_DOWNLOAD_MODE));
}

static void printStatus() {
  Serial.printf("STATUS boot=%lu ms=%lu wifi=%d(ws=%d) yetki=%d ortam=%d force=%d mounted=%d proto=%s preboot=%d okunan=%lu red=%lu yazma=%lu enter=%lu ip=%s rssi=%d\n",
                (unsigned long)g_bootNo, (unsigned long)millis(), (int)g_wifiVerified, (int)g_ws, (int)g_authorized, (int)g_mediaOn, (int)g_forceMedia,
                (int)tud_mounted(), tud_hid_n_get_protocol(0) == HID_PROTOCOL_BOOT ? "BOOT" : "REPORT", (int)g_preboot,
                (unsigned long)g_readCount, (unsigned long)g_deniedReads, (unsigned long)g_writeAttempts, (unsigned long)g_enterCount,
                WiFi.localIP().toString().c_str(), WiFi.RSSI());
  Serial.println(keyInfo());
  Serial.printf("CIKARMA sure_ms=%d okundu=%d sure_doldu=%d cikarildi=%d isletim_sistemi=%d\n", EJECT_AFTER_READ_MS, (int)g_keyEverRead, (int)g_keyTimeUp, (int)g_ejected, (int)g_osSeen);
  const esp_partition_t *rp = esp_ota_get_running_partition(), *np = esp_ota_get_next_update_partition(NULL);
  esp_ota_img_states_t ist = ESP_OTA_IMG_UNDEFINED; esp_ota_get_state_partition(rp, &ist);
  Serial.printf("YUVA durum=%d (0=yeni 1=onay_bekliyor 2=onayli 3=gecersiz 4=iptal -1=tanimsiz) os_tasima=%d\n", (int)ist, (int)(g_rtcOsCarry == OS_CARRY_MAGIC));
  Serial.printf("YAZILIM derleme=\"%s\" calisan=%s sonraki=%s(%lu B) boyut=%lu ota=%d\n", BUILD_TAG, rp ? rp->label : "?", np ? np->label : "YOK",
                (unsigned long)(np ? np->size : 0), (unsigned long)ESP.getSketchSize(), (int)g_otaStarted);
  printFuses();
  Serial.printf("CFG ssid=%s bssid=%s mod=%d retry=%d settle=%d enter_boot_sart=%d ortam_yalniz_acilis=%d\n", TARGET_SSID, TARGET_BSSID,
                AUTHENTICATION_MODE, RETRY_INTERVAL_MS, PREBOOT_SETTLE_MS, ENTER_REQUIRES_BOOT_PROTOCOL, MEDIA_ONLY_PREBOOT);
}

static void handleLine(String &ln) {
  ln.trim();
  if (ln == "STATUS") printStatus();
  else if (ln == "LOG") {
    for (const char *p : {"/log.old", "/log.txt"}) {
      File f = LittleFS.open(p, FILE_READ);
      if (f) { while (f.available()) Serial.write(f.read()); f.close(); }
    }
    Serial.println("LOG-END");
  } else if (ln == "CLRLOG") { LittleFS.remove("/log.txt"); LittleFS.remove("/log.old"); Serial.println("OK"); }
  else if (ln.startsWith("FORCE ")) { g_forceMedia = ln.substring(6).toInt() != 0; Serial.printf("OK force=%d\n", (int)g_forceMedia); }
  else if (ln == "WIPE") {
    prefs.begin("bek", false); prefs.clear(); prefs.end();
    setVerified(false, "WIPE"); g_ws = W_IDLE;
    Serial.println("OK silindi");
  } else if (ln.startsWith("PROV ")) {
    int sp = ln.indexOf(' ', 5);
    if (sp < 0) { Serial.println("ERR bicim: PROV <ad> <hex>"); return; }
    String name = ln.substring(5, sp), hx = ln.substring(sp + 1);
    size_t n = hx.length() / 2;
    if (hx.length() % 2 || !n || n > MAX_BEK_SIZE || name.length() > MAX_NAME_LEN) { Serial.println("ERR boyut"); return; }
    uint8_t tmp[MAX_BEK_SIZE];
    for (size_t i = 0; i < n; i++) {
      int a = hexv(hx[i * 2]), b = hexv(hx[i * 2 + 1]);
      if (a < 0 || b < 0) { Serial.println("ERR hex"); return; }
      tmp[i] = a << 4 | b;
    }
    prefs.begin("bek", false);
    prefs.putString("name", name);
    size_t w = prefs.putBytes("data", tmp, n);
    prefs.end();
    memset(tmp, 0, sizeof(tmp));
    for (size_t i = 0; i < hx.length(); i++) hx.setCharAt(i, '0');
    setVerified(false, "PROV"); g_ws = W_IDLE; g_wT = 0;     // yeni anahtar bir sonraki dogrulamada yuklenir
    Serial.printf("OK yazilan=%u\n", (unsigned)w);
    Serial.println(keyInfo());
  } else if (ln.startsWith("TYPE ")) {            // test: metni klavyeden yazar (ENTER gondermez)
    String tx = ln.substring(5);
    Serial.println("OK 4 sn sonra yaziliyor");
    delay(4000);
    for (size_t i = 0; i < tx.length(); i++) {
      char ch = tx[i]; uint8_t k = 0;
      if (ch >= '1' && ch <= '9') k = HID_KEY_1 + (ch - '1');
      else if (ch == '0') k = HID_KEY_0;
      else if (ch == '-') k = HID_KEY_KEYPAD_SUBTRACT;      // klavye duzeninden bagimsiz
      else if (ch == ' ') k = HID_KEY_SPACE;
      else if (ch >= 'a' && ch <= 'z') k = HID_KEY_A + (ch - 'a');
      if (!k) continue;
      Keyboard.pressRaw(k); delay(40); ReleaseAllKeys(); delay(40);
    }
    logf("TYPE testi: %u karakter yazildi", (unsigned)tx.length());
  } else if (ln == "REBOOT") { Serial.println("OK"); delay(200); ESP.restart(); }
#ifdef STAGE2_CMD
  else if (ln == "LOCK2 EVET-KALICI") {            // yalniz kilit yazilimi: flash sifrelemeyi kalici kipe alir (geri alinamaz)
    esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED; esp_ota_get_state_partition(esp_ota_get_running_partition(), &st);
    if (esp_get_flash_encryption_mode() != ESP_FLASH_ENC_MODE_DEVELOPMENT) { Serial.println("ERR kip gelistirme degil"); return; }
    if (st != ESP_OTA_IMG_VALID) { Serial.println("ERR calisan yuva onayli degil"); return; }
    logf("LOCK2: kalici kilit sigortalari yakiliyor");
    esp_flash_encryption_set_release_mode();
    logf("LOCK2: bitti kip=%d", (int)esp_get_flash_encryption_mode());
    printFuses();
  }
#endif
  else if (ln.length()) Serial.println("ERR komutlar: STATUS LOG CLRLOG FORCE 0|1 PROV <ad> <hex> WIPE REBOOT");
}

static void serialTask() {
  static String buf;
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n' || c == '\r') { if (buf.length()) { handleLine(buf); buf = ""; } }
    else if (buf.length() < 2 * MAX_BEK_SIZE + MAX_NAME_LEN + 16) buf += c;
  }
}

// ---------- bekleme kipi ----------
static void toDiskMode(const char *why) {
  logf("BEKLEME bitti: disk kipine donuluyor (%s, baglanti=%lu)", why, (unsigned long)g_kbdStarted);
  g_rtcMode = 0; g_rtcOsCarry = 0;               // disk kipi sifirdan baslar: isletim sistemi MODE SENSE ile yeniden taninir
  delay(100);
  ESP.restart();
}
static void kbdTask() {
  uint32_t now = millis(), n = g_kbdStarted, s = g_kbdSuspendAt;
#ifdef KBD_TEST_RETURN_MS
  if (now > KBD_TEST_RETURN_MS) toDiskMode("SINAMA suresi");
#endif
  if (n >= 2) toDiskMode("yeni USB baglantisi");                       // bilgisayar yeniden basladi
  if (n == 0 && now > KBD_NO_MOUNT_MS) toDiskMode("USB baglantisi yok"); // gecis sirasinda bilgisayar kapandi
  if (n >= 1 && s && now - s > KBD_SUSPEND_MS) toDiskMode("USB askida"); // bilgisayar kapandi ya da uyudu
}

// ---------- kurulum ----------
void setup() {
  pinMode(LED_PIN, OUTPUT);
  g_kbdMode = (esp_reset_reason() == ESP_RST_SW && g_rtcMode == KBD_MODE_MAGIC);
  g_rtcMode = 0;                                 // cokme/beklenmeyen sifirlamada disk kipine donulur
#if ARDUINO_USB_CDC_ON_BOOT
  g_kbdMode = false;
#endif
  LittleFS.begin(true);
  prefs.begin("sys", false);
  g_bootNo = prefs.getULong("boot", 0) + 1;
  prefs.putULong("boot", g_bootNo);
  prefs.end();

  g_haveBssid = strlen(TARGET_BSSID) > 0 && parseBssid(TARGET_BSSID, g_bssid);

  if (g_kbdMode) {
    g_osSeen = true;                             // bu kipte tus gonderen kod hic calismaz
    Keyboard.begin();
    USB.onEvent(usbEvent);
    USB.productName(USB_PRODUCT);
    USB.manufacturerName(USB_MANUFACTURER);
    USB.PID(0x80C4);                             // yalniz klavye: ayri aygit kimligi
    USB.begin();
    WiFi.mode(WIFI_OFF);
    digitalWrite(LED_PIN, LOW);
    logf("BEKLEME KIPI: yalniz klavye, disk ve Wi-Fi kapali (derleme=\"%s\")", BUILD_TAG);
    return;
  }
  g_msc = new USBMSC();

  if (esp_reset_reason() != ESP_RST_POWERON && g_rtcOsCarry == OS_CARRY_MAGIC) { g_osCarry = true; g_osSeen = true; }
  else g_rtcOsCarry = 0;
  MSC.vendorID("ESP32S2");
  MSC.productID("BEK Key");
  MSC.productRevision("1.0");
  MSC.onRead(onRead);
  MSC.onWrite(onWrite);
  MSC.onStartStop(onStartStop);
  MSC.isWritable(false);
  MSC.mediaPresent(false);                 // acilista: MEDIUM NOT PRESENT
  MSC.begin(DISK_SECTORS, 512);

  Keyboard.begin();
  USB.onEvent(usbEvent);
  Keyboard.onEvent(usbEvent);
  USB.productName(USB_PRODUCT);
  USB.manufacturerName(USB_MANUFACTURER);
#if !ARDUINO_USB_CDC_ON_BOOT
  USB.PID(0x80C3);                           // COM'suz gunluk yazilim: arayuz dizilimi farkli, Windows ayri aygit olarak tanisin
#endif
  USB.begin();
#if ARDUINO_USB_CDC_ON_BOOT
  Serial.begin(115200);
#ifndef STAGE2_CMD
  Serial.enableReboot(false);                // kilitli kartta 1200 bps dokunusu karti ise yaramaz yukleme moduna sokmasin
#endif
#endif

  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.persistent(false);

  const esp_partition_t *rp = esp_ota_get_running_partition();
  if (g_osCarry) logf("isletim sistemi bilgisi yeniden baslatmadan tasindi (ENTER kapali)");
  logf("ACILDI reset_nedeni=%d bolum=%s derleme=\"%s\" %s", (int)esp_reset_reason(), rp ? rp->label : "?", BUILD_TAG, keyInfo().c_str());
}

void loop() {
  if (g_kbdMode) { kbdTask(); delay(20); return; }
  wifiTask();
  otaTask();
  usbTask();
#if ARDUINO_USB_CDC_ON_BOOT
  serialTask();                              // seri komutlar yalniz COM'lu servis yazilimda
#endif
  uint32_t t = millis();
  digitalWrite(LED_PIN, g_wifiVerified ? HIGH : ((t / 150) & 1));   // Wi-Fi dogrulandi: surekli yanik; degilse hizli yanip soner
  delay(5);
}
