## Donanım Kısıtlamaları

1. NodeMCU TX (GPIO1) ve D8 (GPIO15) KULLANILMAZ — boot kilitlenmesi
2. NodeMCU'ya kod yükleme: GND, D7, D6 kablolarını SÖK → yükle → geri tak → RST
3. Arduino D0/D1 KULLANILMAZ — USB çakışması
4. SoftwareSerial aynı anda tek port dinler — listen() ile seçilir
5. HM-11'e println() DEĞİL print() kullanılır — \r\n AT komutunu bozar
6. CH340 sürücüsü v3.5 (2019) kullanılmalı — v3.8 PermissionError verir
7. NodeMCU SoftwareSerial baud rate -> 115200
8. Arduino Uno R3 baud rate -> 9600