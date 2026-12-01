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
 *   #<id> PIT                  Tramp: I=0 + readback (pit flag)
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
struct LineTiming {
  uint32_t bitUs;
  uint8_t stopBits;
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
  uint16_t freqMin;   // програмне обмеження (звірити з мануалом кожного VTX)
  uint16_t freqMax;
};

// Розведення з HARDWARE_MAP (v3.3+). Перевірити маркування плат перед тестом.
static const VtxCfg VTX[N_VTX] = {
  {"SPOT DK1/DEC1 4.5G",   PROTO_TRAMP,        17, 18, 4200, 4996},
  {"RUSH MAX SOLO 5.8G",   PROTO_SMARTAUDIO,   16, 19, 5645, 5945},
  {"PEAK THOR T67",        PROTO_SMARTAUDIO,   32, 22, 5645, 5945},
  {"iFlight BLITZ 1.2G",   PROTO_TRAMP,        33, 23, 1080, 1280},
  {"RUSHFPV 3.3G",         PROTO_TRAMP,        21, 27, 3300, 3500},
};

struct VtxRuntime {
  bool powered;
  VtxState state;
  uint16_t freqMhz;      // останній ПІДТВЕРДЖЕНИЙ readback
  uint16_t powerRaw;     // останній ПІДТВЕРДЖЕНИЙ readback (Tramp raw)
  bool pit;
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

// ---------- Одношинний обмін (bit-bang, open-drain + pull-up) ----------
static const LineTiming TRAMP_T = {104, 1};   // 9600 8N1
static const LineTiming SA_T    = {208, 2};   // 4800 8N2

static void lineTxImpl(uint8_t pin, const LineTiming& t, const uint8_t* buf, size_t n) {
  pinMode(pin, OUTPUT_OPEN_DRAIN);
  gpio_pullup_en((gpio_num_t)pin);
  digitalWrite(pin, HIGH);
  for (size_t i = 0; i < n; i++) {
    uint8_t b = buf[i];
    digitalWrite(pin, LOW);                       // start bit
    delayMicroseconds(t.bitUs);
    for (int k = 0; k < 8; k++) {                 // LSB first
      digitalWrite(pin, ((b >> k) & 1) ? HIGH : LOW);
      delayMicroseconds(t.bitUs);
    }
    for (uint8_t s = 0; s < t.stopBits; s++) {    // stop bit(s)
      digitalWrite(pin, HIGH);
      delayMicroseconds(t.bitUs);
    }
  }
  digitalWrite(pin, HIGH);
  pinMode(pin, INPUT_PULLUP);
}

// Читання n байт; повертає false при таймауті.
static bool lineRxImpl(uint8_t pin, const LineTiming& t, uint8_t* buf, size_t n, uint32_t timeoutMs) {
  pinMode(pin, INPUT_PULLUP);
  uint32_t t0 = millis();
  for (size_t i = 0; i < n; i++) {
    while (digitalRead(pin) == HIGH) {            // очікуємо start bit
      if (millis() - t0 > timeoutMs) return false;
    }
    delayMicroseconds(t.bitUs + t.bitUs / 2);     // центр першого біта даних
    uint8_t b = 0;
    for (int k = 0; k < 8; k++) {
      if (digitalRead(pin)) b |= (1 << k);
      delayMicroseconds(t.bitUs);
    }
    delayMicroseconds(t.bitUs * t.stopBits - t.bitUs / 2);  // кінець стоп-бітів
    buf[i] = b;
  }
  return true;
}

// Обгортки: на час bit-bang вимикаємо переривання (ISR відео), інакше тайминг 104 мкс «плаває».
// Відео на цей час завмирає; ціна ~17 мс на Tramp-кадр.
static void lineTx(uint8_t pin, const LineTiming& t, const uint8_t* buf, size_t n) {
  noInterrupts();
  lineTxImpl(pin, t, buf, n);
  interrupts();
}

static bool lineRx(uint8_t pin, const LineTiming& t, uint8_t* buf, size_t n, uint32_t timeoutMs) {
  noInterrupts();
  bool ok = lineRxImpl(pin, t, buf, n, timeoutMs);
  interrupts();
  return ok;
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
static bool trampExchange(int i, char op, uint16_t val, uint8_t rsp[16]) {
  uint8_t req[16];
  trampBuild(req, op, val);
  logRaw("TX", "TRAMP", req, 16);
  lineTx(VTX[i].dataPin, TRAMP_T, req, 16);
  delay(20);
  if (!lineRx(VTX[i].dataPin, TRAMP_T, rsp, 16, 120)) {
    logRaw("RX", "TRAMP", rsp, 0);
    return false;
  }
  logRaw("RX", "TRAMP", rsp, 16);
  return trampValid(rsp);
}

// readback 'v': mhz, power raw, pit flag
static bool trampReadback(int i, uint16_t* mhz, uint16_t* powerRaw, bool* pit) {
  uint8_t r[16];
  if (!trampExchange(i, 'v', 0, r)) return false;
  if (r[1] != 'v') return false;
  *mhz = r[2] | (r[3] << 8);
  *powerRaw = r[4] | (r[5] << 8);
  *pit = (r[7] != 0);
  return true;
}

// ---------- SmartAudio (ЧЕРНЕТКА: кадр за TBS rev08, НЕ ПЕРЕВІРЕНО) ----------
static uint8_t crc8DVBS2(const uint8_t* d, size_t n) {
  uint8_t c = 0;
  for (size_t i = 0; i < n; i++) {
    c ^= d[i];
    for (int k = 0; k < 8; k++) c = (c & 0x80) ? (uint8_t)((c << 1) ^ 0xD5) : (uint8_t)(c << 1);
  }
  return c;
}

// Кадр: AA 55 cmd len payload... crc  (CRC по cmd..payload). ПІДТВЕРДИТИ по TBS rev08.
static bool saExchange(int i, uint8_t cmd, const uint8_t* payload, uint8_t plen, uint8_t* rsp, size_t rspMax, size_t* rspLen) {
  uint8_t f[64];
  size_t n = 0;
  f[n++] = 0xAA;
  f[n++] = 0x55;
  f[n++] = cmd;
  f[n++] = plen;
  for (uint8_t k = 0; k < plen; k++) f[n++] = payload[k];
  f[n++] = crc8DVBS2(&f[2], 2 + plen);
  logRaw("TX", "SA", f, n);
  lineTx(VTX[i].dataPin, SA_T, f, n);
  delay(30);
  // Відповідь: короткий прийом фіксованої довжини; не розбираємо payload поки не підтверджено.
  size_t want = rspMax;
  if (!lineRx(VTX[i].dataPin, SA_T, rsp, want, 150)) {
    *rspLen = 0;
    return false;
  }
  *rspLen = want;
  logRaw("RX", "SA", rsp, want);
  return true;
}

// ---------- Операції (з readback) ----------
static uint32_t msSince(uint32_t t0) { return millis() - t0; }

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
  relaySet(n, true);
  selected = n;
  rt[n].state = ST_POWER_ON_DATA_UNVERIFIED;
  delay(BOOT_MS);

  if (VTX[n].proto == PROTO_TRAMP) {
    uint16_t mhz, pw;
    bool pit;
    if (trampReadback(n, &mhz, &pw, &pit)) {
      rt[n].freqMhz = mhz;
      rt[n].powerRaw = pw;
      rt[n].pit = pit;
      rt[n].state = ST_CONFIG_CONFIRMED;
      emitf("RES #%lu OK state=CONFIG_CONFIRMED sel=%d freq=%u raw=%u ms=%lu",
            (unsigned long)id, n, mhz, pw, (unsigned long)msSince(t0));
    } else {
      emitf("RES #%lu UNVERIFIED state=POWER_ON_DATA_UNVERIFIED sel=%d reason=tramp_no_response ms=%lu",
            (unsigned long)id, n, (unsigned long)msSince(t0));
    }
  } else {
    // SmartAudio: readback ще не підтверджено (див. заголовок файлу).
    uint8_t r[64]; size_t rl = 0;
    saExchange(n, 0x03, nullptr, 0, r, 16, &rl);
    emitf("RES #%lu UNVERIFIED state=POWER_ON_DATA_UNVERIFIED sel=%d reason=smartaudio_readback_not_verified ms=%lu",
          (unsigned long)id, n, (unsigned long)msSince(t0));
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

static void doFreq(uint32_t id, uint16_t mhz) {
  uint32_t t0 = millis();
  if (!requireSelected(id, "FREQ", t0)) return;
  int i = selected;
  if (mhz < VTX[i].freqMin || mhz > VTX[i].freqMax) {
    emitf("RES #%lu FAIL reason=freq_out_of_range_%u_%u ms=%lu", (unsigned long)id,
          VTX[i].freqMin, VTX[i].freqMax, (unsigned long)msSince(t0));
    return;
  }
  if (VTX[i].proto == PROTO_TRAMP) {
    uint8_t r[16];
    trampExchange(i, 'F', mhz, r);      // відповідь на F не довіряємо, перевіряємо readback
    delay(40);
    uint16_t rmhz, rpw; bool rpit;
    if (!trampReadback(i, &rmhz, &rpw, &rpit)) {
      rt[i].state = ST_ERROR;
      emitf("RES #%lu FAIL state=ERROR reason=readback_no_response ms=%lu", (unsigned long)id, (unsigned long)msSince(t0));
      return;
    }
    rt[i].freqMhz = rmhz;
    rt[i].powerRaw = rpw;
    rt[i].pit = rpit;
    if (rmhz == mhz) {
      rt[i].state = ST_CONFIG_CONFIRMED;
      emitf("RES #%lu OK state=CONFIG_CONFIRMED freq=%u readback=%u ms=%lu",
            (unsigned long)id, mhz, rmhz, (unsigned long)msSince(t0));
    } else {
      rt[i].state = ST_ERROR;
      emitf("RES #%lu FAIL state=ERROR freq=%u readback=%u reason=readback_mismatch ms=%lu",
            (unsigned long)id, mhz, rmhz, (unsigned long)msSince(t0));
    }
  } else {
    // SmartAudio SET_FREQUENCY: кадр не перевірено → UNVERIFIED, не CONFIRMED.
    uint8_t p[2] = {(uint8_t)(mhz >> 8), (uint8_t)(mhz & 0xFF)};
    uint8_t r[16]; size_t rl = 0;
    saExchange(i, 0x09, p, 2, r, 16, &rl);
    emitf("RES #%lu UNVERIFIED state=POWER_ON_DATA_UNVERIFIED freq_req=%u reason=smartaudio_readback_not_verified ms=%lu",
          (unsigned long)id, mhz, (unsigned long)msSince(t0));
  }
}

static void doPower(uint32_t id, uint16_t raw) {
  uint32_t t0 = millis();
  if (!requireSelected(id, "POWER", t0)) return;
  int i = selected;
  if (VTX[i].proto == PROTO_TRAMP) {
    uint8_t r[16];
    trampExchange(i, 'P', raw, r);
    delay(40);
    uint16_t rmhz, rpw; bool rpit;
    if (!trampReadback(i, &rmhz, &rpw, &rpit)) {
      emitf("RES #%lu FAIL state=ERROR reason=readback_no_response ms=%lu", (unsigned long)id, (unsigned long)msSince(t0));
      return;
    }
    rt[i].freqMhz = rmhz; rt[i].powerRaw = rpw; rt[i].pit = rpit;
    if (rpw == raw) {
      rt[i].state = ST_CONFIG_CONFIRMED;
      // raw НЕ є мВт: ніяких «мВт» у відповіді, тільки сирий код і readback
      emitf("RES #%lu OK state=CONFIG_CONFIRMED power_raw=%u readback=%u rf=unmeasured ms=%lu",
            (unsigned long)id, raw, rpw, (unsigned long)msSince(t0));
    } else {
      rt[i].state = ST_ERROR;
      emitf("RES #%lu FAIL state=ERROR power_raw=%u readback=%u reason=readback_mismatch ms=%lu",
            (unsigned long)id, raw, rpw, (unsigned long)msSince(t0));
    }
  } else {
    uint8_t p[1] = {(uint8_t)(raw & 0xFF)};
    uint8_t r[16]; size_t rl = 0;
    saExchange(i, 0x05, p, 1, r, 16, &rl);
    emitf("RES #%lu UNVERIFIED state=POWER_ON_DATA_UNVERIFIED power_idx=%u reason=smartaudio_readback_not_verified ms=%lu",
          (unsigned long)id, raw, (unsigned long)msSince(t0));
  }
}

static void doPit(uint32_t id) {
  uint32_t t0 = millis();
  if (!requireSelected(id, "PIT", t0)) return;
  int i = selected;
  if (VTX[i].proto == PROTO_TRAMP) {
    uint8_t r[16];
    trampExchange(i, 'I', 0, r);
    delay(40);
    uint16_t rmhz, rpw; bool rpit;
    if (trampReadback(i, &rmhz, &rpw, &rpit) && rpit) {
      rt[i].pit = true;
      rt[i].state = ST_PIT_CONFIRMED_BY_DEVICE;
      emitf("RES #%lu OK state=PIT_CONFIRMED_BY_DEVICE rf=unmeasured ms=%lu", (unsigned long)id, (unsigned long)msSince(t0));
    } else {
      rt[i].state = ST_PIT_REQUESTED_UNVERIFIED;
      emitf("RES #%lu UNVERIFIED state=PIT_REQUESTED_UNVERIFIED rf=unmeasured ms=%lu", (unsigned long)id, (unsigned long)msSince(t0));
    }
  } else {
    uint8_t r[64]; size_t rl = 0;
    saExchange(i, 0x0B, nullptr, 0, r, 16, &rl);
    rt[i].state = ST_PIT_REQUESTED_UNVERIFIED;
    emitf("RES #%lu UNVERIFIED state=PIT_REQUESTED_UNVERIFIED reason=smartaudio_not_verified ms=%lu",
          (unsigned long)id, (unsigned long)msSince(t0));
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
    doPit(id);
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
