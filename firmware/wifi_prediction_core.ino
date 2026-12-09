/*
 * Wi-Fi Mentalism Prediction Device - M5Stack Basic Core V2.7 Edition
 *
 * Hardware: M5Stack ESP32 Basic Core IoT Dev Kit V2.7 (3 physical buttons + 2" LCD)
 * Required Libraries (Arduino Library Manager):
 *   1. M5Unified (by M5Stack)
 *   2. NimBLE-Arduino (by h2zero)
 *
 * Physical Button Controls (Blind Pocket Input):
 *   - Short Click:
 *       - Button A: Next Suit in CHaSeD order (Clubs -> Hearts -> Spades -> Diamonds)
 *       - Button B: Add +5 to card value
 *       - Button C: Add +1 to card value
 *   - Long Press (~0.6s):
 *       - Button A: Previous Suit (-1 Suit)
 *       - Button B: Subtract -5 from card value
 *       - Button C: Subtract -1 from card value (e.g. 8 -> 7)
 *   - Double Click:
 *       - Button A: Clear current card input
 *       - Button B: STOP active broadcast & reset
 *       - Button C: Toggle screen backlight (Stealth Mode)
 *   - Auto-Lock: 5 seconds after your last press (configurable below or via BLE "LOCK:3").
 *   - Manual Stop: Broadcasts until stopped via Double-Click Button B or BLE "STOP" (hold 0 on phone).
 */

#include <M5Unified.h>
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <Preferences.h>
#include "esp_wifi.h"
#include <NimBLEDevice.h>
#include "web_app.h"
#include "icon_png.h"

// Local Offline Server Config (Hacker-style, persisted in NVS)
#define DEFAULT_AP_SSID "WIFI"
#define DEFAULT_AP_PASS "Shinlim1"
#define LOCAL_HOST "magic.hacker"

Preferences prefs;
String apSsid = DEFAULT_AP_SSID;
String apPass = DEFAULT_AP_PASS;

DNSServer dnsServer;
WebServer webServer(80);
String lastScannedWifi = "";

// Custom multi-character lookalike rules for a..z (cycles through characters)
String leetRules[26];
bool leetRulesInitialized = false;

void initDefaultLeetRules() {
  if (leetRulesInitialized) return;
  for (int i = 0; i < 26; i++) leetRules[i] = "";
  leetRulesInitialized = true;
}

#define SERVICE_UUID        "4fafc201-1fb5-459e-8fcc-c5c9c331914b"
#define CHARACTERISTIC_UUID "beb5483e-36e1-4688-b7f5-ea07361b26a8"
#define NOTIFY_UUID         "beb5483e-36e1-4688-b7f5-ea07361b26a9"

NimBLECharacteristic* pNotifyChar = nullptr;

#define MAX_SSIDS 50
#define WIFI_CHANNEL 6
#define POCKET_FLOOD_MODE true // true = pocket buttons fill screen (50x); false = single line

enum DisplayStyle {
  STYLE_TEXT,        // "Seven of Hearts"
  STYLE_EMOJI,       // "7 ♥️"
  STYLE_HACKER_SOME, // "S3ven 0f H3art$"
  STYLE_HACKER_ALL   // "$3v3n 0f H34r7$"
};
DisplayStyle currentStyle = STYLE_TEXT;

// Auto-lock delay after last button press (5000 ms = 5 seconds)
unsigned long cardLockDelayMs = 5000;

String ssids[MAX_SSIDS];
int ssidCount = 0;
int beaconIndex = 0;
bool isBroadcasting = false;
bool isPromoFlood = false;
bool promoFloodEnabled = false; // Default false = 1 clean joinable Promo Wi-Fi; true = 50x flood
bool promoMode = false;
unsigned long lastBeaconMs = 0;

// Side Mode (2x BtnB opens active mode; Hold A+B toggles API <-> Crib on the fly)
// 0 = API Monitor, 1 = Crib
uint8_t sideMode = 0;
bool sideModeActive = false;
unsigned long modeComboStartMs = 0;
bool modeComboHandled = false;

// Battery-Saving BLE-Only Eco Standby (Hold B+C toggles Local Wi-Fi ON/OFF)
bool ecoStandby = true;
bool wifiRadioOn = false;
bool localServerStarted = false;
unsigned long wifiComboStartMs = 0;
bool wifiComboHandled = false;

// Live API Monitor state (populated over BLE from Aura Browser)
#define MAX_MONITOR_APIS 8
String apiNames[MAX_MONITOR_APIS];
String apiValues[MAX_MONITOR_APIS];
int apiCount = 0;
int apiIndex = 0;

// Crib state
String cribText = "Set your crib in Settings -> Modes";
int cribScroll = 0;

void setupLocalServer();

void ensureWifiOn(bool startSoftAp = true) {
  if (!wifiRadioOn) {
    WiFi.mode(WIFI_AP_STA);
    esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
    wifiRadioOn = true;
  }
  if (startSoftAp) {
    WiFi.softAP(apSsid.c_str(), apPass.c_str(), WIFI_CHANNEL, 0);
    delay(80);
    if (!localServerStarted) {
      setupLocalServer();
      localServerStarted = true;
    }
  }
}

void shutdownWifiIfEco() {
  if (ecoStandby && !promoMode && !isBroadcasting && wifiRadioOn) {
    WiFi.softAPdisconnect(true);
    WiFi.mode(WIFI_OFF);
    wifiRadioOn = false;
  }
}
String promoSsid   = "Robert Dolan Magic";
String promoName   = "Robert Dolan";
String promoBio    = "Close-Up Magician & Mentalist";
String promoSocial    = "";
String promoSocialLbl = "Robert's Socials";
String promoWeb       = "";
String promoWebLbl    = "Robert's Website";
String promoPhone     = "";
String promoPhoneLbl  = "Phone";
String promoEmail     = "";
String promoEmailLbl  = "Email";
String promoCustomVcf = "";
bool screenOn = true;
unsigned long autoStealthMs = 30000; // Default 30s screen auto-off (0 = disabled)
uint8_t stealthLevel = 0; // 0 = Normal, 1 = Dim (22), 2 = Off (0)
uint8_t screenBrightness = 128;
uint8_t screenRotation = 1; // 0=0°, 1=90° (default landscape), 2=180°, 3=270°
unsigned long autoStopMs = 90000; // Default 90s auto-stop (0 = disabled)
unsigned long broadcastStartMs = 0;
unsigned long lastBatDrawMs = 0;
unsigned long lastScreenWakeMs = 0;
unsigned long promoComboStartMs = 0;
bool promoComboHandled = false;
String flashBannerMsg = "";
uint16_t flashBannerColor = TFT_YELLOW;
unsigned long flashBannerUntilMs = 0;

// Thread-safe 16-slot BLE command ring buffer (NimBLE runs on Core 0, loop() runs on Core 1)
portMUX_TYPE bleMux = portMUX_INITIALIZER_UNLOCKED;
#define BLE_Q_SIZE 16
String bleQueue[BLE_Q_SIZE];
volatile int bleQHead = 0;
volatile int bleQTail = 0;

// CHaSeD Suit & Card Input State
const char* suitNames[4] = { "Clubs", "Hearts", "Spades", "Diamonds" };
const char* suitEmojis[4] = { "♣️", "♥️", "♠️", "♦️" };
const char* shortRanks[14] = {
  "--", "A", "2", "3", "4", "5", "6", "7",
  "8", "9", "10", "J", "Q", "K"
};
const char* rankNames[14] = {
  "--", "Ace", "Two", "Three", "Four", "Five", "Six", "Seven",
  "Eight", "Nine", "Ten", "Jack", "Queen", "King"
};
int selectedSuit = -1;
int selectedValue = 0;
bool pendingCardLock = false;
unsigned long lastButtonPressTime = 0;

// Minimal 802.11 Beacon Frame template
uint8_t beaconHeader[38] = {
  0x80, 0x00,                         // Frame Control: Beacon
  0x00, 0x00,                         // Duration
  0xff, 0xff, 0xff, 0xff, 0xff, 0xff, // Destination: Broadcast
  0x02, 0x00, 0x00, 0x00, 0x00, 0x01, // Source MAC (modified per SSID)
  0x02, 0x00, 0x00, 0x00, 0x00, 0x01, // BSSID (modified per SSID)
  0x00, 0x00,                         // Sequence Control
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, // Timestamp
  0x64, 0x00,                         // Beacon Interval (100 TU)
  0x11, 0x00,                         // Capability Info (0x11 = Lock icon, 0x01 = Open)
  0x00, 0x00                          // Tag 0 (SSID), Length placeholder
};

uint8_t beaconTail[35] = {
  0x01, 0x08, 0x82, 0x84, 0x8b, 0x96, 0x24, 0x30, 0x48, 0x6c, // Supported Rates
  0x03, 0x01, WIFI_CHANNEL,                                   // DS Parameter (Channel)
  // WPA2-PSK (AES/CCMP) RSN IE so iOS shows a clean password-protected lock icon
  0x30, 0x14,                                                 // Tag 48 (RSN), Length 20
  0x01, 0x00,                                                 // RSN Version 1
  0x00, 0x0f, 0xac, 0x04,                                     // Group Cipher: AES-CCMP
  0x01, 0x00,                                                 // Pairwise Cipher Count: 1
  0x00, 0x0f, 0xac, 0x04,                                     // Pairwise Cipher: AES-CCMP
  0x01, 0x00,                                                 // AKM Count: 1
  0x00, 0x0f, 0xac, 0x02,                                     // AKM: PSK (Password)
  0x00, 0x00                                                  // RSN Capabilities
};

uint8_t beaconTailOpen[13] = {
  0x01, 0x08, 0x82, 0x84, 0x8b, 0x96, 0x24, 0x30, 0x48, 0x6c, // Supported Rates
  0x03, 0x01, WIFI_CHANNEL                                    // DS Parameter (Channel)
};

// Raw 802.11 beacon frames (0x80) are natively permitted by esp_wifi_80211_tx on ESP-IDF / ESP32 Arduino Core 3.x/4.x.

void sendBeacon(const String& ssid, uint8_t index, bool openNetwork = false) {
  uint8_t len = min((int)ssid.length(), 32);
  uint8_t packet[128];

  memcpy(packet, beaconHeader, 38);
  packet[15] = index + 1;
  packet[21] = index + 1;
  packet[34] = openNetwork ? 0x01 : 0x11; // 0x01 = Open (no lock), 0x11 = WPA2 Lock
  packet[37] = len;

  memcpy(packet + 38, ssid.c_str(), len);
  if (openNetwork) {
    memcpy(packet + 38 + len, beaconTailOpen, sizeof(beaconTailOpen));
    esp_wifi_80211_tx(WIFI_IF_AP, packet, 38 + len + sizeof(beaconTailOpen), false);
  } else {
    memcpy(packet + 38 + len, beaconTail, sizeof(beaconTail));
    esp_wifi_80211_tx(WIFI_IF_AP, packet, 38 + len + sizeof(beaconTail), false);
  }
}

void drawScreen() {
  if (!screenOn) return;

  M5.Display.fillScreen(TFT_BLACK);
  int w = M5.Display.width();
  int h = M5.Display.height();
  bool isPortrait = (h > w);
  M5.Display.setTextSize(2);

  // Top Status Bar
  M5.Display.setCursor(8, 8);
  if (sideModeActive) {
    M5.Display.setTextColor(TFT_CYAN, TFT_BLACK);
    M5.Display.print(sideMode == 0 ? "API MONITOR" : "CRIB");
  } else if (promoMode) {
    M5.Display.setTextColor(TFT_MAGENTA, TFT_BLACK);
    M5.Display.print(promoFloodEnabled ? "PROMO 50x" : "PROMO 1x");
  } else if (isBroadcasting) {
    M5.Display.setTextColor(TFT_GREEN, TFT_BLACK);
    M5.Display.printf("TX (%d)", ssidCount);
  } else {
    M5.Display.setTextColor(TFT_CYAN, TFT_BLACK);
    M5.Display.print(wifiRadioOn ? (isPortrait ? "WiFi+BLE" : "magic.hacker | BLE") : "BLE ECO");
  }

  // 4-Bar Battery Indicator (top-right, matches IP5306 25% hardware steps)
  int bat = M5.Power.getBatteryLevel();
  bool chg = M5.Power.isCharging();
  uint16_t batColor = (bat >= 50) ? TFT_GREEN : ((bat >= 25) ? TFT_YELLOW : TFT_RED);
  int bars = (bat >= 90) ? 4 : ((bat >= 65) ? 3 : ((bat >= 40) ? 2 : ((bat >= 15) ? 1 : 0)));
  int bx = w - 42;
  int by = 8;
  if (chg) {
    M5.Display.setTextColor(TFT_GREEN, TFT_BLACK);
    M5.Display.setTextSize(2);
    M5.Display.setCursor(bx - 16, by);
    M5.Display.print("+");
  }
  M5.Display.drawRoundRect(bx, by, 32, 16, 3, TFT_LIGHTGREY);
  M5.Display.fillRect(bx + 32, by + 4, 3, 8, TFT_LIGHTGREY);
  for (int i = 0; i < 4; i++) {
    int sx = bx + 3 + (i * 7);
    if (i < bars) {
      M5.Display.fillRect(sx, by + 3, 5, 10, batColor);
    } else {
      M5.Display.fillRect(sx, by + 3, 5, 10, 0x2104); // dim dark grey empty bar
    }
  }
  lastBatDrawMs = millis();

  M5.Display.drawFastHLine(0, 32, w, TFT_DARKGREY);

  // Main Content: flash banner, API monitor, card builder, or active peek/SSIDs
  M5.Display.setCursor(8, 46);
  if (flashBannerMsg.length() > 0 && millis() < flashBannerUntilMs) {
    M5.Display.setTextColor(flashBannerColor, TFT_BLACK);
    M5.Display.setTextSize(3);
    int tx = max(8, (w - (int)flashBannerMsg.length() * 18) / 2);
    M5.Display.setCursor(tx, (h / 2) - 18);
    M5.Display.print(flashBannerMsg);
  } else if (sideModeActive) {
    if (sideMode == 0) {
      // API Monitor
      if (apiCount == 0) {
        M5.Display.setTextColor(TFT_YELLOW, TFT_BLACK);
        M5.Display.setTextSize(2);
        M5.Display.setCursor(8, 64);
        M5.Display.println("Waiting for APIs...");
        M5.Display.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
        M5.Display.setCursor(8, 96);
        M5.Display.println("Connect BLE in Aura");
      } else {
        if (apiIndex >= apiCount) apiIndex = 0;
        M5.Display.setTextColor(TFT_CYAN, TFT_BLACK);
        M5.Display.setTextSize(2);
        M5.Display.setCursor(8, 44);
        M5.Display.printf("%d/%d %s", apiIndex + 1, apiCount, apiNames[apiIndex].substring(0, isPortrait ? 14 : 20).c_str());
        M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
        String val = apiValues[apiIndex];
        M5.Display.setTextSize(val.length() <= 10 ? 3 : 2);
        M5.Display.setCursor(8, 84);
        M5.Display.println(val.substring(0, 32));
      }
    } else {
      // Crib Viewer
      M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
      M5.Display.setTextSize(2);
      int charsPerLine = isPortrait ? 18 : 25;
      int maxLines = isPortrait ? 10 : 6;
      int startChar = cribScroll * charsPerLine;
      if (startChar >= (int)cribText.length()) { cribScroll = 0; startChar = 0; }
      for (int ln = 0; ln < maxLines; ln++) {
        int pos = startChar + ln * charsPerLine;
        if (pos >= (int)cribText.length()) break;
        M5.Display.setCursor(8, 42 + ln * 22);
        M5.Display.println(cribText.substring(pos, min((int)cribText.length(), pos + charsPerLine)));
      }
    }
  } else if (pendingCardLock || (selectedSuit >= 0 || selectedValue > 0)) {
    M5.Display.setTextColor(TFT_YELLOW, TFT_BLACK);
    M5.Display.setTextSize(2);
    M5.Display.println("CARD INPUT:");
    M5.Display.setTextSize(3);
    M5.Display.setCursor(8, 80);
    M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
    String rankStr = rankNames[selectedValue];
    String suitStr = (selectedSuit >= 0) ? suitNames[selectedSuit] : "--";
    M5.Display.printf("%s of\n %s", rankStr.c_str(), suitStr.c_str());
  } else if (isBroadcasting && ssidCount > 0) {
    M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
    M5.Display.setTextSize(2);
    int maxLines = isPortrait ? 9 : 6;
    for (int i = 0; i < min(ssidCount, maxLines); i++) {
      M5.Display.setCursor(8, 44 + (i * 24));
      String trimmed = ssids[i];
      trimmed.trim();
      M5.Display.println(trimmed.substring(0, isPortrait ? 18 : 24));
    }
  } else {
    M5.Display.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
    M5.Display.setTextSize(2);
    M5.Display.setCursor(8, 70);
    M5.Display.println("Waiting for card");
    M5.Display.setCursor(8, 96);
    M5.Display.println("or Wi-Fi/BLE...");
  }

  // Bottom Button Legend (each 2x label centered directly above its button)
  M5.Display.drawFastHLine(0, h - 42, w, TFT_DARKGREY);
  int colA = w / 6;
  int colB = w / 2;
  int colC = (w * 5) / 6;
  M5.Display.setTextDatum(top_center);
  M5.Display.setTextSize(1);
  M5.Display.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  const char* modeLbl = (sideMode == 0) ? "2x:API" : "2x:Crib";
  M5.Display.drawString("2x:Stop", colA, h - 36);
  M5.Display.drawString(sideModeActive ? "2x:Exit" : modeLbl, colB, h - 36);
  M5.Display.drawString("2x:Dim",  colC, h - 36);
  M5.Display.setTextSize(2);
  M5.Display.setTextColor(TFT_DARKGREY, TFT_BLACK);
  if (sideModeActive) {
    if (sideMode == 0) {
      M5.Display.drawString("<Prev", colA, h - 22);
      M5.Display.drawString("SEND",  colB, h - 22);
      M5.Display.drawString("Next>", colC, h - 22);
    } else {
      M5.Display.drawString("Up",   colA, h - 22);
      M5.Display.drawString("Exit", colB, h - 22);
      M5.Display.drawString("Down", colC, h - 22);
    }
  } else {
    M5.Display.drawString(isPortrait ? "[S]" : "[Suit]", colA, h - 22);
    M5.Display.drawString("[+5]", colB, h - 22);
    M5.Display.drawString("[+1]", colC, h - 22);
  }
  M5.Display.setTextDatum(top_left);
}

void triggerFlashBanner(const String& msg, uint16_t color, unsigned long durationMs = 1200) {
  flashBannerMsg = msg;
  flashBannerColor = color;
  flashBannerUntilMs = millis() + durationMs;
  wakeScreen();
}

void wakeScreen() {
  lastScreenWakeMs = millis();
  if (stealthLevel == 2) stealthLevel = 0;
  screenOn = true;
  M5.Display.setBrightness(stealthLevel == 1 ? 10 : screenBrightness);
  drawScreen();
}

void clearCardInput() {
  selectedSuit = -1;
  selectedValue = 0;
  pendingCardLock = false;
  triggerFlashBanner("CLEARED", TFT_YELLOW, 1200);
}

void stopBroadcast() {
  bool wasActive = isBroadcasting || promoMode;
  promoMode = false;
  isBroadcasting = false;
  isPromoFlood = false;
  sideModeActive = false;
  ssidCount = 0;
  beaconIndex = 0;
  selectedSuit = -1;
  selectedValue = 0;
  pendingCardLock = false;
  if (ecoStandby) {
    shutdownWifiIfEco();
  } else if (wifiRadioOn) {
    WiFi.softAP(apSsid.c_str(), apPass.c_str(), WIFI_CHANNEL, 0);
  }
  if (pNotifyChar != nullptr) { pNotifyChar->setValue("API:OFF"); pNotifyChar->notify(); }
  triggerFlashBanner(wasActive ? "STOPPED" : "CLEARED", wasActive ? TFT_ORANGE : TFT_YELLOW, 1200);
}

void enablePromoMode() {
  isBroadcasting = false;
  isPromoFlood = false;
  ssidCount = 0;
  beaconIndex = 0;
  promoMode = true;
  ensureWifiOn(false);

  // Real connectable Open SoftAP uses a leading space (" " = 0x20) so it ALWAYS sorts
  // #1 at the very top, ABOVE all 49 ". " (0x2E) flood rows! Empty "" = Open (no password).
  String cleanPromo = promoSsid;
  cleanPromo.trim();
  if (cleanPromo.startsWith(". ")) cleanPromo = cleanPromo.substring(2);
  String topPromo = " " + cleanPromo;
  if (topPromo.length() > 31) topPromo = topPromo.substring(0, 31);
  WiFi.softAP(topPromo.c_str(), "", WIFI_CHANNEL, 0);
  delay(80);
  esp_wifi_set_channel(WIFI_CHANNEL, WIFI_SECOND_CHAN_NONE);
  if (!localServerStarted) {
    setupLocalServer();
    localServerStarted = true;
  }

  if (promoFloodEnabled) {
    // Pack maximum invisible spaces at the END and minimum spaces at the START
    String pBase = cleanPromo;
    if (pBase.length() > 17) pBase = pBase.substring(0, 17);
    ssidCount = 49;
    beaconIndex = 0;
    int avail = 32 - 2 - (int)pBase.length();
    int leadMax = 0;
    while ((leadMax + 1) * max(1, avail - leadMax + 1) < ssidCount && leadMax < 7) leadMax++;
    int trailBuckets = max(1, avail - leadMax + 1);
    for (int i = 0; i < ssidCount; i++) {
      int extraSpaces = i / trailBuckets;
      int trail = i % trailBuckets;
      String line = ". ";
      for (int s = 0; s < extraSpaces; s++) line += ' ';
      line += pBase;
      for (int s = 0; s < trail; s++) line += ' ';
      ssids[i] = line.substring(0, 32);
    }
    isPromoFlood = true;
    isBroadcasting = true;
    broadcastStartMs = millis();
  }
  wakeScreen();
}

void disablePromoMode() {
  promoMode = false;
  isBroadcasting = false;
  isPromoFlood = false;
  ssidCount = 0;
  beaconIndex = 0;
  if (ecoStandby) {
    shutdownWifiIfEco();
  } else {
    ensureWifiOn(true);
  }
  triggerFlashBanner("STOPPED", TFT_ORANGE, 1000);
}

String applyHackerStyle(String text, bool replaceAll, int cycleOffset = 0) {
  initDefaultLeetRules();
  String out = "";
  int matchCount = 0;
  int letterHits[26] = {0};

  for (int i = 0; i < (int)text.length(); i++) {
    char c = text[i];
    char lower = tolower(c);
    if (lower >= 'a' && lower <= 'z') {
      int idx = lower - 'a';
      String choices = leetRules[idx];
      if (choices.length() > 0) {
        matchCount++;
        if (replaceAll || (matchCount % 2 == 1)) {
          int pick = (letterHits[idx] + cycleOffset) % choices.length();
          letterHits[idx]++;
          out += choices[pick];
          continue;
        }
      }
    }
    out += c;
  }
  return out;
}

String formatCardPrediction(int val, int suit) {
  if (currentStyle == STYLE_EMOJI) {
    return String(shortRanks[val]) + " " + suitEmojis[suit];
  }
  String spelled = String(rankNames[val]) + " of " + suitNames[suit];
  if (currentStyle == STYLE_HACKER_SOME) return applyHackerStyle(spelled, false);
  if (currentStyle == STYLE_HACKER_ALL)  return applyHackerStyle(spelled, true);
  return spelled;
}

void triggerFlood(String phrase) {
  phrase.trim();
  if (phrase.length() == 0) return;

  // Strip leading ". " if already present so we don't double-prefix
  if (phrase.startsWith(". ")) phrase = phrase.substring(2);

  // Keep phrase <= 17 chars so ". " + 0..6 spaces + phrase + 0..6 spaces <= 32 bytes
  if (phrase.length() > 17) {
    phrase = phrase.substring(0, 17);
  }

  ssidCount = MAX_SSIDS; // 50 unnumbered unique SSIDs starting with ". "
  beaconIndex = 0;
  int avail = 32 - 2 - (int)phrase.length();
  int leadMax = 0;
  while ((leadMax + 1) * max(1, avail - leadMax + 1) < ssidCount && leadMax < 7) leadMax++;
  int trailBuckets = max(1, avail - leadMax + 1);
  for (int i = 0; i < ssidCount; i++) {
    int extraSpaces = i / trailBuckets; // Minimum possible leading spaces
    int trail = i % trailBuckets;       // Maximum invisible trailing spaces at the end
    String line = ". ";
    for (int s = 0; s < extraSpaces; s++) line += ' ';
    line += phrase;
    for (int s = 0; s < trail; s++) line += ' ';
    ssids[i] = line.substring(0, 32);
  }
  selectedSuit = -1;
  selectedValue = 0;
  pendingCardLock = false;
  ensureWifiOn(true);
  esp_wifi_set_channel(WIFI_CHANNEL, WIFI_SECOND_CHAN_NONE);
  isBroadcasting = true;
  broadcastStartMs = millis();
  wakeScreen();
}

String scanRoomWifi() {
  bool wasOff = !wifiRadioOn;
  ensureWifiOn(false);
  WiFi.scanDelete();
  int n = WiFi.scanNetworks(false, false, false, 200);
  String result = "";
  String seen[12];
  int count = 0;
  for (int i = 0; i < n && count < 10; i++) {
    String name = WiFi.SSID(i);
    name.trim();
    if (name.length() == 0 || name == apSsid || name == promoSsid || name == "hidden_setup") continue;
    bool dup = false;
    for (int j = 0; j < count; j++) {
      if (seen[j] == name) { dup = true; break; }
    }
    if (dup) continue;
    seen[count] = name;
    if (count > 0) result += "\n";
    result += name;
    count++;
  }
  WiFi.scanDelete();
  if (wasOff && ecoStandby && !isBroadcasting && !promoMode) {
    shutdownWifiIfEco();
  } else {
    esp_wifi_set_channel(WIFI_CHANNEL, WIFI_SECOND_CHAN_NONE);
  }
  lastScannedWifi = result;
  return result;
}

void scanRoomWifiAndNotify() {
  String result = scanRoomWifi();
  if (pNotifyChar != nullptr) {
    String payload = (result.length() > 0) ? result : "NONE";
    pNotifyChar->setValue(payload.c_str());
    pNotifyChar->notify();
  }
}

void processBleCommand(String input) {
  input.trim();
  if (input.equalsIgnoreCase("STOP")) {
    stopBroadcast();
    return;
  }
  if (input.equalsIgnoreCase("SCAN")) {
    scanRoomWifiAndNotify();
    return;
  }
  if (input.equalsIgnoreCase("STATUS")) {
    if (pNotifyChar != nullptr) {
      int bat = M5.Power.getBatteryLevel();
      int chg = M5.Power.isCharging() ? 1 : 0;
      String mode = promoMode ? "PROMO" : (isBroadcasting ? "TX" : "STANDBY");
      String active = (isBroadcasting && ssidCount > 0) ? ssids[0] : "";
      active.trim();
      String msg = "STATUS:" + String(bat) + "|" + String(chg) + "|" + mode + "|" + String(ssidCount) + "|" + active;
      pNotifyChar->setValue(msg.c_str());
      pNotifyChar->notify();
    }
    return;
  }
  if (input.startsWith("AUTOSTEALTH:") || input.startsWith("autostealth:")) {
    long secs = input.substring(12).toInt();
    if (secs >= 0 && secs <= 600) {
      autoStealthMs = (unsigned long)secs * 1000UL;
      prefs.begin("hacker", false);
      prefs.putULong("stealthMs", autoStealthMs);
      prefs.end();
      wakeScreen();
    }
    return;
  }
  if (input.equalsIgnoreCase("PROMO:ON")) {
    enablePromoMode();
    return;
  }
  if (input.equalsIgnoreCase("PROMO:OFF")) {
    disablePromoMode();
    return;
  }
  if (input.equalsIgnoreCase("PROMO:VCF_CLEAR")) {
    promoCustomVcf = "";
    prefs.begin("hacker", false);
    prefs.remove("pVcf");
    prefs.end();
    return;
  }
  if (input.startsWith("PROMO:VCF:")) {
    promoCustomVcf = input.substring(10);
    prefs.begin("hacker", false);
    prefs.putString("pVcf", promoCustomVcf);
    prefs.end();
    return;
  }
  if (input.startsWith("PROMO:FLOOD:")) {
    promoFloodEnabled = (input.substring(12).toInt() != 0);
    prefs.begin("hacker", false); prefs.putBool("pFlood", promoFloodEnabled); prefs.end();
    if (promoMode) enablePromoMode();
    return;
  }
  if (input.startsWith("ECO:")) {
    ecoStandby = (input.substring(4).toInt() != 0);
    prefs.begin("hacker", false); prefs.putBool("eco", ecoStandby); prefs.end();
    if (ecoStandby) shutdownWifiIfEco();
    else ensureWifiOn(true);
    triggerFlashBanner(ecoStandby ? "WIFI: ECO" : "WIFI: ON", TFT_CYAN, 900);
    return;
  }
  if (input.startsWith("MODE:")) {
    int m = input.substring(5).toInt();
    if (m >= 0 && m <= 1) {
      sideMode = (uint8_t)m;
      prefs.begin("hacker", false); prefs.putUChar("sideMode", sideMode); prefs.end();
      triggerFlashBanner(sideMode == 0 ? "MODE: API" : "MODE: CRIB", TFT_CYAN, 900);
    }
    return;
  }
  if (input.startsWith("CRIB:")) {
    cribText = input.substring(5);
    cribScroll = 0;
    prefs.begin("hacker", false); prefs.putString("crib", cribText); prefs.end();
    if (sideModeActive && sideMode == 1) wakeScreen();
    return;
  }
  if (input.startsWith("API:SET:")) {
    // Format: API:SET:idx|total|name|value
    String spec = input.substring(8);
    int b1 = spec.indexOf('|');
    int b2 = (b1 >= 0) ? spec.indexOf('|', b1 + 1) : -1;
    int b3 = (b2 >= 0) ? spec.indexOf('|', b2 + 1) : -1;
    if (b1 >= 0 && b2 >= 0 && b3 >= 0) {
      int idx = spec.substring(0, b1).toInt();
      int tot = constrain(spec.substring(b1 + 1, b2).toInt(), 0, MAX_MONITOR_APIS);
      String nm = spec.substring(b2 + 1, b3);
      String vl = spec.substring(b3 + 1);
      apiCount = tot;
      if (idx >= 0 && idx < MAX_MONITOR_APIS) {
        apiNames[idx] = nm;
        apiValues[idx] = vl;
      }
      if (sideModeActive && sideMode == 0) wakeScreen();
    }
    return;
  }
  if (input.startsWith("PROMO:SSID:")) {
    String v = input.substring(11); v.trim();
    if (v.length() > 0) {
      promoSsid = v.substring(0, 31);
      prefs.begin("hacker", false); prefs.putString("pSsid", promoSsid); prefs.end();
      if (promoMode) enablePromoMode(); else drawScreen();
    }
    return;
  }
  if (input.startsWith("PROMO:NAME:")) {
    String v = input.substring(11); v.trim();
    if (v.length() > 0) { promoName = v; prefs.begin("hacker", false); prefs.putString("pName", promoName); prefs.end(); }
    return;
  }
  if (input.startsWith("PROMO:BIO:")) {
    promoBio = input.substring(10); promoBio.trim();
    prefs.begin("hacker", false); prefs.putString("pBio", promoBio); prefs.end();
    return;
  }
  if (input.startsWith("PROMO:SOC:")) {
    promoSocial = input.substring(10); promoSocial.trim();
    prefs.begin("hacker", false); prefs.putString("pSocial", promoSocial); prefs.end();
    return;
  }
  if (input.startsWith("PROMO:WEB:")) {
    promoWeb = input.substring(10); promoWeb.trim();
    prefs.begin("hacker", false); prefs.putString("pWeb", promoWeb); prefs.end();
    return;
  }
  if (input.startsWith("PROMO:PHN:")) {
    promoPhone = input.substring(10); promoPhone.trim();
    prefs.begin("hacker", false); prefs.putString("pPhone", promoPhone); prefs.end();
    return;
  }
  if (input.startsWith("PROMO:EML:")) {
    promoEmail = input.substring(10); promoEmail.trim();
    prefs.begin("hacker", false); prefs.putString("pEmail", promoEmail); prefs.end();
    return;
  }
  if (input.startsWith("PROMO:LBL:")) {
    String spec = input.substring(10);
    String parts[4]; int p = 0, idx = 0;
    while (idx < 4) {
      int bar = spec.indexOf('|', p);
      if (bar == -1) { parts[idx++] = spec.substring(p); break; }
      parts[idx++] = spec.substring(p, bar);
      p = bar + 1;
    }
    if (idx > 0 && parts[0].length() > 0) promoSocialLbl = parts[0];
    if (idx > 1 && parts[1].length() > 0) promoWebLbl    = parts[1];
    if (idx > 2 && parts[2].length() > 0) promoPhoneLbl  = parts[2];
    if (idx > 3 && parts[3].length() > 0) promoEmailLbl  = parts[3];
    prefs.begin("hacker", false);
    prefs.putString("pSocialL", promoSocialLbl);
    prefs.putString("pWebL", promoWebLbl);
    prefs.putString("pPhoneL", promoPhoneLbl);
    prefs.putString("pEmailL", promoEmailLbl);
    prefs.end();
    return;
  }
  if (input.startsWith("PROMO:CFG:")) {
    String spec = input.substring(10);
    String parts[11];
    int p = 0, idx = 0;
    while (idx < 11) {
      int bar = spec.indexOf('|', p);
      if (bar == -1) { parts[idx++] = spec.substring(p); break; }
      parts[idx++] = spec.substring(p, bar);
      p = bar + 1;
    }
    if (parts[0].length() > 0) promoSsid = parts[0].substring(0, 31);
    if (parts[1].length() > 0) promoName = parts[1];
    promoBio    = parts[2];
    promoSocial = parts[3];
    promoWeb    = parts[4];
    promoPhone  = parts[5];
    promoEmail  = parts[6];
    if (idx > 7 && parts[7].length() > 0)   promoSocialLbl = parts[7];
    if (idx > 8 && parts[8].length() > 0)   promoWebLbl    = parts[8];
    if (idx > 9 && parts[9].length() > 0)   promoPhoneLbl  = parts[9];
    if (idx > 10 && parts[10].length() > 0) promoEmailLbl  = parts[10];
    prefs.begin("hacker", false);
    prefs.putString("pSsid", promoSsid);
    prefs.putString("pName", promoName);
    prefs.putString("pBio", promoBio);
    prefs.putString("pSocial", promoSocial);
    prefs.putString("pWeb", promoWeb);
    prefs.putString("pPhone", promoPhone);
    prefs.putString("pEmail", promoEmail);
    prefs.putString("pSocialL", promoSocialLbl);
    prefs.putString("pWebL", promoWebLbl);
    prefs.putString("pPhoneL", promoPhoneLbl);
    prefs.putString("pEmailL", promoEmailLbl);
    prefs.end();
    if (promoMode) enablePromoMode();
    else drawScreen();
    return;
  }
  if (input.startsWith("TIMER:") || input.startsWith("timer:")) {
    long secs = input.substring(6).toInt();
    if (secs >= 0 && secs <= 600) {
      autoStopMs = (unsigned long)secs * 1000UL;
      prefs.begin("hacker", false);
      prefs.putULong("autoStop", autoStopMs);
      prefs.end();
    }
    return;
  }
  if (input.equalsIgnoreCase("STEALTH:DIM")) {
    stealthLevel = 1; screenOn = true; lastScreenWakeMs = millis(); M5.Display.setBrightness(22); drawScreen(); return;
  }
  if (input.equalsIgnoreCase("STEALTH:OFF")) {
    stealthLevel = 2; screenOn = false; M5.Display.setBrightness(0); return;
  }
  if (input.equalsIgnoreCase("STEALTH:ON")) {
    stealthLevel = 0; screenOn = true; lastScreenWakeMs = millis(); M5.Display.setBrightness(screenBrightness); drawScreen(); return;
  }
  if (input.startsWith("BRIGHT:") || input.startsWith("bright:")) {
    int b = constrain(input.substring(7).toInt(), 10, 255);
    screenBrightness = (uint8_t)b;
    prefs.begin("hacker", false);
    prefs.putUChar("bright", screenBrightness);
    prefs.end();
    if (screenOn) M5.Display.setBrightness(screenBrightness);
    return;
  }
  if (input.startsWith("ROT:") || input.startsWith("rot:")) {
    int r = input.substring(4).toInt();
    if (r >= 0 && r <= 3) {
      screenRotation = (uint8_t)r;
      prefs.begin("hacker", false);
      prefs.putUChar("rot", screenRotation);
      prefs.end();
      M5.Display.setRotation(screenRotation);
      drawScreen();
    }
    return;
  }
  if (input.startsWith("LOCK:") || input.startsWith("lock:")) {
    int secs = input.substring(5).toInt();
    if (secs >= 1 && secs <= 30) {
      cardLockDelayMs = (unsigned long)secs * 1000UL;
      drawScreen();
    }
    return;
  }
  if (input.startsWith("STYLE:") || input.startsWith("style:")) {
    String mode = input.substring(6);
    mode.trim();
    mode.toUpperCase();
    if (mode == "EMOJI") currentStyle = STYLE_EMOJI;
    else if (mode == "HACKER_SOME") currentStyle = STYLE_HACKER_SOME;
    else if (mode == "HACKER_ALL") currentStyle = STYLE_HACKER_ALL;
    else currentStyle = STYLE_TEXT;
    drawScreen();
    return;
  }
  if (input.startsWith("APNAME:") || input.startsWith("apname:")) {
    String nextSsid = input.substring(7);
    nextSsid.trim();
    if (nextSsid.length() >= 1 && nextSsid.length() <= 31) {
      apSsid = nextSsid;
      prefs.begin("hacker", false);
      prefs.putString("apSsid", apSsid);
      prefs.end();
      WiFi.softAP(apSsid.c_str(), apPass.c_str(), WIFI_CHANNEL, 0);
      drawScreen();
    }
    return;
  }
  if (input.startsWith("LEET:") || input.startsWith("leet:")) {
    initDefaultLeetRules();
    for (int i = 0; i < 26; i++) leetRules[i] = "";
    String spec = input.substring(5);
    int pos = 0;
    while (pos < (int)spec.length()) {
      int sep = spec.indexOf(';', pos);
      if (sep == -1) sep = spec.length();
      String pair = spec.substring(pos, sep);
      int eq = pair.indexOf('=');
      if (eq == 1) {
        char ch = tolower(pair[0]);
        if (ch >= 'a' && ch <= 'z') {
          leetRules[ch - 'a'] = pair.substring(eq + 1);
        }
      }
      pos = sep + 1;
    }
    return;
  }
  if (input.startsWith("FLOOD:") || input.startsWith("flood:")) {
    triggerFlood(input.substring(6));
    return;
  }

  ssidCount = 0;
  beaconIndex = 0;
  int start = 0;
  while (ssidCount < MAX_SSIDS && start < (int)input.length()) {
    int nl = input.indexOf('\n', start);
    if (nl == -1) nl = input.length();
    String line = input.substring(start, nl);
    line.trim();
    if (line.length() > 0) {
      ssids[ssidCount++] = line.substring(0, 32);
    }
    start = nl + 1;
  }

  if (ssidCount > 0) {
    selectedSuit = -1;
    selectedValue = 0;
    pendingCardLock = false;
    ensureWifiOn(true);
    esp_wifi_set_channel(WIFI_CHANNEL, WIFI_SECOND_CHAN_NONE);
    isBroadcasting = true;
    broadcastStartMs = millis();
    wakeScreen();
  }
}

class ServerCallbacks : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer* pServer, NimBLEConnInfo& connInfo) override {
    // 30-60ms interval, 4.0s supervision timeout so Wi-Fi bursts never drop BLE
    pServer->updateConnParams(connInfo.getConnHandle(), 24, 48, 0, 400);
  }
  void onDisconnect(NimBLEServer* pServer, NimBLEConnInfo& connInfo, int reason) override {
    NimBLEDevice::startAdvertising();
  }
};

class WriteCallback : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* pChar, NimBLEConnInfo& connInfo) override {
    std::string val = pChar->getValue();
    portENTER_CRITICAL(&bleMux);
    int nextTail = (bleQTail + 1) % BLE_Q_SIZE;
    if (nextTail != bleQHead) {
      bleQueue[bleQTail] = String(val.c_str());
      bleQTail = nextTail;
    }
    portEXIT_CRITICAL(&bleMux);
  }
};

void handlePhysicalButtons() {
  M5.update();

  // --- POCKET PROMO TOGGLE: Hold Button A + Button C together for 0.8s ---
  if (M5.BtnA.isPressed() && M5.BtnC.isPressed()) {
    if (promoComboStartMs == 0) promoComboStartMs = millis();
    if (!promoComboHandled && (millis() - promoComboStartMs >= 800)) {
      promoComboHandled = true;
      if (promoMode) disablePromoMode();
      else enablePromoMode();
    }
    return;
  } else {
    promoComboStartMs = 0;
    if (promoComboHandled && !M5.BtnA.isPressed() && !M5.BtnC.isPressed()) {
      promoComboHandled = false;
    }
  }

  // --- ON-THE-FLY SIDE MODE SWITCH: Hold Button A + Button B together for 0.6s ---
  if (M5.BtnA.isPressed() && M5.BtnB.isPressed()) {
    if (modeComboStartMs == 0) modeComboStartMs = millis();
    if (!modeComboHandled && (millis() - modeComboStartMs >= 600)) {
      modeComboHandled = true;
      sideMode = (sideMode + 1) % 2; // Toggle API <-> Crib
      prefs.begin("hacker", false); prefs.putUChar("sideMode", sideMode); prefs.end();
      if (sideModeActive && sideMode == 0 && pNotifyChar != nullptr) {
        pNotifyChar->setValue("API:ON"); pNotifyChar->notify();
      }
      triggerFlashBanner(sideMode == 0 ? "MODE: API" : "MODE: CRIB", TFT_CYAN, 900);
    }
    return;
  } else {
    modeComboStartMs = 0;
    if (modeComboHandled && !M5.BtnA.isPressed() && !M5.BtnB.isPressed()) {
      modeComboHandled = false;
    }
  }

  // --- LOCAL WI-FI ON/OFF TOGGLE: Hold Button B + Button C together for 0.6s ---
  if (M5.BtnB.isPressed() && M5.BtnC.isPressed()) {
    if (wifiComboStartMs == 0) wifiComboStartMs = millis();
    if (!wifiComboHandled && (millis() - wifiComboStartMs >= 600)) {
      wifiComboHandled = true;
      ecoStandby = !ecoStandby;
      prefs.begin("hacker", false); prefs.putBool("eco", ecoStandby); prefs.end();
      if (ecoStandby) shutdownWifiIfEco();
      else ensureWifiOn(true);
      triggerFlashBanner(ecoStandby ? "WIFI: ECO" : "WIFI: ON", TFT_CYAN, 900);
    }
    return;
  } else {
    wifiComboStartMs = 0;
    if (wifiComboHandled && !M5.BtnB.isPressed() && !M5.BtnC.isPressed()) {
      wifiComboHandled = false;
    }
  }

  // Wake screen on any physical button activity
  if (M5.BtnA.wasPressed() || M5.BtnB.wasPressed() || M5.BtnC.wasPressed()) {
    if (!screenOn) {
      wakeScreen();
      return;
    }
    lastScreenWakeMs = millis();
  }

  // --- DOUBLE CLICKS (Utility Actions) ---
  if (M5.BtnA.wasDoubleClicked()) {
    // UNIVERSAL STOP: stops broadcast, exits Promo Mode, clears input, exits Side Mode
    stopBroadcast();
    return;
  }
  if (M5.BtnB.wasDoubleClicked()) {
    // Toggle Active Side Mode (API / Crib)
    sideModeActive = !sideModeActive;
    if (sideModeActive && sideMode == 1) cribScroll = 0;
    if (pNotifyChar != nullptr) {
      pNotifyChar->setValue((sideModeActive && sideMode == 0) ? "API:ON" : "API:OFF");
      pNotifyChar->notify();
    }
    wakeScreen();
    return;
  }
  if (M5.BtnC.wasDoubleClicked()) {
    stealthLevel = (stealthLevel + 1) % 3; // Normal -> Dim(22) -> Off(0)
    if (stealthLevel == 0) {
      screenOn = true;
      lastScreenWakeMs = millis();
      M5.Display.setBrightness(screenBrightness);
      drawScreen();
    } else if (stealthLevel == 1) {
      screenOn = true;
      lastScreenWakeMs = millis();
      M5.Display.setBrightness(22);
      drawScreen();
    } else {
      screenOn = false;
      M5.Display.setBrightness(0);
    }
    return;
  }

  // --- ACTIVE SIDE MODE BUTTONS ---
  if (sideModeActive) {
    if (sideMode == 0) {
      // API Monitor
      if (M5.BtnA.wasSingleClicked() && apiCount > 0) {
        apiIndex = (apiIndex - 1 + apiCount) % apiCount;
        wakeScreen();
      }
      if (M5.BtnC.wasSingleClicked() && apiCount > 0) {
        apiIndex = (apiIndex + 1) % apiCount;
        wakeScreen();
      }
      if (M5.BtnB.wasSingleClicked() && apiCount > 0) {
        String val = apiValues[apiIndex];
        val.trim();
        if (val.length() > 0 && val != "Loading...") {
          sideModeActive = false;
          if (pNotifyChar != nullptr) { pNotifyChar->setValue("API:OFF"); pNotifyChar->notify(); }
          triggerFlood(val);
        }
      }
    } else {
      // Crib Viewer: BtnA = Up, BtnC = Down, BtnB = Exit
      if (M5.BtnA.wasSingleClicked() && cribScroll > 0) { cribScroll--; wakeScreen(); }
      if (M5.BtnC.wasSingleClicked()) { cribScroll++; wakeScreen(); }
      if (M5.BtnB.wasSingleClicked()) { sideModeActive = false; wakeScreen(); }
    }
    return;
  }

  bool changed = false;

  // --- SHORT CLICKS (Add / Next) ---
  if (M5.BtnA.wasSingleClicked()) {
    selectedSuit = (selectedSuit + 1) % 4;
    changed = true;
  }
  if (M5.BtnB.wasSingleClicked()) {
    selectedValue = (selectedValue == 0) ? 5 : ((selectedValue - 1 + 5) % 13) + 1;
    changed = true;
  }
  if (M5.BtnC.wasSingleClicked()) {
    selectedValue = (selectedValue == 0) ? 1 : (selectedValue % 13) + 1;
    changed = true;
  }

  // --- LONG PRESSES (Subtract / Previous) ---
  if (M5.BtnA.wasHold()) {
    selectedSuit = (selectedSuit <= 0) ? 3 : (selectedSuit - 1);
    changed = true;
  }
  if (M5.BtnB.wasHold()) {
    if (selectedValue == 0) {
      selectedValue = 8; // 13 - 5
    } else {
      selectedValue = ((selectedValue - 1 - 5 + 13) % 13) + 1;
    }
    changed = true;
  }
  if (M5.BtnC.wasHold()) {
    if (selectedValue == 0) {
      selectedValue = 13; // Wrap down to King
    } else {
      selectedValue = ((selectedValue - 2 + 13) % 13) + 1;
    }
    changed = true;
  }

  if (changed) {
    lastButtonPressTime = millis();
    pendingCardLock = (selectedSuit >= 0 && selectedValue > 0);
    drawScreen();
  }

  // Auto-lock & broadcast after cardLockDelayMs (default 5s) of inactivity
  if (pendingCardLock && (millis() - lastButtonPressTime >= cardLockDelayMs)) {
    pendingCardLock = false;
    String formatted = formatCardPrediction(selectedValue, selectedSuit);
    if (POCKET_FLOOD_MODE) {
      triggerFlood(formatted);
    } else {
      ssids[0] = String(". ") + formatted;
      ssidCount = 1;
      beaconIndex = 0;
      isBroadcasting = true;
      broadcastStartMs = millis();
      drawScreen();
    }
  }
}

String escHtml(String s) {
  s.replace("&", "&amp;");
  s.replace("<", "&lt;");
  s.replace(">", "&gt;");
  return s;
}

String buildPromoRow(const String& lbl, const String& val) {
  if (val.length() == 0) return "";
  String safeVal = escHtml(val);
  String r = "<div class='row' onclick='cp(this)' data-val='" + safeVal + "'>";
  r += "<span class='lbl'>" + escHtml(lbl) + "</span><span class='val'>" + safeVal + "</span></div>";
  return r;
}

String buildPromoHtml() {
  String h = "<!DOCTYPE html><html><head><meta charset='UTF-8'><meta name='viewport' content='width=device-width,initial-scale=1'>";
  h += "<meta name='format-detection' content='telephone=no, email=no, address=no'>";
  h += "<title>" + escHtml(promoName) + "</title><style>";
  h += "body{margin:0;background:#0a0a0c;color:#fff;font-family:-apple-system,BlinkMacSystemFont,sans-serif;display:flex;align-items:center;justify-content:center;min-height:100vh;padding:20px;box-sizing:border-box;}";
  h += "a{color:#fff;text-decoration:none;}";
  h += ".card{width:100%;max-width:380px;background:#141416;border:1px solid rgba(255,255,255,0.12);border-radius:24px;padding:30px 22px;text-align:center;box-shadow:0 20px 50px rgba(0,0,0,0.6);}";
  h += "h1{margin:0 0 6px;font-size:26px;font-weight:700;letter-spacing:-0.5px;color:#fff;}";
  h += ".bio{color:#a1a1aa;font-size:14px;margin:0 0 22px;line-height:1.4;}";
  h += ".row{background:#1e1e22;border:1px solid rgba(255,255,255,0.07);border-radius:14px;padding:13px 14px;margin-bottom:10px;font-size:15px;font-weight:600;color:#fff;word-break:break-word;cursor:pointer;}";
  h += ".lbl{font-size:11px;color:#8e8e93;text-transform:uppercase;letter-spacing:0.6px;display:block;margin-bottom:3px;font-weight:700;}";
  h += ".note{margin:14px 0 0;font-size:12px;color:#71717a;line-height:1.4;}";
  h += "</style></head><body><div class='card'>";
  h += "<h1>" + escHtml(promoName) + "</h1>";
  if (promoBio.length() > 0) h += "<p class='bio'>" + escHtml(promoBio) + "</p>";
  h += buildPromoRow(promoSocialLbl, promoSocial);
  h += buildPromoRow(promoWebLbl, promoWeb);
  h += buildPromoRow(promoEmailLbl, promoEmail);
  h += buildPromoRow(promoPhoneLbl, promoPhone);
  h += "<p class='note'>Tap any item above to copy &amp; save it for later.</p>";
  h += "</div><script>";
  h += "function cp(el){var v=el.getAttribute('data-val'),s=el.querySelector('.val'),o=s.textContent;";
  h += "if(navigator.clipboard&&navigator.clipboard.writeText){navigator.clipboard.writeText(v).catch(function(){});}";
  h += "else{var t=document.createElement('textarea');t.value=v;document.body.appendChild(t);t.select();try{document.execCommand('copy');}catch(e){}document.body.removeChild(t);}";
  h += "s.textContent='Copied!';setTimeout(function(){s.textContent=o;},1000);}";
  h += "</script></body></html>";
  return h;
}

void setupLocalServer() {
  dnsServer.start(53, "*", WiFi.softAPIP());

  auto serveController = []() {
    webServer.sendHeader("Content-Encoding", "gzip");
    webServer.sendHeader("Cache-Control", "no-store");
    webServer.send_P(200, "text/html", (const char*)WEB_APP_GZ, WEB_APP_GZ_LEN);
  };

  webServer.on("/", HTTP_GET, [serveController]() {
    if (promoMode) {
      webServer.sendHeader("Cache-Control", "no-store");
      webServer.send(200, "text/html", buildPromoHtml());
    } else {
      serveController();
    }
  });

  webServer.on("/admin", HTTP_GET, serveController);

  webServer.on("/contact.vcf", HTTP_GET, []() {
    String vcf = promoCustomVcf;
    if (vcf.length() == 0) {
      vcf = "BEGIN:VCARD\r\nVERSION:3.0\r\nFN:" + promoName + "\r\n";
      if (promoBio.length() > 0) vcf += "TITLE:" + promoBio + "\r\n";
      if (promoPhone.length() > 0) vcf += "TEL;TYPE=CELL:" + promoPhone + "\r\n";
      if (promoEmail.length() > 0) vcf += "EMAIL:" + promoEmail + "\r\n";
      if (promoWeb.length() > 0) vcf += "URL:https://" + promoWeb + "\r\n";
      if (promoSocial.length() > 0) vcf += "NOTE:" + promoSocialLbl + ": " + promoSocial + "\r\n";
      vcf += "END:VCARD\r\n";
    }
    webServer.sendHeader("Content-Disposition", "attachment; filename=\"contact.vcf\"");
    webServer.send(200, "text/vcard; charset=utf-8", vcf);
  });

  webServer.on("/aurakit.js", HTTP_GET, []() {
    webServer.send(200, "application/javascript", "// offline local mode");
  });
  webServer.on("/web-controller/aurakit.js", HTTP_GET, []() {
    webServer.send(200, "application/javascript", "// offline local mode");
  });
  webServer.on("/manifest.json", HTTP_GET, []() {
    webServer.sendHeader("Cache-Control", "no-store");
    webServer.send(200, "application/manifest+json",
      "{\"name\":\"Settings\",\"short_name\":\"Settings\",\"start_url\":\"/\",\"display\":\"standalone\",\"background_color\":\"#000000\",\"theme_color\":\"#000000\",\"icons\":[{\"src\":\"/icon-v2.png\",\"sizes\":\"180x180\",\"type\":\"image/png\"}]}");
  });
  auto serveIcon = []() {
    webServer.sendHeader("Cache-Control", "no-store");
    webServer.send_P(200, "image/png", (const char*)APPLE_ICON_PNG, APPLE_ICON_PNG_LEN);
  };
  webServer.on("/icon-v2.png", HTTP_GET, serveIcon);
  webServer.on("/apple-touch-icon.png", HTTP_GET, serveIcon);
  webServer.on("/apple-touch-icon-precomposed.png", HTTP_GET, serveIcon);

  webServer.on("/api/status", HTTP_GET, []() {
    webServer.sendHeader("Access-Control-Allow-Origin", "*");
    int bat = M5.Power.getBatteryLevel();
    bool chg = M5.Power.isCharging();
    String mode = promoMode ? "PROMO" : (isBroadcasting ? "TX" : "STANDBY");
    String active = (isBroadcasting && ssidCount > 0) ? ssids[0] : "";
    active.trim();
    active.replace("\"", "'");
    String json = "{\"ok\":true,\"host\":\"magic.hacker\",\"apSsid\":\"" + apSsid + "\",\"bat\":" + String(bat) +
      ",\"chg\":" + String(chg ? "true" : "false") +
      ",\"mode\":\"" + mode + "\",\"promo\":" + String(promoMode ? "true" : "false") +
      ",\"tx\":" + String(isBroadcasting ? "true" : "false") +
      ",\"ssids\":" + String(ssidCount) + ",\"active\":\"" + active + "\"" +
      ",\"stealthSecs\":" + String(autoStealthMs / 1000UL) + "}";
    webServer.send(200, "application/json", json);
  });

  webServer.on("/api/scan", HTTP_GET, []() {
    webServer.sendHeader("Access-Control-Allow-Origin", "*");
    String list = scanRoomWifi();
    webServer.send(200, "text/plain", list);
  });

  auto handleCmd = []() {
    webServer.sendHeader("Access-Control-Allow-Origin", "*");
    String cmd = "";
    if (webServer.hasArg("cmd")) cmd = webServer.arg("cmd");
    else if (webServer.hasArg("plain")) cmd = webServer.arg("plain");
    cmd.trim();
    if (cmd.length() > 0) {
      processBleCommand(cmd);
      webServer.send(200, "application/json", "{\"ok\":true}");
    } else {
      webServer.send(400, "application/json", "{\"ok\":false,\"error\":\"empty\"}");
    }
  };
  webServer.on("/api/cmd", HTTP_OPTIONS, []() {
    webServer.sendHeader("Access-Control-Allow-Origin", "*");
    webServer.sendHeader("Access-Control-Allow-Methods", "GET,POST,OPTIONS");
    webServer.sendHeader("Access-Control-Allow-Headers", "*");
    webServer.send(204, "text/plain", "");
  });
  webServer.on("/api/cmd", HTTP_POST, handleCmd);
  webServer.on("/api/cmd", HTTP_GET, handleCmd);

  auto handleAppleCaptive = []() {
    if (promoMode) {
      webServer.sendHeader("Cache-Control", "no-store");
      webServer.send(200, "text/html", buildPromoHtml());
    } else {
      webServer.send(200, "text/html", "<HTML><HEAD><TITLE>Success</TITLE></HEAD><BODY>Success</BODY></HTML>");
    }
  };
  webServer.on("/hotspot-detect.html", HTTP_GET, handleAppleCaptive);
  webServer.on("/library/test/success.html", HTTP_GET, handleAppleCaptive);

  auto handleAndroidCaptive = []() {
    if (promoMode) {
      webServer.sendHeader("Cache-Control", "no-store");
      webServer.send(200, "text/html", buildPromoHtml());
    } else {
      webServer.send(204, "text/plain", "");
    }
  };
  webServer.on("/generate_204", HTTP_GET, handleAndroidCaptive);
  webServer.on("/gen_204", HTTP_GET, handleAndroidCaptive);

  webServer.on("/connecttest.txt", HTTP_GET, []() {
    if (promoMode) {
      webServer.sendHeader("Cache-Control", "no-store");
      webServer.send(200, "text/html", buildPromoHtml());
    } else {
      webServer.send(200, "text/plain", "Microsoft Connect Test");
    }
  });

  webServer.onNotFound([]() {
    if (promoMode) {
      webServer.sendHeader("Cache-Control", "no-store");
      webServer.send(200, "text/html", buildPromoHtml());
    } else {
      webServer.sendHeader("Location", String("http://") + LOCAL_HOST + "/", true);
      webServer.send(302, "text/plain", "");
    }
  });

  webServer.begin();
}

void setup() {
  // Drop CPU to 80MHz (lowest Wi-Fi/BLE-supported clock) to cut battery draw nearly in half!
  setCpuFrequencyMhz(80);

  auto cfg = M5.config();
  cfg.internal_spk = false; // Keep speaker amp OFF -> 0% buzzing + saves battery!
  M5.begin(cfg);
  M5.Speaker.end();
  pinMode(25, OUTPUT);
  digitalWrite(25, LOW);    // Ground DAC pin 25 so speaker is 100% dead silent
  M5.Display.setRotation(1);
  M5.Display.setBrightness(128);

  // Set 0.6s hold threshold for subtracting values
  M5.BtnA.setHoldThresh(600);
  M5.BtnB.setHoldThresh(600);
  M5.BtnC.setHoldThresh(600);

  initDefaultLeetRules();
  prefs.begin("hacker", true);
  apSsid = prefs.getString("apSsid", DEFAULT_AP_SSID);
  apPass = prefs.getString("apPass", DEFAULT_AP_PASS);
  screenBrightness = prefs.getUChar("bright", 128);
  screenRotation = prefs.getUChar("rot", 1);
  autoStealthMs = prefs.getULong("stealthMs", 30000);
  autoStopMs = prefs.getULong("autoStop", 90000);
  ecoStandby = prefs.getBool("eco", true);
  sideMode = prefs.getUChar("sideMode", 0) % 2;
  cribText = prefs.getString("crib", cribText);
  promoSsid   = prefs.getString("pSsid", promoSsid);
  promoFloodEnabled = prefs.getBool("pFlood", false);
  promoName   = prefs.getString("pName", promoName);
  promoBio    = prefs.getString("pBio", promoBio);
  promoSocial = prefs.getString("pSocial", promoSocial);
  promoWeb    = prefs.getString("pWeb", promoWeb);
  promoPhone     = prefs.getString("pPhone", promoPhone);
  promoEmail     = prefs.getString("pEmail", promoEmail);
  promoSocialLbl = prefs.getString("pSocialL", promoSocialLbl);
  promoWebLbl    = prefs.getString("pWebL", promoWebLbl);
  promoPhoneLbl  = prefs.getString("pPhoneL", promoPhoneLbl);
  promoEmailLbl  = prefs.getString("pEmailL", promoEmailLbl);
  promoCustomVcf = prefs.getString("pVcf", "");
  prefs.end();
  M5.Display.setRotation(screenRotation);
  M5.Display.setBrightness(screenBrightness);

  // BLE-Only Eco Standby: keep Wi-Fi OFF at boot until broadcast, Promo Mode, or Hold B+C!
  if (ecoStandby) {
    WiFi.mode(WIFI_OFF);
    wifiRadioOn = false;
  } else {
    ensureWifiOn(true);
  }

  // Start BLE Server disguised as a common tracker (+3dBm saves battery while reaching 20+ ft)
  NimBLEDevice::init("Tile_8F2A");
  NimBLEDevice::setPower(ESP_PWR_LVL_P3);
  NimBLEDevice::setMTU(512);
  NimBLEServer* pServer = NimBLEDevice::createServer();
  pServer->setCallbacks(new ServerCallbacks());

  NimBLEService* pService = pServer->createService(SERVICE_UUID);
  NimBLECharacteristic* pChar = pService->createCharacteristic(
    CHARACTERISTIC_UUID,
    NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR
  );
  pChar->setCallbacks(new WriteCallback());

  pNotifyChar = pService->createCharacteristic(
    NOTIFY_UUID,
    NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY
  );
  pService->start();

  NimBLEAdvertising* pAdv = NimBLEDevice::getAdvertising();
  pAdv->setName("Tile_8F2A");
  pAdv->enableScanResponse(true);
  pAdv->addServiceUUID(SERVICE_UUID);
  pAdv->setMinInterval(32);  // 20ms fast discovery
  pAdv->setMaxInterval(64);  // 40ms
  pAdv->start();

  lastScreenWakeMs = millis();
  drawScreen();
}

void loop() {
  if (wifiRadioOn && localServerStarted) {
    dnsServer.processNextRequest();
    webServer.handleClient();
  }

  // Safely process ALL queued BLE commands in order on Core 1
  while (bleQHead != bleQTail) {
    String cmd;
    portENTER_CRITICAL(&bleMux);
    cmd = bleQueue[bleQHead];
    bleQHead = (bleQHead + 1) % BLE_Q_SIZE;
    portEXIT_CRITICAL(&bleMux);
    processBleCommand(cmd);
  }

  handlePhysicalButtons();

  // Dismiss temporary flash banner ("CLEARED") once its timer expires
  if (flashBannerMsg.length() > 0 && millis() >= flashBannerUntilMs) {
    flashBannerMsg = "";
    drawScreen();
  }

  if (screenOn && !pendingCardLock && (millis() - lastBatDrawMs > 30000)) {
    drawScreen();
  }

  // Pocket Auto-Stealth: blank screen after configurable timeout (default 30s; wakes on input or button)
  if (autoStealthMs > 0 && screenOn && !pendingCardLock && (millis() - lastScreenWakeMs >= autoStealthMs)) {
    screenOn = false;
    M5.Display.setBrightness(0);
  }

  // Auto-stop broadcast timer (does not auto-stop Promo Mode)
  if (isBroadcasting && !promoMode && autoStopMs > 0 && (millis() - broadcastStartMs >= autoStopMs)) {
    stopBroadcast();
  }

  // Non-blocking beacon pacer (10ms interval = 100 beacons/sec, refreshes 50 SSIDs every 0.5s
  // while leaving plenty of airtime for iPhones to join the SoftAP reliably!)
  if (isBroadcasting && ssidCount > 0) {
    unsigned long now = millis();
    if (now - lastBeaconMs >= 10) {
      lastBeaconMs = now;
      sendBeacon(ssids[beaconIndex], beaconIndex, isPromoFlood);
      beaconIndex = (beaconIndex + 1) % ssidCount;
    }
  }
  delay(1);
}
