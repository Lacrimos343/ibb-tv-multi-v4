# План перевірок v4 (PASS / FAIL / NOT TESTED)

Жодну позицію не позначати PASS без лога, відео або вимірювання. Колонка «Доказ» — файл логу або запис.

| № | Перевірка | Як | Результат | Доказ |
|---|---|---|---|---|
| A1 | Після reset усі 5 реле OFF | мультиметр на 5 DC-IN, USB відключено/підключено | NOT TESTED | |
| A2 | `SELECT 0` подає напругу тільки на канал 0 | мультиметр на 5 виходах | NOT TESTED | |
| A3 | `OFF` знімає напругу з усіх 5, BT лишається на зв'язку | мультиметр + телефон | NOT TESTED | |
| A4 | Перемикання без `ESP.restart()` | лог `BOOT` не з'являється після `SELECT` | NOT TESTED | |
| P1 | Діагностика всіх VTX: у журналі `PRB result` для кожного, `line=` і `tramp=/sa=` | «ДІАГНОСТИКА ВСІХ VTX», журнал | NOT TESTED | |
| P2 | Те, що VTX відповів, відповідає таблиці протоколів (SPOT/BLITZ/3.3G — Tramp; MAX SOLO/T67 — SmartAudio) | `PRB result` | NOT TESTED | |
| B1 | SPOT (Tramp): `v` читається після `SELECT 0` | лог RAW TX/RX, `RES ... CONFIG_CONFIRMED` | NOT TESTED | |
| B2 | SPOT: `FREQ 4350` змінює реальну частоту | `RES OK readback=4350` + спектроаналізатор або частотомір | NOT TESTED | |
| B3 | SPOT: `FREQ` з невірним readback дає FAIL | перевірка логіки (підмінити значення в тесті) | NOT TESTED | |
| B4 | SPOT: `POWER 14` дає readback=14 | лог | NOT TESTED | |
| B5 | SPOT: RF-потужність вимірена окремо | вимірювач потужності | NOT TESTED | |
| B6 | SPOT: `PIT` дає PIT_CONFIRMED_BY_DEVICE | лог | NOT TESTED | |
| C1 | BLITZ 1.2G (Tramp): ті самі B1–B4 | лог | NOT TESTED | |
| C2 | RUSH 3.3G (Tramp): ті самі B1–B4 | лог | NOT TESTED | |
| D1 | RUSH MAX SOLO 5.8G (SmartAudio): кадр/CRC за TBS rev08 | логічний аналізатор або лог RAW SA | NOT TESTED | |
| D2 | PEAK THOR T67 (SmartAudio): кадр/CRC за TBS rev08 | те саме | NOT TESTED | |
| E1 | Відео: CVBS на одному VTX (1 В p-p, стабільний sync) | осцилограф на GPIO25 і VIDEO IN | NOT TESTED | |
| E2 | Відео: CVBS на п'яти входах (без буфера) | осцилограф, порівняння з E1 | NOT TESTED | |
| F1 | Android: п'ять карток на 360×800, 412×915, 430×932 без обрізання | скріншоти | NOT TESTED | |
| F2 | Android: Bluetooth перепідключення після обриву | відключити BT, дивитися журнал | NOT TESTED | |
| F3 | Android: рівні потужності показуються тільки після `OK` readback | UI | NOT TESTED | |
| F4 | APK зібрано (Gradle) | `./gradlew assembleDebug` | NOT TESTED | |
