# План перевірок v4 (PASS / FAIL / NOT TESTED)

Жодну позицію не позначати PASS без лога, відео або вимірювання. Колонка «Доказ» — файл логу або запис.

| № | Перевірка | Як | Результат | Доказ |
|---|---|---|---|---|
| A1 | Після reset усі 5 реле OFF | мультиметр на 5 DC-IN, USB відключено/підключено | NOT TESTED | |
| A2 | `SELECT 0` подає напругу тільки на канал 0 | мультиметр на 5 виходах | NOT TESTED | |
| A3 | `OFF` знімає напругу з усіх 5, BT лишається на зв'язку | мультиметр + телефон | NOT TESTED | |
| A4 | Перемикання без `ESP.restart()` | лог `BOOT` не з'являється після `SELECT` | NOT TESTED | |
| P1 | Діагностика всіх VTX: у журналі `PRB result` для кожного, `line=` і `tramp=/sa=` | «ДІАГНОСТИКА ВСІХ VTX», журнал | PASS (4 з 5) | PRB result для SPOT/MAX SOLO/BLITZ/3.3G; T67 — no_reply_any_protocol, line=FLOATING; стенд 2026-12-02, fw 4.1.3 |
| P2 | Те, що VTX відповів, відповідає таблиці протоколів (SPOT/BLITZ/3.3G — Tramp; MAX SOLO/T67 — SmartAudio) | `PRB result` | PASS (4 з 5) | SPOT/BLITZ/3.3G — Tramp, MAX SOLO — SmartAudio; T67 не відповів; стенд 2026-12-02, fw 4.1.3 |
| B1 | SPOT (Tramp): `v` читається після `SELECT 0` | лог RAW TX/RX, `RES ... CONFIG_CONFIRMED` | PASS | SPOT: `v` читається; стенд 2026-12-02, fw 4.1.3 |
| B2 | SPOT: `FREQ 4350` змінює реальну частоту | `RES OK readback=4350` + спектроаналізатор або частотомір | PASS (readback) | FREQ 4800/4801/4805/4810 → readback збігся; RF спектр не міряли |
| B3 | SPOT: `FREQ` з невірним readback дає FAIL | перевірка логіки (підмінити значення в тесті) | PASS | реальний 3.3G: позасітчаста частота давала `FAIL readback_mismatch` (VTX мовчки ігнорував); тепер fw 4.1.3 відхиляє її до відправки (`freq_not_on_vtx_grid`) |
| B4 | SPOT: `POWER 14` дає readback=14 | лог | PASS (readback) | SPOT: POWER код підтверджено VTX; RF-потужність не міряли |
| B5 | SPOT: RF-потужність вимірена окремо | вимірювач потужності | NOT TESTED | |
| B6 | SPOT: `PIT` дає PIT_CONFIRMED_BY_DEVICE | лог | NOT TESTED | T67: `PIT` надсилається, але біт PIT у відповіді не змінюється → PIT_REQUESTED_UNVERIFIED (чесний статус) |
| C1 | BLITZ 1.2G (Tramp): ті самі B1–B4 | лог | PASS (readback) | BLITZ: FREQ 1240/1200/1280/1360, POWER 400, PIT/UNPIT підтверджено; приймає лише 1080+40n |
| C2 | RUSH 3.3G (Tramp): ті самі B1–B4 | лог | PASS (readback) | 3.3G: діапазон 3330–3470, FREQ 3330/3410, POWER 200 підтверджено; сітка 3330+20n |
| D1 | RUSH MAX SOLO 5.8G (SmartAudio): кадр/CRC за TBS rev08 | логічний аналізатор або лог RAW SA | PASS (readback) | MAX SOLO: канал/частота і потужність підтверджено (лінк sa-n-pp); RF не міряли |
| D2 | PEAK THOR T67 (SmartAudio): кадр/CRC за TBS rev08 | те саме | PASS (readback) | T67 мовчав через відпаяний дріт DATA; після пропаювання: SmartAudio v2, лінк sa-n-od, канали 0/8/16/24/32/55 і потужність 0–3 підтверджено readback (15 з 15 команд у серії на fw 4.1.5, 5 з них — після автоповтору SET). Частота у відповіді T67 завжди 5865 — істина лише в номері каналу |
| E1 | Відео: CVBS на одному VTX (1 В p-p, стабільний sync) | осцилограф на GPIO25 і VIDEO IN | NOT TESTED | |
| E2 | Відео: CVBS на п'яти входах (без буфера) | осцилограф, порівняння з E1 | NOT TESTED | |
| F1 | Android: п'ять карток на 360×800, 412×915, 430×932 без обрізання | скріншоти | NOT TESTED | |
| F2 | Android: Bluetooth перепідключення після обриву | відключити BT, дивитися журнал | NOT TESTED | |
| F3 | Android: рівні потужності показуються тільки після `OK` readback | UI | NOT TESTED | |
| F4 | APK зібрано (Gradle) | `./gradlew assembleDebug` | NOT TESTED | |

Примітка: «PASS (readback)» = підтверджено відповіддю самого VTX; радіочастотний вихід (спектр, потужність) і відео на цьому стенді не вимірювались.
