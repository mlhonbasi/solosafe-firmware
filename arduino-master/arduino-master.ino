#include <SoftwareSerial.h>

SoftwareSerial hm11(2, 3);
SoftwareSerial nodeMcu(4, 5);

const uint8_t TRIGGER_PIN = 6;
const unsigned long DEBOUNCE_MS = 50;
const unsigned long ALARM_COOLDOWN_MS = 5000;

unsigned long lastTriggerTime = 0;
bool lastPinState = HIGH; // PULLUP varsayilanı HIGH

void setup() {
  Serial.begin(9600);
  hm11.begin(9600);
  nodeMcu.begin(9600);

  pinMode(TRIGGER_PIN, INPUT_PULLUP);

  nodeMcu.listen();
  Serial.println("=== SISTEM HAZIR ===");
  Serial.println("Tetikleyici: D6 jumper'ini GND'ye dokundur.");
  Serial.println("Veya Serial Monitor'a 'A' yaz.");
}

void triggerAlarm(float intensity) {
  Serial.print("[TETIK] Alarm gonderiliyor, intensity=");
  Serial.println(intensity);

  nodeMcu.listen();
  nodeMcu.print("ALARM:");
  nodeMcu.println(intensity, 2);
}

void loop() {
  // ---- Tetik pini: LOW olunca tetik (PULLUP) ----
  bool currentState = digitalRead(TRIGGER_PIN);
  unsigned long now = millis();

  // HIGH -> LOW gecisi + cooldown gecmis mi?
  if (currentState == LOW && lastPinState == HIGH &&
      (now - lastTriggerTime) > ALARM_COOLDOWN_MS) {
    delay(DEBOUNCE_MS); // jumper kablo gurultusunu yut
    if (digitalRead(TRIGGER_PIN) == LOW) {
      float simulatedIntensity = 850.0 + random(0, 200) / 10.0;
      triggerAlarm(simulatedIntensity);
      lastTriggerTime = now;
    }
  }
  lastPinState = currentState;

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

  // ---- Bilgisayardan gelen komut ----
  if (Serial.available()) {
    delay(50);
    String data = "";
    while (Serial.available()) data += (char)Serial.read();
    data.trim();
    Serial.println("[GONDERILDI]: " + data);

    if (data == "A") {
      triggerAlarm(999.99); // klavyeden tetik
    } else if (data.startsWith("ALARM:")) {
      nodeMcu.listen();
      nodeMcu.println(data);
      delay(200);
    } else if (data.startsWith("AT")) {
      hm11.listen();
      hm11.print(data);
      unsigned long t = millis();
      while (millis() - t < 2000) {
        if (hm11.available()) {
          delay(50);
          String cevap = "";
          while (hm11.available()) cevap += (char)hm11.read();
          cevap.trim();
          if (cevap.length() > 0) Serial.println("[HM11]: " + cevap);
        }
      }
      nodeMcu.listen();
    }
  }
}