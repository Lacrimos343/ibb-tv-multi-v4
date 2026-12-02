/*
 * IBB TV MULTI VTX v4.1 — контролер 5 аналогових VTX
 * Плата: ESP32-D0WD-V3, 4 MB Flash, Arduino ESP32 core 2.0.14, Partition: Huge APP (3MB No OTA)
 *
 * СТАТУС: НЕ ПЕРЕВІРЕНО НА ЗАЛІЗІ (немає доступу до пристроїв). Тому прошивка сама діагностує лінії:
 *   команда PROBE показує, що робить кожна лінія даних і чи відповідає VTX (Tramp / SmartAudio, обидві полярності).
 *
 * Що змінилося у 4.1 (за логами власника та вихідниками Betaflight/ArduPilot/INAV):
 *   - Лінія даних: тайминг по лічильнику тактів CPU (не накопичується похибка), прийом пачкою з вимкненими
 *     перериваннями, фільтр глітчів, толерантність до 1/2 стоп-бітів. Відео «завмирає» лише на час самого кадру.
 *   - Передача: open-drain (як Betaflight/старий код Spot) І push-pull. Якщо вхід VTX має підтяжку до землі
 *     (у логах BLITZ і RUSH 3.3G лінія «залипла» в LOW) — open-drain не здатний дати логічну 1, а push-pull здатний.
 *     Невідомий лінк: команда йде по черзі обома способами (команди ідемпотентні), після першого readback лінк запам'ятовується.
 *   - Немає readback ≠ помилка: якщо VTX мовчить, відповідь UNVERIFIED state=CMD_SENT_UNVERIFIED (команду надіслано).
 *     FAIL лише тоді, коли VTX відповів і значення не збіглося.
 *   - Tramp: читаємо ще й «фактичну потужність» (байти 8-9 відповіді 'v'), як Betaflight (rpt=).
 *
 * ПРАВИЛО: ACK від ESP32 означає лише «команду прийнято». Фактичний стан дає RES ... після readback.
 *
 * Протокол (рядки, завершені \n; USB Serial 115200 і Bluetooth SPP):
 *   #<id> HELLO
 *   #<id> SELECT <0..4|-1>     -1 = жодного
 *   #<id> FREQ <MHz>           Tramp: F + readback 'v'; SmartAudio: канал за індексом / частота + Get Settings
 *   #<id> POWER <raw>          Tramp: P + readback; SmartAudio: індекс або dBm (v2.1)
 *   #<id> PIT | UNPIT          PIT вкл/викл + readback
 *   #<id> INFO                 повторно опитати VTX
 *   #<id> PROBE [n]            ДІАГНОСТИКА лінії і протоколу VTX n (за замовчуванням вибраного), ~12 с
 *   #<id> OFF                  знімає живлення з усіх 5 VTX (реле OFF)
 *   #<id> STATE
 *
 * Відповіді:
 *   EVT #<id> ACCEPTED
 *   RES #<id> OK|FAIL|UNVERIFIED state=<STATE> <деталі> ms=<час>
 *   STATE sel=.. pw=.. st=.. freq=.. raw=.. pit=.. relays=.. link=..
 *   INFO ...   PRB ...   LINE ...   RAW <dir> <link> <hex...>   NOTE ...
 */

#include <Arduino.h>
#include <BluetoothSerial.h>
#include <string.h>
#include "driver/gpio.h"
#include "soc/gpio_struct.h"   // GPIO.enable_w1tc — миттєве відпускання лінії після передачі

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

#define FW_VERSION   "4.1.5"
#define BT_NAME      "IBB-TV-MULTI"
#define N_VTX        5
#define BOOT_MS      1050      // зафіксовано в v3.9 як стартова пауза VTX; міняти лише з вимірами
#define RAW_LOG      1         // 1 = друкувати сирі кадри TX/RX
#define LINE_MAX     96
#define N_TRAMP_C    2         // кандидати лінку Tramp:      open-drain, push-pull
#define N_SA_C       3         // кандидати лінку SmartAudio: normal push-pull, normal open-drain, inverted push-pull

#define RELAY_ON     LOW       // active LOW за спостереженням власника (v3.5+)
#define RELAY_OFF    HIGH

// ВСІ типи, що входять у сигнатури функцій, оголошено ДО першої функції:
// Arduino IDE автоматично ставить прототипи функцій перед першою функцією, а типи після неї не бачить.
struct SaInfo {
  uint8_t ver;        // 0=v1, 1=v2, 2=v2.1
  uint8_t ch, pow, mode;
  uint16_t freq;
  uint8_t dbm;        // лише v2.1
  uint8_t nLv;
  uint8_t lv[8];
};

enum Drive : uint8_t { DR_OD = 0, DR_PP = 1 };

struct LineCfg {
  const char* tag;
  uint32_t baud;
  uint8_t stop;      // кількість стоп-бітів при передачі
  bool inv;          // true = інверсний UART (спокій LOW, старт HIGH)
  Drive drive;       // open-drain чи push-pull при передачі
};

struct TrampV {
  uint16_t freq, pw, rpt;   // частота, налаштована потужність (байти 4-5), фактична (байти 8-9)
  bool pit;
};

enum Proto : uint8_t { PROTO_TRAMP = 0, PROTO_SMARTAUDIO = 1 };

// ---- Стани (окремі, за ТЗ). Не змішувати ACK із RF. ----
enum VtxState : uint8_t {
  ST_POWER_OFF = 0,
  ST_POWER_ON_DATA_UNVERIFIED,
  ST_CONFIG_CONFIRMED,
  ST_CMD_SENT_UNVERIFIED,          // команду надіслано, VTX не відповідає — перевіряйте на приймачі
  ST_PIT_REQUESTED_UNVERIFIED,
  ST_PIT_CONFIRMED_BY_DEVICE,
  ST_ERROR                         // VTX відповів, але значення не збіглося
};

static const char* stateName(VtxState s) {
  switch (s) {
    case ST_POWER_OFF:                 return "POWER_OFF";
    case ST_POWER_ON_DATA_UNVERIFIED:  return "POWER_ON_DATA_UNVERIFIED";
    case ST_CONFIG_CONFIRMED:          return "CONFIG_CONFIRMED";
    case ST_CMD_SENT_UNVERIFIED:       return "CMD_SENT_UNVERIFIED";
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
  uint16_t gridBase;  // сітка частот самого VTX (перевірено на залізі): допустимі gridBase + n*gridStep; 0 = сітки немає/невідома
  uint16_t gridStep;
};

// Розведення з HARDWARE_MAP (v3.3+). Діапазони: паспортні (freqMin/Max) + розширені для спроб (hardMin/Max).
static const VtxCfg VTX[N_VTX] = {
  {"SPOT DK1/DEC1 4.5G",   PROTO_TRAMP,        17, 18, 4200, 4996, 4000, 5100,    0,  0},
  {"RUSH MAX SOLO 5.8G",   PROTO_SMARTAUDIO,   16, 19, 5362, 5945, 5300, 5999,    0,  0},
  {"PEAK THOR T67",        PROTO_SMARTAUDIO,   32, 22, 6110, 7210, 6000, 7500,    0,  0},
  // BLITZ приймає ТІЛЬКИ 1080+40n (8 каналів); інші частоти VTX мовчки ігнорує (readback не змінюється) — перевірено на залізі
  {"iFlight BLITZ 1.2G",   PROTO_TRAMP,        33, 23, 1080, 1360, 1000, 1400, 1080, 40},
  // 3.3G: діапазон підтверджено відповіддю VTX (Tramp r), сітка 3330+20n (8 каналів) — перевірено на залізі
  {"RUSHFPV 3.3G",         PROTO_TRAMP,        21, 27, 3330, 3470, 3330, 3470, 3330, 20},
};

// Кандидати лінку (параметри UART + спосіб передачі)
static const LineCfg TRAMP_C[N_TRAMP_C] = {
  {"tramp-od", 9600, 1, false, DR_OD},
  {"tramp-pp", 9600, 1, false, DR_PP},
};
static const LineCfg SA_C[N_SA_C] = {
  {"sa-n-pp", 4800, 2, false, DR_PP},
  {"sa-n-od", 4800, 2, false, DR_OD},
  {"sa-i-pp", 4800, 2, true,  DR_PP},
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
  uint16_t rpt;          // Tramp: фактична потужність, що звітує VTX (байти 8-9 'v'), 0 = немає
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

// Навчений лінк кожного VTX
static int8_t linkIdx[N_VTX]  = {-1, -1, -1, -1, -1};   // індекс кандидата, що відповів; -1 = невідомо
static int8_t protoOv[N_VTX]  = {-1, -1, -1, -1, -1};   // протокол, виявлений PROBE (якщо відрізняється від таблиці)
static bool   blind[N_VTX]    = {false, false, false, false, false};  // PROBE: VTX не відповів нічим

static Proto vproto(int i) { return protoOv[i] >= 0 ? (Proto)protoOv[i] : VTX[i].proto; }
static int nCand(int i) { return vproto(i) == PROTO_TRAMP ? N_TRAMP_C : N_SA_C; }
static const LineCfg& candCfg(int i, int c) { return vproto(i) == PROTO_TRAMP ? TRAMP_C[c] : SA_C[c]; }
static const char* linkName(int i) { return linkIdx[i] >= 0 ? candCfg(i, linkIdx[i]).tag : "unknown"; }

// Порядок спроб: навчений кандидат першим
static void candOrder(int i, int n, int* order) {
  int k = 0;
  if (linkIdx[i] >= 0 && linkIdx[i] < n) order[k++] = linkIdx[i];
  for (int c = 0; c < n; c++) if (c != linkIdx[i]) order[k++] = c;
}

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
  emitf("STATE sel=%d pw=%d st=%s freq=%u raw=%u pit=%d relays=%s fw=%s link=%s",
        selected,
        (selected >= 0 && rt[selected].powered) ? 1 : 0,
        st,
        selected >= 0 ? rt[selected].freqMhz : 0,
        selected >= 0 ? rt[selected].powerRaw : 0,
        (selected >= 0 && rt[selected].pit) ? 1 : 0,
        relays, FW_VERSION,
        selected >= 0 ? linkName(selected) : "none");
  if (selected >= 0) {
    const VtxRuntime& r = rt[selected];
    char lv[64] = "";
    int p = 0;
    for (int k = 0; k < r.nLv && p < 56; k++) p += snprintf(lv + p, sizeof(lv) - p, k ? "/%u" : "%u", r.lv[k]);
    emitf("INFO sel=%d proto=%s sa_ver=%d rmin=%u rmax=%u rpow=%u rpt=%u lv=%s fmin=%u fmax=%u hmin=%u hmax=%u gbase=%u gstep=%u link=%s blind=%d",
          selected, vproto(selected) == PROTO_TRAMP ? "TRAMP" : "SMARTAUDIO",
          r.saVer == 255 ? -1 : (int)r.saVer, r.rMin, r.rMax, r.rPow, r.rpt, p ? lv : "-",
          VTX[selected].freqMin, VTX[selected].freqMax, VTX[selected].hardMin, VTX[selected].hardMax,
          VTX[selected].gridBase, VTX[selected].gridStep,
          linkName(selected), blind[selected] ? 1 : 0);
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

// ---------- Одношинний обмін (bit-bang по лічильнику тактів) ----------
// Усі моменти часу — абсолютні (старт + k * такти на біт), тому похибка digitalWrite/digitalRead не накопичується.
// Передача: Tramp 9600 8N1 (спокій HIGH), SmartAudio 4800 8N2 (спокій HIGH; запасний варіант — інверсний).
static inline void waitCyc(uint32_t target) { while ((int32_t)(ESP.getCycleCount() - target) < 0) {} }
static inline uint32_t cycPerBit(uint32_t baud) { return (uint32_t)getCpuFrequencyMhz() * 1000000UL / baud; }

static void lineIdle(uint8_t pin) { pinMode(pin, INPUT_PULLUP); }   // як у Betaflight/старому коді Spot: у спокої підтяжка вгору

// Ядро прийому одного «пачки» байтів. ПЕРЕРИВАННЯ ВЖЕ ВИМКНЕНО, перший старт-біт щойно виявлено (момент t0).
// Жорстка стеля 60 мс і лічильник хибних стартів — щоб шумна/«плаваюча» лінія ніколи не підвішувала ядро (interrupt WDT).
// Стоп-біт перевіряємо лише для статистики; 1 чи 2 стоп-біти — байдуже, бо наступний старт шукаємо активно.
// stuck = лінія в неактивному для спокою стані (напр. «залипла» в LOW) — кілька кадрів поспіль без стоп-біта.
static size_t lineRxCore(uint8_t pin, const LineCfg& c, uint8_t* buf, size_t maxN, bool* stuck, uint32_t t0) {
  const uint32_t cpb = cycPerBit(c.baud);
  const int idle = c.inv ? LOW : HIGH;
  size_t n = 0;
  uint8_t bad = 0, glitch = 0;
  const uint32_t maxCyc = (uint32_t)getCpuFrequencyMhz() * 60000UL;
  const uint32_t tStart = t0;
  for (;;) {
    if ((uint32_t)(ESP.getCycleCount() - tStart) > maxCyc) { *stuck = true; break; }
    waitCyc(t0 + cpb / 2);                          // фільтр глітчів: старт-біт має тримати рівень до середини
    if (digitalRead(pin) == idle) {
      if (++glitch > 6) { *stuck = true; break; }   // постійні хибні старти = шум на лінії
    } else {
      uint8_t v = 0;
      for (int k = 0; k < 8; k++) {
        waitCyc(t0 + cpb * (k + 1) + cpb / 2);
        int bit = digitalRead(pin) ? 1 : 0;
        if (c.inv) bit = !bit;
        if (bit) v |= (uint8_t)(1 << k);
      }
      waitCyc(t0 + cpb * 9 + cpb / 2);
      if (digitalRead(pin) == idle) bad = 0; else bad++;
      if (n < maxN) buf[n++] = v;
      if (bad >= 3) { *stuck = true; break; }
      if (n >= maxN) break;
    }
    const uint32_t tg = ESP.getCycleCount();
    bool got = false;
    while ((uint32_t)(ESP.getCycleCount() - tg) < cpb * 24) {
      if (digitalRead(pin) != idle) { got = true; break; }
    }
    if (!got) break;
    t0 = ESP.getCycleCount();
  }
  return n;
}

static inline void gpioOutputOff(uint8_t pin) {      // миттєво перевести пін на вхід (без повільного pinMode)
  if (pin < 32) GPIO.enable_w1tc = (1UL << pin);
  else GPIO.enable1_w1tc.val = (1UL << (pin - 32));
}

// Передача кадру. Якщо rx != nullptr: ПРИЙОМ ПОЧИНАЄТЬСЯ МИТТЄВО після останнього стоп-біта, у тій самій секції без переривань.
// Це критично: BLITZ відповідає вже через ~6 мкс після кадру — повільний pinMode() «губив» початок відповіді.
static void lineXfer(uint8_t pin, const LineCfg& c, const uint8_t* b, size_t n,
                     uint8_t* rx, size_t rxMax, size_t* rxN, bool* stuck) {
  const uint32_t cpb = cycPerBit(c.baud);
  const int idle = c.inv ? LOW : HIGH;
  const int act  = c.inv ? HIGH : LOW;
  if (c.drive == DR_PP || c.inv) {
    pinMode(pin, OUTPUT);
    gpio_set_pull_mode((gpio_num_t)pin, c.inv ? GPIO_PULLDOWN_ONLY : GPIO_PULLUP_ONLY);   // підтяжка на момент відпускання
  } else {
    pinMode(pin, OUTPUT_OPEN_DRAIN);
    gpio_pullup_en((gpio_num_t)pin);
  }
  digitalWrite(pin, idle);
  noInterrupts();                                   // ISR відео руйнує тайминг біт; тривалість ≤ ~20 мс
  uint32_t t = ESP.getCycleCount() + 3 * cpb;       // преамбула спокою
  waitCyc(t);
  for (size_t i = 0; i < n; i++) {
    const uint8_t v = b[i];
    digitalWrite(pin, act);                         // старт-біт
    t += cpb; waitCyc(t);
    for (int k = 0; k < 8; k++) {                   // LSB first
      const int bit = ((v >> k) & 1) ^ (c.inv ? 1 : 0);
      digitalWrite(pin, bit ? HIGH : LOW);
      t += cpb; waitCyc(t);
    }
    digitalWrite(pin, idle);                        // стоп-біт(и)
    t += cpb * c.stop; waitCyc(t);
  }
  if (rx) {
    if (c.drive == DR_PP || c.inv) gpioOutputOff(pin);            // відпустити лінію одразу
    const uint32_t tEnd = ESP.getCycleCount() + (uint32_t)getCpuFrequencyMhz() * 3000UL;   // перші 3 мс слухаємо без переривань
    bool seen = false;
    uint32_t tEdge = 0;
    while ((int32_t)(ESP.getCycleCount() - tEnd) < 0) {
      if (digitalRead(pin) != idle) { tEdge = ESP.getCycleCount(); seen = true; break; }
    }
    if (seen) *rxN = lineRxCore(pin, c, rx, rxMax, stuck, tEdge);
  }
  interrupts();
  pinMode(pin, c.inv ? INPUT_PULLDOWN : INPUT_PULLUP);
}

static void lineTx(uint8_t pin, const LineCfg& c, const uint8_t* b, size_t n) {
  lineXfer(pin, c, b, n, nullptr, 0, nullptr, nullptr);
}

// Одна «пачка»: перший старт-біт чекаємо до firstMs З УВІМКНЕНИМИ перериваннями (відео не страждає),
// далі приймаємо байти з вимкненими перериваннями (ядро lineRxCore).
static size_t lineRxBurst(uint8_t pin, const LineCfg& c, uint8_t* buf, size_t maxN, uint32_t firstMs, bool* stuck) {
  const int idle = c.inv ? LOW : HIGH;
  pinMode(pin, c.inv ? INPUT_PULLDOWN : INPUT_PULLUP);
  const uint32_t tw = millis();
  while (digitalRead(pin) == idle) {
    if (millis() - tw >= firstMs) return 0;
  }
  noInterrupts();
  const size_t n = lineRxCore(pin, c, buf, maxN, stuck, ESP.getCycleCount());
  interrupts();
  return n;
}

// Збирає пачки до totalMs або доки done(buf,n) не скаже, що відповідь повна.
static size_t lineRxCollect(uint8_t pin, const LineCfg& c, uint8_t* buf, size_t maxN, uint32_t totalMs,
                            bool (*done)(const uint8_t*, size_t), bool* stuck) {
  size_t n = 0;
  *stuck = false;
  const uint32_t t0 = millis();
  while (n < maxN) {
    const uint32_t el = millis() - t0;
    if (el >= totalMs) break;
    const size_t got = lineRxBurst(pin, c, buf + n, maxN - n, totalMs - el, stuck);
    n += got;
    if (got == 0 || *stuck) break;
    if (done && done(buf, n)) break;
  }
  return n;
}

// Діагностика лінії: рівень і кількість перепадів за ms мілісекунд (переривання увімкнені).
static uint32_t lineProbe(uint8_t pin, bool pullUp, uint32_t ms) {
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
  emitf("LINE pin=%u pull=%s first=%d last=%d edges=%lu low%%=%lu", pin, pullUp ? "up" : "down", first, prev,
        (unsigned long)edges, (unsigned long)(n ? lows * 100UL / n : 0));
  return edges;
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

static bool trampValid(const uint8_t* p) {
  if (p[0] != 0x0F || p[15] != 0) return false;
  uint8_t s = 0;
  for (int i = 1; i <= 13; i++) s += p[i];
  return p[14] == s;
}

// Шукає у потоці валідний кадр з потрібним op; ехо запиту ('r'/'v' з нульовою частотою) ігнорує.
static bool trampFind(const uint8_t* b, size_t n, char op, uint8_t* rsp) {
  bool found = false;
  for (size_t k = 0; k + 16 <= n; k++) {
    if (b[k] == 0x0F && b[k + 1] == (uint8_t)op && trampValid(b + k)) {
      const uint16_t f = (uint16_t)(b[k + 2] | (b[k + 3] << 8));
      if ((op == 'v' || op == 'r') && f == 0) continue;
      memcpy(rsp, b + k, 16);
      found = true;
    }
  }
  return found;
}

static char gTrampOp = 'v';
static bool trampDone(const uint8_t* b, size_t n) {
  uint8_t t[16];
  return trampFind(b, n, gTrampOp, t);
}

static void trampTx(int i, int c, char op, uint16_t val) {
  uint8_t req[16];
  trampBuild(req, op, val);
  logRaw("TX", TRAMP_C[c].tag, req, 16);
  lineTx(VTX[i].dataPin, TRAMP_C[c], req, 16);
}

// Запит із відповіддю: true = знайдено валідну відповідь на op.
static bool trampAsk(int i, int c, char op, uint8_t* rsp) {
  uint8_t req[16];
  trampBuild(req, op, 0);
  logRaw("TX", TRAMP_C[c].tag, req, 16);
  uint8_t buf[64];
  size_t n = 0;
  bool stuck = false;
  gTrampOp = op;
  lineXfer(VTX[i].dataPin, TRAMP_C[c], req, 16, buf, sizeof(buf), &n, &stuck);   // TX + миттєвий прийом
  if (!stuck && !trampDone(buf, n))
    n += lineRxCollect(VTX[i].dataPin, TRAMP_C[c], buf + n, sizeof(buf) - n, 450, trampDone, &stuck);
  logRaw("RX", TRAMP_C[c].tag, buf, n);
  if (stuck) emit("NOTE line_stuck_low: лінія тримається LOW (підтяжка до землі на вході VTX або VTX тримає лінію)");
  return trampFind(buf, n, op, rsp);
}

static void trampParseV(const uint8_t* r, TrampV* v) {
  v->freq = (uint16_t)(r[2] | (r[3] << 8));
  v->pw   = (uint16_t)(r[4] | (r[5] << 8));
  v->pit  = (r[7] != 0);
  v->rpt  = (uint16_t)(r[8] | (r[9] << 8));
}

static void trampStoreV(int i, const TrampV& v) {
  rt[i].freqMhz = v.freq;
  rt[i].powerRaw = v.pw;
  rt[i].pit = v.pit;
  rt[i].rpt = v.rpt;
}

// Команда F/P/I (без ACK) + readback 'v'. Якщо лінк не навчений — по черзі всі кандидати (команди ідемпотентні).
// true = readback отримано (out заповнено). *sent = команду фізично відправлено.
static bool trampSetRead(int i, char op, uint16_t val, TrampV* out, bool* sent) {
  int order[N_TRAMP_C];
  candOrder(i, N_TRAMP_C, order);
  if (blind[i]) {
    // VTX уже не відповідав: не чекаємо відповіді після кожного способу, шлемо всіма та пробуємо один readback
    for (int a = 0; a < N_TRAMP_C; a++) { trampTx(i, order[a], op, val); *sent = true; delay(150); }
    uint8_t r[16];
    if (trampAsk(i, order[0], 'v', r)) { trampParseV(r, out); linkIdx[i] = order[0]; blind[i] = false; return true; }
    return false;
  }
  for (int a = 0; a < N_TRAMP_C; a++) {
    const int c = order[a];
    trampTx(i, c, op, val);
    *sent = true;
    delay(350);                                      // Betaflight: ≥200 мс між запитами; старий код Spot: 350 мс
    for (int tries = 0; tries < 2; tries++) {
      uint8_t r[16];
      if (trampAsk(i, c, 'v', r)) {
        trampParseV(r, out);
        linkIdx[i] = c;
        blind[i] = false;
        return true;
      }
      delay(60);
    }
    if (linkIdx[i] >= 0) break;                      // лінк відомий — не дублювати команду іншим способом
  }
  blind[i] = true;                                   // VTX не відповів на readback — наступні команди без довгих очікувань
  return false;
}

// ---------- SmartAudio (TBS rev08/09 + практика Betaflight/ArduPilot) ----------
// Кадр: AA 55 cmd len payload crc8. CRC8 poly 0xD5 по ВСІХ байтах кадру до CRC (перевірено на прикладі AA 55 03 00 → 9F).
// cmd хоста = (cmd<<1)|1: Get 0x03, Power 0x05, Channel 0x07, Freq 0x09, Mode 0x0B.
// Відповідь: cmd 0x01/0x09/0x11 = v1/v2/v2.1; len може включати CRC (TBS) або ні (Betaflight) — визначаємо за збігом CRC.
static uint8_t crc8DVBS2(const uint8_t* d, size_t n) {
  uint8_t c = 0;
  for (size_t i = 0; i < n; i++) {
    c ^= d[i];
    for (int k = 0; k < 8; k++) c = (c & 0x80) ? (uint8_t)((c << 1) ^ 0xD5) : (uint8_t)(c << 1);
  }
  return c;
}

static size_t saBuild(uint8_t* f, uint8_t cmd, const uint8_t* payload, uint8_t plen) {
  size_t n = 0;
  f[n++] = 0x00;                       // dummy: лінія має бути LOW перед кадром
  f[n++] = 0xAA;
  f[n++] = 0x55;
  f[n++] = cmd;
  f[n++] = plen;
  for (uint8_t k = 0; k < plen; k++) f[n++] = payload[k];
  f[n] = crc8DVBS2(&f[1], n - 1);      // від AA до кінця payload
  n++;
  return n;
}

static bool saParse(const uint8_t* rx, size_t rn, uint8_t* rspCmd, uint8_t* rspData, uint8_t* rspLen) {
  for (size_t k = 0; k + 5 <= rn; k++) {
    if (rx[k] != 0xAA || rx[k + 1] != 0x55) continue;
    const uint8_t len = rx[k + 3];
    if (len < 1 || len > 40) continue;
    int plen2 = -1;
    if (k + 4 + len <= rn && crc8DVBS2(&rx[k], 4 + len - 1) == rx[k + 3 + len]) plen2 = len - 1;     // len включає CRC
    else if (k + 5 + len <= rn && crc8DVBS2(&rx[k], 4 + len) == rx[k + 4 + len]) plen2 = len;       // len без CRC
    else if (k + 4 + len <= rn) plen2 = len - 1;                                                    // клони: CRC не збігся
    if (plen2 < 0) continue;
    *rspCmd = rx[k + 2];
    *rspLen = (uint8_t)plen2;
    memcpy(rspData, &rx[k + 4], plen2);
    return true;
  }
  return false;
}

static bool saDone(const uint8_t* b, size_t n) {
  uint8_t c, d[40], l;
  return saParse(b, n, &c, d, &l);
}

static void saTx(int i, int c, uint8_t cmd, const uint8_t* payload, uint8_t plen) {
  uint8_t f[40];
  const size_t n = saBuild(f, cmd, payload, plen);
  logRaw("TX", SA_C[c].tag, f, n);
  lineTx(VTX[i].dataPin, SA_C[c], f, n);
}

static bool saAsk(int i, int c, uint8_t cmd, const uint8_t* payload, uint8_t plen, uint32_t listenMs,
                  uint8_t* rc, uint8_t* rd, uint8_t* rl) {
  uint8_t f[40];
  const size_t fn = saBuild(f, cmd, payload, plen);
  logRaw("TX", SA_C[c].tag, f, fn);
  uint8_t rx[64];
  size_t rn = 0;
  bool stuck = false;
  lineXfer(VTX[i].dataPin, SA_C[c], f, fn, rx, sizeof(rx), &rn, &stuck);   // TX + миттєвий прийом
  if (!stuck && !saDone(rx, rn))
    rn += lineRxCollect(VTX[i].dataPin, SA_C[c], rx + rn, sizeof(rx) - rn, listenMs, saDone, &stuck);
  logRaw("RX", SA_C[c].tag, rx, rn);
  if (stuck) emit("NOTE line_stuck: лінія не повертається в стан спокою");
  return saParse(rx, rn, rc, rd, rl);
}

// Розбір відповіді Get Settings
static bool saDecode(uint8_t c, const uint8_t* d, uint8_t l, SaInfo* out) {
  if ((c & 7) != 1 || l < 5) return false;
  out->ver = c >> 3;
  if (out->ver > 2) out->ver = 2;
  out->ch = d[0]; out->pow = d[1]; out->mode = d[2];
  out->freq = ((uint16_t)d[3] << 8) | d[4];
  out->dbm = 0; out->nLv = 0;
  if (out->ver == 2 && l >= 7) {
    out->dbm = d[5];
    const uint8_t cnt = l - 7;            // решта payload — dBm рівні (перший 0 = PIT пропускаємо)
    for (uint8_t k = 0; k < cnt && out->nLv < 8; k++) if (d[7 + k] > 0) out->lv[out->nLv++] = d[7 + k];
  }
  return true;
}

static bool saGetC(int i, int c, SaInfo* out, uint32_t listenMs) {
  uint8_t rc, rd[40], rl;
  if (!saAsk(i, c, 0x03, nullptr, 0, listenMs, &rc, rd, &rl)) return false;
  return saDecode(rc, rd, rl, out);
}

// Оновити rt[i] з відповіді SmartAudio
// T67 у відповіді завжди повідомляє freq=5865 (перевірено на залізі), правду каже лише номер каналу → частота за таблицею виробника.
static uint16_t saReportFreq(int i, const SaInfo& s) {
  if (i == 2 && s.ch < 64) return T67_FREQ[s.ch];
  return s.freq;
}

static void saApply(int i, const SaInfo& s) {
  rt[i].saVer = s.ver;
  rt[i].freqMhz = saReportFreq(i, s);
  rt[i].powerRaw = (s.ver == 2) ? s.dbm : s.pow;
  rt[i].pit = (s.mode & 0x02) != 0;      // bit1 = PitMode running
  rt[i].nLv = s.nLv;
  memcpy(rt[i].lv, s.lv, sizeof(rt[i].lv));
}

// Команда SmartAudio + readback Get Settings; якщо лінк не навчений — всі кандидати по черзі.
static bool saSetRead(int i, uint8_t cmd, const uint8_t* payload, uint8_t plen, SaInfo* out, bool* sent) {
  int order[N_SA_C];
  candOrder(i, N_SA_C, order);
  if (blind[i]) {
    for (int a = 0; a < N_SA_C; a++) { saTx(i, order[a], cmd, payload, plen); *sent = true; delay(150); }
    if (saGetC(i, order[0], out, 450)) { linkIdx[i] = order[0]; blind[i] = false; return true; }
    return false;
  }
  for (int a = 0; a < N_SA_C; a++) {
    const int c = order[a];
    uint8_t rc, rd[40], rl;
    saAsk(i, c, cmd, payload, plen, 350, &rc, rd, &rl);   // відповідь-ехо на SET читаємо, але їй не довіряємо
    *sent = true;
    delay(120);
    for (int tries = 0; tries < 2; tries++) {
      if (saGetC(i, c, out, 450)) {
        linkIdx[i] = c;
        blind[i] = false;
        return true;
      }
      delay(80);
    }
    if (linkIdx[i] >= 0) {
      // Лінк уже працював (стенд: T67 інколи не відповідає на перший запит після команди). SET ідемпотентний —
      // повторюємо його на тому ж лінку, даємо VTX більше часу і питаємо ще двічі, перш ніж оголосити «наосліп».
      saTx(i, c, cmd, payload, plen);
      *sent = true;
      delay(250);
      for (int tries = 0; tries < 2; tries++) {
        if (saGetC(i, c, out, 450)) {
          linkIdx[i] = c;
          blind[i] = false;
          return true;
        }
        delay(150);
      }
      break;
    }
  }
  blind[i] = true;
  return false;
}

// ---------- Операції (з readback) ----------
static uint32_t msSince(uint32_t t0) { return millis() - t0; }

// Опитати VTX: Tramp 'r'+'v', SmartAudio Get Settings. true = VTX відповів.
// quick = лише один кандидат лінку, один раунд (для VTX, що мовчав під час PROBE).
static bool queryVtx(int i, bool quick) {
  const int n = nCand(i);
  int order[N_SA_C];
  candOrder(i, n, order);
  const int cands = quick ? 1 : n;
  const int rounds = quick ? 1 : 2;
  for (int round = 0; round < rounds; round++) {
    if (round > 0) delay(700);
    for (int a = 0; a < cands; a++) {
      const int c = order[a];
      if (vproto(i) == PROTO_TRAMP) {
        uint8_t r[16];
        if (trampAsk(i, c, 'r', r)) {
          rt[i].rMin = (uint16_t)(r[2] | (r[3] << 8));
          rt[i].rMax = (uint16_t)(r[4] | (r[5] << 8));
          rt[i].rPow = (uint16_t)(r[6] | (r[7] << 8));
          linkIdx[i] = c;
        }
        TrampV v;
        bool ok = trampAsk(i, c, 'v', r);
        if (!ok && linkIdx[i] == c) { delay(100); ok = trampAsk(i, c, 'v', r); }
        if (ok) {
          trampParseV(r, &v);
          trampStoreV(i, v);
          linkIdx[i] = c;
          blind[i] = false;
          return true;
        }
      } else {
        SaInfo s;
        if (saGetC(i, c, &s, 600)) {
          saApply(i, s);
          linkIdx[i] = c;
          blind[i] = false;
          return true;
        }
        delay(60);
      }
    }
  }
  return false;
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
  rt[n].rpt = 0;
  rt[n].saVer = 255; rt[n].nLv = 0;
  relaySet(n, true);
  selected = n;
  rt[n].state = ST_POWER_ON_DATA_UNVERIFIED;
  delay(BOOT_MS);

  if (queryVtx(n, blind[n])) {
    rt[n].state = ST_CONFIG_CONFIRMED;
    emitf("RES #%lu OK state=CONFIG_CONFIRMED sel=%d freq=%u raw=%u link=%s ms=%lu",
          (unsigned long)id, n, rt[n].freqMhz, rt[n].powerRaw, linkName(n), (unsigned long)msSince(t0));
  } else {
    emitf("RES #%lu UNVERIFIED state=POWER_ON_DATA_UNVERIFIED sel=%d reason=%s_no_response ms=%lu",
          (unsigned long)id, n, vproto(n) == PROTO_TRAMP ? "tramp" : "smartaudio", (unsigned long)msSince(t0));
  }
  lineIdle(VTX[n].dataPin);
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
  if (queryVtx(selected, false)) {
    rt[selected].state = ST_CONFIG_CONFIRMED;
    emitf("RES #%lu OK state=CONFIG_CONFIRMED freq=%u raw=%u link=%s ms=%lu", (unsigned long)id,
          rt[selected].freqMhz, rt[selected].powerRaw, linkName(selected), (unsigned long)msSince(t0));
  } else {
    emitf("RES #%lu UNVERIFIED reason=no_response ms=%lu", (unsigned long)id, (unsigned long)msSince(t0));
  }
  lineIdle(VTX[selected].dataPin);
}

// Єдиний формат підсумку "команду надіслано, але VTX не відповів"
static void emitSentUnverified(uint32_t id, int i, const char* cmd, unsigned val, uint32_t t0) {
  rt[i].state = ST_CMD_SENT_UNVERIFIED;
  emitf("RES #%lu UNVERIFIED state=CMD_SENT_UNVERIFIED cmd=%s val=%u readback=none link=%s ms=%lu",
        (unsigned long)id, cmd, val, linkName(i), (unsigned long)msSince(t0));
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
  if (VTX[i].gridStep > 0) {
    const int gb = (int)VTX[i].gridBase, gs = (int)VTX[i].gridStep, d = (int)mhz - gb;
    if (d < 0 || d % gs != 0) {
      // VTX приймає лише точки своєї сітки; інші мовчки ігнорує. Не шлемо марну команду — одразу даємо найближчі допустимі.
      const int lo = (d < 0) ? gb : gb + (d / gs) * gs;
      emitf("RES #%lu FAIL reason=freq_not_on_vtx_grid freq=%u grid_base=%d grid_step=%d near_lo=%d near_hi=%d ms=%lu",
            (unsigned long)id, mhz, gb, gs, lo, (d < 0) ? gb : lo + gs, (unsigned long)msSince(t0));
      return;
    }
  }
  const bool ext = (mhz < VTX[i].freqMin || mhz > VTX[i].freqMax);
  uint16_t got = 0;
  bool ok = false, sent = false, chMatch = false;
  if (vproto(i) == PROTO_TRAMP) {
    if (rt[i].rMax > 0 && (mhz < rt[i].rMin || mhz > rt[i].rMax)) {   // VTX сам повідомив свій діапазон (Tramp 'r')
      emitf("RES #%lu FAIL reason=out_of_vtx_range freq=%u vtx_min=%u vtx_max=%u ms=%lu",
            (unsigned long)id, mhz, rt[i].rMin, rt[i].rMax, (unsigned long)msSince(t0));
      return;
    }
    TrampV v;
    ok = trampSetRead(i, 'F', mhz, &v, &sent);
    if (ok) { trampStoreV(i, v); got = v.freq; }
  } else {
    const int ci = saChannelIndex(i, mhz);          // за таблицею: канал за індексом (FACTORY mode)
    SaInfo s;
    // Стенд (T67): приблизно кожен 4-й SET губиться, а readback віддає СТАРИЙ стан. Тому при розбіжності
    // (або без відповіді) повторюємо SET один раз; вердикт усе одно виносить лише readback.
    for (int att = 0; att < 2; att++) {
      if (ci >= 0) {
        uint8_t pc = (uint8_t)ci;
        ok = saSetRead(i, 0x07, &pc, 1, &s, &sent);
      } else {
        uint8_t p[2] = {(uint8_t)(mhz >> 8), (uint8_t)(mhz & 0xFF)};
        ok = saSetRead(i, 0x09, p, 2, &s, &sent);
      }
      if (ok) { saApply(i, s); got = saReportFreq(i, s); chMatch = (ci >= 0 && s.ch == (uint8_t)ci); }
      if (ok && (got == mhz || chMatch)) break;
      if (att == 0) delay(200);
    }
  }
  lineIdle(VTX[i].dataPin);
  if (!ok) { emitSentUnverified(id, i, "FREQ", mhz, t0); return; }
  rt[i].freqMhz = got;
  if (got == mhz || chMatch) {
    rt[i].state = ST_CONFIG_CONFIRMED;
    emitf("RES #%lu OK state=CONFIG_CONFIRMED freq=%u readback=%u ext=%d link=%s%s ms=%lu",
          (unsigned long)id, mhz, got, ext ? 1 : 0, linkName(i),
          (got != mhz) ? " note=channel_confirmed_freq_differs_from_table" : "", (unsigned long)msSince(t0));
  } else {
    rt[i].state = ST_ERROR;
    emitf("RES #%lu FAIL state=ERROR freq=%u readback=%u ext=%d reason=readback_mismatch link=%s ms=%lu",
          (unsigned long)id, mhz, got, ext ? 1 : 0, linkName(i), (unsigned long)msSince(t0));
  }
}

static void doPower(uint32_t id, uint16_t raw) {
  uint32_t t0 = millis();
  if (!requireSelected(id, "POWER", t0)) return;
  int i = selected;
  uint16_t got = 0;
  bool ok = false, sent = false;
  if (vproto(i) == PROTO_TRAMP) {
    TrampV v;
    ok = trampSetRead(i, 'P', raw, &v, &sent);
    if (ok) { trampStoreV(i, v); got = v.pw; }
  } else {
    // v2.1: 0x80|dBm ; v2: індекс таблиці ; v1: значення DAC
    uint8_t pl = (rt[i].saVer == 2) ? (uint8_t)(0x80 | (raw & 0x7F)) : (uint8_t)raw;
    SaInfo s;
    for (int att = 0; att < 2; att++) {      // той самий повтор SET при розбіжності, що й у FREQ
      ok = saSetRead(i, 0x05, &pl, 1, &s, &sent);
      if (ok) { saApply(i, s); got = rt[i].powerRaw; }
      if (ok && got == raw) break;
      if (att == 0) delay(200);
    }
  }
  lineIdle(VTX[i].dataPin);
  if (!ok) { emitSentUnverified(id, i, "POWER", raw, t0); return; }
  rt[i].powerRaw = got;
  if (got == raw) {
    rt[i].state = ST_CONFIG_CONFIRMED;
    // raw НЕ є мВт: ніяких «мВт» у відповіді, лише сирий код, readback і (Tramp) фактична потужність, яку звітує VTX
    emitf("RES #%lu OK state=CONFIG_CONFIRMED power_raw=%u readback=%u rpt=%u rf=unmeasured link=%s ms=%lu",
          (unsigned long)id, raw, got, rt[i].rpt, linkName(i), (unsigned long)msSince(t0));
  } else {
    rt[i].state = ST_ERROR;
    emitf("RES #%lu FAIL state=ERROR power_raw=%u readback=%u rpt=%u reason=readback_mismatch link=%s ms=%lu",
          (unsigned long)id, raw, got, rt[i].rpt, linkName(i), (unsigned long)msSince(t0));
  }
}

// on=true: PIT увімкнути; false: вимкнути
static void doPit(uint32_t id, bool on) {
  uint32_t t0 = millis();
  if (!requireSelected(id, "PIT", t0)) return;
  int i = selected;
  bool pitNow = false, ok = false, sent = false;
  if (vproto(i) == PROTO_TRAMP) {
    TrampV v;
    ok = trampSetRead(i, 'I', on ? 0 : 1, &v, &sent);   // Betaflight: 0 = pit on, 1 = pit off
    if (ok) { trampStoreV(i, v); pitNow = v.pit; }
  } else {
    uint8_t pl = on ? 0x01 : 0x04;          // 0x01 in-range pit on, 0x04 pit off (TBS rev09)
    SaInfo s;
    ok = saSetRead(i, 0x0B, &pl, 1, &s, &sent);
    if (ok) { saApply(i, s); pitNow = rt[i].pit; }
  }
  lineIdle(VTX[i].dataPin);
  if (!ok) { emitSentUnverified(id, i, on ? "PIT" : "UNPIT", on ? 1 : 0, t0); return; }
  rt[i].pit = pitNow;
  if (pitNow == on) {
    rt[i].state = on ? ST_PIT_CONFIRMED_BY_DEVICE : ST_CONFIG_CONFIRMED;
    emitf("RES #%lu OK state=%s rf=unmeasured link=%s ms=%lu", (unsigned long)id, stateName(rt[i].state), linkName(i), (unsigned long)msSince(t0));
  } else {
    rt[i].state = ST_PIT_REQUESTED_UNVERIFIED;
    emitf("RES #%lu UNVERIFIED state=PIT_REQUESTED_UNVERIFIED pit_readback=%d rf=unmeasured link=%s ms=%lu",
          (unsigned long)id, pitNow ? 1 : 0, linkName(i), (unsigned long)msSince(t0));
  }
}

// ---------- ДІАГНОСТИКА (PROBE) ----------
// Електричні рівні лінії: підтяжка вгору/вниз, активне утримання, «залипання» після відпускання.
// Повертає: 0 = висить у повітрі (нічого сильного на лінії), 1 = лінія тримається HIGH ззовні, 2 = LOW ззовні, 3 = інше.
static int probeLevels(int n) {
  const uint8_t pin = VTX[n].dataPin;
  pinMode(pin, INPUT_PULLUP);   delay(3); const int pu = digitalRead(pin);
  pinMode(pin, INPUT_PULLDOWN); delay(3); const int pd = digitalRead(pin);
  pinMode(pin, OUTPUT); digitalWrite(pin, HIGH); delayMicroseconds(300); const int dh = digitalRead(pin);
  pinMode(pin, INPUT);  delayMicroseconds(150); const int rh = digitalRead(pin);   // після відпускання з HIGH
  pinMode(pin, OUTPUT); digitalWrite(pin, LOW);  delayMicroseconds(300); const int dl = digitalRead(pin);
  pinMode(pin, INPUT);  delayMicroseconds(150); const int rl = digitalRead(pin);   // після відпускання з LOW
  lineIdle(pin);
  int verdict = 3;
  const char* name = "OTHER";
  if (pu == 1 && pd == 0) { verdict = 0; name = "FLOATING"; }
  else if (pu == 1 && pd == 1) { verdict = 1; name = "HELD_HIGH_EXTERNAL"; }
  else if (pu == 0 && pd == 0) { verdict = 2; name = "HELD_LOW_EXTERNAL"; }
  emitf("PRB vtx=%d pin=%u pu=%d pd=%d drive_hi=%d rel_after_hi=%d drive_lo=%d rel_after_lo=%d verdict=%s",
        n, pin, pu, pd, dh, rh, dl, rl, name);
  return verdict;
}

static void doProbe(uint32_t id, int n) {
  const uint32_t t0 = millis();
  if (n < 0 || n >= N_VTX) {
    emitf("RES #%lu FAIL reason=bad_vtx_index ms=%lu", (unsigned long)id, (unsigned long)msSince(t0));
    return;
  }
  relaysAllOff();
  selected = -1;
  delay(400);
  rt[n].rMin = rt[n].rMax = rt[n].rPow = 0;
  rt[n].rpt = 0;
  rt[n].saVer = 255; rt[n].nLv = 0;
  relaySet(n, true);
  selected = n;
  rt[n].state = ST_POWER_ON_DATA_UNVERIFIED;
  const uint8_t pin = VTX[n].dataPin;
  emitf("PRB start vtx=%d name=\"%s\" pin=%u table_proto=%s cpu_mhz=%u", n, VTX[n].name, pin,
        VTX[n].proto == PROTO_TRAMP ? "TRAMP" : "SMARTAUDIO", (unsigned)getCpuFrequencyMhz());

  // 1) Слухаємо лінію, поки VTX завантажується (≈2.7 с): чи говорить він сам?
  uint32_t edges = 0;
  for (int w = 0; w < 8; w++) edges += lineProbe(pin, true, 450);   // ≈3.6 с: SPOT відповідає лише через ≈3.5 с після подачі живлення
  // 2) Рівні лінії
  const int lvl = probeLevels(n);

  // 3) Tramp: кожен кандидат, запити 'r' і 'v'
  int trampOk = -1;
  TrampV tv = {0, 0, 0, false};
  for (int c = 0; c < N_TRAMP_C && trampOk < 0; c++) {
    uint8_t r[16];
    if (trampAsk(n, c, 'r', r)) {
      rt[n].rMin = (uint16_t)(r[2] | (r[3] << 8));
      rt[n].rMax = (uint16_t)(r[4] | (r[5] << 8));
      rt[n].rPow = (uint16_t)(r[6] | (r[7] << 8));
      trampOk = c;
    }
    delay(100);
    if (trampAsk(n, c, 'v', r)) { trampParseV(r, &tv); trampOk = c; }
    delay(100);
  }
  // 4) SmartAudio: кожен кандидат, Get Settings
  int saOk = -1;
  SaInfo sv;
  memset(&sv, 0, sizeof(sv));
  for (int c = 0; c < N_SA_C && saOk < 0 && trampOk < 0; c++) {   // якщо Tramp відповів — SmartAudio не чіпаємо
    if (saGetC(n, c, &sv, 700)) saOk = c;
    delay(100);
  }
  lineIdle(pin);

  // 5) Підсумок і навчання лінку
  const Proto tbl = VTX[n].proto;
  Proto found = tbl;
  bool any = (trampOk >= 0) || (saOk >= 0);
  if (trampOk >= 0 && saOk < 0) found = PROTO_TRAMP;
  else if (saOk >= 0 && trampOk < 0) found = PROTO_SMARTAUDIO;
  protoOv[n] = (found == tbl) ? -1 : (int8_t)found;
  blind[n] = !any;
  if (found == PROTO_TRAMP) {
    linkIdx[n] = (int8_t)trampOk;
    if (trampOk >= 0) trampStoreV(n, tv);
  } else {
    linkIdx[n] = (int8_t)saOk;
    if (saOk >= 0) saApply(n, sv);
  }
  if (any) rt[n].state = ST_CONFIG_CONFIRMED;
  const char* lv = (lvl == 0) ? "FLOATING" : (lvl == 1) ? "HELD_HIGH" : (lvl == 2) ? "HELD_LOW" : "OTHER";
  emitf("PRB result vtx=%d tramp=%s sa=%s proto=%s boot_edges=%lu line=%s freq=%u raw=%u rpt=%u",
        n, trampOk >= 0 ? TRAMP_C[trampOk].tag : "none", saOk >= 0 ? SA_C[saOk].tag : "none",
        found == PROTO_TRAMP ? "TRAMP" : "SMARTAUDIO", (unsigned long)edges, lv,
        rt[n].freqMhz, rt[n].powerRaw, rt[n].rpt);
  if (!any) {
    if (lvl == 2) emit("PRB hint: лінія тримається LOW зовні — на вході VTX підтяжка до землі, або дріт іде на RX-пад VTX без зворотного каналу. Команди йдуть push-pull; readback неможливий без окремого проводу від TX-пада VTX.");
    else if (lvl == 0) emit("PRB hint: лінія «висить у повітрі» — перевірте, що дріт DATA припаяний до правильного пада (Tramp/SA/IRC) і є спільна земля.");
    else emit("PRB hint: лінія з підтяжкою, але VTX не відповідає — VTX може бути лише на прийом (readback недоступний) або потрібне довше завантаження.");
  }
  if (any) {
    emitf("RES #%lu OK probe=1 vtx=%d proto=%s link=%s line=%s ms=%lu", (unsigned long)id, n,
          found == PROTO_TRAMP ? "TRAMP" : "SMARTAUDIO", linkName(n), lv, (unsigned long)msSince(t0));
  } else {
    emitf("RES #%lu UNVERIFIED probe=1 vtx=%d reason=no_reply_any_protocol line=%s ms=%lu",
          (unsigned long)id, n, lv, (unsigned long)msSince(t0));
  }
}

// ---------- SCOPE: «осцилограф» лінії даних (діагностика, коли протокол/полярність невідомі) ----------
// SCOPE <vtx> [кандидат]  — живить VTX (≈3.6 с), надсилає один запит (Tramp 'v' або SmartAudio Get) обраним кандидатом
// і записує всі перепади рівня на лінії одразу після кадру (до 70 мс, роздільність ≈1 мкс).
// Кандидат 9 = пасивно, без передачі. Вивід: SCOPE … t:рівень, де t — мкс від кінця передачі.
#define SCOPE_MAX 480
static uint32_t scopeT[SCOPE_MAX];
static uint8_t  scopeV[SCOPE_MAX];

static void doScope(uint32_t id, int n, int cand) {
  const uint32_t t0 = millis();
  if (n < 0 || n >= N_VTX) {
    emitf("RES #%lu FAIL reason=bad_vtx_index ms=%lu", (unsigned long)id, (unsigned long)msSince(t0));
    return;
  }
  const uint8_t pin = VTX[n].dataPin;
  if (selected != n || !rt[n].powered) {
    relaysAllOff();
    selected = -1;
    delay(400);
    relaySet(n, true);
    selected = n;
    delay(3600);                                    // повне завантаження VTX
  }
  const bool passive = (cand == 9);
  const bool isTr = (vproto(n) == PROTO_TRAMP);
  const int nc = isTr ? N_TRAMP_C : N_SA_C;
  if (!passive && (cand < 0 || cand >= nc)) cand = 0;
  const LineCfg& lc = passive ? (isTr ? TRAMP_C[0] : SA_C[0]) : (isTr ? TRAMP_C[cand] : SA_C[cand]);

  pinMode(pin, lc.inv ? INPUT_PULLDOWN : INPUT_PULLUP);
  delay(5);
  const int lvBefore = digitalRead(pin);
  if (!passive) {
    uint8_t f[40];
    size_t fn;
    if (isTr) { uint8_t p[16]; trampBuild(p, 'v', 0); memcpy(f, p, 16); fn = 16; }
    else      { fn = saBuild(f, 0x03, nullptr, 0); }
    logRaw("TX", lc.tag, f, fn);
    // передача без викиду рівня в INPUT_PULLUP: після кадру одразу вмикаємо запис
    const uint32_t cpb = cycPerBit(lc.baud);
    const int idle = lc.inv ? LOW : HIGH;
    const int act  = lc.inv ? HIGH : LOW;
    if (lc.drive == DR_PP || lc.inv) pinMode(pin, OUTPUT);
    else { pinMode(pin, OUTPUT_OPEN_DRAIN); gpio_pullup_en((gpio_num_t)pin); }
    digitalWrite(pin, idle);
    noInterrupts();
    uint32_t t = ESP.getCycleCount() + 3 * cpb;
    waitCyc(t);
    for (size_t i = 0; i < fn; i++) {
      const uint8_t v = f[i];
      digitalWrite(pin, act);  t += cpb; waitCyc(t);
      for (int k = 0; k < 8; k++) {
        const int bit = ((v >> k) & 1) ^ (lc.inv ? 1 : 0);
        digitalWrite(pin, bit ? HIGH : LOW); t += cpb; waitCyc(t);
      }
      digitalWrite(pin, idle); t += cpb * lc.stop; waitCyc(t);
    }
    pinMode(pin, lc.inv ? INPUT_PULLDOWN : INPUT_PULLUP);
  } else {
    noInterrupts();
  }
  const uint32_t mhz = (uint32_t)getCpuFrequencyMhz();
  const uint32_t cStart = ESP.getCycleCount();
  const uint32_t cMax = mhz * 70000UL;
  int prev = digitalRead(pin);
  const int first = prev;
  uint32_t cnt = 0;
  while (cnt < SCOPE_MAX) {
    const int v = digitalRead(pin);
    const uint32_t dt = ESP.getCycleCount() - cStart;
    if (dt > cMax) break;
    if (v != prev) { scopeT[cnt] = dt / mhz; scopeV[cnt] = (uint8_t)v; cnt++; prev = v; }
  }
  interrupts();
  lineIdle(pin);
  emitf("SCOPE vtx=%d link=%s before=%d first=%d edges=%lu full=%d window_us=70000", n, passive ? "passive" : lc.tag,
        lvBefore, first, (unsigned long)cnt, cnt >= SCOPE_MAX ? 1 : 0);
  char line[200];
  uint32_t k = 0;
  while (k < cnt) {
    int len = snprintf(line, sizeof(line), "SCOPE e");
    for (int j = 0; j < 16 && k < cnt; j++, k++) {
      len += snprintf(line + len, sizeof(line) - len, " %lu:%u", (unsigned long)scopeT[k], (unsigned)scopeV[k]);
    }
    emit(line);
    delay(8);
  }
  emitf("RES #%lu OK scope=1 vtx=%d edges=%lu ms=%lu", (unsigned long)id, n, (unsigned long)cnt, (unsigned long)msSince(t0));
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
    emitf("RES #%lu OK fw=%s vtx=%d cap=probe,link,scope", (unsigned long)id, FW_VERSION, N_VTX);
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
  } else if (!strcmp(cmd, "PROBE")) {
    doProbe(id, arg ? atoi(arg) : (int)selected);
  } else if (!strcmp(cmd, "SCOPE")) {
    int sv = arg ? atoi(arg) : (int)selected, sc = 0;
    const char* sp2 = arg ? strchr(arg, ' ') : nullptr;
    if (sp2) sc = atoi(sp2 + 1);
    doScope(id, sv, sc);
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
        : (rt[selected].state == ST_ERROR) ? C_RED : C_YELLOW;   // CMD_SENT_UNVERIFIED та інші непідтверджені — жовтий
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
  videoOut.setCursor(16, 168);
  snprintf(line, sizeof(line), "LINK: %s", has ? linkName(selected) : "-");
  videoOut.print(line);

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
