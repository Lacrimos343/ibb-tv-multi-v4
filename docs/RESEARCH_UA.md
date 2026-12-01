# Що відомо про керування цими VTX (дослідження, 2026-12-02)

Нижче лише те, що знайдено в джерелах; кожен пункт має посилання. Те, що не підтверджено, позначено окремо.

## IRC Tramp (SPOT, BLITZ?, RUSHFPV 3.3G)
- UART 9600 8N1, 16-байтний кадр `0F cmd lo hi … sum 00`; `sum` — сума байтів 1..13. Запити `r` (діапазон частот і макс. потужність), `v` (частота, налаштована потужність, pit), `s` (температура); команди `F`, `P`, `I` відповіді НЕ мають — результат перевіряють запитом `v`. Мінімум 200 мс між запитами. Betaflight сам ініціалізує VTX запитом `r`.
- Відповідь на `v`: байти 2-3 частота, 4-5 налаштована потужність, 7 pit, 8-9 фактична потужність (її ми тепер показуємо як `rpt`). Ехо запиту має нульову частоту — ігнорується.
- Лінія одна на обидва напрямки (half-duplex). Betaflight використовує open-drain з підтяжкою вгору; якщо на вході VTX є підтяжка до землі, open-drain не дає логічної 1 — тому прошивка 4.1 пробує і push-pull.
- RushFPV 3.3G 2W: Tramp; BAND-A 3330–3470, BAND-B 3170–3310 (різні апаратні моделі); потужність у мВт: 25/200/1000/2000 (yohorc.com).
- 1.2/1.3 ГГц (Matek VTX-1G3SE і подібні): «Tramp protocol variant for 1.3G»; частоти 1080,1120,…,1360 (+1258); потужність 0 (pit) / 25 / 200 / 800 мВт; INAV підтримав це лише PR #7949 (потрібен `vtx_frequency_group = FREQUENCYGROUP_1G3`). Деталі «варіанта» ніде не описані — тому для BLITZ прошивка не покладається на таблицю і перевіряє обидва протоколи в діагностиці.

## SmartAudio (RUSH MAX SOLO, PEAK THOR T67)
- UART 4800 8N2, одна лінія, кадр `AA 55 cmd len payload crc8` (CRC8 poly 0xD5). Версії v1/v2/v2.1 відрізняються кодуванням потужності: v1 — значення, v2 — індекс, v2.1 — dBm (`0x80|dBm` у команді). Відповідь-приклад v2.1 з ArduPilot: `AA 55 11 0D 00 00 06 16 E9 07 04 00 0E 17 1B 1D F3` (довжина включає CRC; рівні 14/23/27/29 dBm).
- Практичні відхилення (VTXControl, ArduPilot): клони шлють ведучі сміттєві байти і неправильний CRC; деякі VTX відповідають з 1 стоп-бітом; відповідь приходить через 200–400 мс, інколи до 1 с; рівень «1» у деяких VTX лише ≈1.5 В — нижче порога ESP32 (див. нижче).
- PEAK THOR T67: 6110–7210 МГц, 64 канали, діапазони A,B,E,F,R,P,H,U, SmartAudio, режим FACTORY — керується ІНДЕКСОМ каналу, а не частотою; потужність 25/200/500/1000/3000 мВт (PX4 docs). Статус PIT у T67 ненадійний.
- Betaflight: при FACTORY шлеться індекс band/channel; при вимкненому — точна частота.

## Що це означає для залізa
1. Якщо після `ДІАГНОСТИКА` лінія «HELD_LOW» і VTX мовчить — на вході VTX підтяжка до землі (або дріт іде тільки на RX-пад). Команди туди йдуть (push-pull), але прочитати стан без окремого дроту від TX-пада VTX неможливо.
2. Якщо SmartAudio-VTX не відповідає на жоден варіант полярності, але лінія «HELD_HIGH» — перевірте рівень: ESP32 розпізнає «1» від ≈2.5 В; VTX з рівнем 1.5 В потребує підтяжки 3.3 В (резистор ≈4.7 кОм між DATA і 3V3) або компаратора.
3. Реальна RF-потужність і частота по Tramp/SmartAudio не вимірюються — це лише регістри VTX. Для остаточної перевірки потрібен приймач/спектроаналізатор.

## Джерела
- Matek VTX-1G3SE (Tramp variant 1.3G): https://www.readymaderc.com/products/details/matek-800mw-13ghz-vtx-se-usa , https://manuals.plus/ae/1005003353962071
- INAV PR #7949 «Matek 1G3SE control via IRC Tramp»: https://github.com/iNavFlight/inav/pull/7949 ; issue #7469: https://github.com/iNavFlight/inav/issues/7469
- PX4 docs, Analog Video Transmitters (PEAK THOR T67, SmartAudio v1/v2 — індекси): https://docs.px4.io/main/en/vtx/index
- Betaflight VTX / VTX tables: https://betaflight.com/docs/wiki/guides/current/VTX , https://oscarliang.com/smartaudio-tramp-vtx-control-vtxtables/ , https://brushlesswhoop.com/betaflight-vtx-tables/
- RushFPV 3.3G 2W: https://yohorc.com/product/rushfpv-3-3ghz-2w-vtx/
- RandyReover/VTXControl (SmartAudio/Tramp на мікроконтролері, нюанси клонів), ArduPilot SmartAudio thread, ELRS Serial VTX — отримано під час попередніх запитів.
