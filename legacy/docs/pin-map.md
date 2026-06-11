### Arduino UNO

| Arduino Pin | Bağlantı | Yön | Not |
|-------------|----------|-----|-----|
| D0 (RX) | BOŞ | — | USB için ayrıldı, DOKUNMA |
| D1 (TX) | BOŞ | — | USB için ayrıldı, DOKUNMA |
| D2 | HM-11 TX | Arduino okur | Doğrudan (3.3V→5V sorunsuz) |
| D3 | HM-11 RX | Arduino yazar | Gerilim bölücü ile (5V→3.3V) |
| D4 | NodeMCU D7 (GPIO13) | Arduino okur | Doğrudan (3.3V→5V sorunsuz) |
| D5 | NodeMCU D6 (GPIO12) | Arduino yazar | Gerilim bölücü ile (5V→3.3V) |
| A4 (SDA) | MPU-6050 SDA | I2C | Henüz bağlanmadı |
| A5 (SCL) | MPU-6050 SCL | I2C | Henüz bağlanmadı |

### NodeMCU V3

| NodeMCU Pin | GPIO | Bağlantı |
|-------------|------|----------|
| D6 | GPIO12 | Arduino D5'ten gelir (SoftwareSerial RX) |
| D7 | GPIO13 | Arduino D4'e gider (SoftwareSerial TX) |
| TX/RX/D8 | — | DOKUNMA! Boot sorunları |

### HM-11

| HM-11 Pin | Bağlantı |
|-----------|----------|
| VCC | Arduino 3.3V |
| GND | Ortak toprak |
| UART_TX | Arduino D2 (doğrudan) |
| UART_RX | Arduino D3 (gerilim bölücü üzerinden) |

---

## Gerilim Bölücü

R1: 1x 220Ω, R2: 2x 220Ω seri = 440Ω → 5V × (440/660) ≈ 3.33V
İki köprü: Sütun 15 (HM-11) ve Sütun 25 (NodeMCU)

---