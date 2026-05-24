#include <ESP8266WiFi.h>
#include <ESP8266HTTPClient.h>
#include <WiFiClient.h>
#include <ArduinoJson.h>
#include <SoftwareSerial.h>
#include "secrets.h"

// ============ KONFİG ============
const char* WIFI_SSID     = SECRET_WIFI_SSID;
const char* WIFI_PASSWORD = SECRET_WIFI_PASSWORD;

const char* API_HOST      = SECRET_API_HOST;
const uint16_t API_PORT   = SECRET_API_PORT;

const char* DEVICE_EMAIL  = SECRET_DEVICE_EMAIL;
const char* DEVICE_PASS   = SECRET_DEVICE_PASS;
const char* DEVICE_ID     = SECRET_DEVICE_ID;

const unsigned long HEARTBEAT_INTERVAL_MS = 30000UL;  // 30 sn
// ================================

// ============ OFFLINE ALARM KUYRUĞU ============
struct QueuedAlarm {
  float intensity;
  unsigned long timestamp;  // millis() ani
  bool used;                // slot dolu mu
};

const uint8_t QUEUE_CAPACITY = 10;
QueuedAlarm alarmQueue[QUEUE_CAPACITY];
uint8_t queueHead = 0;           // bir sonraki yazilacak slot
uint8_t queueCount = 0;          // kuyrukta kac alarm var

const unsigned long QUEUE_FLUSH_INTERVAL_MS = 10000UL;  // 10sn'de bir kuyruk kontrol
unsigned long lastQueueFlushMs = 0;
// ================================================

SoftwareSerial arduinoHat(12, 13); // RX=D6(GPIO12), TX=D7(GPIO13)

String jwtToken = "";
String deviceGuid = "";
bool wifiOk = false;
unsigned long lastHeartbeatMs = 0;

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
// Login
// ------------------------------------------------
bool login() {
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[LOGIN] WiFi yok");
    return false;
  }

  WiFiClient client;
  HTTPClient http;
  if (!http.begin(client, buildUrl("/api/auth/login"))) {
    Serial.println("[LOGIN] http.begin basarisiz");
    return false;
  }
  http.addHeader("Content-Type", "application/json");

  StaticJsonDocument<128> req;
  req["email"]    = DEVICE_EMAIL;
  req["password"] = DEVICE_PASS;
  String body;
  serializeJson(req, body);

  int code = http.POST(body);
  String resp = http.getString();
  http.end();

  Serial.printf("[LOGIN] HTTP %d\n", code);

  if (code != 200) {
    Serial.println("[LOGIN] HATA: " + resp);
    return false;
  }

  StaticJsonDocument<1024> doc;
  if (deserializeJson(doc, resp)) {
    Serial.println("[LOGIN] JSON parse hatasi");
    return false;
  }
  const char* t = doc["token"];
  if (!t) { Serial.println("[LOGIN] token yok"); return false; }

  jwtToken = String(t);
  Serial.println("[LOGIN] Token alindi (" + String(jwtToken.length()) + " char)");
  return true;
}

// ------------------------------------------------
// Cihaz GUID Bul
// ------------------------------------------------
bool fetchDeviceGuid() {
  if (jwtToken.length() == 0) {
    Serial.println("[GUID] Token yok");
    return false;
  }

  WiFiClient client;
  HTTPClient http;
  if (!http.begin(client, buildUrl("/api/devices"))) {
    Serial.println("[GUID] http.begin basarisiz");
    return false;
  }
  http.addHeader("Authorization", "Bearer " + jwtToken);

  int code = http.GET();
  String resp = http.getString();
  http.end();

  Serial.printf("[GUID] HTTP %d\n", code);

  if (code == 401) {
    Serial.println("[GUID] 401 -> relogin");
    jwtToken = "";
    if (login()) return fetchDeviceGuid();
    return false;
  }

  if (code != 200) {
    Serial.println("[GUID] HATA: " + resp);
    return false;
  }

  StaticJsonDocument<128> filter;
  filter[0]["id"] = true;
  filter[0]["deviceIdentifier"] = true;

  StaticJsonDocument<1024> doc;
  if (deserializeJson(doc, resp, DeserializationOption::Filter(filter))) {
    Serial.println("[GUID] JSON parse hatasi");
    return false;
  }

  for (JsonObject dev : doc.as<JsonArray>()) {
    const char* ident = dev["deviceIdentifier"];
    if (ident && strcmp(ident, DEVICE_ID) == 0) {
      const char* g = dev["id"];
      if (g) {
        deviceGuid = String(g);
        Serial.println("[GUID] Bulundu: " + deviceGuid);
        return true;
      }
    }
  }

  Serial.println("[GUID] Bu DEVICE_ID kayit yok: " + String(DEVICE_ID));
  return false;
}

// ------------------------------------------------
// Alarm Gonder (Dogrudan — kuyruk kullanmaz)
// ------------------------------------------------
bool sendAlarmDirect(float shakeIntensity, bool retry = true) {
  if (WiFi.status() != WL_CONNECTED) return false;
  if (jwtToken.length() == 0 && !login()) return false;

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

  if (code == 401 && retry) {
    jwtToken = "";
    if (login()) return sendAlarmDirect(shakeIntensity, false);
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
// Alarm Gonder (Kuyruklu — basarisizsa kuyruga atar)
// ------------------------------------------------
bool sendAlarm(float shakeIntensity) {
  if (sendAlarmDirect(shakeIntensity)) {
    return true;
  }
  // Gonderilemedi — kuyruga ekle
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
  if (queueCount < QUEUE_CAPACITY) {
    queueCount++;
  }
  // queueCount == CAPACITY ise en eski overwrite edildi (ring buffer)
  Serial.printf("[QUEUE] Kuyruga eklendi (kuyrukta: %d/%d)\n", queueCount, QUEUE_CAPACITY);
}

void flushAlarmQueue() {
  if (queueCount == 0) return;
  if (WiFi.status() != WL_CONNECTED) return;
  if (jwtToken.length() == 0 && !login()) return;

  Serial.printf("[QUEUE] Kuyruk bosaltiliyor (%d alarm)...\n", queueCount);

  // En eski slotu bul: ring buffer math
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
        // API hala ulasilamaz — kalan alarmlari birak, sonra tekrar dene
        Serial.printf("[QUEUE] Gonderilemedi, %d alarm kuyrukta kaldi\n", queueCount);
        break;
      }
    } else {
      queueCount--;
    }
    readIdx = (readIdx + 1) % QUEUE_CAPACITY;
    delay(500);  // API'yi flood etme
  }

  if (sent > 0) {
    Serial.printf("[QUEUE] %d alarm basariyla gonderildi\n", sent);
  }
}

// ------------------------------------------------
// Heartbeat
// ------------------------------------------------
bool sendHeartbeat(bool retry = true) {
  if (WiFi.status() != WL_CONNECTED) { Serial.println("[HB] WiFi yok"); return false; }
  if (jwtToken.length() == 0 && !login()) return false;
  if (deviceGuid.length() == 0) {
    Serial.println("[HB] deviceGuid yok, fetch deneniyor...");
    if (!fetchDeviceGuid()) return false;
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

  if (code == 401 && retry) {
    jwtToken = "";
    if (login()) return sendHeartbeat(false);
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

  if (msg.startsWith("ALARM:")) {
    float intensity = msg.substring(6).toFloat();
    bool ok = sendAlarm(intensity);
    if (ok) {
      arduinoHat.println("API:OK");
    } else {
      arduinoHat.println("API:QUEUED:" + String(queueCount));
    }
  } else if (msg == "PING") {
    arduinoHat.println("PONG");
  } else {
    arduinoHat.println("ECHO:" + msg);
  }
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
  // Boot sirasinda gelen cop byte'lari yut
  while (arduinoHat.available()) arduinoHat.read();

  // Kuyrugu sifirla
  for (uint8_t i = 0; i < QUEUE_CAPACITY; i++) {
    alarmQueue[i].used = false;
  }

  arduinoHat.println("NodeMCU CANLI!");

  connectWiFi();
  if (wifiOk) {
    if (login()) {
      fetchDeviceGuid();
    }
  }

  // Ilk heartbeat
  if (wifiOk && deviceGuid.length() > 0) {
    sendHeartbeat();
    lastHeartbeatMs = millis();
  }
}

// ------------------------------------------------
// Loop
// ------------------------------------------------
void loop() {
  unsigned long now = millis();

  // WiFi reconnect
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[WiFi] Koptu, yeniden baglaniyor...");
    connectWiFi();
    if (wifiOk && jwtToken.length() == 0) {
      if (login()) fetchDeviceGuid();
    }
  }

  // Periyodik heartbeat (30sn)
  if (wifiOk && (now - lastHeartbeatMs) >= HEARTBEAT_INTERVAL_MS) {
    sendHeartbeat();
    lastHeartbeatMs = now;
  }

  // Kuyruk bosaltma (10sn'de bir — WiFi varsa ve kuyrukta alarm varsa)
  if (wifiOk && queueCount > 0 && (now - lastQueueFlushMs) >= QUEUE_FLUSH_INTERVAL_MS) {
    flushAlarmQueue();
    lastQueueFlushMs = now;
  }

  // Arduino'dan veri al
  if (arduinoHat.available()) {
    delay(50);
    String gelenVeri = "";
    while (arduinoHat.available()) gelenVeri += (char)arduinoHat.read();
    gelenVeri.trim();
    if (gelenVeri.length() > 0) {
      handleArduinoMessage(gelenVeri);
    }
  }
}
