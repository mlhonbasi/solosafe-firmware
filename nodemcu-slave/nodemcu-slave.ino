#include <ESP8266WiFi.h>
#include <ESP8266HTTPClient.h>
#include <WiFiClient.h>
#include <ArduinoJson.h>
#include <SoftwareSerial.h>
#include <EEPROM.h>
#include "secrets.h"

// ============ KONFİG ============
const char* WIFI_SSID     = SECRET_WIFI_SSID;
const char* WIFI_PASSWORD = SECRET_WIFI_PASSWORD;

const char* API_HOST      = SECRET_API_HOST;
const uint16_t API_PORT   = SECRET_API_PORT;

const char* DEVICE_ID     = SECRET_DEVICE_ID;

const unsigned long HEARTBEAT_INTERVAL_MS = 30000UL;  // 30 sn
// ================================

// ============ EEPROM LAYOUT ============
// [0]      Magic byte (0x42 = "provisioned")
// [1]      Format version
// [2-3]    Token length (uint16, little-endian)
// [4-507]  Token bytes (UTF-8, max 504 char)
const uint16_t EEPROM_SIZE    = 512;
const uint8_t  EEPROM_MAGIC   = 0x42;
const uint8_t  EEPROM_VERSION = 0x01;
const uint16_t TOKEN_MAX_LEN  = 504;
// =========================================

// ============ OFFLINE ALARM KUYRUĞU ============
struct QueuedAlarm {
  float intensity;
  unsigned long timestamp;
  bool used;
};

const uint8_t QUEUE_CAPACITY = 10;
QueuedAlarm alarmQueue[QUEUE_CAPACITY];
uint8_t queueHead = 0;
uint8_t queueCount = 0;

const unsigned long QUEUE_FLUSH_INTERVAL_MS = 10000UL;
unsigned long lastQueueFlushMs = 0;
// ================================================

SoftwareSerial arduinoHat(12, 13); // RX=D6(GPIO12), TX=D7(GPIO13)

String jwtToken = "";
String deviceGuid = "";
bool wifiOk = false;
bool provisioned = false;
unsigned long lastHeartbeatMs = 0;

// Forward declarations
void enqueueAlarm(float intensity);

// ------------------------------------------------
// EEPROM Token Saklama
// ------------------------------------------------
bool eepromReadToken(String& out) {
  if (EEPROM.read(0) != EEPROM_MAGIC) return false;
  if (EEPROM.read(1) != EEPROM_VERSION) {
    Serial.println("[EEPROM] Bilinmeyen format versiyonu");
    return false;
  }

  uint16_t len = EEPROM.read(2) | (EEPROM.read(3) << 8);
  if (len == 0 || len > TOKEN_MAX_LEN) {
    Serial.printf("[EEPROM] Gecersiz token uzunlugu: %u\n", len);
    return false;
  }

  out.reserve(len);
  out = "";
  for (uint16_t i = 0; i < len; i++) {
    char c = (char)EEPROM.read(4 + i);
    out += c;
  }
  return true;
}

bool eepromWriteToken(const String& token) {
  uint16_t len = token.length();
  if (len == 0 || len > TOKEN_MAX_LEN) {
    Serial.printf("[EEPROM] Token uzunlugu gecersiz: %u (max %u)\n", len, TOKEN_MAX_LEN);
    return false;
  }

  EEPROM.write(0, EEPROM_MAGIC);
  EEPROM.write(1, EEPROM_VERSION);
  EEPROM.write(2, (uint8_t)(len & 0xFF));
  EEPROM.write(3, (uint8_t)((len >> 8) & 0xFF));
  for (uint16_t i = 0; i < len; i++) {
    EEPROM.write(4 + i, (uint8_t)token[i]);
  }
  bool committed = EEPROM.commit();
  if (!committed) {
    Serial.println("[EEPROM] commit() basarisiz!");
    return false;
  }
  Serial.printf("[EEPROM] Token yazildi (%u char)\n", len);
  return true;
}

void eepromWipe() {
  for (uint16_t i = 0; i < EEPROM_SIZE; i++) {
    EEPROM.write(i, 0);
  }
  EEPROM.commit();
  Serial.println("[EEPROM] Silindi");
}

// ------------------------------------------------
// Yardimci: URL kur
// ------------------------------------------------
String buildUrl(const String& path) {
  return "http://" + String(API_HOST) + ":" + String(API_PORT) + path;
}

// ------------------------------------------------
// WiFi
// ------------------------------------------------
void connectWiFi() {
  Serial.print("[WiFi] Baglaniyor: "); Serial.println(WIFI_SSID);
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 20000) {
    delay(500);
    Serial.print(".");
  }

  if (WiFi.status() == WL_CONNECTED) {
    wifiOk = true;
    Serial.println();
    Serial.print("[WiFi] OK, IP: "); Serial.println(WiFi.localIP());
  } else {
    wifiOk = false;
    Serial.println("\n[WiFi] BASARISIZ");
  }
}

// ------------------------------------------------
// JWT Payload Parse (sub claim'i = device GUID)
// ------------------------------------------------
// JWT format: header.payload.signature (her parca base64url)
// Sadece payload'in 'sub' alanini okuyoruz - validation backend'de.
String parseJwtSubject(const String& token) {
  int dot1 = token.indexOf('.');
  int dot2 = token.indexOf('.', dot1 + 1);
  if (dot1 < 0 || dot2 < 0) return "";

  String payload64 = token.substring(dot1 + 1, dot2);

  // base64url -> base64 (- -> +, _ -> /, padding ekle)
  payload64.replace('-', '+');
  payload64.replace('_', '/');
  while (payload64.length() % 4 != 0) payload64 += '=';

  // Base64 decode (kucuk, manuel)
  static const char b64chars[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

  String decoded;
  decoded.reserve(payload64.length());
  int val = 0, bits = 0;
  for (uint16_t i = 0; i < payload64.length(); i++) {
    char c = payload64[i];
    if (c == '=') break;
    const char* p = strchr(b64chars, c);
    if (!p) continue;
    val = (val << 6) | (p - b64chars);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      decoded += (char)((val >> bits) & 0xFF);
    }
  }

  // JSON'dan 'sub' claim'i cek
  StaticJsonDocument<512> doc;
  if (deserializeJson(doc, decoded)) return "";
  const char* sub = doc["sub"];
  return sub ? String(sub) : "";
}

// ------------------------------------------------
// Alarm Gonder (Dogrudan)
// ------------------------------------------------
bool sendAlarmDirect(float shakeIntensity) {
  if (WiFi.status() != WL_CONNECTED) return false;
  if (jwtToken.length() == 0) {
    Serial.println("[ALARM] Token yok, provision gerekli");
    return false;
  }

  WiFiClient client;
  HTTPClient http;
  if (!http.begin(client, buildUrl("/api/alarms"))) return false;
  http.addHeader("Content-Type", "application/json");
  http.addHeader("Authorization", "Bearer " + jwtToken);

  StaticJsonDocument<128> req;
  req["deviceIdentifier"] = DEVICE_ID;
  req["shakeIntensity"]   = shakeIntensity;
  String body;
  serializeJson(req, body);

  int code = http.POST(body);
  String resp = http.getString();
  http.end();

  Serial.printf("[ALARM] HTTP %d\n", code);

  if (code == 401 || code == 403) {
    Serial.println("[ALARM] Token gecersiz/expired, WIPE ile temizleyip yeniden provision yapilmali");
    return false;
  }

  if (code >= 200 && code < 300) {
    Serial.println("[ALARM] OK");
    return true;
  }
  Serial.println("[ALARM] HATA: " + resp);
  return false;
}

// ------------------------------------------------
// Alarm Gonder (Kuyruklu)
// ------------------------------------------------
bool sendAlarm(float shakeIntensity) {
  if (sendAlarmDirect(shakeIntensity)) {
    return true;
  }
  Serial.println("[ALARM] Gonderilemedi, kuyruga ekleniyor...");
  enqueueAlarm(shakeIntensity);
  return false;
}

// ------------------------------------------------
// Kuyruk Islemleri
// ------------------------------------------------
void enqueueAlarm(float intensity) {
  alarmQueue[queueHead].intensity = intensity;
  alarmQueue[queueHead].timestamp = millis();
  alarmQueue[queueHead].used = true;
  queueHead = (queueHead + 1) % QUEUE_CAPACITY;
  if (queueCount < QUEUE_CAPACITY) queueCount++;
  Serial.printf("[QUEUE] Kuyruga eklendi (%d/%d)\n", queueCount, QUEUE_CAPACITY);
}

void flushAlarmQueue() {
  if (queueCount == 0) return;
  if (WiFi.status() != WL_CONNECTED) return;
  if (jwtToken.length() == 0) return;

  Serial.printf("[QUEUE] Kuyruk bosaltiliyor (%d alarm)...\n", queueCount);
  uint8_t readIdx = (queueHead + QUEUE_CAPACITY - queueCount) % QUEUE_CAPACITY;
  uint8_t sent = 0;

  while (queueCount > 0) {
    if (alarmQueue[readIdx].used) {
      Serial.printf("[QUEUE] Gonderiliyor [%d] intensity=%.2f\n",
                    readIdx, alarmQueue[readIdx].intensity);
      if (sendAlarmDirect(alarmQueue[readIdx].intensity)) {
        alarmQueue[readIdx].used = false;
        queueCount--;
        sent++;
      } else {
        Serial.printf("[QUEUE] Gonderilemedi, %d kuyrukta\n", queueCount);
        break;
      }
    } else {
      queueCount--;
    }
    readIdx = (readIdx + 1) % QUEUE_CAPACITY;
    delay(500);
  }

  if (sent > 0) Serial.printf("[QUEUE] %d alarm gonderildi\n", sent);
}

// ------------------------------------------------
// Heartbeat
// ------------------------------------------------
bool sendHeartbeat() {
  if (WiFi.status() != WL_CONNECTED) return false;
  if (jwtToken.length() == 0) return false;
  if (deviceGuid.length() == 0) {
    Serial.println("[HB] deviceGuid yok");
    return false;
  }

  WiFiClient client;
  HTTPClient http;
  String url = buildUrl("/api/devices/" + deviceGuid + "/heartbeat");
  if (!http.begin(client, url)) return false;
  http.addHeader("Content-Type", "application/json");
  http.addHeader("Authorization", "Bearer " + jwtToken);

  StaticJsonDocument<128> req;
  req["batteryLevel"]     = 100;
  req["isPhoneConnected"] = false;
  req["isAlarmActive"]    = false;
  String body;
  serializeJson(req, body);

  int code = http.POST(body);
  String resp = http.getString();
  http.end();

  Serial.printf("[HB] HTTP %d\n", code);

  if (code == 401 || code == 403) {
    Serial.println("[HB] Token gecersiz/expired");
    return false;
  }

  if (code >= 200 && code < 300) {
    Serial.println("[HB] OK");
    return true;
  }
  Serial.println("[HB] HATA: " + resp);
  return false;
}

// ------------------------------------------------
// Arduino Mesaj Isleme
// ------------------------------------------------
void handleArduinoMessage(const String& msg) {
  Serial.println("[ARDUINO->]: " + msg);

  if (!provisioned) {
    arduinoHat.println("API:NOPROV");
    return;
  }

  if (msg.startsWith("ALARM:")) {
    float intensity = msg.substring(6).toFloat();
    bool ok = sendAlarm(intensity);
    arduinoHat.println(ok ? "API:OK" : ("API:QUEUED:" + String(queueCount)));
  } else if (msg == "PING") {
    arduinoHat.println("PONG");
  } else {
    arduinoHat.println("ECHO:" + msg);
  }
}

// ------------------------------------------------
// Provision: Serial'dan token al, EEPROM'a yaz, restart
// ------------------------------------------------
void handleProvisionCommand(const String& payload) {
  String token = payload;
  token.trim();
  if (token.length() < 50) {
    Serial.println("[PROV] Token cok kisa, gecersiz gibi gozukuyor");
    return;
  }
  if (token.length() > TOKEN_MAX_LEN) {
    Serial.printf("[PROV] Token cok uzun (%u > %u)\n", token.length(), TOKEN_MAX_LEN);
    return;
  }

  Serial.println("[PROV] Token yaziliyor...");
  if (!eepromWriteToken(token)) {
    Serial.println("[PROV] EEPROM yazma basarisiz");
    return;
  }
  Serial.println("[PROV] Tamam, 2 saniye sonra restart...");
  delay(2000);
  ESP.restart();
}

void printStatus() {
  Serial.println("=== STATUS ===");
  Serial.printf("Provisioned : %s\n", provisioned ? "YES" : "NO");
  Serial.printf("WiFi        : %s\n", wifiOk ? "OK" : "DOWN");
  if (wifiOk) {
    Serial.print("IP          : "); Serial.println(WiFi.localIP());
  }
  Serial.printf("Token len   : %u\n", jwtToken.length());
  Serial.println("Device GUID : " + (deviceGuid.length() ? deviceGuid : String("(yok)")));
  Serial.println("Device ID   : " + String(DEVICE_ID));
  Serial.printf("Queue       : %u/%u\n", queueCount, QUEUE_CAPACITY);
  Serial.println("==============");
}

// ------------------------------------------------
// Setup
// ------------------------------------------------
void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("\n\n=== NodeMCU SoloSafe Boot ===");

  arduinoHat.begin(9600);
  delay(200);
  while (arduinoHat.available()) arduinoHat.read();

  for (uint8_t i = 0; i < QUEUE_CAPACITY; i++) alarmQueue[i].used = false;

  // EEPROM baslat
  EEPROM.begin(EEPROM_SIZE);

  // Token EEPROM'dan oku
  if (eepromReadToken(jwtToken)) {
    provisioned = true;
    Serial.printf("[EEPROM] Token bulundu (%u char)\n", jwtToken.length());

    // Token'in sub claim'inden device GUID'i al
    String sub = parseJwtSubject(jwtToken);
    if (sub.length() > 0) {
      deviceGuid = sub;
      Serial.println("[JWT] sub = " + deviceGuid);
    } else {
      Serial.println("[JWT] sub parse edilemedi");
    }
  } else {
    provisioned = false;
    Serial.println("[EEPROM] Token YOK - PROVISIONING REQUIRED");
    Serial.println("Komut: PROVISION:<jwt-token>");
  }

  arduinoHat.println("NodeMCU CANLI!");

  connectWiFi();

  // Ilk heartbeat
  if (wifiOk && provisioned && deviceGuid.length() > 0) {
    sendHeartbeat();
    lastHeartbeatMs = millis();
  }

  Serial.println("Serial komutlari: PROVISION:<token>  |  WIPE  |  STATUS");
}

// ------------------------------------------------
// Loop
// ------------------------------------------------
void loop() {
  unsigned long now = millis();

  // WiFi reconnect
  if (WiFi.status() != WL_CONNECTED && wifiOk) {
    Serial.println("[WiFi] Koptu, yeniden baglaniyor...");
    wifiOk = false;
    connectWiFi();
  }

  // Periyodik heartbeat
  if (wifiOk && provisioned && deviceGuid.length() > 0 &&
      (now - lastHeartbeatMs) >= HEARTBEAT_INTERVAL_MS) {
    sendHeartbeat();
    lastHeartbeatMs = now;
  }

  // Kuyruk bosaltma
  if (wifiOk && provisioned && queueCount > 0 &&
      (now - lastQueueFlushMs) >= QUEUE_FLUSH_INTERVAL_MS) {
    flushAlarmQueue();
    lastQueueFlushMs = now;
  }

  // Arduino'dan veri
  if (arduinoHat.available()) {
    delay(50);
    String gelenVeri = "";
    while (arduinoHat.available()) gelenVeri += (char)arduinoHat.read();
    gelenVeri.trim();
    if (gelenVeri.length() > 0) handleArduinoMessage(gelenVeri);
  }

  // Serial komutlari (provision, wipe, status)
  if (Serial.available()) {
    String line = Serial.readStringUntil('\n');
    line.trim();
    if (line.length() == 0) return;

    if (line.startsWith("PROVISION:")) {
      handleProvisionCommand(line.substring(10));
    } else if (line == "WIPE") {
      eepromWipe();
      Serial.println("[WIPE] EEPROM silindi, restart...");
      delay(1000);
      ESP.restart();
    } else if (line == "STATUS") {
      printStatus();
    } else {
      Serial.println("[CMD] Bilinmeyen: " + line);
      Serial.println("Komutlar: PROVISION:<token>  |  WIPE  |  STATUS");
    }
  }
}
