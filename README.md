# 🛡️ SoloSafe Firmware — Deprem/Afet Sarsıntı Algılama ve Kurtarma Beacon'ı

![Board](https://img.shields.io/badge/board-ESP32--C3%20SuperMini-blue.svg)
![Framework](https://img.shields.io/badge/framework-Arduino-00979D.svg)
![Sensor](https://img.shields.io/badge/sensor-MPU--6050-orange.svg)
![BLE](https://img.shields.io/badge/BLE-NimBLE-lightgrey.svg)

## Genel Bakış

SoloSafe, bir mekânda/kişide sabit duran ve **deprem/yıkım gibi şiddetli
sarsıntıları** algılayan bir cihazın donanım yazılımıdır. Amaç sadece
sahibini uyarmak değil — afet sonrası sahada **arama-kurtarma ekiplerinin
cihazı fiziksel olarak bulmasını** sağlamak.

Cihaz sarsıntıyı algıladığında iki kanaldan aynı anda haber verir:

- **WiFi/HTTP → backend:** ağ varsa alarmı anında kaydettirir, cihaz
  sahibine gerçek zamanlı bildirim gider (ağ yoksa alarm kuyruğa alınır,
  bağlantı gelince gönderilir).
- **BLE broadcast → yakın çevre:** ağ olsun olmasın, sarsıntı şiddeti ve
  cihaz kimliği sürekli yayınlanır. Afet bölgesinde internet genelde
  çöktüğü için asıl kritik kanal budur: sahadaki arama-kurtarma ekibi,
  mobil uygulamayla bu yayını dinleyip önceden indirdiği
  sahip/adres/erişim bilgileriyle eşleştirerek **kimin nerede olduğunu**
  tespit eder.

Bu repo yalnızca donanım tarafını (firmware) içerir.

## Ekosistemdeki Yeri

SoloSafe üç ayrı repoda geliştiriliyor:

| Repo | Görev | Durum |
|---|---|---|
| **solosafe-firmware** (bu repo) | Sarsıntı algılama, BLE yayını, backend'e alarm/heartbeat | ESP32-C3 üzerinde çalışıyor |
| [`solosafe-backend`](https://github.com/mlhonbasi/solosafe-backend) | ASP.NET Core API (Clean Architecture + CQRS/MediatR) — kimlik doğrulama, cihaz kaydı/provisioning/heartbeat, alarm kaydı, SignalR ile gerçek zamanlı bildirim | Auth/Devices/Alarms uçları ve SignalR çalışıyor; konum bazlı "yakındaki cihazlar" sorgusu henüz yok |
| [`solosafe-mobile`](https://github.com/mlhonbasi/solosafe-mobile) | Expo/React Native — cihaz sahibi, arama-kurtarma ve teknik ekip için rol bazlı ekranlar; bu firmware'in BLE yayınını okuyan tarama ekranı | Auth/cihaz/alarm akışları çalışıyor |

Sistemde üç kullanıcı rolü var: **DeviceOwner** (cihaz sahibi),
**SearchAndRescue** (arama-kurtarma ekibi) ve **TechnicalTeam**. Hedeflenen
tam akış: arama-kurtarma ekibi sahaya gitmeden önce bölgedeki kayıtlı
cihazları (sahip/adres/erişim notuyla) indirir; sahada ağ koptuğunda bu
firmware'in yaydığı BLE paketini telefonla dinleyip cihaz kimliğini
önceden indirdiği kayıtla eşleştirerek kimin nerede olduğunu tespit eder.
Bu eşleştirmeyi besleyecek backend sorgusu (konuma göre yakındaki cihazlar)
henüz geliştirilmedi; bu firmware'in üstüne düşen kısım — cihaz kimliğini
BLE yayınına gömmek — zaten uygulandı (bkz. aşağıdaki BLE Yayın Formatı).

## İçindekiler

- [Nasıl Çalışır](#nasıl-çalışır)
- [BLE Yayın Formatı](#ble-yayın-formatı)
- [Donanım](#donanım)
- [Proje Yapısı](#proje-yapısı)
- [Seri Port Komutları](#seri-port-komutları)
- [Teknoloji Yığını](#teknoloji-yığını)
- [Kurulum ve Yükleme](#kurulum-ve-yükleme)
- [Legacy (3 Kartlı Prototip)](#legacy-3-kartlı-prototip)
- [Durum](#durum)

## Nasıl Çalışır

1. **Sarsıntı algılama** — MPU-6050'den 10 Hz'de ivme okunur; yerçekiminden
   sapma (`delta`) **3.0 m/s²** eşiğini **3 ardışık örnekte** (300 ms) aşarsa
   alarm tetiklenir.
2. **Alarm tetiklendiğinde:**
   - BLE advertising verisi güncellenir — custom bir Service UUID (`0xFFC1`)
     altında **Service Data** olarak sarsıntı şiddeti, alarm bayrağı,
     batarya seviyesi ve cihaz kimliği yayınlanır; alarm süresince en
     yüksek şiddet (peak) yayında tutulur. Bu format bilinçli olarak
     **iBeacon değildir** — ilk prototipteki HM-11 modülü Apple company
     ID'li iBeacon paketi yayınlıyordu, modern Samsung Android (One UI
     14+) bunu üçüncü parti uygulamalara denylist ile filtreliyor; ESP32-C3
     geçişiyle Apple company ID içermeyen bu custom formata geçildi.
   - Backend'e `POST /api/alarms` ile HTTP isteği atılır (JWT ile).
   - Alarm **30 saniye** aktif kalır, ardından otomatik söner; yeni alarm
     için **5 saniyelik cooldown** vardır.
3. **Offline kuyruk** — backend'e ulaşılamazsa alarm 10 kayıtlık dairesel bir
   kuyruğa (`RAM`, enerji kesilirse silinir) eklenir; WiFi/backend tekrar
   erişilebilir olduğunda 10 saniyede bir kuyruk boşaltılmaya çalışılır.
4. **Heartbeat** — cihaz sağlıklıyken 30 saniyede bir `POST /api/devices/{guid}/heartbeat`
   ile batarya seviyesi ve alarm durumu backend'e bildirilir.
5. **WiFi** — bloklamayan bir state machine (`WIFI_NONE → CONNECTING → CONNECTED / RETRY_WAIT`)
   ile yönetilir; bağlantı koparsa 5 saniyede bir otomatik yeniden dener.

## BLE Yayın Formatı

Cihaz, standart BLE advertising içinde custom bir Service UUID (`0xFFC1`)
altında Service Data yayınlar; Apple company ID içermez (bkz. yukarıdaki
iBeacon notu). `updateBleAdvertisement()` fonksiyonunun ürettiği payload:

| Offset | Uzunluk | İçerik |
|---|---|---|
| 0–1 | 2 byte | Major (big-endian) — sarsıntı deltası (m/s²) × 100 |
| 2 | 1 byte | Flags — bit 0: alarm aktif (1) / idle (0) |
| 3 | 1 byte | Batarya — 0-100 |
| 4+ | N byte | `DEVICE_ID` (ASCII, örn. `SS-DEV-001`) |

Idle durumda Major = `0x0001` (zorunlu baseline), Flags = `0x00`. Scan
Response'ta cihaz adı her zaman `"SoloSafe"` yayınlanır (tüm cihazlarda
aynı) — cihazları birbirinden ayıran, Service Data içindeki `DEVICE_ID`'dir.

## Donanım

| Bileşen | Not |
|---|---|
| **ESP32-C3 SuperMini** | Ana kart — WiFi + BLE tek çip üzerinde |
| **MPU-6050** | I2C ivmeölçer/jiroskop — `SDA=GPIO6`, `SCL=GPIO7` |

Cihaz kimliği ve oturum, backend'in verdiği bir **JWT**'nin NVS'e (ESP32
`Preferences` API, `solosafe` namespace) yazılmasıyla sağlanır; token'ın
`sub` claim'i cihazın backend'deki GUID'i olarak kullanılır (JWT imza
doğrulaması backend'de yapılır, cihaz sadece payload'ı okur).

## Proje Yapısı

```
solosafe-firmware/
├── esp32-c3-main/
│   ├── esp32-c3-main.ino       # Güncel firmware (ESP32-C3 + MPU-6050 + NimBLE)
│   ├── secrets.h.example       # WiFi/API/Device ID şablonu (secrets.h olarak kopyalanır)
│   └── secrets.h               # Gerçek bilgiler — gitignore'da, commit edilmez
└── legacy/
    ├── arduino-master/         # Eski 3 kartlı prototipin Arduino Uno tarafı
    ├── nodemcu-slave/          # Eski prototipin NodeMCU (WiFi/API) tarafı
    └── docs/                   # Pin haritası ve donanım kısıtlamaları notları
```

## Seri Port Komutları

Firmware, 115200 baud'da seri porttan basit komutlar kabul eder:

| Komut | Ne yapar |
|---|---|
| `PROVISION:<jwt-token>` | Token'ı NVS'e yazar ve cihazı yeniden başlatır |
| `WIPE` | NVS'i temizler (token silinir), yeniden başlatır |
| `STATUS` | Provisioning, WiFi, token, alarm ve kuyruk durumunu yazdırır |
| `DISCONNECT` | WiFi'ı manuel olarak keser (SSID ayarı korunur) |
| `RECONNECT` | Manuel kesintiyi kaldırıp yeniden bağlanmayı tetikler |

## Teknoloji Yığını

- **Arduino framework** (ESP32 core) — `Wire`, `WiFi`, `HTTPClient`, `Preferences`
- **NimBLE-Arduino** — düşük bellekli BLE advertising/GATT yığını
- **ArduinoJson** — heartbeat/alarm istek gövdeleri ve JWT payload parse'ı
- Elle yazılmış minimal bir **Base64 decode** ile JWT `sub` claim'i okunur
  (imza doğrulama yok — güven backend'e ait)

## Kurulum ve Yükleme

1. Arduino IDE'de **ESP32 board paketi** ve **NimBLE-Arduino**, **ArduinoJson**
   kütüphanelerini kurun.
2. `esp32-c3-main/secrets.h.example` dosyasını `secrets.h` olarak kopyalayıp
   kendi WiFi ve backend bilgilerinizi girin:

   ```cpp
   #define SECRET_WIFI_SSID     "..."
   #define SECRET_WIFI_PASSWORD "..."
   #define SECRET_API_HOST      "..."
   #define SECRET_API_PORT      5000
   #define SECRET_DEVICE_ID     "..."
   ```

3. Board olarak **ESP32C3 Dev Module** seçip `esp32-c3-main.ino`'yu yükleyin.
4. Seri monitörden (115200 baud) `PROVISION:<jwt-token>` komutuyla cihazı
   backend'den alınan bir token ile provision edin.

## Legacy (3 Kartlı Prototip)

`legacy/` klasörü, ESP32-C3'e geçilmeden önceki ilk prototipi belgeler:
**Arduino Uno** (MPU-6050 okuma + karar mantığı) + **NodeMCU** (WiFi/API) +
**HM-11** (BLE modülü), üç kart arasında SoftwareSerial ile haberleşiyordu.
Tek çipli ESP32-C3 çözümüne geçilmesiyle bu tasarım terk edildi; kod ve
donanım notları (`docs/pin-map.md`, `docs/hardware-notes.md`) yalnızca
referans amacıyla saklanıyor, aktif geliştirme görmüyor.

## Durum

Bu firmware'in kapsamındaki her şey çalışır durumda: provisioning, sarsıntı
algılama, cihaz kimlikli BLE yayını, backend'e heartbeat/alarm ve offline
kuyruk. Ekosistemin geri kalanında SAR "yakındaki cihazlar" akışı (backend
sorgusu + mobile eşleştirme ekranı) henüz tamamlanmadı — bkz.
[Ekosistemdeki Yeri](#ekosistemdeki-yeri).
