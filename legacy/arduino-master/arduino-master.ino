#include <SoftwareSerial.h>
#include <Wire.h>

// ============ PIN/PORT KONFIG ============
SoftwareSerial hm11(2, 3);     // HM-11: RX=D2, TX=D3
SoftwareSerial nodeMcu(4, 5);  // NodeMCU: RX=D4, TX=D5
// MPU-6050: I2C uzerinden A4(SDA), A5(SCL)
// =========================================

// ============ MPU-6050 KONFIG ============
const uint8_t MPU_ADDR = 0x68;
// +/- 2g range: 1g = 16384 ham birim = 9.81 m/s^2
const float ACCEL_SCALE = 9.81f / 16384.0f;

const float ALARM_DELTA_THRESHOLD = 3.0f;          // m/s^2 - sarsinti esigi
const uint8_t ALARM_SUSTAIN_COUNT = 3;             // ardisik okuma (300ms surekli)
const unsigned long MPU_SAMPLE_INTERVAL_MS = 100;  // 10 Hz okuma
// =========================================

// ============ TIMING KONFIG ============
const unsigned long ALARM_COOLDOWN_MS   = 5000;
const unsigned long ALARM_TIMEOUT_MS    = 30000;
const unsigned long HM11_CMD_TIMEOUT_MS = 1000;
const unsigned long HM11_RESET_WAIT_MS  = 1500;
// =========================================

// ============ BLE PROTOKOL ============
const uint16_t FLAG_ALARM_ACTIVE = 0x0100;
// =========================================

// ============ STATE ============
unsigned long lastTriggerTime = 0;

bool alarmActive = false;
unsigned long alarmActiveStartMs = 0;

uint8_t batteryLevel = 100;

// MPU state
unsigned long lastMpuSampleMs = 0;
uint8_t mpuTriggerCounter = 0;
float lastMpuDelta = 0.0f;
float lastMpuMagnitude = 0.0f;
bool mpuOk = false;
// ================================

// Forward declarations
void triggerAlarm(float intensity);
void bleSetAlarm(uint16_t intensity, uint8_t battery);
void bleClearAlarm(uint8_t battery);
void hm11SendCommand(const String& cmd);

// ------------------------------------------------
// MPU-6050 Init
// ------------------------------------------------
bool mpuInit() {
  Wire.beginTransmission(MPU_ADDR);
  Wire.write(0x6B);  // PWR_MGMT_1
  Wire.write(0);     // 0 = uyandir
  byte err = Wire.endTransmission(true);
  delay(50);
  return (err == 0);
}

// ------------------------------------------------
// MPU Veri Okuma + Hesaplama
// ------------------------------------------------
void mpuRead(float& magnitude, float& delta) {
  Wire.beginTransmission(MPU_ADDR);
  Wire.write(0x3B);  // ACCEL_XOUT_H
  Wire.endTransmission(false);
  Wire.requestFrom(MPU_ADDR, (uint8_t)6, (uint8_t)true);

  int16_t rawX, rawY, rawZ;
  int16_t high, low;
  high = Wire.read();  low = Wire.read();
  rawX = (high << 8) | (low & 0xFF);
  high = Wire.read();  low = Wire.read();
  rawY = (high << 8) | (low & 0xFF);
  high = Wire.read();  low = Wire.read();
  rawZ = (high << 8) | (low & 0xFF);

  float ax = rawX * ACCEL_SCALE;
  float ay = rawY * ACCEL_SCALE;
  float az = rawZ * ACCEL_SCALE;

  magnitude = sqrt(ax*ax + ay*ay + az*az);
  delta = fabs(magnitude - 9.81f);
}

// ------------------------------------------------
// MPU Kontrol (her 100ms loop'tan cagrilir)
// ------------------------------------------------
void mpuCheck() {
  if (!mpuOk) return;

  unsigned long now = millis();
  if (now - lastMpuSampleMs < MPU_SAMPLE_INTERVAL_MS) return;
  lastMpuSampleMs = now;

  float magnitude, delta;
  mpuRead(magnitude, delta);
  lastMpuDelta = delta;
  lastMpuMagnitude = magnitude;

  if (delta > ALARM_DELTA_THRESHOLD) {
    mpuTriggerCounter++;
    if (mpuTriggerCounter >= ALARM_SUSTAIN_COUNT &&
        (now - lastTriggerTime) > ALARM_COOLDOWN_MS) {
      float intensity = delta * 100.0f;  // delta -> protokol degeri
      Serial.print("[MPU] TETIK! delta=");
      Serial.print(delta, 2);
      Serial.print(" sayac=");
      Serial.println(mpuTriggerCounter);
      triggerAlarm(intensity);
      lastTriggerTime = now;
      mpuTriggerCounter = 0;
    }
  } else {
    mpuTriggerCounter = 0;
  }
}

// ------------------------------------------------
// HM-11 Komut Helper
// ------------------------------------------------
String hex16(uint16_t value) {
  char buf[8];
  snprintf(buf, sizeof(buf), "0x%04X", value);
  return String(buf);
}

void hm11SendCommand(const String& cmd) {
  Serial.println("[HM11<-]: " + cmd);
  hm11.listen();
  hm11.print(cmd);

  unsigned long t = millis();
  bool gotResponse = false;
  while (millis() - t < HM11_CMD_TIMEOUT_MS) {
    if (hm11.available()) {
      delay(50);
      String resp = "";
      while (hm11.available()) resp += (char)hm11.read();
      resp.trim();
      if (resp.length() > 0) {
        Serial.println("[HM11->]: " + resp);
      }
      gotResponse = true;
      break;
    }
  }
  if (!gotResponse) {
    Serial.println("[HM11->]: (cevap yok)");
  }
  nodeMcu.listen();
}

// ------------------------------------------------
// BLE Alarm Ac / Kapat
// ------------------------------------------------
void bleSetAlarm(uint16_t intensity, uint8_t battery) {
  if (intensity < 1) intensity = 1;
  uint16_t minor = FLAG_ALARM_ACTIVE | (uint16_t)battery;

  Serial.println("[BLE] Alarm AC: Major=" + hex16(intensity) + " Minor=" + hex16(minor));
  hm11SendCommand("AT+MARJ" + hex16(intensity));
  delay(100);
  hm11SendCommand("AT+MINO" + hex16(minor));
  delay(100);
  hm11SendCommand("AT+RESET");
  delay(HM11_RESET_WAIT_MS);
  Serial.println("[BLE] Alarm yayini aktif");
}

void bleClearAlarm(uint8_t battery) {
  uint16_t minor = (uint16_t)battery;
  Serial.println("[BLE] Alarm KAPAT: Major=0x0001 Minor=" + hex16(minor));
  hm11SendCommand("AT+MARJ0x0001");
  delay(100);
  hm11SendCommand("AT+MINO" + hex16(minor));
  delay(100);
  hm11SendCommand("AT+RESET");
  delay(HM11_RESET_WAIT_MS);
  Serial.println("[BLE] Idle moda donuldu");
}

// ------------------------------------------------
// Alarm Tetikle
// ------------------------------------------------
void triggerAlarm(float intensity) {
  Serial.print("[TETIK] intensity=");
  Serial.println(intensity);

  // NodeMCU'ya gonder (API icin)
  nodeMcu.listen();
  nodeMcu.print("ALARM:");
  nodeMcu.println(intensity, 2);

  // BLE yayinini guncelle
  uint16_t intensityHex;
  if (intensity < 1.0f) intensityHex = 1;
  else if (intensity > 65535.0f) intensityHex = 65535;
  else intensityHex = (uint16_t)intensity;

  bleSetAlarm(intensityHex, batteryLevel);

  alarmActive = true;
  alarmActiveStartMs = millis();
}

// ------------------------------------------------
// Setup
// ------------------------------------------------
void setup() {
  Serial.begin(9600);
  hm11.begin(9600);
  nodeMcu.begin(9600);
  Wire.begin();

  Serial.println();
  Serial.println("=== SOLOSAFE ARDUINO MASTER ===");

  if (mpuInit()) {
    mpuOk = true;
    Serial.println("[MPU] Sensor uyandirildi");
    Serial.print("[MPU] Esik delta=");
    Serial.print(ALARM_DELTA_THRESHOLD, 1);
    Serial.println(" m/s^2");
  } else {
    mpuOk = false;
    Serial.println("[MPU] HATA: Sensor bulunamadi (kablo kontrol)");
  }

  nodeMcu.listen();
  Serial.println("Tetik: MPU sarsinti  |  Klavye: A, CLEAR, M, AT+...");
  Serial.println("BLE timeout: 30sn");
  Serial.println("================================");
}

// ------------------------------------------------
// Loop
// ------------------------------------------------
void loop() {
  unsigned long now = millis();

  // ---- MPU okuma ----
  mpuCheck();

  // ---- BLE timeout ----
  if (alarmActive && (now - alarmActiveStartMs) >= ALARM_TIMEOUT_MS) {
    Serial.println("[BLE] 30sn timeout -> flag temizleniyor");
    bleClearAlarm(batteryLevel);
    alarmActive = false;
  }

  // ---- NodeMCU'dan gelen veri ----
  if (nodeMcu.available()) {
    delay(50);
    String mesaj = "";
    while (nodeMcu.available()) mesaj += (char)nodeMcu.read();
    mesaj.trim();
    if (mesaj.length() > 0) Serial.println("[NODE]: " + mesaj);
  }

  // ---- HM-11'den gelen veri ----
  hm11.listen();
  if (hm11.available()) {
    delay(50);
    String mesaj = "";
    while (hm11.available()) mesaj += (char)hm11.read();
    mesaj.trim();
    if (mesaj.length() > 0) Serial.println("[HM11]: " + mesaj);
  }
  nodeMcu.listen();

  // ---- Serial Monitor komutlari ----
  if (Serial.available()) {
    delay(50);
    String data = "";
    while (Serial.available()) data += (char)Serial.read();
    data.trim();
    Serial.println("[GONDERILDI]: " + data);

    if (data == "A") {
      triggerAlarm(999.99);
    } else if (data == "CLEAR") {
      bleClearAlarm(batteryLevel);
      alarmActive = false;
      Serial.println("[MANUEL] Alarm temizlendi");
    } else if (data == "M") {
      Serial.print("[MPU] Magnitude=");
      Serial.print(lastMpuMagnitude, 2);
      Serial.print(" Delta=");
      Serial.print(lastMpuDelta, 2);
      Serial.print(" Sayac=");
      Serial.print(mpuTriggerCounter);
      Serial.print(" Esik=");
      Serial.println(ALARM_DELTA_THRESHOLD, 1);
    } else if (data.startsWith("ALARM:")) {
      nodeMcu.listen();
      nodeMcu.println(data);
      delay(200);
    } else if (data.startsWith("AT")) {
      hm11SendCommand(data);
    }
  }
}
