// Knomi Detector v0.1 — passive Wi-Fi/BLE signature radar
// for the BigTreeTech Knomi V1.0 (ESP32-WROVER-E + GC9A01 240x240).
//
// What it does
//   Alternates passive BLE advertisement scans with Wi-Fi network scans,
//   matches what it hears against a small table of publicly documented
//   wireless signatures, and plots everything on a round radar screen.
//   Radius on the radar = signal strength (RSSI), NOT distance.
//   A match is an observable signature, not proof of what a device is
//   or who owns it. Only test devices/networks you own or are
//   authorized to test, and follow your local laws.
//
// Controls (only one button on this board)
//   BOOT tap        next screen: Radar -> List -> Stats
//   BOOT hold 1s    clear the device list
//
// Serial (115200) prints one CSV line per new/updated detection:
//   millis,radio,type,confidence,rssi,mac,name

#include <Arduino.h>
#include <TFT_eSPI.h>
#include <WiFi.h>
#include <BLEDevice.h>
#include <BLEScan.h>
#include <BLEAdvertisedDevice.h>
#include <string.h>
#include <strings.h>

static TFT_eSPI tft = TFT_eSPI();

static const int PIN_BACKLIGHT = 2;  // LCD_BL_PIN, pinout_knomi_v1.h
static const int PIN_BOOT = 0;       // BOOT_PIN,    pinout_knomi_v1.h

// ---------------------------------------------------------------- types
enum DevType : uint8_t {
  T_OTHER = 0, T_FLOCK, T_RAVEN, T_AXON, T_GLASSES, T_TRACKER, T_SKIMMER
};
static const char *TYPE_NAME[] = {
  "other", "FLOCK", "RAVEN", "AXON", "GLASSES", "TRACKER", "SKIMMER?"
};
static const uint16_t TYPE_COLOR[] = {
  TFT_DARKGREY, TFT_RED, TFT_ORANGE, TFT_YELLOW,
  TFT_MAGENTA, TFT_CYAN, TFT_GREEN
};

struct Device {
  char mac[18];
  char name[28];
  uint8_t type;
  uint8_t confidence;  // 0..100, our heuristic score, not a probability
  int8_t rssi;
  bool ble;
  uint32_t lastSeenMs;
  bool used;
};

static const size_t MAX_DEVICES = 64;
static Device devices[MAX_DEVICES];
static portMUX_TYPE storeMux = portMUX_INITIALIZER_UNLOCKED;
static uint32_t totalDetections = 0;
static uint32_t wifiScans = 0, bleScans = 0;

// Alert state: a fresh high-confidence serious match takes the screen.
static char alertText[48] = "";
static uint16_t alertColor = TFT_RED;
static uint32_t alertUntilMs = 0;

static int screenIndex = 0;  // 0 radar, 1 list, 2 stats

// Button events are captured by interrupt: loop() blocks for seconds in
// BLE/Wi-Fi scans, so polling there misses almost every tap (v0.1 bug,
// found on first bench test 2026-12-09).
static volatile uint32_t bootDownAtIsr = 0;
static volatile uint32_t bootUpAtIsr = 0;
static volatile bool bootEventPending = false;
static void IRAM_ATTR bootIsr() {
  if (digitalRead(PIN_BOOT) == LOW) {
    bootDownAtIsr = millis();
  } else if (bootDownAtIsr != 0) {
    bootUpAtIsr = millis();
    bootEventPending = true;
  }
}

// ------------------------------------------------------------- helpers
static bool startsWithCI(const char *s, const char *prefix) {
  return strncasecmp(s, prefix, strlen(prefix)) == 0;
}
static bool containsCI(const char *s, const char *needle) {
  if (!s || !*s) return false;
  size_t n = strlen(needle);
  for (const char *p = s; *p; p++)
    if (strncasecmp(p, needle, n) == 0) return true;
  return false;
}

// Insert or refresh a device. Returns true if it is brand new.
static bool upsert(const char *mac, const char *name, bool ble, int rssi,
                   uint8_t type, uint8_t confidence) {
  bool isNew = false;
  portENTER_CRITICAL(&storeMux);
  Device *slot = nullptr;
  for (size_t i = 0; i < MAX_DEVICES; i++) {
    if (devices[i].used && devices[i].ble == ble &&
        strcasecmp(devices[i].mac, mac) == 0) { slot = &devices[i]; break; }
  }
  if (!slot) {
    for (size_t i = 0; i < MAX_DEVICES; i++)
      if (!devices[i].used) { slot = &devices[i]; break; }
  }
  if (!slot) {  // full: evict the stalest low-confidence entry
    slot = &devices[0];
    for (size_t i = 1; i < MAX_DEVICES; i++) {
      if (devices[i].confidence < slot->confidence ||
          (devices[i].confidence == slot->confidence &&
           devices[i].lastSeenMs < slot->lastSeenMs))
        slot = &devices[i];
    }
  }
  isNew = !(slot->used && strcasecmp(slot->mac, mac) == 0 && slot->ble == ble);
  memset(slot, 0, sizeof(*slot));
  strncpy(slot->mac, mac, sizeof(slot->mac) - 1);
  strncpy(slot->name, (name && *name) ? name : "(no name)",
          sizeof(slot->name) - 1);
  slot->type = type;
  slot->confidence = confidence;
  slot->rssi = (int8_t)constrain(rssi, -127, 0);
  slot->ble = ble;
  slot->lastSeenMs = millis();
  slot->used = true;
  totalDetections++;
  portEXIT_CRITICAL(&storeMux);

  Serial.printf("%lu,%s,%s,%u,%d,%s,%s\n", (unsigned long)millis(),
                ble ? "BLE" : "WiFi", TYPE_NAME[type], confidence, rssi,
                mac, (name && *name) ? name : "");
  if (isNew && confidence >= 70 &&
      (type == T_FLOCK || type == T_RAVEN || type == T_AXON)) {
    snprintf(alertText, sizeof(alertText), "%s %d dBm", TYPE_NAME[type], rssi);
    alertColor = TYPE_COLOR[type];
    alertUntilMs = millis() + 5000;
  }
  return isNew;
}

// ------------------------------------------------------- signature rules
// Publicly documented signatures only (see README for sources).
// Scores are a simple heuristic so strong evidence outranks weak evidence.
static void classifyWifi(const char *ssid, const char *bssid, int rssi,
                         int channel) {
  uint8_t type = T_OTHER;
  uint8_t conf = 10;
  if (startsWithCI(ssid, "Flock-") || strcasecmp(ssid, "Flock") == 0) {
    type = T_FLOCK; conf = 85;
  } else if (strcasecmp(ssid, "flocknet") == 0) {
    type = T_FLOCK; conf = 85;
  } else if (startsWithCI(bssid, "b4:1e:52")) {  // Flock Safety IEEE OUI
    type = T_FLOCK; conf = 80;
  } else if (startsWithCI(ssid, "AB2-") || startsWithCI(ssid, "AB3-") ||
             startsWithCI(ssid, "AB4-") || startsWithCI(ssid, "AXON-")) {
    type = T_AXON; conf = 75;
  }
  (void)channel;
  upsert(bssid, ssid, false, rssi, type, conf);
}

static void classifyBle(const char *mac, const char *name, int rssi,
                        uint16_t companyId, const uint8_t *mfg, size_t mfgLen,
                        const uint16_t *svcUuids, size_t svcCount) {
  uint8_t type = T_OTHER;
  uint8_t conf = 10;

  for (size_t i = 0; i < svcCount; i++) {
    uint16_t u = svcUuids[i];
    if (u >= 0x3100 && u <= 0x3500) { type = T_RAVEN; conf = 85; }
    else if (u == 0xFD5F && conf < 70) { type = T_GLASSES; conf = 70; }
  }
  if (companyId == 0x09C8 && conf < 75) { type = T_FLOCK; conf = 75; }
  if (containsCI(name, "flock") || containsCI(name, "penguin") ||
      containsCI(name, "pigvision") || containsCI(name, "FS Ext Battery")) {
    type = T_FLOCK; conf = 80;
  } else if (containsCI(name, "axon") && conf < 75) {
    type = T_AXON; conf = 75;
  } else if ((containsCI(name, "HC-05") || containsCI(name, "HC-06") ||
              containsCI(name, "HC-03") || containsCI(name, "RN42") ||
              containsCI(name, "BT04-A")) && conf < 60) {
    type = T_SKIMMER; conf = 60;
  }
  // Apple Find My / AirTag-style advertisement: company 0x004C, type 0x12.
  if (type == T_OTHER && companyId == 0x004C && mfgLen >= 3 && mfg[2] == 0x12) {
    type = T_TRACKER; conf = 65;
  }
  upsert(mac, name, true, rssi, type, conf);
}

// ---------------------------------------------------------------- BLE
class ScanCallbacks : public BLEAdvertisedDeviceCallbacks {
  void onResult(BLEAdvertisedDevice dev) override {
    uint16_t companyId = 0;
    const uint8_t *mfg = nullptr;
    size_t mfgLen = 0;
    std::string mfgStr;
    if (dev.haveManufacturerData()) {
      mfgStr = dev.getManufacturerData();
      mfg = (const uint8_t *)mfgStr.data();
      mfgLen = mfgStr.size();
      if (mfgLen >= 2) companyId = mfg[0] | (mfg[1] << 8);  // little-endian
    }
    uint16_t svcs[8];
    size_t svcCount = 0;
    int n = dev.getServiceUUIDCount();
    for (int i = 0; i < n && svcCount < 8; i++) {
      std::string u = dev.getServiceUUID(i).toString();
      // 16-bit UUIDs expand to 0000xxxx-0000-1000-8000-00805f9b34fb
      if (u.size() == 36 && u.compare(0, 4, "0000") == 0)
        svcs[svcCount++] = (uint16_t)strtoul(u.substr(4, 4).c_str(), nullptr, 16);
    }
    classifyBle(dev.getAddress().toString().c_str(),
                dev.haveName() ? dev.getName().c_str() : "",
                dev.getRSSI(), companyId, mfg, mfgLen, svcs, svcCount);
  }
};
static ScanCallbacks bleCallbacks;
static BLEScan *bleScan = nullptr;

// ---------------------------------------------------------------- Wi-Fi
static void scanWifi() {
  int n = WiFi.scanNetworks(false /*blocking*/, true /*show hidden*/);
  wifiScans++;
  for (int i = 0; i < n; i++) {
    classifyWifi(WiFi.SSID(i).c_str(), WiFi.BSSIDstr(i).c_str(),
                 WiFi.RSSI(i), WiFi.channel(i));
  }
  WiFi.scanDelete();
}

// ---------------------------------------------------------------- drawing
static size_t snapshot(Device *out, uint32_t maxAgeMs) {
  size_t count = 0;
  uint32_t now = millis();
  portENTER_CRITICAL(&storeMux);
  for (size_t i = 0; i < MAX_DEVICES; i++) {
    if (devices[i].used && now - devices[i].lastSeenMs <= maxAgeMs)
      out[count++] = devices[i];
  }
  portEXIT_CRITICAL(&storeMux);
  // strongest / most confident first (simple insertion sort, n <= 64)
  for (size_t i = 1; i < count; i++) {
    Device key = out[i];
    size_t j = i;
    while (j > 0 && (out[j - 1].confidence < key.confidence ||
           (out[j - 1].confidence == key.confidence &&
            out[j - 1].rssi < key.rssi))) {
      out[j] = out[j - 1]; j--;
    }
    out[j] = key;
  }
  return count;
}

static void drawRadar(const Device *list, size_t count) {
  tft.fillScreen(TFT_BLACK);
  for (int r = 30; r <= 110; r += 27) tft.drawCircle(120, 120, r, TFT_DARKGREY);
  tft.drawFastHLine(10, 120, 220, TFT_DARKGREY);
  tft.drawFastVLine(120, 10, 220, TFT_DARKGREY);

  uint32_t sweep = (millis() / 30) % 360;
  float a = sweep * DEG_TO_RAD;
  tft.drawLine(120, 120, 120 + 110 * cosf(a), 120 + 110 * sinf(a), TFT_GREEN);

  size_t matched = 0;
  for (size_t i = 0; i < count; i++) {
    const Device &d = list[i];
    if (d.type != T_OTHER) matched++;
    // Stable pseudo-bearing from the MAC; radius from RSSI.
    uint32_t h = 0;
    for (const char *p = d.mac; *p; p++) h = h * 31 + (uint8_t)*p;
    float ang = (h % 360) * DEG_TO_RAD;
    int radius = map(constrain(d.rssi, -95, -30), -30, -95, 16, 106);
    int x = 120 + radius * cosf(ang);
    int y = 120 + radius * sinf(ang);
    tft.fillCircle(x, y, d.type == T_OTHER ? 3 : 6, TYPE_COLOR[d.type]);
  }
  tft.fillCircle(120, 120, 4, TFT_WHITE);
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  char buf[40];
  snprintf(buf, sizeof(buf), "%u seen  %u match", (unsigned)count,
           (unsigned)matched);
  tft.drawString(buf, 120, 205, 2);
  tft.setTextColor(TFT_GREEN, TFT_BLACK);
  tft.drawString("KNOMI DETECTOR", 120, 38, 2);
}

static void drawList(const Device *list, size_t count) {
  tft.fillScreen(TFT_BLACK);
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(TFT_GREEN, TFT_BLACK);
  tft.drawString("STRONGEST MATCHES", 120, 30, 2);
  tft.setTextDatum(TL_DATUM);
  int y = 52;
  size_t shown = 0;
  for (size_t i = 0; i < count && shown < 7; i++) {
    const Device &d = list[i];
    if (d.type == T_OTHER) continue;
    char buf[44];
    snprintf(buf, sizeof(buf), "%s %udB %u%%", TYPE_NAME[d.type],
             (unsigned)-d.rssi, d.confidence);
    tft.setTextColor(TYPE_COLOR[d.type], TFT_BLACK);
    tft.drawString(buf, 28, y, 2);
    tft.setTextColor(TFT_WHITE, TFT_BLACK);
    char name[24];
    strncpy(name, d.name, sizeof(name) - 1); name[sizeof(name) - 1] = 0;
    tft.drawString(name, 28, y + 14, 1);
    y += 30; shown++;
  }
  if (shown == 0) {
    tft.setTextDatum(MC_DATUM);
    tft.setTextColor(TFT_WHITE, TFT_BLACK);
    tft.drawString("no matches yet", 120, 120, 2);
    tft.drawString("keep scanning...", 120, 142, 2);
  }
}

static void drawStats(const Device *list, size_t count) {
  tft.fillScreen(TFT_BLACK);
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(TFT_GREEN, TFT_BLACK);
  tft.drawString("STATS", 120, 34, 4);
  size_t perType[7] = {0};
  for (size_t i = 0; i < count; i++) perType[list[i].type]++;
  tft.setTextDatum(TL_DATUM);
  int y = 62;
  for (int t = 1; t < 7; t++) {
    char buf[36];
    snprintf(buf, sizeof(buf), "%-8s %u", TYPE_NAME[t], (unsigned)perType[t]);
    tft.setTextColor(TYPE_COLOR[t], TFT_BLACK);
    tft.drawString(buf, 62, y, 2);
    y += 20;
  }
  char buf[48];
  snprintf(buf, sizeof(buf), "WiFi scans %lu  BLE %lu",
           (unsigned long)wifiScans, (unsigned long)bleScans);
  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  tft.setTextDatum(MC_DATUM);
  tft.drawString(buf, 120, y + 8, 1);
  snprintf(buf, sizeof(buf), "up %lus  heap %uK",
           (unsigned long)(millis() / 1000),
           (unsigned)(ESP.getFreeHeap() / 1024));
  tft.drawString(buf, 120, y + 24, 1);
}

static void drawAlert() {
  // Blink the backlight so an alert is visible across the room.
  digitalWrite(PIN_BACKLIGHT, (millis() / 250) % 2 ? HIGH : LOW);
  tft.fillScreen(TFT_BLACK);
  tft.drawCircle(120, 120, 114, alertColor);
  tft.drawCircle(120, 120, 108, alertColor);
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(alertColor, TFT_BLACK);
  tft.drawString("ALERT", 120, 88, 4);
  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  tft.drawString(alertText, 120, 126, 4);
  tft.drawString("signature match", 120, 158, 2);
  tft.drawString("not proof - verify", 120, 176, 2);
}

// ---------------------------------------------------------------- main
void setup() {
  Serial.begin(115200);
  pinMode(PIN_BOOT, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(PIN_BOOT), bootIsr, CHANGE);
  pinMode(PIN_BACKLIGHT, OUTPUT);
  digitalWrite(PIN_BACKLIGHT, HIGH);

  tft.init();
  tft.setRotation(0);
  tft.fillScreen(TFT_BLACK);
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(TFT_GREEN, TFT_BLACK);
  tft.drawString("KNOMI", 120, 96, 4);
  tft.drawString("DETECTOR", 120, 128, 4);
  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  tft.drawString("starting scans...", 120, 160, 2);

  WiFi.mode(WIFI_STA);
  WiFi.disconnect(true);

  BLEDevice::init("");
  bleScan = BLEDevice::getScan();
  bleScan->setAdvertisedDeviceCallbacks(&bleCallbacks, true);
  bleScan->setActiveScan(false);  // passive: listen only, never connect
  bleScan->setInterval(100);
  bleScan->setWindow(99);

  Serial.println("Knomi Detector v0.1.1 running. BOOT tap = screen, hold = clear.");
}

void loop() {
  // --- button (tap = next screen, hold = clear), events from ISR
  if (bootEventPending) {
    bootEventPending = false;
    uint32_t heldMs = bootUpAtIsr - bootDownAtIsr;
    bootDownAtIsr = 0;
    if (heldMs >= 1000) {
      portENTER_CRITICAL(&storeMux);
      memset(devices, 0, sizeof(devices));
      portEXIT_CRITICAL(&storeMux);
      Serial.println("Device list cleared.");
    } else if (heldMs >= 40) {
      screenIndex = (screenIndex + 1) % 3;
    }
  }

  // --- alternate radios: classic ESP32 shares one 2.4 GHz front end,
  //     so BLE and Wi-Fi scans take turns instead of fighting.
  static uint32_t nextScanAt = 0;
  static bool bleTurn = true;
  if (millis() >= nextScanAt) {
    if (bleTurn) {
      bleScan->start(2, false);  // 2 s passive BLE scan (blocking)
      bleScan->clearResults();
      bleScans++;
    } else {
      scanWifi();                // ~1-3 s Wi-Fi scan (blocking)
    }
    bleTurn = !bleTurn;
    nextScanAt = millis() + 250;
  }

  // --- display, ~4 fps is plenty and keeps the SPI bus quiet
  static uint32_t lastDraw = 0;
  if (millis() - lastDraw >= 250) {
    lastDraw = millis();
    if (millis() < alertUntilMs) {
      drawAlert();
    } else {
      digitalWrite(PIN_BACKLIGHT, HIGH);
      static Device snap[MAX_DEVICES];
      size_t count = snapshot(snap, 120000);  // forget after 2 min unseen
      if (screenIndex == 0) drawRadar(snap, count);
      else if (screenIndex == 1) drawList(snap, count);
      else drawStats(snap, count);
    }
  }
  delay(10);
}
