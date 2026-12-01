# ESP_8_BIT_composite — копія для IBB TV Multi v4

Основа: https://github.com/Roger-random/ESP_8_BIT_composite (MIT, Roger Cheng; генератор SEGA/ESP_8_BIT by Peter Barrett).

Зміни IBB (лише два місця в `ESP_8_BIT_composite.cpp`):
1. `begin()`: другий кадровий буфер = перший (`_bufferB = _bufferA`). Економія ~60 KB RAM, щоб Bluetooth працював разом з відео.
2. Деструктор: не звільняє той самий буфер двічі.

Вимоги: Arduino-ESP32 core **2.0.14** (бібліотека використовує IDF 4.4 API: `driver/dac.h`, `rtc_clk_apll_enable`). На core 3.x не збереться.
Залежність: Adafruit GFX Library.

Встановлення: скопіювати папку `ESP_8_BIT_composite` у `Documents\Arduino\libraries\` і перезапустити Arduino IDE.
