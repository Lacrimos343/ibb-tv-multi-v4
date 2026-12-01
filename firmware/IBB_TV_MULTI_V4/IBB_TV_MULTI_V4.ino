/*
 * IBB TV MULTI VTX v4 — контролер 5 аналогових VTX
 * Плата: ESP32-D0WD-V3, 4 MB Flash, Arduino ESP32 core 2.0.14, Partition: Huge APP (3MB No OTA)
 *
 * СТАТУС: НЕ ПЕРЕВІРЕНО НА ЗАЛІЗІ.
 *   - Вихідники v3.9 у роботі НЕ збережено, цей код написано заново.
 *   - Tramp (IRC) реалізовано за старим перевіреним SPOT-кодом (16 байт, 9600 8N1).
 *   - SmartAudio: кадр і CRC ЗА ОПИСОМ TBS rev08 — НЕ ПЕРЕВІРЕНО; readback SmartAudio позначається UNVERIFIED.
 *   - NTSC-відео: ESP_8_BIT_composite (локальна копія з libraries/, патч IBB: один буфер).
 *     Вимагає Arduino-ESP32 core 2.0.14. Під час обміну з VTX переривання вимикаються,
 *     тому відео на короткий час «завмирає» (до ~20 мс на одну команду).
 *
 * ПРАВИЛО: ACK від ESP32 означає лише «команду прийнято». Фактичний стан дає RES ... після readback.
 *
 * Протокол (рядки, завершені \n; USB Serial 115200 і Bluetooth SPP):
 *   #<id> HELLO
 *   #<id> SELECT <0..4|-1>     -1 = жодного
 *   #<id> FREQ <MHz>           Tramp: F + readback 'v'
 *   #<id> POWER <raw>          Tramp: P + readback; значення raw НЕ є мВт
 *   #<id> PIT | UNPIT          PIT вкл/викл + readback
 *   #<id> INFO                 повторно опитати VTX (Tramp r+v, SmartAudio Get Settings)
 *   #<id> OFF                  знімає живлення з усіх 5 VTX (реле OFF)
 *   #<id> STATE
 *
 * Відповіді:
 *   EVT #<id> ACCEPTED
 *   RES #<id> OK|FAIL|UNVERIFIED state=<STATE> <деталі> ms=<час>
 *   STATE sel=.. pw=.. st=.. freq=.. raw=.. pit=.. relays=..
 *   RAW <dir> <proto> <hex...>   (діагностика)
 */

#include <Arduino.h>
#include <BluetoothSerial.h>
#include <string.h>
#include "driver/gpio.h"

#define VIDEO_ENABLED 1   // ДІАГНОСТИКА: 1 = NTSC, у логу буде [MEM] — 0 = лише Bluetooth/реле (працює)

#if VIDEO_ENABLED
#if ESP_ARDUINO_VERSION_MAJOR != 2
#error "IBB TV Multi v4: відео потребує Arduino-ESP32 core 2.0.x (перевірено 2.0.14). Встановіть 2.0.14 у Board Manager."
#endif
#include "ESP_8_BIT_GFX.h"   // ЛОКАЛЬНА копія в папці скетча (патч IBB: один буфер) — не залежить від libraries
#define VIDEO_TAG "video=NTSC_GPIO25"
#else
#define VIDEO_TAG "video=OFF"
#endif

#define FW_VERSION   "4.0.0-draft"
#define BT_NAME      "IBB-TV-MULTI"
#define N_VTX        5
#define BOOT_MS      1050      // зафіксовано в v3.9 як стартова пауза VTX; міняти лише з вимірами
#define RAW_LOG      1         // 1 = друкувати сирі кадри TX/RX
#define LINE_MAX     96

#define RELAY_ON     LOW       // active LOW за спостереженням власника (v3.5+)
#define RELAY_OFF    HIGH

// Оголошено на початку, бо Arduino IDE ставить прототипи функцій вище за решту коду.
struct SaInfo {
  uint8_t ver;        // 0=v1, 1=v2, 2=v2.1
  uint8_t ch, pow, mode;
  uint16_t freq;
  uint8_t dbm;        // лише v2.1
  uint8_t nLv;
  uint8_t lv[8];
};

struct LineTiming {
  uint32_t bitUs;
  uint8_t stopBits;
  bool inverted;     // true = SmartAudio: лінія в спокої LOW, старт-біт HIGH, біти інвертовані
};

enum Proto : uint8_t { PROTO_TRAMP = 0, PROTO_SMARTAUDIO = 1 };

// ---- Стани (окремі, за ТЗ). Не змішувати ACK із RF. ----
enum VtxState : uint8_t {
  ST_POWER_OFF = 0,
  ST_POWER_ON_DATA_UNVERIFIED,
  ST_CONFIG_CONFIRMED,
  ST_PIT_REQUESTED_UNVERIFIED,
  ST_PIT_CONFIRMED_BY_DEVICE,
  ST_ERROR
};

static const char* stateName(VtxState s) {
  switch (s) {
    case ST_POWER_OFF:                 return "POWER_OFF";
    case ST_POWER_ON_DATA_UNVERIFIED:  return "POWER_ON_DATA_UNVERIFIED";
    case ST_CONFIG_CONFIRMED:          return "CONFIG_CONFIRMED";
    case ST_PIT_REQUESTED_UNVERIFIED:  return "PIT_REQUESTED_UNVERIFIED";
    case ST_PIT_CONFIRMED_BY_DEVICE:   return "PIT_CONFIRMED_BY_DEVICE";
    default:                           return "ERROR";
  }
}

struct VtxCfg {
  const char* name;
  Proto proto;
  uint8_t dataPin;
  uint8_t relayPin;
  uint16_t freqMin;   // паспортний діапазон
  uint16_t freqMax;
  uint16_t hardMin;   // розширений діапазон для спроб (FREQ приймає його; результат підтверджує readback)
  uint16_t hardMax;
};

// Розведення з HARDWARE_MAP (v3.3+). Діапазони: паспортні (freqMin/Max) + розширені для спроб (hardMin/Max).
// Джерела: RushFPV 3.3G — 3300–3400 МГц, 8 кан.; 1.2G VTX — 1080–1360 МГц (1080/1120/…/1360);
// RUSH MAX SOLO — 48 кан. A/B/E/F/R/L, 5362–5945 МГц; Thor — SmartAudio, 5.8 ГГц.
static const VtxCfg VTX[N_VTX] = {
  {"SPOT DK1/DEC1 4.5G",   PROTO_TRAMP,        17, 18, 4200, 4996, 4000, 5100},
  {"RUSH MAX SOLO 5.8G",   PROTO_SMARTAUDIO,   16, 19, 5362, 5945, 5300, 5999},
  {"PEAK THOR T67",        PROTO_SMARTAUDIO,   32, 22, 6110, 7210, 6000, 7500},
  {"iFlight BLITZ 1.2G",   PROTO_TRAMP,        33, 23, 1080, 1360, 1000, 1400},
  {"RUSHFPV 3.3G",         PROTO_TRAMP,        21, 27, 3170, 3470, 3100, 3500},
};

// SmartAudio: керування каналом за ІНДЕКСОМ (команда 0x07), а не частотою.
// PEAK THOR T67: 64 каналів 6110–7210 МГц, бенди A,B,E,F,R,P,H,U по 8 (таблиця виробника / PX4 docs).
static const uint16_t T67_FREQ[64] = {
  6110,6130,6150,6170,6190,6210,6230,6250,  6270,6290,6310,6330,6350,6370,6390,6410,
  6430,6450,6470,6490,6510,6530,6550,6570,  6590,6610,6630,6650,6670,6690,6710,6730,
  6750,6770,6790,6810,6830,6850,6870,6890,  6910,6930,6950,6970,6990,7010,7030,7050,
  7070,7090,7110,7130,7150,7170,7190,7210,  6115,6265,6425,6585,6745,6905,7065,7185 };
// RUSH MAX SOLO / стандартна 5.8 ГГц таблиця TBS: A, B, E, F(Airwave), R(Race), L(LowRace) — 48 каналів.
static const uint16_t STD58_FREQ[48] = {
  5865,5845,5825,5805,5785,5765,5745,5725,  5733,5752,5771,5790,5809,5828,5847,5866,
  5705,5685,5665,5645,5885,5905,5925,5945,  5740,5760,5780,5800,5820,5840,5860,5880,
  5658,5695,5732,5769,5806,5843,5880,5917,  5621,5584,5547,5510,5473,5436,5399,5362 };
static int saChannelIndex(int vtx, uint16_t mhz) {
  if (vtx == 2) { for (int k = 0; k < 64; k++) if (T67_FREQ[k] == mhz) return k; }
  if (vtx == 1) { for (int k = 0; k < 48; k++) if (STD58_FREQ[k] == mhz) return k; }
  return -1;
}

struct VtxRuntime {
  bool powered;
  VtxState state;
  uint16_t freqMhz;      // останній ПІДТВЕРДЖЕНИЙ readback
  uint16_t powerRaw;     // останній ПІДТВЕРДЖЕНИЙ readback (Tramp: значення P; SmartAudio 2.1: dBm; v2: індекс)
  bool pit;
  uint8_t saVer;         // SmartAudio: 0=v1, 1=v2, 2=v2.1 (255 = невідомо)
  uint16_t rMin, rMax, rPow;   // Tramp 'r': діапазон частот і макс. потужність, що звітує сам VTX
  uint8_t nLv;           // SmartAudio 2.1: кількість рівнів потужності, які звітує VTX
  uint8_t lv[8];         // dBm рівні
};

static VtxRuntime rt[N_VTX];
static int8_t selected = -1;
static BluetoothSerial SerialBT;
static bool btConnected = false;

// ---------- Вивід ----------
static void emit(const char* s) {
  Serial.println(s);
  if (SerialBT.hasClient()) SerialBT.println(s);
}

static void emitf(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static void emitf(const char* fmt, ...) {
  char buf[220];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  emit(buf);
}

static void logRaw(const char* dir, const char* proto, const uint8_t* b, size_t n) {
#if RAW_LOG
  char line[220];
  int p = snprintf(line, sizeof(line), "RAW %s %s", dir, proto);
  for (size_t i = 0; i < n && p < (int)sizeof(line) - 4; i++) {
    p += snprintf(line + p, sizeof(line) - p, " %02X", b[i]);
  }
  emit(line);
#else
  (void)dir; (void)proto; (void)b; (void)n;
#endif
}

static void emitState() {
  char relays[N_VTX + 1];
  for (int i = 0; i < N_VTX; i++) relays[i] = rt[i].powered ? '1' : '0';
  relays[N_VTX] = 0;
  const char* st = (selected >= 0) ? stateName(rt[selected].state) : stateName(ST_POWER_OFF);
  emitf("STATE sel=%d pw=%d st=%s freq=%u raw=%u pit=%d relays=%s fw=%s",
        selected,
        (selected >= 0 && rt[selected].powered) ? 1 : 0,
        st,
        selected >= 0 ? rt[selected].freqMhz : 0,
        selected >= 0 ? rt[selected].powerRaw : 0,
        (selected >= 0 && rt[selected].pit) ? 1 : 0,
        relays, FW_VERSION);
  if (selected >= 0) {
    const VtxRuntime& r = rt[selected];
    char lv[64] = "";
    int p = 0;
    for (int k = 0; k < r.nLv && p < 56; k++) p += snprintf(lv + p, sizeof(lv) - p, k ? "/%u" : "%u", r.lv[k]);
    emitf("INFO sel=%d proto=%s sa_ver=%d rmin=%u rmax=%u rpow=%u lv=%s fmin=%u fmax=%u hmin=%u hmax=%u",
          selected, VTX[selected].proto == PROTO_TRAMP ? "TRAMP" : "SMARTAUDIO",
          r.saVer == 255 ? -1 : (int)r.saVer, r.rMin, r.rMax, r.rPow, p ? lv : "-",
          VTX[selected].freqMin, VTX[selected].freqMax, VTX[selected].hardMin, VTX[selected].hardMax);
  }
}

// ---------- Реле ----------
static void relaysAllOff() {
  for (int i = 0; i < N_VTX; i++) {
    digitalWrite(VTX[i].relayPin, RELAY_OFF);
    rt[i].powered = false;
    rt[i].state = ST_POWER_OFF;
    rt[i].pit = false;
  }
}

static void relaySet(int i, bool on) {
  digitalWrite(VTX[i].relayPin, on ? RELAY_ON : RELAY_OFF);
  rt[i].powered = on;
  if (!on) rt[i].state = ST_POWER_OFF;
}

// ---------- Одношинний обмін (bit-bang) ----------
// Tramp: 9600 8N1, спокій HIGH, open-drain + pull-up.
// SmartAudio: 4800 8N2, ІНВЕРТОВАНИЙ: спокій LOW, старт-біт HIGH (TBS rev09: «лінія має бути LOW перед кадром»).
static const LineTiming TRAMP_T = {104, 1, false};   // 9600 8N1
static const LineTiming SA_TN   = {208, 2, false};   // 4800 8N2, звичайний UART (idle HIGH) — як у Betaflight
static const LineTiming SA_TI   = {208, 2, true};    // 4800 8N2, інверсний (idle LOW) — запасний варіант
static int8_t saInv[N_VTX] = {-1, -1, -1, -1, -1}; // яка полярність відповіла: -1 невідомо, 0 звичайна, 1 інверсна

static inline void lvl(uint8_t pin, bool v) { digitalWrite(pin, v ? HIGH : LOW); }

static void lineTxImpl(uint8_t pin, const LineTiming& t, const uint8_t* buf, size_t n) {
  const bool idle = !t.inverted;                  // рівень спокою
  if (t.inverted) { pinMode(pin, OUTPUT); }
  else { pinMode(pin, OUTPUT_OPEN_DRAIN); gpio_pullup_en((gpio_num_t)pin); }
  lvl(pin, idle);
  delayMicroseconds(t.bitUs * 2);
  for (size_t i = 0; i < n; i++) {
    uint8_t b = buf[i];
    lvl(pin, !idle);                              // start bit
    delayMicroseconds(t.bitUs);
    for (int k = 0; k < 8; k++) {                 // LSB first
      bool bit = (b >> k) & 1;
      lvl(pin, t.inverted ? !bit : bit);
      delayMicroseconds(t.bitUs);
    }
    lvl(pin, idle);                               // stop bit(s)
    delayMicroseconds(t.bitUs * t.stopBits);
  }
  lvl(pin, idle);
  pinMode(pin, t.inverted ? INPUT_PULLDOWN : INPUT_PULLUP);
}

// Один байт: старт-біт чекаємо З УВІМКНЕНИМИ перериваннями (відео не страждає),
// переривання вимикаються лише на ~1-2 мс самого байта. Повертає -1 при таймауті.
static int lineRxByte(uint8_t pin, const LineTiming& t, uint32_t timeoutUs) {
  const bool idle = !t.inverted;
  uint32_t t0 = micros();
  while (digitalRead(pin) == (idle ? HIGH : LOW)) {
    if ((uint32_t)(micros() - t0) > timeoutUs) return -1;
  }
  noInterrupts();
  delayMicroseconds(t.bitUs + t.bitUs / 2);       // центр першого біта даних
  uint8_t b = 0;
  for (int k = 0; k < 8; k++) {
    bool bit = digitalRead(pin) ? true : false;
    if (t.inverted) bit = !bit;
    if (bit) b |= (1 << k);
    delayMicroseconds(t.bitUs);
  }
  delayMicroseconds(t.bitUs * t.stopBits - t.bitUs / 2);
  interrupts();
  return b;
}

static void lineTx(uint8_t pin, const LineTiming& t, const uint8_t* buf, size_t n) {
  noInterrupts();                                 // ISR відео руйнує тайминг біт
  lineTxImpl(pin, t, buf, n);
  interrupts();
}

// Читання n байт; false при таймауті.
static bool lineRx(uint8_t pin, const LineTiming& t, uint8_t* buf, size_t n, uint32_t timeoutMs) {
  pinMode(pin, t.inverted ? INPUT_PULLDOWN : INPUT_PULLUP);
  for (size_t i = 0; i < n; i++) {
    int b = lineRxByte(pin, t, i == 0 ? timeoutMs * 1000UL : 5000UL);
    if (b < 0) return false;
    buf[i] = (uint8_t)b;
  }
  return true;
}

// Потік: до maxN байт; перший байт — до firstMs, далі пауза > 3 мс = кінець. Повертає кількість.
static size_t lineRxStream(uint8_t pin, const LineTiming& t, uint8_t* buf, size_t maxN, uint32_t firstMs) {
  pinMode(pin, t.inverted ? INPUT_PULLDOWN : INPUT_PULLUP);
  size_t n = 0;
  while (n < maxN) {
    int b = lineRxByte(pin, t, n == 0 ? firstMs * 1000UL : 3000UL);
    if (b < 0) break;
    buf[n++] = (uint8_t)b;
  }
  return n;
}

// Діагностика лінії: рівень і кількість перепадів за ms мілісекунд (переривання увімкнені).
static void lineProbe(uint8_t pin, bool pullUp, uint32_t ms) {
  pinMode(pin, pullUp ? INPUT_PULLUP : INPUT_PULLDOWN);
  int first = digitalRead(pin), prev = first;
  uint32_t edges = 0, lows = 0, n = 0;
  uint32_t t0 = millis();
  while (millis() - t0 < ms) {
    int v = digitalRead(pin);
    if (v != prev) { edges++; prev = v; }
    if (!v) lows++;
    n++;
  }
  emitf("LINE pin=%u first=%d last=%d edges=%lu low%%=%lu", pin, first, prev,
        (unsigned long)edges, (unsigned long)(n ? lows * 100UL / n : 0));
}

// ---------- Tramp (IRC) ----------
static void trampBuild(uint8_t p[16], char op, uint16_t val) {
  memset(p, 0, 16);
  p[0] = 0x0F;
  p[1] = (uint8_t)op;
  p[2] = val & 0xFF;
  p[3] = (val >> 8) & 0xFF;
  uint8_t s = 0;
  for (int i = 1; i <= 13; i++) s += p[i];
  p[14] = s;
  p[15] = 0;
}

static bool trampValid(const uint8_t p[16]) {
  if (p[0] != 0x0F || p[15] != 0) return false;
  uint8_t s = 0;
  for (int i = 1; i <= 13; i++) s += p[i];
  return p[14] == s;
}

// Відправити команду і прочитати 16-байтову відповідь.
// Betaflight: VTX може відповісти ехо запиту (r/v/s з нульовою частотою) — такі кадри ігноруємо.
static bool trampExchange(int i, char op, uint16_t val, uint8_t rsp[16]) {
  uint8_t req[16];
  trampBuild(req, op, val);
  logRaw("TX", "TRAMP", req, 16);
  lineTx(VTX[i].dataPin, TRAMP_T, req, 16);
  // Слухаємо одразу, без паузи: потік до ~48 байт, далі шукаємо валідний кадр з потрібним op
  // (відповідь може йти після ехо запиту і з довільним зсувом).
  uint8_t buf[128];
  size_t n = lineRxStream(VTX[i].dataPin, TRAMP_T, buf, sizeof(buf), 120);
  logRaw("RX", "TRAMP", buf, n);
  if (n == 0 || (n >= 16 && buf[0] == 0 && buf[1] == 0)) lineProbe(VTX[i].dataPin, true, 25);
  bool found = false;
  for (size_t k = 0; k + 16 <= n; k++) {
    if (buf[k] == 0x0F && trampValid(buf + k) && buf[k + 1] == (uint8_t)op) {
      memcpy(rsp, buf + k, 16);
      found = true;                                // беремо останній валідний (не ехо)
    }
  }
  return found;
}

// readback 'v': частота, налаштована потужність (байти 4-5), pit (байт 7)
static bool trampReadback(int i, uint16_t* mhz, uint16_t* powerRaw, bool* pit) {
  for (int attempt = 0; attempt < 3; attempt++) {
    uint8_t r[16];
    if (trampExchange(i, 'v', 0, r) && r[1] == 'v') {
      uint16_t f = r[2] | (r[3] << 8);
      if (f == 0) { delay(40); continue; }        // ехо запиту
      *mhz = f;
      *powerRaw = r[4] | (r[5] << 8);
      *pit = (r[7] != 0);
      return true;
    }
    delay(40);
  }
  return false;
}

// 'r': діапазон частот і макс. потужність, які звітує сам VTX (байти 2-3, 4-5, 6-7)
static bool trampRange(int i) {
  for (int attempt = 0; attempt < 3; attempt++) {
    uint8_t r[16];
    if (trampExchange(i, 'r', 0, r) && r[1] == 'r') {
      uint16_t mn = r[2] | (r[3] << 8);
      if (mn == 0) { delay(40); continue; }
      rt[i].rMin = mn;
      rt[i].rMax = r[4] | (r[5] << 8);
      rt[i].rPow = r[6] | (r[7] << 8);
      return true;
    }
    delay(40);
  }
  return false;
}

// ---------- SmartAudio (TBS rev09) ----------
// Кадр: AA 55 cmd len payload crc8. CRC8 poly 0xD5 по ВСІХ байтах кадру до CRC (перевірено на прикладі AA 55 03 00 → 9F).
// cmd хоста = (cmd<<1)|1: Get 0x03, Power 0x05, Channel 0x07, Freq 0x09, Mode 0x0B. Відповідь: len включає CRC.
static uint8_t crc8DVBS2(const uint8_t* d, size_t n) {
  uint8_t c = 0;
  for (size_t i = 0; i < n; i++) {
    c ^= d[i];
    for (int k = 0; k < 8; k++) c = (c & 0x80) ? (uint8_t)((c << 1) ^ 0xD5) : (uint8_t)(c << 1);
  }
  return c;
}


// Надсилає кадр і розбирає першу валідну відповідь. rspCmd/payload — що VTX повернув.
static bool saTransact(int i, uint8_t cmd, const uint8_t* payload, uint8_t plen,
                       uint8_t* rspCmd, uint8_t* rspData, uint8_t* rspLen) {
  uint8_t f[40];
  size_t n = 0;
  f[n++] = 0x00;                       // dummy: лінія має бути LOW перед кадром
  f[n++] = 0xAA;
  f[n++] = 0x55;
  f[n++] = cmd;
  f[n++] = plen;
  for (uint8_t k = 0; k < plen; k++) f[n++] = payload[k];
  f[n] = crc8DVBS2(&f[1], n - 1);      // від AA до кінця payload
  n++;
  logRaw("TX", "SA", f, n);

  // Спершу звичайний UART (idle HIGH, як у Betaflight); якщо мовчить — інверсний. Запам'ятовуємо, що відповіло.
  const int first = (saInv[i] == 1) ? 1 : 0;
  for (int pass = 0; pass < 2; pass++) {
    const int pol = pass == 0 ? first : 1 - first;
    const LineTiming& T = pol ? SA_TI : SA_TN;
    lineTx(VTX[i].dataPin, T, f, n);
    uint8_t rx[64];
    size_t rn = lineRxStream(VTX[i].dataPin, T, rx, sizeof(rx), 120);
    logRaw(pol ? "RX-INV" : "RX", "SA", rx, rn);
    for (size_t k = 0; k + 5 <= rn; k++) {
      if (rx[k] != 0xAA || rx[k + 1] != 0x55) continue;
      uint8_t len = rx[k + 3];
      if (len < 1 || len > 40) continue;
      // Довжина може включати CRC (TBS) або ні (Betaflight): вибираємо за збігом CRC.
      int plen2 = -1;
      if (k + 4 + len <= rn && crc8DVBS2(&rx[k], 4 + len - 1) == rx[k + 3 + len]) plen2 = len - 1;
      else if (k + 5 + len <= rn && crc8DVBS2(&rx[k], 4 + len) == rx[k + 4 + len]) plen2 = len;
      else if (k + 4 + len <= rn) { plen2 = len - 1; emit("NOTE SA response crc mismatch (accepted)"); }
      if (plen2 < 0) continue;
      saInv[i] = pol;
      *rspCmd = rx[k + 2];
      *rspLen = (uint8_t)plen2;
      memcpy(rspData, &rx[k + 4], plen2);
      return true;
    }
    delay(30);
  }
  return false;
}

static bool saGet(int i, SaInfo* out) {
  for (int attempt = 0; attempt < 3; attempt++) {
    uint8_t c, d[40], l;
    if (saTransact(i, 0x03, nullptr, 0, &c, d, &l) && (c & 7) == 1 && l >= 5) {
      out->ver = c >> 3;
      if (out->ver > 2) out->ver = 2;
      out->ch = d[0]; out->pow = d[1]; out->mode = d[2];
      out->freq = ((uint16_t)d[3] << 8) | d[4];
      out->dbm = 0; out->nLv = 0;
      if (out->ver == 2 && l >= 7) {
        out->dbm = d[5];
        uint8_t cnt = l - 7;           // решта payload — dBm рівні (перший 0 = PIT пропускаємо)
        for (uint8_t k = 0; k < cnt && out->nLv < 8; k++) if (d[7 + k] > 0) out->lv[out->nLv++] = d[7 + k];
      }
      return true;
    }
    delay(60);
  }
  return false;
}

// Оновити rt[i] з відповіді SmartAudio
static void saApply(int i, const SaInfo& s) {
  rt[i].saVer = s.ver;
  rt[i].freqMhz = s.freq;
  rt[i].powerRaw = (s.ver == 2) ? s.dbm : s.pow;
  rt[i].pit = (s.mode & 0x02) != 0;      // bit1 = PitMode running
  rt[i].nLv = s.nLv;
  memcpy(rt[i].lv, s.lv, sizeof(rt[i].lv));
}

// ---------- Операції (з readback) ----------
static uint32_t msSince(uint32_t t0) { return millis() - t0; }

// Опитати VTX після вибору: Tramp 'r'+'v', SmartAudio Get Settings. true = VTX відповів.
static bool queryVtx(int i) {
  if (VTX[i].proto == PROTO_TRAMP) {
    trampRange(i);
    uint16_t mhz, pw; bool pit;
    if (!trampReadback(i, &mhz, &pw, &pit)) return false;
    rt[i].freqMhz = mhz; rt[i].powerRaw = pw; rt[i].pit = pit;
    return true;
  }
  SaInfo s;
  if (!saGet(i, &s)) return false;
  saApply(i, s);
  return true;
}

static void doSelect(uint32_t id, int8_t n) {
  uint32_t t0 = millis();
  relaysAllOff();
  selected = -1;
  if (n < 0) {
    emitf("RES #%lu OK state=POWER_OFF all=off ms=%lu", (unsigned long)id, (unsigned long)msSince(t0));
    return;
  }
  if (n >= N_VTX) {
    emitf("RES #%lu FAIL bad_index ms=%lu", (unsigned long)id, (unsigned long)msSince(t0));
    return;
  }
  rt[n].rMin = rt[n].rMax = rt[n].rPow = 0;
  rt[n].saVer = 255; rt[n].nLv = 0;
  relaySet(n, true);
  selected = n;
  rt[n].state = ST_POWER_ON_DATA_UNVERIFIED;
  delay(BOOT_MS);

  if (queryVtx(n)) {
    rt[n].state = ST_CONFIG_CONFIRMED;
    emitf("RES #%lu OK state=CONFIG_CONFIRMED sel=%d freq=%u raw=%u ms=%lu",
          (unsigned long)id, n, rt[n].freqMhz, rt[n].powerRaw, (unsigned long)msSince(t0));
  } else {
    emitf("RES #%lu UNVERIFIED state=POWER_ON_DATA_UNVERIFIED sel=%d reason=%s_no_response ms=%lu",
          (unsigned long)id, n, VTX[n].proto == PROTO_TRAMP ? "tramp" : "smartaudio", (unsigned long)msSince(t0));
  }
}

static bool requireSelected(uint32_t id, const char* op, uint32_t t0) {
  if (selected < 0) {
    emitf("RES #%lu FAIL state=POWER_OFF reason=not_selected op=%s ms=%lu",
          (unsigned long)id, op, (unsigned long)msSince(t0));
    return false;
  }
  return true;
}

static void doInfo(uint32_t id) {
  uint32_t t0 = millis();
  if (!requireSelected(id, "INFO", t0)) return;
  if (queryVtx(selected)) {
    rt[selected].state = ST_CONFIG_CONFIRMED;
    emitf("RES #%lu OK state=CONFIG_CONFIRMED freq=%u raw=%u ms=%lu", (unsigned long)id,
          rt[selected].freqMhz, rt[selected].powerRaw, (unsigned long)msSince(t0));
  } else {
    emitf("RES #%lu UNVERIFIED reason=no_response ms=%lu", (unsigned long)id, (unsigned long)msSince(t0));
  }
}

static void doFreq(uint32_t id, uint16_t mhz) {
  uint32_t t0 = millis();
  if (!requireSelected(id, "FREQ", t0)) return;
  int i = selected;
  if (mhz < VTX[i].hardMin || mhz > VTX[i].hardMax) {
    emitf("RES #%lu FAIL reason=freq_out_of_range_%u_%u ms=%lu", (unsigned long)id,
          VTX[i].hardMin, VTX[i].hardMax, (unsigned long)msSince(t0));
    return;
  }
  const bool ext = (mhz < VTX[i].freqMin || mhz > VTX[i].freqMax);
  uint16_t got = 0;
  bool ok = false;
  if (VTX[i].proto == PROTO_TRAMP) {
    uint8_t r[16];
    trampExchange(i, 'F', mhz, r);       // відповідь на F не довіряємо
    delay(200);                          // Betaflight: мінімум 200 мс між запитами
    uint16_t pw; bool pit;
    ok = trampReadback(i, &got, &pw, &pit);
    if (ok) { rt[i].powerRaw = pw; rt[i].pit = pit; }
  } else {
    uint8_t c, d[40], l;
    const int ci = saChannelIndex(i, mhz);          // за таблицею: канал за індексом
    if (ci >= 0) {
      uint8_t pc = (uint8_t)ci;
      saTransact(i, 0x07, &pc, 1, &c, d, &l);
    } else {
      uint8_t p[2] = {(uint8_t)(mhz >> 8), (uint8_t)(mhz & 0xFF)};
      saTransact(i, 0x09, p, 2, &c, d, &l);
    }
    delay(100);
    SaInfo s;
    ok = saGet(i, &s);
    if (ok) { saApply(i, s); got = s.freq; }
  }
  if (!ok) {
    rt[i].state = ST_ERROR;
    emitf("RES #%lu FAIL state=ERROR reason=readback_no_response ms=%lu", (unsigned long)id, (unsigned long)msSince(t0));
    return;
  }
  rt[i].freqMhz = got;
  if (got == mhz) {
    rt[i].state = ST_CONFIG_CONFIRMED;
    emitf("RES #%lu OK state=CONFIG_CONFIRMED freq=%u readback=%u ext=%d ms=%lu",
          (unsigned long)id, mhz, got, ext ? 1 : 0, (unsigned long)msSince(t0));
  } else {
    rt[i].state = ST_ERROR;
    emitf("RES #%lu FAIL state=ERROR freq=%u readback=%u ext=%d reason=readback_mismatch ms=%lu",
          (unsigned long)id, mhz, got, ext ? 1 : 0, (unsigned long)msSince(t0));
  }
}

static void doPower(uint32_t id, uint16_t raw) {
  uint32_t t0 = millis();
  if (!requireSelected(id, "POWER", t0)) return;
  int i = selected;
  uint16_t got = 0;
  bool ok = false;
  if (VTX[i].proto == PROTO_TRAMP) {
    uint8_t r[16];
    trampExchange(i, 'P', raw, r);
    delay(200);
    uint16_t rmhz; bool rpit;
    ok = trampReadback(i, &rmhz, &got, &rpit);
    if (ok) { rt[i].freqMhz = rmhz; rt[i].pit = rpit; }
  } else {
    // v2.1: 0x80|dBm ; v2: індекс таблиці ; v1: значення DAC
    uint8_t pl = (rt[i].saVer == 2) ? (uint8_t)(0x80 | (raw & 0x7F)) : (uint8_t)raw;
    uint8_t c, d[40], l;
    saTransact(i, 0x05, &pl, 1, &c, d, &l);
    delay(100);
    SaInfo s;
    ok = saGet(i, &s);
    if (ok) { saApply(i, s); got = rt[i].powerRaw; }
  }
  if (!ok) {
    rt[i].state = ST_ERROR;
    emitf("RES #%lu FAIL state=ERROR reason=readback_no_response ms=%lu", (unsigned long)id, (unsigned long)msSince(t0));
    return;
  }
  rt[i].powerRaw = got;
  if (got == raw) {
    rt[i].state = ST_CONFIG_CONFIRMED;
    // raw НЕ є мВт: ніяких «мВт» у відповіді, лише сирий код і readback
    emitf("RES #%lu OK state=CONFIG_CONFIRMED power_raw=%u readback=%u rf=unmeasured ms=%lu",
          (unsigned long)id, raw, got, (unsigned long)msSince(t0));
  } else {
    rt[i].state = ST_ERROR;
    emitf("RES #%lu FAIL state=ERROR power_raw=%u readback=%u reason=readback_mismatch ms=%lu",
          (unsigned long)id, raw, got, (unsigned long)msSince(t0));
  }
}

// on=true: PIT увімкнути; false: вимкнути
static void doPit(uint32_t id, bool on) {
  uint32_t t0 = millis();
  if (!requireSelected(id, "PIT", t0)) return;
  int i = selected;
  bool pitNow = false, ok = false;
  if (VTX[i].proto == PROTO_TRAMP) {
    uint8_t r[16];
    trampExchange(i, 'I', on ? 0 : 1, r);   // Betaflight: 0 = pit on, 1 = pit off
    delay(200);
    uint16_t m, pw;
    ok = trampReadback(i, &m, &pw, &pitNow);
    if (ok) { rt[i].freqMhz = m; rt[i].powerRaw = pw; }
  } else {
    uint8_t pl = on ? 0x01 : 0x04;          // 0x01 in-range pit on, 0x04 pit off (TBS rev09)
    uint8_t c, d[40], l;
    saTransact(i, 0x0B, &pl, 1, &c, d, &l);
    delay(100);
    SaInfo s;
    ok = saGet(i, &s);
    if (ok) { saApply(i, s); pitNow = rt[i].pit; }
  }
  rt[i].pit = pitNow;
  if (ok && pitNow == on) {
    rt[i].state = on ? ST_PIT_CONFIRMED_BY_DEVICE : ST_CONFIG_CONFIRMED;
    emitf("RES #%lu OK state=%s rf=unmeasured ms=%lu", (unsigned long)id, stateName(rt[i].state), (unsigned long)msSince(t0));
  } else {
    rt[i].state = ST_PIT_REQUESTED_UNVERIFIED;
    emitf("RES #%lu UNVERIFIED state=PIT_REQUESTED_UNVERIFIED pit_readback=%d ok=%d rf=unmeasured ms=%lu",
          (unsigned long)id, pitNow ? 1 : 0, ok ? 1 : 0, (unsigned long)msSince(t0));
  }
}

// ---------- Розбір команд ----------
static void handleLine(char* line) {
  // Очікуємо: #<id> <CMD> [аргументи]
  if (line[0] != '#') {
    emit("RES #0 FAIL reason=expected_id_prefix");
    return;
  }
  char* sp = strchr(line, ' ');
  if (!sp) {
    emit("RES #0 FAIL reason=empty_command");
    return;
  }
  *sp = 0;
  uint32_t id = (uint32_t)strtoul(line + 1, nullptr, 10);
  char* cmd = sp + 1;
  char* arg = strchr(cmd, ' ');
  if (arg) { *arg = 0; arg++; }

  emitf("EVT #%lu ACCEPTED", (unsigned long)id);

  if (!strcmp(cmd, "HELLO")) {
    emitf("RES #%lu OK fw=%s vtx=%d", (unsigned long)id, FW_VERSION, N_VTX);
  } else if (!strcmp(cmd, "SELECT")) {
    doSelect(id, arg ? (int8_t)atoi(arg) : -1);
  } else if (!strcmp(cmd, "FREQ")) {
    doFreq(id, arg ? (uint16_t)atoi(arg) : 0);
  } else if (!strcmp(cmd, "POWER")) {
    doPower(id, arg ? (uint16_t)atoi(arg) : 0);
  } else if (!strcmp(cmd, "PIT")) {
    doPit(id, true);
  } else if (!strcmp(cmd, "UNPIT")) {
    doPit(id, false);
  } else if (!strcmp(cmd, "INFO")) {
    doInfo(id);
  } else if (!strcmp(cmd, "OFF")) {
    relaysAllOff();
    selected = -1;
    emitf("RES #%lu OK state=POWER_OFF all=off", (unsigned long)id);
  } else if (!strcmp(cmd, "STATE")) {
    emitf("RES #%lu OK", (unsigned long)id);
  } else {
    emitf("RES #%lu FAIL reason=unknown_cmd", (unsigned long)id);
  }
  emitState();
}

// Читання рядків із двох джерел (USB Serial і BT SPP)
static char inbuf[LINE_MAX];
static size_t inlen = 0;

static void pollSource(Stream& s) {
  while (s.available()) {
    char c = (char)s.read();
    if (c == '\r') continue;
    if (c == '\n') {
      if (inlen > 0) {
        inbuf[inlen] = 0;
        handleLine(inbuf);
        inlen = 0;
      }
    } else if (inlen < LINE_MAX - 1) {
      inbuf[inlen++] = c;
    } else {
      inlen = 0;
      emit("RES #0 FAIL reason=line_too_long");
    }
  }
}

#if VIDEO_ENABLED
// ---------- NTSC-відео (тестовий екран статусу) ----------
// Колір RGB332 (RRRGGGBB), бо ESP_8_BIT_GFX(true, 8).
static ESP_8_BIT_GFX videoOut(true, 8);
static uint32_t lastDrawMs = 0;
static const uint8_t C_WHITE = 0xFF, C_GREEN = 0x1C, C_YELLOW = 0xFC, C_RED = 0xE0, C_GRAY = 0x6D, C_CYAN = 0x1F;

static void drawScreen() {
  char line[48];
  videoOut.fillScreen(0x00);
  videoOut.setTextWrap(false);

  videoOut.setTextSize(2);
  videoOut.setTextColor(C_WHITE);
  videoOut.setCursor(16, 12);
  videoOut.print("IBB TV MULTI");

  videoOut.setTextSize(1);
  videoOut.setTextColor(C_GRAY);
  videoOut.setCursor(16, 40);
  videoOut.print(SerialBT.hasClient() ? "BT: connected" : "BT: waiting for app");

  const bool has = (selected >= 0);
  videoOut.setTextColor(C_CYAN);
  videoOut.setCursor(16, 60);
  snprintf(line, sizeof(line), "VTX: %s", has ? VTX[selected].name : "NONE");
  videoOut.print(line);

  uint8_t stc = C_GRAY;
  const char* st = "POWER_OFF";
  if (has) {
    st = stateName(rt[selected].state);
    stc = (rt[selected].state == ST_CONFIG_CONFIRMED) ? C_GREEN
        : (rt[selected].state == ST_ERROR) ? C_RED : C_YELLOW;
  }
  videoOut.setTextColor(stc);
  videoOut.setCursor(16, 76);
  snprintf(line, sizeof(line), "STATE: %s", st);
  videoOut.print(line);

  videoOut.setTextColor(C_WHITE);
  videoOut.setCursor(16, 92);
  snprintf(line, sizeof(line), "FREQ: %u MHz (readback)", has ? rt[selected].freqMhz : 0);
  videoOut.print(line);

  videoOut.setCursor(16, 104);
  snprintf(line, sizeof(line), "POWER RAW: %u  PIT: %d", has ? rt[selected].powerRaw : 0,
           (has && rt[selected].pit) ? 1 : 0);
  videoOut.print(line);

  char relays[N_VTX * 2 + 1];
  for (int i = 0; i < N_VTX; i++) { relays[i * 2] = rt[i].powered ? '1' : '0'; relays[i * 2 + 1] = ' '; }
  relays[N_VTX * 2] = 0;
  videoOut.setTextColor(C_GRAY);
  videoOut.setCursor(16, 124);
  snprintf(line, sizeof(line), "RELAYS: %s", relays);
  videoOut.print(line);

  videoOut.setCursor(16, 144);
  videoOut.print("RF power: unmeasured");
  videoOut.setCursor(16, 156);
  videoOut.print("Control: Bluetooth SPP");

  videoOut.setCursor(16, 216);
  snprintf(line, sizeof(line), "fw %s  heap %u", FW_VERSION, (unsigned)ESP.getFreeHeap());
  videoOut.print(line);
}

#endif  // VIDEO_ENABLED

// Лог підключення Bluetooth SPP (видно в Serial Monitor)
static void sppEvent(esp_spp_cb_event_t ev, esp_spp_cb_param_t* param) {
  (void)param;
  if (ev == ESP_SPP_SRV_OPEN_EVT) emit("BT: client connected");
  if (ev == ESP_SPP_CLOSE_EVT)    emit("BT: client disconnected");
}

static void memLog(const char* tag) {
  char b[96];
  snprintf(b, sizeof(b), "[MEM] %s heap=%u maxblock=%u", tag,
           (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());
  Serial.println(b);
}

void setup() {
  // Спочатку реле у OFF, потім OUTPUT, щоб не було короткого імпульсу ON після reset.
  for (int i = 0; i < N_VTX; i++) {
    digitalWrite(VTX[i].relayPin, RELAY_OFF);
    pinMode(VTX[i].relayPin, OUTPUT);
    digitalWrite(VTX[i].relayPin, RELAY_OFF);
    pinMode(VTX[i].dataPin, INPUT);            // DATA у high-Z, поки VTX не вибрано
    rt[i].powered = false;
    rt[i].state = ST_POWER_OFF;
    rt[i].pit = false;
    rt[i].saVer = 255;
  }
  Serial.begin(115200);
  delay(100);
  memLog("start");
  SerialBT.begin(BT_NAME);                // Bluetooth ПЕРШИМ (порядок з робочої v3.9)
  delay(200);
  memLog("after BT");
#if VIDEO_ENABLED
  if (ESP.getMaxAllocHeap() >= 8192 && ESP.getFreeHeap() >= 90000) {
    videoOut.begin();                     // один кадровий буфер ~61 КБ
    memLog("after video");
  } else {
    emit("VIDEO SKIPPED: not enough heap");   // краще без відео, ніж цикл перезавантажень
  }
#endif
  SerialBT.register_callback(sppEvent);
  emitf("BOOT fw=%s all_relays=OFF %s heap=%u", FW_VERSION, VIDEO_TAG, (unsigned)ESP.getFreeHeap());
  emitState();
}

void loop() {
  pollSource(Serial);
  pollSource(SerialBT);
#if VIDEO_ENABLED
  if (millis() - lastDrawMs >= 250) {
    lastDrawMs = millis();
    drawScreen();
  }
#endif
}
