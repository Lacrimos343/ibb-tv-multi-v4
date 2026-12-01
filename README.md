# IBB TV Multi VTX v4 (чернетка)

Контролер п'яти аналогових FPV-передавачів: ESP32-D0WD-V3 + п'ять силових реле + Android-застосунок (Bluetooth Classic SPP).

**Статус: НОВИЙ КАРКАС. Нічого не перевірено на залізі.** Вихідники v3.9 втрачено, код написано заново за:
- `HARDWARE_MAP_UA.md` (GPIO, реле active LOW),
- перевіреним 16-байтним Tramp із `IBB_TV_SPOT_CINEMA_HUD_v2_2.ino` (SPOT).

## Структура
- `firmware/IBB_TV_MULTI_V4/IBB_TV_MULTI_V4.ino` — прошивка ESP32 (Arduino ESP32 core 2.0.14, Partition: Huge APP).
- `android/` — застосунок Kotlin + Jetpack Compose (minSdk 26, targetSdk 35).
- `docs/TEST_PLAN.md` — план перевірок з колонками PASS / FAIL / NOT TESTED.

## Що вже є
- Реле: усі OFF при старті та при `OFF`; вибір одного VTX за раз; `SELECT` без `ESP.restart()`.
- Tramp: кадр 16 байт, checksum, readback `v` після `F`, `P`, `I`. Стан береться з readback, а не з ACK.
- SmartAudio: кадр і CRC за описом TBS rev08, але **не перевірено**. Відповідь позначається `UNVERIFIED`.
- Стани: `POWER_OFF`, `POWER_ON_DATA_UNVERIFIED`, `CONFIG_CONFIRMED`, `PIT_REQUESTED_UNVERIFIED`, `PIT_CONFIRMED_BY_DEVICE`, `ERROR`.
- Android: п'ять карток VTX на одному екрані, частота з перевіркою діапазону, рівні потужності показуються тільки після підтвердження readback, журнал.

## Чого немає (свідомо)
- Відеовихід NTSC з GPIO25. Керування спершу, відео після осцилографа. Бібліотека композитного відео в цьому файлі не підключена.
- Перевірки SmartAudio: кадр, CRC і розбір відповіді потрібно звірити з TBS rev08 і зняти логом на столі.
- Збірка Android: у цьому середовищі немає Android SDK, тому APK не зібрано.
- Міграція з v3.9 (конфіг/NVS) — не потрібна, почато з нуля.

## Протокол (USB Serial 115200 та Bluetooth SPP `IBB-TV-MULTI`)
```
#1 HELLO
#2 SELECT 0          (0..4, -1 — жодного)
#3 FREQ 4350         (MHz; діапазон залежить від VTX)
#4 POWER 14          (raw; НЕ мВт)
#5 PIT
#6 OFF               (знімає живлення з усіх 5)
#7 STATE
```
Відповіді: `EVT #id ACCEPTED`, `RES #id OK|FAIL|UNVERIFIED ...`, `STATE sel=.. pw=.. st=.. freq=.. raw=.. pit=.. relays=..`, `RAW TX|RX <proto> <hex>`.

## Прошивка
1. Arduino IDE 2.x, ESP32 core **2.0.14**. Board: ESP32 Dev Module, Flash 4 MB, Partition Scheme: **Huge APP (3MB No OTA)**.
2. Відкрити `IBB_TV_MULTI_V4.ino`, компілювати й записувати на COM16.
3. Перед записом зроби дамп поточної прошивки:
   `esptool.py --port COM16 read_flash 0 0x400000 v39_backup.bin`
4. Монітор порту 115200, очікувати `BOOT fw=4.0.0-draft all_relays=OFF`.

## Безпека
- Перший запуск: без VTX на платі. Мультиметром переконатися, що жоден вихід реле не має напруги. Потім `SELECT 0` і напруга тільки на першому DC-IN.
- Не живити VTX від 3V3 ESP32. Рівні DATA — 3.3 В, з 5 В не підключати.
- Не вмикати MAX без охолодження і навантаження (антена або 50 Ω).

## Відео (NTSC на GPIO25)

- Бібліотека: `libraries/ESP_8_BIT_composite/` (копія Roger-random/ESP_8_BIT_composite з патчем IBB: один кадровий буфер). Скопіювати папку в `Documents\Arduino\libraries\ESP_8_BIT_composite`.
- Arduino-ESP32 core **2.0.14** (інакше прошивка не збереться — `#error` у скетчі).
- Тестовий екран показує стан VTX, readback частоти/RAW і реле. RF-потужність у відео позначається як unmeasured.
- Під час обміну з VTX (Tramp/SmartAudio) переривання вимикаються, відео на час обміну завмирає.
- Статус: **не перевірено на залізі**.
