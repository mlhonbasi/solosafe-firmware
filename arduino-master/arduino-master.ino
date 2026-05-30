#include <SoftwareSerial.h>

// ============ PIN/PORT KONFIG ============
SoftwareSerial hm11(2, 3);     // HM-11: RX=D2, TX=D3
SoftwareSerial nodeMcu(4, 5);  // NodeMCU: RX=D4, TX=D5

const uint8_t TRIGGER_PIN = 6;
// =========================================

// ============ TIMING KONFIG ============
const unsigned long DEBOUNCE_MS         = 50;
const unsigned long ALARM_COOLDOWN_MS   = 5000;    // Yeni alarm tetigi arasi minimum
const unsigned long ALARM_TIMEOUT_MS    = 30000;   // BLE flag'in otomatik s\u00f6nmesi
const unsigned long HM11_CMD_TIMEOUT_MS = 1000;    // HM-11 cevap bekleme
const unsigned long HM11_RESET_WAIT_MS  = 1500;    // AT+RESET sonrasi modul restart
// =========================================

// ============ BLE PROTOKOL ============
// Minor: yuksek byte = flag'ler, dusuk byte = batarya (0-100)
const uint16_t FLAG_ALARM_ACTIVE = 0x0100;  // bit 8 (yuksek byte bit 0)
// Bit 9-15 ileride: wifi durumu, kuyruk durumu, vs.
// =========================================

// ============ STATE ============
unsigned long lastTriggerTime = 0;
bool lastPinState = HIGH;

bool alarmActive = false;
unsigned long alarmActiveStartMs = 0;

uint8_t batteryLevel = 100;  // simdilik sabit, ileride ger\u00e7ek olcum
// ================================

// ------------------------------------------------
// Yardimcilar
// ------------------------------------------------

String hex16(uint16_t value) {
  char buf[8];
  snprintf(buf, sizeof(buf), "0x%04X", value);
  return String(buf);
}

void hm11SendCommand(const String& cmd) {
  Serial.println("[HM11<-]: " + cmd);
  hm11.listen();
  hm11.print(cmd);  // println DEGIL print, HM-11 \\r\\n ile bozulur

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
  nodeMcu.listen();  // tekrar varsay\u0131lan port'a don
}

// ------------------------------------------------
// BLE: Alarm AC
// ------------------------------------------------
void bleSetAlarm(uint16_t intensity, uint8_t battery) {
  // Firmware 0x0000'i reddediyor; minimum 0x0001
  if (intensity < 1) intensity = 1;

  uint16_t minor = FLAG_ALARM_ACTIVE | (uint16_t)battery;

  Serial.println("[BLE] Alarm AC: Major=" + hex16(intensity) + " Minor=" + hex16(minor));
  hm11SendCommand("AT+MARJ" + hex16(intensity));
  delay(100);
  hm11SendCommand("AT+MINO" + hex16(minor));
  delay(100);
  hm11SendCommand("AT+RESET");
  delay(HM11_RESET_WAIT_MS);  // modul restart edip yayina baslayana kadar
  Serial.println("[BLE] Alarm yayini aktif");
}

// ------------------------------------------------
// BLE: Alarm Temizle (timeout veya manuel)
// ------------------------------------------------
void bleClearAlarm(uint8_t battery) {
  uint16_t minor = (uint16_t)battery;  // flag = 0

  Serial.println("[BLE] Alarm KAPAT: Major=0x0001 Minor=" + hex16(minor));
  hm11SendCommand("AT+MARJ0x0001");  // idle baseline
  delay(100);
  hm11SendCommand("AT+MINO" + hex16(minor));
  delay(100);
  hm11SendCommand("AT+RESET");
  delay(HM11_RESET_WAIT_MS);
  Serial.println("[BLE] Idle moda donuldu");
}

// ------------------------------------------------
// Alarm Tetikle (D6 pin veya 'A' komutu)
// ------------------------------------------------
void triggerAlarm(float intensity) {
  Serial.print("[TETIK] intensity=");
  Serial.println(intensity);

  // 1) NodeMCU'ya gonder (API kaydi icin)
  nodeMcu.listen();
  nodeMcu.print("ALARM:");
  nodeMcu.println(intensity, 2);
  // Not: API:OK / API:QUEUED cevabi BLE update sirasinda kacirilabilir,
  // sorun degil, sadece log icin. API tarafi zaten asenkron isliyor.

  // 2) HM-11 BLE yayini guncelle
  uint16_t intensityHex;
  if (intensity < 1.0) intensityHex = 1;
  else if (intensity > 65535.0) intensityHex = 65535;
  else intensityHex = (uint16_t)intensity;

  bleSetAlarm(intensityHex, batteryLevel);

  // 3) State guncelle (timeout sayaci)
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

  pinMode(TRIGGER_PIN, INPUT_PULLUP);

  nodeMcu.listen();
  Serial.println();
  Serial.println("=== SOLOSAFE ARDUINO MASTER ===");
  Serial.println("Tetik: D6 -> GND  |  Klavye: 'A'");
  Serial.println("Manuel temizleme: 'CLEAR'");
  Serial.println("BLE flag timeout: 30sn");
  Serial.println("================================");
}

// ------------------------------------------------
// Loop
// ------------------------------------------------
void loop() {
  unsigned long now = millis();

  // ---- D6 tetik pini ----
  bool currentState = digitalRead(TRIGGER_PIN);
  if (currentState == LOW && lastPinState == HIGH &&
      (now - lastTriggerTime) > ALARM_COOLDOWN_MS) {
    delay(DEBOUNCE_MS);
    if (digitalRead(TRIGGER_PIN) == LOW) {
      float simulatedIntensity = 850.0 + random(0, 200) / 10.0;
      triggerAlarm(simulatedIntensity);
      lastTriggerTime = now;
    }
  }
  lastPinState = currentState;

  // ---- BLE alarm timeout (30sn) ----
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

  // ---- HM-11'den gelen veri (advertising mode'da nadir) ----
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
      // Manuel alarm temizleme (test icin)
      bleClearAlarm(batteryLevel);
      alarmActive = false;
      Serial.println("[MANUEL] Alarm temizlendi");
    } else if (data.startsWith("ALARM:")) {
      nodeMcu.listen();
      nodeMcu.println(data);
      delay(200);
    } else if (data.startsWith("AT")) {
      hm11SendCommand(data);
    }
  }
}
