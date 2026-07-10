#include "secrets.h"
#include <Wire.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <NimBLEDevice.h>
#include <math.h>

// ============ KONFİG ============
const char*    WIFI_SSID                  = SECRET_WIFI_SSID;
const char*    WIFI_PASSWORD              = SECRET_WIFI_PASSWORD;
const char*    API_HOST                   = SECRET_API_HOST;
const uint16_t API_PORT                   = SECRET_API_PORT;
const char*    DEVICE_ID                  = SECRET_DEVICE_ID;

const uint32_t HEARTBEAT_INTERVAL_MS      = 30000UL;
const uint32_t QUEUE_FLUSH_INTERVAL_MS    = 10000UL;
const uint32_t WIFI_RECONNECT_INTERVAL_MS = 5000UL;
const uint32_t WIFI_CONNECT_TIMEOUT_MS    = 20000UL;

// ============ WIFI STATE ============
enum WifiState {
    WIFI_NONE,         // henuz baslatilmadi
    WIFI_CONNECTING,   // WiFi.begin() cagrildi, sonuc bekleniyor
    WIFI_CONNECTED,    // bagli
    WIFI_RETRY_WAIT    // basarisiz, retry interval bekleniyor
};
WifiState wifiState = WIFI_NONE;
uint32_t wifiConnectStartedAt = 0;
// ================================

// I2C pinleri (ESP32-C3 SuperMini board silkscreen)
#define SDA_PIN 6
#define SCL_PIN 7

#define MPU_ADDR 0x68
#define REG_PWR_MGMT_1   0x6B
#define REG_ACCEL_CONFIG 0x1C
#define REG_ACCEL_XOUT_H 0x3B
#define MPU_ACCEL_FS_8G  0x10                          // FS_SEL=2
const float ACCEL_SCALE = 9.80665f / 4096.0f;          // 4096 LSB/g
const float GRAVITY     = 9.80665f;

// Alarm parametreleri (contract Bolum 3-4)
const float    SHAKE_THRESHOLD     = 3.0f;             // m/s2
const uint8_t  SUSTAIN_SAMPLES     = 3;                // 3 ardisik (300ms @ 10Hz)
const uint32_t SAMPLING_PERIOD_MS  = 100;              // 10 Hz
const uint32_t ALARM_DURATION_MS   = 30000;            // 30 sn
const uint32_t ALARM_COOLDOWN_MS   = 5000;             // 5 sn

// BLE (contract Bolum 8)
#define SOLOSAFE_SERVICE_UUID_16 0xFFC1

// NVS
const char* NVS_NAMESPACE = "solosafe";
const char* NVS_KEY_TOKEN = "token";

// Offline alarm kuyrugu (RAM enerji giderse silinir)
const uint8_t QUEUE_CAPACITY = 10;
// ================================

// ============ GLOBALS ============
Preferences prefs;
NimBLEAdvertising* pAdvertising = nullptr;
const NimBLEUUID solosafeUuid((uint16_t)SOLOSAFE_SERVICE_UUID_16);

String  jwtToken    = "";
String  deviceGuid  = "";
bool    wifiOk      = false;
bool    provisioned = false;
uint8_t batteryLevel = 100;
bool wifiManuallyDisabled = false;

uint32_t lastHeartbeatMs   = 0;
uint32_t lastQueueFlushMs  = 0;
uint32_t lastWifiAttemptMs = 0;
uint32_t lastMpuSampleMs   = 0;

struct AlarmState {
    bool     isActive                 = false;
    uint16_t peakIntensity            = 1;
    uint32_t startedAt                = 0;
    uint32_t lastTriggerAt            = 0;
    uint8_t  consecutiveOverThreshold = 0;
} alarmState;

struct QueuedAlarm {
    float intensity;
    bool  used;
};
QueuedAlarm alarmQueue[QUEUE_CAPACITY];
uint8_t queueHead  = 0;
uint8_t queueCount = 0;
// ================================

// Forward declarations
void enqueueAlarm(float intensity);
bool sendAlarmDirect(float intensity);
void updateBleAdvertisement(uint16_t major, uint8_t flags, uint8_t battery);

// ------------------------------------------------
// NVS — Preferences API ile JWT saklama
// ------------------------------------------------
bool nvsReadToken(String& out) {
    prefs.begin(NVS_NAMESPACE, true);   // read-only
    out = prefs.getString(NVS_KEY_TOKEN, "");
    prefs.end();
    return out.length() > 0;
}

bool nvsWriteToken(const String& token) {
    prefs.begin(NVS_NAMESPACE, false);  // read-write
    size_t written = prefs.putString(NVS_KEY_TOKEN, token);
    prefs.end();
    if (written == token.length()) {
        Serial.printf("[NVS] Token yazildi (%u char)\n", token.length());
        return true;
    }
    Serial.println("[NVS] Token yazma BASARISIZ");
    return false;
}

void nvsWipe() {
    prefs.begin(NVS_NAMESPACE, false);
    prefs.clear();
    prefs.end();
    Serial.println("[NVS] Silindi");
}

// ------------------------------------------------
// JWT 'sub' Claim Parser
// Validation backendde
// ------------------------------------------------
String parseJwtSubject(const String& token) {
    Serial.printf("[JWT-DBG] token len = %u\n", token.length());

    int dot1 = token.indexOf('.');
    int dot2 = token.indexOf('.', dot1 + 1);
    Serial.printf("[JWT-DBG] dot1=%d dot2=%d\n", dot1, dot2);
    if (dot1 < 0 || dot2 < 0) { Serial.println("[JWT-DBG] nokta yok"); return ""; }

    String payload64 = token.substring(dot1 + 1, dot2);
    Serial.printf("[JWT-DBG] payload64 len = %u\n", payload64.length());
    Serial.println("[JWT-DBG] payload64 = " + payload64);

    payload64.replace('-', '+');
    payload64.replace('_', '/');
    while (payload64.length() % 4 != 0) payload64 += '=';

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

    Serial.printf("[JWT-DBG] decoded len = %u\n", decoded.length());
    Serial.println("[JWT-DBG] decoded = " + decoded);

    JsonDocument doc;
    DeserializationError err = deserializeJson(doc, decoded);
    if (err) {
        Serial.printf("[JWT-DBG] JSON parse hatasi: %s\n", err.c_str());
        return "";
    }

    const char* sub = doc["sub"];
    Serial.printf("[JWT-DBG] sub = %s\n", sub ? sub : "(null)");
    return sub ? String(sub) : "";
}

// ------------------------------------------------
// MPU-6050
// ------------------------------------------------
bool mpuWriteReg(uint8_t reg, uint8_t val) {
    Wire.beginTransmission(MPU_ADDR);
    Wire.write(reg);
    Wire.write(val);
    return Wire.endTransmission() == 0;
}

bool mpuInit() {
    if (!mpuWriteReg(REG_PWR_MGMT_1, 0x00)) return false;  // uyandir
    delay(100);
    if (!mpuWriteReg(REG_ACCEL_CONFIG, MPU_ACCEL_FS_8G)) return false;
    return true;
}

bool mpuReadAccel(float& ax, float& ay, float& az) {
    Wire.beginTransmission(MPU_ADDR);
    Wire.write(REG_ACCEL_XOUT_H);
    if (Wire.endTransmission(false) != 0) return false;
    if (Wire.requestFrom(MPU_ADDR, 6) != 6) return false;
    int16_t rawX = (Wire.read() << 8) | Wire.read();
    int16_t rawY = (Wire.read() << 8) | Wire.read();
    int16_t rawZ = (Wire.read() << 8) | Wire.read();
    ax = rawX * ACCEL_SCALE;
    ay = rawY * ACCEL_SCALE;
    az = rawZ * ACCEL_SCALE;
    return true;
}

// ------------------------------------------------
// BLE Custom Advertising
// Service Data 4 byte: [majorHi majorLo minorHi(flags) minorLo(battery)]
// ------------------------------------------------
void updateBleAdvertisement(uint16_t major, uint8_t flags, uint8_t battery) {
    uint16_t minor = (uint16_t(flags) << 8) | battery;
    
    size_t idLen = strlen(DEVICE_ID);
    size_t totalLen = 4 + idLen;

    uint8_t payload[totalLen];

    payload[0] = uint8_t((major >> 8) & 0xFF);
    payload[1] = uint8_t(major & 0xFF);
    payload[2] = uint8_t((minor >> 8) & 0xFF);
    payload[3] = uint8_t(minor & 0xFF);

    memcpy(&payload[4], DEVICE_ID, idLen);

    NimBLEAdvertisementData advData;
    advData.setFlags(BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP);
    advData.setCompleteServices(solosafeUuid);
    advData.setServiceData(solosafeUuid, payload, totalLen);

    NimBLEAdvertisementData scanResp;
    scanResp.setName("SoloSafe");

    pAdvertising->stop();
    pAdvertising->setAdvertisementData(advData);
    pAdvertising->setScanResponseData(scanResp);
    pAdvertising->start();
}

void initBle() {
    NimBLEDevice::init("SoloSafe");
    NimBLEDevice::setPower(ESP_PWR_LVL_P9);     // max ~+9 dBm
    pAdvertising = NimBLEDevice::getAdvertising();
    updateBleAdvertisement(0x0001, 0x00, batteryLevel);  // idle
}

// ------------------------------------------------
// WiFi
// ------------------------------------------------
// ------------------------------------------------
// WiFi — non-blocking state machine
// ------------------------------------------------
void startWifiConnect() {
    Serial.printf("[WiFi] Baglaniyor: %s\n", WIFI_SSID);
    WiFi.mode(WIFI_STA);
    WiFi.disconnect();   // eski oturum kalintilarini temizle
    delay(50);
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
    wifiState = WIFI_CONNECTING;
    wifiConnectStartedAt = millis();
}

void tickWifi() {
    if (!provisioned) return;
     if (wifiManuallyDisabled) return; 
    uint32_t now = millis();

    switch (wifiState) {
        case WIFI_NONE:
            startWifiConnect();
            break;

        case WIFI_CONNECTING: {
            static uint32_t lastDot = 0;
            if (now - lastDot >= 500) { Serial.print("."); lastDot = now; }

            if (WiFi.status() == WL_CONNECTED) {
                wifiOk = true;
                wifiState = WIFI_CONNECTED;
                lastHeartbeatMs = now - HEARTBEAT_INTERVAL_MS;  // ilk HB hemen tetiklenir
                Serial.printf("\n[WiFi] OK, IP: %s\n",
                              WiFi.localIP().toString().c_str());
            } else if (now - wifiConnectStartedAt >= WIFI_CONNECT_TIMEOUT_MS) {
                wifiOk = false;
                wifiState = WIFI_RETRY_WAIT;
                lastWifiAttemptMs = now;
                Serial.println("\n[WiFi] BASARISIZ, 5sn sonra yeniden");
            }
            break;
        }

        case WIFI_CONNECTED:
            if (WiFi.status() != WL_CONNECTED) {
                wifiOk = false;
                wifiState = WIFI_RETRY_WAIT;
                lastWifiAttemptMs = now;
                Serial.println("[WiFi] Koptu, 5sn sonra yeniden");
            }
            break;

        case WIFI_RETRY_WAIT:
            if (now - lastWifiAttemptMs >= WIFI_RECONNECT_INTERVAL_MS) {
                startWifiConnect();
            }
            break;
    }
}

// ------------------------------------------------
// HTTP yardimcilari
// ------------------------------------------------
String buildUrl(const String& path) {
    return "http://" + String(API_HOST) + ":" + String(API_PORT) + path;
}

bool sendHeartbeat() {
    if (WiFi.status() != WL_CONNECTED) return false;
    if (jwtToken.length() == 0 || deviceGuid.length() == 0) return false;

    HTTPClient http;
    String url = buildUrl("/api/devices/" + deviceGuid + "/heartbeat");
    if (!http.begin(url)) return false;
    http.addHeader("Content-Type", "application/json");
    http.addHeader("Authorization", "Bearer " + jwtToken);

    JsonDocument req;
    req["batteryLevel"]     = batteryLevel;
    req["isPhoneConnected"] = false;
    req["isAlarmActive"]    = alarmState.isActive;  // gercek durum (Arduino/NodeMCU'da hardcoded false idi)
    String body;
    serializeJson(req, body);

    int code = http.POST(body);
    String resp = http.getString();
    http.end();

    Serial.printf("[HB] HTTP %d\n", code);
    if (code == 401 || code == 403) {
        Serial.println("[HB] Token gecersiz/expired, WIPE ile yeniden provision yapilmali");
        return false;
    }
    if (code >= 200 && code < 300) {
        Serial.println("[HB] OK");
        return true;
    }
    Serial.printf("[HB] HATA: %s\n", resp.c_str());
    return false;
}

bool sendAlarmDirect(float shakeIntensity) {
    if (WiFi.status() != WL_CONNECTED) return false;
    if (jwtToken.length() == 0) {
        Serial.println("[ALARM] Token yok, provision gerekli");
        return false;
    }

    HTTPClient http;
    if (!http.begin(buildUrl("/api/alarms"))) return false;
    http.addHeader("Content-Type", "application/json");
    http.addHeader("Authorization", "Bearer " + jwtToken);

    JsonDocument req;
    req["deviceIdentifier"] = DEVICE_ID;
    req["shakeIntensity"]   = shakeIntensity;
    String body;
    serializeJson(req, body);

    int code = http.POST(body);
    String resp = http.getString();
    http.end();

    Serial.printf("[ALARM] HTTP %d\n", code);
    if (code == 401 || code == 403) {
        Serial.println("[ALARM] Token gecersiz/expired");
        return false;
    }
    if (code >= 200 && code < 300) {
        Serial.println("[ALARM] OK");
        return true;
    }
    Serial.printf("[ALARM] HATA: %s\n", resp.c_str());
    return false;
}

bool sendAlarm(float shakeIntensity) {
    if (sendAlarmDirect(shakeIntensity)) return true;
    Serial.println("[ALARM] Gonderilemedi, kuyruga ekleniyor");
    enqueueAlarm(shakeIntensity);
    return false;
}

// ------------------------------------------------
// Offline alarm kuyrugu
// ------------------------------------------------
void enqueueAlarm(float intensity) {
    alarmQueue[queueHead].intensity = intensity;
    alarmQueue[queueHead].used      = true;
    queueHead = (queueHead + 1) % QUEUE_CAPACITY;
    if (queueCount < QUEUE_CAPACITY) queueCount++;
    Serial.printf("[QUEUE] Eklendi (%u/%u)\n", queueCount, QUEUE_CAPACITY);
}

void flushAlarmQueue() {
    if (queueCount == 0) return;
    if (WiFi.status() != WL_CONNECTED) return;
    if (jwtToken.length() == 0) return;

    Serial.printf("[QUEUE] Bosaltiliyor (%u alarm)\n", queueCount);
    uint8_t readIdx = (queueHead + QUEUE_CAPACITY - queueCount) % QUEUE_CAPACITY;
    uint8_t sent = 0;

    while (queueCount > 0) {
        if (alarmQueue[readIdx].used) {
            if (sendAlarmDirect(alarmQueue[readIdx].intensity)) {
                alarmQueue[readIdx].used = false;
                queueCount--;
                sent++;
            } else {
                Serial.printf("[QUEUE] %u kuyrukta kaldi, sonra denenir\n", queueCount);
                break;
            }
        } else {
            queueCount--;
        }
        readIdx = (readIdx + 1) % QUEUE_CAPACITY;
        delay(500);
    }
    if (sent > 0) Serial.printf("[QUEUE] %u alarm gonderildi\n", sent);
}

// ------------------------------------------------
// Alarm state machine
// Sustained detection (3 ardisik) + 5sn cooldown + 30sn timeout
// Peak intensity tracking BLE Major'a yansir
// ------------------------------------------------
void triggerAlarm(float delta) {
    uint16_t intensity = (uint16_t)(delta * 100.0f);
    alarmState.isActive       = true;
    alarmState.startedAt      = millis();
    alarmState.lastTriggerAt  = millis();
    alarmState.peakIntensity  = intensity;

    Serial.printf(">>> ALARM TETIK! delta=%.2f m/s2 (Major=0x%04X)\n", delta, intensity);

    updateBleAdvertisement(intensity, 0x01, batteryLevel);

    if (provisioned) {
        sendAlarm(delta * 100.0f);  // shakeIntensity = delta*100
    }
}

void endAlarm() {
    alarmState.isActive      = false;
    alarmState.peakIntensity = 1;
    updateBleAdvertisement(0x0001, 0x00, batteryLevel);
    Serial.println(">>> ALARM SONLANDI (30sn timeout)");
}

void processShake(float delta) {
    uint32_t now = millis();
    bool inCooldown = (alarmState.lastTriggerAt > 0) &&
                      (now - alarmState.lastTriggerAt < ALARM_COOLDOWN_MS);

    if (delta > SHAKE_THRESHOLD) {
        alarmState.consecutiveOverThreshold++;

        if (alarmState.isActive) {
            // Peak tracking — alarm penceresi boyunca max delta yayinda goster
            uint16_t currentIntensity = (uint16_t)(delta * 100.0f);
            if (currentIntensity > alarmState.peakIntensity) {
                alarmState.peakIntensity = currentIntensity;
                updateBleAdvertisement(currentIntensity, 0x01, batteryLevel);
            }
        } else if (alarmState.consecutiveOverThreshold >= SUSTAIN_SAMPLES && !inCooldown) {
            triggerAlarm(delta);
        }
    } else {
        alarmState.consecutiveOverThreshold = 0;
    }

    if (alarmState.isActive && (now - alarmState.startedAt >= ALARM_DURATION_MS)) {
        endAlarm();
    }
}

// ------------------------------------------------
// Serial komutlari: PROVISION, WIPE, STATUS
// ------------------------------------------------
void handleProvisionCommand(const String& payload) {
    String token = payload;
    token.trim();
    if (token.length() < 50) {
        Serial.println("[PROV] Token cok kisa, gecersiz gozukuyor");
        return;
    }
    Serial.println("[PROV] Token yaziliyor...");
    if (!nvsWriteToken(token)) {
        Serial.println("[PROV] NVS yazma basarisiz");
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
    if (wifiOk) Serial.printf("IP          : %s\n", WiFi.localIP().toString().c_str());
    Serial.printf("Token len   : %u\n", jwtToken.length());
    Serial.printf("Device GUID : %s\n", deviceGuid.length() ? deviceGuid.c_str() : "(yok)");
    Serial.printf("Device ID   : %s\n", DEVICE_ID);
    Serial.printf("Alarm aktif : %s\n", alarmState.isActive ? "YES" : "NO");
    Serial.printf("Peak (last) : %.2f m/s2\n", alarmState.peakIntensity / 100.0f);
    Serial.printf("Queue       : %u/%u\n", queueCount, QUEUE_CAPACITY);
    Serial.printf("BLE MAC     : %s\n", NimBLEDevice::getAddress().toString().c_str());
    Serial.println("==============");
}

void handleSerialCommands() {
    if (!Serial.available()) return;
    String line = Serial.readStringUntil('\n');
    line.trim();
    if (line.length() == 0) return;

    if (line.startsWith("PROVISION:")) {
        handleProvisionCommand(line.substring(10));
    } else if (line == "WIPE") {
        nvsWipe();
        Serial.println("[WIPE] Tamam, 1sn sonra restart");
        delay(1000);
        ESP.restart();
    } else if (line == "STATUS") {
        printStatus();
    }
     else if (line == "DISCONNECT") {
    WiFi.disconnect(true, false);       // SSID config'i koru, sadece bagi kes
    wifiOk = false;
    wifiState = WIFI_NONE;
    wifiManuallyDisabled = true;
    Serial.println("[WiFi] Manuel olarak koparildi. RECONNECT ile geri ac.");

    } else if (line == "RECONNECT") {
        wifiManuallyDisabled = false;
        wifiState = WIFI_NONE;              // tickWifi bir sonraki iterasyonda baglanmayi tetikler
        Serial.println("[WiFi] Manuel reconnect tetiklendi..."); 
    }
    else {
        Serial.println("[CMD] Bilinmeyen: " + line);
        Serial.println("Komutlar: PROVISION:<jwt-token>  |  WIPE  |  STATUS");
    }
}

// ------------------------------------------------
// Setup
// ------------------------------------------------
void setup() {
    Serial.setRxBufferSize(2048);
    Serial.begin(115200);
    Serial.setTimeout(10000); 
    delay(2000);
    Serial.println("\n=== SoloSafe ESP32-C3 Firmware v0.1 ===");

    // Kuyruk init
    for (uint8_t i = 0; i < QUEUE_CAPACITY; i++) alarmQueue[i].used = false;

    // I2C + MPU
    Wire.begin(SDA_PIN, SCL_PIN);
    Wire.setClock(400000);
    if (mpuInit()) {
        Serial.println("[MPU] OK (+/-8g, 10Hz, esik 3.0 m/s2)");
    } else {
        Serial.println("[MPU] INIT BASARISIZ — kablo/I2C kontrol");
    }

    // NVS'den token oku
    if (nvsReadToken(jwtToken)) {
        provisioned = true;
        Serial.printf("[NVS] Token bulundu (%u char)\n", jwtToken.length());
        deviceGuid = parseJwtSubject(jwtToken);
        if (deviceGuid.length() > 0) {
            Serial.printf("[JWT] sub = %s\n", deviceGuid.c_str());
        } else {
            Serial.println("[JWT] sub parse edilemedi");
        }
    } else {
        provisioned = false;
        Serial.println("[NVS] Token YOK — PROVISIONING REQUIRED");
        Serial.println("       Komut: PROVISION:<jwt-token>");
    }

    // BLE
    initBle();
    Serial.printf("[BLE] OK (UUID=0x%04X, MAC=%s)\n",
                  SOLOSAFE_SERVICE_UUID_16,
                  NimBLEDevice::getAddress().toString().c_str());

    // WiFi (sadece provisioned ise)

    Serial.println("Komutlar: PROVISION:<token>  |  WIPE  |  STATUS");
    Serial.println("=====================================\n");
}

// ------------------------------------------------
// Loop
// ------------------------------------------------
void loop() {
    uint32_t now = millis();

    // 1. MPU sampling @ 10Hz
    if (now - lastMpuSampleMs >= SAMPLING_PERIOD_MS) {
        lastMpuSampleMs = now;
        float ax, ay, az;
        if (mpuReadAccel(ax, ay, az)) {
            float magnitude = sqrtf(ax*ax + ay*ay + az*az);
            float delta     = fabsf(magnitude - GRAVITY);
            processShake(delta);
        }
    }

    tickWifi();

    // 3. Heartbeat @ 30sn
    if (provisioned && wifiOk && deviceGuid.length() > 0 &&
        now - lastHeartbeatMs >= HEARTBEAT_INTERVAL_MS) {
        lastHeartbeatMs = now;
        sendHeartbeat();
    }

    // 4. Alarm kuyrugu flush @ 10sn
    if (provisioned && wifiOk && queueCount > 0 &&
        now - lastQueueFlushMs >= QUEUE_FLUSH_INTERVAL_MS) {
        lastQueueFlushMs = now;
        flushAlarmQueue();
    }

    // 5. Serial komutlar
    handleSerialCommands();
}
