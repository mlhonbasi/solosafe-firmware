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

const unsigned long HEARTBEAT_INTERVAL_MS = 30000UL; // 30 sn
// ================================

SoftwareSerial arduinoHat(12, 13); // RX=D6, TX=D7

String jwtToken = "";
String deviceGuid = "";    // GET /api/devices ile boot'ta dolduruluyor
bool wifiOk = false;
unsigned long lastHeartbeatMs = 0;

// ---------- Yardimci: URL kur ----------
String buildUrl(const String& path) {
  return "http://" + String(API_HOST) + ":" + String(API_PORT) + path;
}

// ---------- WiFi ----------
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

// ---------- Login ----------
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

// ---------- Cihaz GUID'ini Bul ----------
// GET /api/devices -> DeviceDto[] icinde deviceIdentifier eslesen kaydin id'sini al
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

  // 5 cihaz ~ 2KB. Filtre kullanarak sadece istedigimiz alanlari al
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

// ---------- Alarm Gonder ----------
bool sendAlarm(float shakeIntensity, bool retry = true) {
  if (WiFi.status() != WL_CONNECTED) { Serial.println("[ALARM] WiFi yok"); return false; }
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
    if (login()) return sendAlarm(shakeIntensity, false);
    return false;
  }

  if (code >= 200 && code < 300) {
    Serial.println("[ALARM] OK");
    return true;
  }
  Serial.println("[ALARM] HATA: " + resp);
  return false;
}

// ---------- Heartbeat Gonder ----------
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

  // Simdilik sahte degerler. Sonra MPU/HM11/batarya'dan gerceklesecek.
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

// ---------- Arduino'dan Gelen Mesajlari Isle ----------
void handleArduinoMessage(const String& msg) {
  Serial.println("[ARDUINO->]: " + msg);

  if (msg.startsWith("ALARM:")) {
    float intensity = msg.substring(6).toFloat();
    bool ok = sendAlarm(intensity);
    arduinoHat.println(ok ? "API:OK" : "API:FAIL");
  } else if (msg == "PING") {
    arduinoHat.println("PONG");
  } else {
    arduinoHat.println("ECHO:" + msg);
  }
}

// ---------- Setup / Loop ----------
void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("\n\n=== NodeMCU SoloSafe Boot ===");

  arduinoHat.begin(9600);
  delay(200);
  // Boot sirasinda gelen cop byte'lari yut (Arduino taraf flush)
  while (arduinoHat.available()) arduinoHat.read();

  arduinoHat.println("NodeMCU CANLI!");

  connectWiFi();
  if (wifiOk) {
    if (login()) {
      fetchDeviceGuid();
    }
  }

  // Ilk heartbeat'i hemen at, sonra periyodik
  if (wifiOk && deviceGuid.length() > 0) {
    sendHeartbeat();
    lastHeartbeatMs = millis();
  }
}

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

  // Periyodik heartbeat
  if (wifiOk && (now - lastHeartbeatMs) >= HEARTBEAT_INTERVAL_MS) {
    sendHeartbeat();
    lastHeartbeatMs = now;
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