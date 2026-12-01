#include <Arduino.h>
#include <WiFi.h>
#include <Preferences.h>
#include <Update.h>
#include <ESPmDNS.h>
#include <ArduinoOTA.h>
#include <esp_wifi.h>
#include <esp_sleep.h>
#include <esp_sntp.h>
#include <sys/time.h>
#include <time.h>
#include <driver/gpio.h>
#include "soc/gpio_reg.h"
#include "driver/i2c.h"
#include "hal/i2c_ll.h"
#include "soc/i2c_struct.h"

#ifndef FW_VERSION
#define FW_VERSION "dev"
#endif

// ---------------- Pins ----------------
#define PIN_BTN 9             // SuperMini BOOT button, active low
#define PIN_PWR 5

#define PIN_TMS 1
#define PIN_TCK 2
#define PIN_TDO 3
#define PIN_TDI 4
#define PIN_LED 8             // SuperMini blue LED, active low

#define M_TCK (1UL << PIN_TCK)
#define M_TMS (1UL << PIN_TMS)
#define M_TDI (1UL << PIN_TDI)

#define PIN_SDA    6          // 5-EEPROM -> FPGA P2 (software master)
#define PIN_SCL    7          // 6-EEPROM -> FPGA P1
#define FPGA_ADDR  0x42
// #define I2C_FREQ   400000
#define SI2C_US    1          // soft I2C half-bit delay (~250-300 kHz)

#define RTC_SDA    10         // DS3231 "D"
#define RTC_SCL    0          // DS3231 "C"
#define RTC_ADDR   0x68
#define RTC_NREG   19         // 0x00..0x12
#define RTC_HZ     100000
#define NTP1       "a.st1.ntp.br"
#define NTP2       "pool.ntp.org"

// ---------------- Config ----------------
#define SETTLE_NOPS      20
#define MAX_BYTES      8192            // per TMS/TDI buffer
#define XVC_VECLEN    16384            // reported in getinfo (= 2 * MAX_BYTES)
#define IO_TIMEOUT     2000            // ms
#define BAUD_RATE   2000000            // USB CDC

static_assert(XVC_VECLEN == 2 * MAX_BYTES, "XVC_VECLEN must be 2*MAX_BYTES");

static bool usbActive = false;
#define LOG(...) do { if (!usbActive) Serial.printf(__VA_ARGS__); } while (0)

#define STR_(x) #x
#define STR(x)  STR_(x)

// Defaults (stored in NVS, changed via commands)
#define DEF_AP_SSID      "ESP32-XVC"
#define DEF_AP_PASS      "xvc12345"
#define DEF_CHANNEL      11              // 0 = auto
#define DEF_BW           40              // MHz
#define DEF_POWER_Q      8               // quarter-dBm (8 = 2 dBm)
#define DEF_CYCLE_S      180             // sta_timeout = 0 -> 180 s
#define MAX_SLEEP_S      604800          // 7 days
#define HOSTNAME         "esp-1013dw"
#define OTA_PASS         "xvc54321"      // ArduinoOTA (espota) password
#define XVC_PORT         2542
#define CMD_LEN          160
#define DEF_TZ           "<-03>3"        // America/Sao_Paulo (POSIX)
#define DEF_RTC_SAVE     10              // min

#define CAPTURE_SIZE  32768
#define CHUNK         128                 // Arduino-ESP32 Wire buffer limit

static uint8_t tmsBuf[MAX_BYTES], tdiBuf[MAX_BYTES], tdoBuf[MAX_BYTES];

WiFiServer server(XVC_PORT);
WiFiClient client;
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;

static volatile int16_t tempQ = 25 * 4;      // quarter °C
static float ahtT = NAN, ahtRH = NAN;

// ---------------- Settings ----------------
struct Config {
  String apSsid, apPass, staSsid, staPass, tz;
  uint16_t staTimeout;   // 0 = DEF_CYCLE_S
  uint8_t  channel;      // 0 = auto
  uint8_t  bw;           // 20 | 40
  int8_t   powerQ;       // quarter-dBm
  uint32_t sleepS;       // 0 = off
  uint32_t radioS;       // 0 = radio always on
  uint16_t rtcSaveMin;   // 0 = save only on set/NTP
} cfg;

static Preferences prefs;
#define NS "esp1013dw"

enum WState { W_STA_CONN, W_STA_OK, W_AP };
static WState wst = W_AP;
static uint32_t wT0 = 0, lastActivity = 0;
static bool radioOn = true;

static void loadCfg() {
  prefs.begin(NS, true);
  cfg.apSsid     = prefs.getString("ap_ssid", DEF_AP_SSID);
  cfg.apPass     = prefs.getString("ap_pass", DEF_AP_PASS);
  cfg.staSsid    = prefs.getString("sta_ssid", "");
  cfg.staPass    = prefs.getString("sta_pass", "");
  cfg.staTimeout = prefs.getUShort("sta_to", 0);
  cfg.channel    = prefs.getUChar("chan", DEF_CHANNEL);
  cfg.bw         = prefs.getUChar("bw", DEF_BW);
  cfg.powerQ     = prefs.getChar("pwr", DEF_POWER_Q);
  cfg.sleepS     = prefs.getUInt("sleep", 0);
  cfg.tz         = prefs.getString("tz", DEF_TZ);
  cfg.radioS     = prefs.getUInt("radio", 0);
  cfg.rtcSaveMin = prefs.getUShort("rtc_save", DEF_RTC_SAVE);
  prefs.end();
}

static void saveCfg() {
  prefs.begin(NS, false);
  prefs.putString("ap_ssid", cfg.apSsid);
  prefs.putString("ap_pass", cfg.apPass);
  prefs.putString("sta_ssid", cfg.staSsid);
  prefs.putString("sta_pass", cfg.staPass);
  prefs.putUShort("sta_to", cfg.staTimeout);
  prefs.putUChar("chan", cfg.channel);
  prefs.putUChar("bw", cfg.bw);
  prefs.putChar("pwr", cfg.powerQ);
  prefs.putUInt("sleep", cfg.sleepS);
  prefs.putString("tz", cfg.tz);
  prefs.putUInt("radio", cfg.radioS);
  prefs.putUShort("rtc_save", cfg.rtcSaveMin);
  prefs.end();
}

static uint32_t cycleS(uint16_t t) { return t ? t : DEF_CYCLE_S; }
static uint32_t cycleMs() { return cycleS(cfg.staTimeout) * 1000UL; }
static bool staEnabled() { return cfg.staSsid.length() > 0; }

// ---------------- JTAG ----------------
static inline void IRAM_ATTR settle() {
  for (int i = 0; i < SETTLE_NOPS; i++) __asm__ __volatile__("nop");
}

static inline uint8_t IRAM_ATTR clk(bool tms, bool tdi) {
  uint32_t set = (tms ? M_TMS : 0) | (tdi ? M_TDI : 0);
  uint32_t clr = (tms ? 0 : M_TMS) | (tdi ? 0 : M_TDI);
  portENTER_CRITICAL(&mux);
  REG_WRITE(GPIO_OUT_W1TC_REG, M_TCK);                   // falling edge: target updates TDO
  REG_WRITE(GPIO_OUT_W1TC_REG, clr);
  REG_WRITE(GPIO_OUT_W1TS_REG, set);
  settle(); settle(); settle();
  uint8_t v = (REG_READ(GPIO_IN_REG) >> PIN_TDO) & 1;    // sample just before rise
  REG_WRITE(GPIO_OUT_W1TS_REG, M_TCK);                   // rising edge: target samples TMS/TDI
  settle(); settle();
  portEXIT_CRITICAL(&mux);
  return v;
}

static void tapReset() {                                 // 6x TMS=1 -> Test-Logic-Reset
  for (int i = 0; i < 6; i++) clk(true, false);
  REG_WRITE(GPIO_OUT_W1TC_REG, M_TCK);                   // idle with TCK low
}

// ---------------- Stream I/O ----------------
static bool linkAlive(Stream& s) {
  if (&s == &client) return client.connected();
  return true;
}

static bool readN(Stream& s, uint8_t* buf, size_t n, uint32_t to = IO_TIMEOUT) {
  size_t got = 0; uint32_t t0 = millis();
  while (got < n) {
    int a = s.available();
    if (a > 0) {
      size_t r = s.readBytes(buf + got, min((size_t)a, n - got));
      if (r) { got += r; t0 = millis(); }
    } else if (!linkAlive(s) || millis() - t0 > to) return false;
    else delay(0);
  }
  return true;
}

static bool writeN(Stream& s, const uint8_t* buf, size_t n) {
  size_t sent = 0; uint32_t t0 = millis();
  while (sent < n) {
    size_t w = s.write(buf + sent, n - sent);
    if (w > 0) { sent += w; t0 = millis(); }
    else if (!linkAlive(s) || millis() - t0 > IO_TIMEOUT) return false;
    else delay(1);
  }
  if (&s == &client) s.flush();
  return true;
}

static void flushIn(Stream& s) { while (s.available()) s.read(); }

static void reply(Stream& s, const char* msg) {
  s.print(msg);
  if (&s == &client) s.flush();
}

static void rebootReply(Stream& s) {
  reply(s, "OK rebooting\n");
  delay(300);
  ESP.restart();
}

// ---------------- LED ----------------
static void ledSet(bool on) { digitalWrite(PIN_LED, on ? LOW : HIGH); }

static void ledTick() {
  if (!radioOn) { ledSet(false); return; }
  uint32_t half;                                         // toggle period (ms), 0 = steady
  bool steady = false;
  switch (wst) {
    case W_STA_CONN: half = 250; break;                  // 2 blinks/s
    case W_STA_OK:   half = 0; break;                    // off
    default:
      if (WiFi.softAPgetStationNum() > 0 || client.connected()) { half = 0; steady = true; }
      else half = 500;                                   // 1 blink/s
  }
  ledSet(half ? (millis() / half) & 1 : steady);
}

// ---------------- Soft I2C master (FPGA) ----------------
static int sSda = PIN_SDA, sScl = PIN_SCL;

static inline void hd() { delayMicroseconds(SI2C_US); }
static inline void sdaW(bool v) { digitalWrite(sSda, v); }
static inline void sclL() { digitalWrite(sScl, LOW); }
static bool sclH() {                                   // release SCL, honor stretching
  digitalWrite(sScl, HIGH);
  uint32_t t = micros();
  while (!digitalRead(sScl)) if (micros() - t > 2000) return false;
  return true;
}
static void siPins() {
  for (int p : {sSda, sScl}) {
    pinMode(p, OUTPUT_OPEN_DRAIN);
    digitalWrite(p, HIGH);
    gpio_pullup_en((gpio_num_t)p);                     // board pull-ups to ~2.9 V
  }
}
static void siStart() { sdaW(1); sclH(); hd(); sdaW(0); hd(); sclL(); hd(); }
static void siStop()  { sdaW(0); hd(); sclH(); hd(); sdaW(1); hd(); }

static bool siWrite(uint8_t b) {
  for (int i = 7; i >= 0; i--) { sdaW((b >> i) & 1); hd(); sclH(); hd(); sclL(); }
  sdaW(1); hd(); sclH(); hd();
  bool ack = !digitalRead(sSda);
  sclL(); hd();
  return ack;
}

static uint8_t siRead(bool ack) {
  uint8_t v = 0; sdaW(1);
  for (int i = 0; i < 8; i++) { hd(); sclH(); hd(); v = (v << 1) | digitalRead(sSda); sclL(); }
  sdaW(!ack); hd(); sclH(); hd(); sclL(); sdaW(1);
  return v;
}

static bool siProbe(uint8_t a7) { siStart(); bool a = siWrite(a7 << 1); siStop(); return a; }

// ---------------- I2C tools ----------------
static inline uint8_t fakeMem(uint16_t a) {
  uint16_t x = (uint16_t)(a * 0x6D2B);
  return (x >> 8) ^ (x & 0xFF);
}

static int scanBus(Stream& s) {
  siPins(); delay(2);
  s.printf("SDA=%d SCL=%d  idle: SDA=%d SCL=%d\n", sSda, sScl, digitalRead(sSda), digitalRead(sScl));
  int found = 0;
  for (uint8_t a = 0x08; a < 0x78; a++)
    if (siProbe(a)) { found++; s.printf("  0x%02X\n", a); }
  if (!found) s.print("  none\n");
  return found;
}

// --- Free a stuck bus: 9 SCL pulses + STOP ---
static void i2cRecover(Stream& s) {
  siPins();
  for (int i = 0; i < 9 && !digitalRead(sSda); i++) {
    sclL(); delayMicroseconds(20); sclH(); delayMicroseconds(20);
  }
  siStop();
  s.printf("recover: SDA=%d SCL=%d\n", digitalRead(sSda), digitalRead(sScl));
}

static int bbAck(int sda, int scl, uint8_t a7) {
  sSda = sda; sScl = scl; siPins();
  int ack = siProbe(a7);
  siStop();
  sSda = PIN_SDA; sScl = PIN_SCL; siPins();
  return ack;
}

static bool fpgaSetPtr() {
  siStart();
  bool ok = siWrite(FPGA_ADDR << 1) && siWrite(0) && siWrite(0);
  siStop();
  return ok;
}

static void fpgaTest(Stream& s) {
  bool ok = fpgaSetPtr();
  siStart();
  ok = siWrite((FPGA_ADDR << 1) | 1) && ok;
  int bad = 0;
  s.printf("ack=%d:", ok);
  for (int i = 0; i < 16; i++) {
    uint8_t v = siRead(i < 15);
    s.printf(" %02X", v);
    if (v != fakeMem(i)) bad++;
  }
  siStop();
  s.printf(" %s\n", (ok && !bad) ? "OK" : "FAIL");
}

static void i2cInfo(Stream& s) {
  i2cRecover(s);                       // also re-inits Wire at 10 kHz
  scanBus(s);                          // should list 0x42
  s.printf("bb 0x42 normal=%d swapped=%d\n",
           bbAck(PIN_SDA, PIN_SCL, FPGA_ADDR), bbAck(PIN_SCL, PIN_SDA, FPGA_ADDR));
  fpgaTest(s);
  reply(s, "OK\n");
}

// raw=false: verify and print stats; raw=true: send the binary to the client
static void fpgaRead(Stream& s, uint32_t len, bool raw) {
  if (!fpgaSetPtr()) { if (!raw) reply(s, "no ACK\n"); return; }
  siStart();
  if (!siWrite((FPGA_ADDR << 1) | 1)) { siStop(); if (!raw) reply(s, "no ACK\n"); return; }

  static uint8_t buf[CHUNK];
  uint32_t bad = 0, sum = 0, t0 = micros();
  for (uint32_t off = 0; off < len; off += CHUNK) {
    uint32_t want = min((uint32_t)CHUNK, len - off);
    for (uint32_t i = 0; i < want; i++) buf[i] = siRead(off + i < len - 1);
    if (raw) {
      if (!writeN(s, buf, want)) { if (off + want < len) siRead(false); siStop(); return; }
      continue;
    }
    for (uint32_t i = 0; i < want; i++) {
      sum += buf[i];
      if (buf[i] != fakeMem(off + i)) {
        if (bad < 8) s.printf("  @%04X got %02X exp %02X\n", off + i, buf[i], fakeMem(off + i));
        bad++;
      }
    }
  }
  siStop();
  uint32_t us = micros() - t0;
  if (!raw) {
    s.printf("%u B in %u ms = %.1f kB/s, sum=%08X, errors=%u %s\n",
             len, us / 1000, len * 1000.0f / us, sum, bad, bad ? "FAIL" : "OK");
    if (&s == &client) s.flush();
  }
}

// ---------------- AHT20/BMP280  ----------------

static bool siWriteBytes(uint8_t a, const uint8_t* d, int n) {
  siStart(); bool ok = siWrite(a << 1);
  for (int i = 0; ok && i < n; i++) ok = siWrite(d[i]);
  siStop(); return ok;
}

static void ahtTick() {                       // call from loop()
  static uint32_t t0 = 0; static uint8_t st = 0;
  const uint8_t AHT = 0x38;
  uint32_t now = millis();
  if (st == 0 && now - t0 >= 2000) {          // trigger every 2 s
    siPins();
    static bool init = false;
    if (!init) { const uint8_t c[] = {0xBE, 0x08, 0x00}; siWriteBytes(AHT, c, 3); delay(10); init = true; }
    const uint8_t m[] = {0xAC, 0x33, 0x00};
    if (siWriteBytes(AHT, m, 3)) { st = 1; t0 = now; } else t0 = now;
  } else if (st == 1 && now - t0 >= 80) {     // conversion ready
    uint8_t d[6];
    siStart();
    bool ok = siWrite((AHT << 1) | 1);
    for (int i = 0; i < 6; i++) d[i] = siRead(i < 5);
    siStop();
    if (ok && !(d[0] & 0x80)) {
      uint32_t h = ((uint32_t)d[1] << 12) | (d[2] << 4) | (d[3] >> 4);
      uint32_t t = ((uint32_t)(d[3] & 0x0F) << 16) | (d[4] << 8) | d[5];
      ahtRH = h * 100.0f / 1048576.0f;
      ahtT  = t * 200.0f / 1048576.0f - 50.0f;
      tempQ = (int16_t)lroundf(ahtT * 4);
    }
    st = 0; t0 = now;
  }
}

// ---------------- BMP280 (0x77, use 0x76 if SDO=GND) ----------------

#define BMP_ADDR 0x77
static uint16_t bT1, bP1; static int16_t bT2, bT3, bP[9];   // bP[1..8] = P2..P9
static bool bmpOk = false;
static float bmpT = NAN, bmpP = NAN;

static bool siReadRegs(uint8_t a, uint8_t reg, uint8_t* d, int n) {
  siStart();
  bool ok = siWrite(a << 1) && siWrite(reg);
  siStart();                                           // repeated START
  ok = ok && siWrite((a << 1) | 1);
  for (int i = 0; i < n; i++) d[i] = siRead(i < n - 1);
  siStop();
  return ok;
}

static bool bmpInit() {
  uint8_t id, c[24];
  if (!siReadRegs(BMP_ADDR, 0xD0, &id, 1) || (id != 0x58 && id != 0x60)) return false;
  if (!siReadRegs(BMP_ADDR, 0x88, c, 24)) return false;
  bT1 = c[0] | c[1] << 8; bT2 = c[2] | c[3] << 8; bT3 = c[4] | c[5] << 8;
  bP1 = c[6] | c[7] << 8;
  for (int i = 1; i < 9; i++) bP[i] = c[6 + 2 * i] | c[7 + 2 * i] << 8;
  const uint8_t cfg[] = {0xF5, 0xA0}, meas[] = {0xF4, 0x57};  // 1 s standby, T x2, P x16, normal mode
  return siWriteBytes(BMP_ADDR, cfg, 2) && siWriteBytes(BMP_ADDR, meas, 2);
}

static void bmpRead() {
  if (!bmpOk && !(bmpOk = bmpInit())) return;
  uint8_t d[6];
  if (!siReadRegs(BMP_ADDR, 0xF7, d, 6)) { bmpOk = false; return; }
  int32_t aP = (d[0] << 12) | (d[1] << 4) | (d[2] >> 4);
  int32_t aT = (d[3] << 12) | (d[4] << 4) | (d[5] >> 4);
  double v1 = (aT / 16384.0 - bT1 / 1024.0) * bT2;
  double v2 = (aT / 131072.0 - bT1 / 8192.0); v2 = v2 * v2 * bT3;
  double tf = v1 + v2;
  bmpT = tf / 5120.0;
  v1 = tf / 2.0 - 64000.0;
  v2 = v1 * v1 * bP[5] / 32768.0 + v1 * bP[4] * 2.0;
  v2 = v2 / 4.0 + bP[3] * 65536.0;
  v1 = (bP[2] * v1 * v1 / 524288.0 + bP[1] * v1) / 524288.0;
  v1 = (1.0 + v1 / 32768.0) * bP1;
  if (v1 == 0) return;
  double p = 1048576.0 - aP;
  p = (p - v2 / 4096.0) * 6250.0 / v1;
  v1 = bP[8] * p * p / 2147483648.0;
  v2 = p * bP[7] / 32768.0;
  bmpP = (p + (v1 + v2 + bP[6]) / 16.0) / 100.0;        // hPa
}

static void sensInfo(Stream& s) {
  bmpRead();
  s.printf("aht20: T=%.2f C RH=%.1f %%\n", ahtT, ahtRH);
  s.printf("bmp280: %s T=%.2f C P=%.2f hPa\n", bmpOk ? "ok" : "not found", bmpT, bmpP);
  s.printf("ds3231 temp reg=%d.%02d C\n", tempQ >> 2, (tempQ & 3) * 25);
  reply(s, "OK\n");
}

// ---------------- DS3231 emulation ----------------
static uint8_t rr[RTC_NREG];
static portMUX_TYPE rtcMux = portMUX_INITIALIZER_UNLOCKED;   // guards rr
static volatile uint8_t rptr = 0;
static volatile bool rtcSaveReq = false, timeValid = false;
static const char* volatile timeSrc = "none";
static time_t lastNtp = 0;
static uint32_t lastSave = 0;

static uint8_t bcd(int v) { return ((v / 10) << 4) | (v % 10); }
static int unbcd(uint8_t b) { return (b >> 4) * 10 + (b & 0x0F); }

// --- RTC bus log ---

#define RLOG_N 64
struct RLog { uint32_t ms; char dir; uint8_t ptr, n, d[RTC_NREG], sent; };
static RLog rlog[RLOG_N];
static portMUX_TYPE rlMux = portMUX_INITIALIZER_UNLOCKED;
static Stream* monS = nullptr;                         // live monitor target
static uint32_t rlHead = 0, rlTail = 0;                // guarded by rlMux


static void rlPush(char dir, uint8_t ptr, const uint8_t* d, int n, int sent) {
  if (n > RTC_NREG) n = RTC_NREG;
  portENTER_CRITICAL(&rlMux);
  RLog& e = rlog[rlHead % RLOG_N];
  e.ms = millis(); e.dir = dir; e.ptr = ptr; e.n = n; e.sent = sent;
  memcpy(e.d, d, n);
  rlHead = rlHead + 1;
  if (rlHead - rlTail > RLOG_N) rlTail = rlHead - RLOG_N;   // overwrite oldest
  portEXIT_CRITICAL(&rlMux);
}

static void rlDump(Stream& s) {
  for (;;) {
    RLog e;
    portENTER_CRITICAL(&rlMux);
    bool empty = (rlTail == rlHead);
    if (!empty) { e = rlog[rlTail % RLOG_N]; rlTail = rlTail + 1; }
    portEXIT_CRITICAL(&rlMux);
    if (empty) break;
    s.printf("%10u %c %2u @%02X:", e.ms, e.dir, e.sent, e.ptr);
    for (int i = 0; i < e.n; i++) s.printf(" %02X", e.d[i]);
    s.print("\n");
  }
}

// --- RTC registers ---
static bool rtcI2cOn = false;

// system time -> r[0..6] + fake temperature; keeps 12/24 h mode from r[2]
static void timeRegs(uint8_t* r) {
  time_t now = time(nullptr); struct tm t; localtime_r(&now, &t);
  r[0] = bcd(t.tm_sec);
  r[1] = bcd(t.tm_min);
  if (r[2] & 0x40) {
    int h = t.tm_hour % 12; if (!h) h = 12;
    r[2] = 0x40 | (t.tm_hour >= 12 ? 0x20 : 0) | bcd(h);
  } else r[2] = bcd(t.tm_hour);
  r[3] = t.tm_wday + 1;
  r[4] = bcd(t.tm_mday);
  int y = t.tm_year + 1900;
  r[5] = bcd(t.tm_mon + 1) | (y >= 2100 ? 0x80 : 0);
  r[6] = bcd(y % 100);

  r[0x11] = (uint8_t)(int8_t)(tempQ >> 2);
  r[0x12] = (tempQ & 3) << 6;

}

static void rtcFill() {                                // refresh rr safely
  uint8_t t[RTC_NREG];
  portENTER_CRITICAL(&rtcMux); memcpy(t, rr, RTC_NREG); portEXIT_CRITICAL(&rtcMux);
  timeRegs(t);
  portENTER_CRITICAL(&rtcMux); memcpy(rr, t, RTC_NREG); portEXIT_CRITICAL(&rtcMux);
}

static void setEpoch(time_t e, const char* src) {
  timeval tv = {e, 0};
  settimeofday(&tv, nullptr);
  timeValid = true; timeSrc = src; rtcSaveReq = true;
}

static void rtcFromRegs(const uint8_t* r) {           // regs 0..6 -> system time
  struct tm t = {};
  t.tm_sec = unbcd(r[0] & 0x7F);
  t.tm_min = unbcd(r[1] & 0x7F);
  uint8_t h = r[2];
  if (h & 0x40) t.tm_hour = unbcd(h & 0x1F) % 12 + ((h & 0x20) ? 12 : 0);
  else          t.tm_hour = unbcd(h & 0x3F);
  t.tm_mday = unbcd(r[4] & 0x3F);
  t.tm_mon  = unbcd(r[5] & 0x1F) - 1;
  t.tm_year = 100 + unbcd(r[6]) + ((r[5] & 0x80) ? 100 : 0);
  t.tm_isdst = -1;
  setEpoch(mktime(&t), "bus");
}

#define RTC_PORT I2C_NUM_0
static TaskHandle_t rtcTask = nullptr;

// Current registers (rr + system time) -> straight into the HW FIFO
static void rtcPreload(uint8_t p, bool log) {
  uint8_t t[RTC_NREG];
  portENTER_CRITICAL(&rtcMux); memcpy(t, rr, RTC_NREG); portEXIT_CRITICAL(&rtcMux);
  timeRegs(t);
  uint8_t len = RTC_NREG - p;
  i2c_ll_txfifo_rst(&I2C0);
  i2c_ll_write_txfifo(&I2C0, t + p, len);
  if (log) rlPush('W', p, t + p, len, len);
}

static void rtcSlaveTask(void*) {
  uint8_t rx[32];
  uint32_t lastTick = millis();
  rtcPreload(0, false);

  for (;;) {
    int n = i2c_slave_read_buffer(RTC_PORT, rx, 1, pdMS_TO_TICKS(5));
    if (n == 1) {
      uint8_t p0 = rx[0] % RTC_NREG;
      rptr = p0;
      rtcPreload(p0, false);                           // ready before Sr + read

      int k = 0, r;                                    // rest of a register write
      while (k < (int)sizeof(rx) &&
             (r = i2c_slave_read_buffer(RTC_PORT, rx + k, sizeof(rx) - k, 1)) > 0) k += r;

      if (k > 0) {
        uint8_t t[RTC_NREG], p = p0;
        portENTER_CRITICAL(&rtcMux); memcpy(t, rr, RTC_NREG); portEXIT_CRITICAL(&rtcMux);
        timeRegs(t);
        bool timeTouched = false;
        for (int i = 0; i < k; i++) { if (p <= 6) timeTouched = true; t[p] = rx[i]; p = (p + 1) % RTC_NREG; }
        portENTER_CRITICAL(&rtcMux); memcpy(rr, t, RTC_NREG); portEXIT_CRITICAL(&rtcMux);
        rlPush('R', p0, rx, k, k);
        if (timeTouched) rtcFromRegs(t);
        rptr = p;
        rtcPreload(p, false);
      } else {
        uint8_t len = RTC_NREG - p0;                   // log what was queued
        uint8_t t[RTC_NREG];
        portENTER_CRITICAL(&rtcMux); memcpy(t, rr, RTC_NREG); portEXIT_CRITICAL(&rtcMux);
        timeRegs(t);
        rlPush('W', p0, t + p0, len > 7 ? 7 : len, len);
      }
    }

    // FIFO always holds a fresh copy from rptr, so a fast Sr gets correct data
    static uint32_t lastPre = 0;
    if (n != 1 && millis() - lastPre >= 5 && !i2c_ll_is_bus_busy(&I2C0)) {
      lastPre = millis();
      rtcPreload(rptr, false);
    }
    // if (millis() - lastTick >= 1000) {                 // keep @00 current
    //   lastTick += 1000;
    //   if (rptr == 0) rtcPreload(0, false);
    // }
  }
}

static void rtcSlaveBegin() {
  i2c_config_t c = {};
  c.mode = I2C_MODE_SLAVE;
  c.sda_io_num = RTC_SDA;  c.scl_io_num = RTC_SCL;
  c.sda_pullup_en = GPIO_PULLUP_ENABLE;
  c.scl_pullup_en = GPIO_PULLUP_ENABLE;
  c.slave.slave_addr = RTC_ADDR;
  c.slave.maximum_speed = 400000;
  ESP_ERROR_CHECK(i2c_param_config(RTC_PORT, &c));
  ESP_ERROR_CHECK(i2c_driver_install(RTC_PORT, c.mode, 128, 128, ESP_INTR_FLAG_IRAM));
  i2c_ll_set_rxfifo_full_thr(&I2C0, 1);                // interrupt on every byte
  rtcI2cOn = true;
  xTaskCreate(rtcSlaveTask, "rtc_slv", 4096, nullptr, configMAX_PRIORITIES - 1, &rtcTask);
}

static void ntpCb(struct timeval*) {
  timeValid = true; timeSrc = "ntp"; lastNtp = time(nullptr);
  portENTER_CRITICAL(&rtcMux); rr[0x0F] &= ~0x80; portEXIT_CRITICAL(&rtcMux); // clear OSF
  rtcSaveReq = true;
}

static void applyTz() { setenv("TZ", cfg.tz.c_str(), 1); tzset(); }

static void saveTime() {
  prefs.begin(NS, false);
  prefs.putLong64("rtc_t", (int64_t)time(nullptr));
  prefs.end();
  lastSave = millis();
}

static void rtcBegin() {
  applyTz();
  prefs.begin(NS, true);
  int64_t e = prefs.getLong64("rtc_t", 0);
  prefs.end();
  rr[0x0E] = 0x1C;                                     // DS3231 default control
  if (e > 1600000000) {
    timeval tv = {(time_t)e, 0}; settimeofday(&tv, nullptr);
    timeValid = true; timeSrc = "nvs";
  } else rr[0x0F] = 0x80;                              // OSF: time invalid
  rtcFill();
  lastSave = millis();
  sntp_set_time_sync_notification_cb(ntpCb);
  rtcSlaveBegin();
}

static void rtcEnd() {                                 // before deep sleep
  if (rtcTask) { vTaskDelete(rtcTask); rtcTask = nullptr; }
  if (rtcI2cOn) { i2c_driver_delete(RTC_PORT); rtcI2cOn = false; }
}

static void rtcTick() {
  uint32_t now = millis();
  static uint32_t last_ms = 0;
  if ((uint32_t)(now - last_ms) >= 1000) { last_ms = now; rtcFill(); }
  if (!timeValid) return;
  if (rtcSaveReq || (cfg.rtcSaveMin && now - lastSave > cfg.rtcSaveMin * 60000UL)) {
    rtcSaveReq = false;
    saveTime();
  }
}

static void fmtTime(char* b, size_t n, time_t e) {
  struct tm t; localtime_r(&e, &t);
  strftime(b, n, "%Y-%m-%d %H:%M:%S %a", &t);
}

static void rtcInfo(Stream& s) {
  char b[40];
  time_t now = time(nullptr);
  fmtTime(b, sizeof(b), now);
  s.printf("time=%s\n", b);
  s.printf("epoch=%lld\n", (long long)now);
  s.printf("tz=%s\n", cfg.tz.c_str());
  s.printf("source=%s%s\n", timeSrc, timeValid ? "" : " (invalid)");
  if (lastNtp) { fmtTime(b, sizeof(b), lastNtp); s.printf("last_ntp=%s\n", b); }
  else s.print("last_ntp=never\n");
  s.printf("save_interval=%u min%s\n", cfg.rtcSaveMin, cfg.rtcSaveMin ? "" : " (on set/NTP only)");
  s.printf("osf=%u mode=%s\n", rr[0x0F] >> 7, (rr[2] & 0x40) ? "12h" : "24h");
  s.printf("radio=%s radiooff=%u s%s\n", radioOn ? "on" : "off", cfg.radioS, cfg.radioS ? "" : " (off)");
  reply(s, "OK\n");
}

// ---------------- Wi-Fi ----------------
static wifi_bandwidth_t bwVal() { return cfg.bw == 20 ? WIFI_BW_HT20 : WIFI_BW_HT40; }

// Levels the driver actually sets (quarter-dBm, 2 ... 20 dBm)
static const int8_t PWR_LEVELS[] = {8, 20, 28, 34, 44, 52, 56, 60, 66, 72, 80};

static int8_t nearestPower(float dbm) {
  int q = lroundf(dbm * 4);
  int8_t best = PWR_LEVELS[0];
  for (int8_t l : PWR_LEVELS) if (abs(l - q) < abs(best - q)) best = l;
  return best;
}

static void applyPower() { esp_wifi_set_max_tx_power(nearestPower(cfg.powerQ / 4.0f)); }

static float actualPowerDbm() {
  int8_t q = 0;
  esp_wifi_get_max_tx_power(&q);
  return q / 4.0f;
}

static void startServices() {
  static bool started = false;
  if (!started) {
    server.begin(); server.setNoDelay(true);
    ArduinoOTA.setHostname(HOSTNAME);
    ArduinoOTA.setPassword(OTA_PASS);
    ArduinoOTA.setMdnsEnabled(false);                    // mDNS handled below
    ArduinoOTA.onStart([]() { if (client) client.stop(); ledSet(true); });
    ArduinoOTA.onProgress([](unsigned, unsigned) { lastActivity = millis(); });
    ArduinoOTA.begin();
    started = true;
  }
  MDNS.end();
  if (MDNS.begin(HOSTNAME)) {
    MDNS.addService("xvc", "tcp", XVC_PORT);
    MDNS.enableArduino(3232, true);                      // espota discovery
  }
}

// Least busy of channels 1/6/11, weighted by RSSI and distance
static uint8_t pickChannel() {
  WiFi.mode(WIFI_STA);
  int n = WiFi.scanNetworks(false, true);
  uint8_t best = 1; long bestScore = LONG_MAX;
  for (uint8_t cand : {1, 6, 11}) {
    long score = 0;
    for (int i = 0; i < n; i++) {
      int d = abs((int)WiFi.channel(i) - cand);
      if (d <= 4) score += (long)(100 + WiFi.RSSI(i)) * (5 - d);
    }
    if (score < bestScore) { bestScore = score; best = cand; }
  }
  WiFi.scanDelete();
  return best;
}

static void startAP() {
  if (client) client.stop();
  WiFi.disconnect(true);
  uint8_t ch = cfg.channel ? cfg.channel : pickChannel();
  WiFi.mode(WIFI_AP);
  WiFi.softAP(cfg.apSsid.c_str(), cfg.apPass.length() ? cfg.apPass.c_str() : nullptr, ch);
  esp_wifi_set_bandwidth(WIFI_IF_AP, bwVal());
  WiFi.setSleep(false);                                  // low latency
  applyPower();
  startServices();
  wst = W_AP; wT0 = millis();
  LOG("Wi-Fi: AP '%s' ch %u\n", cfg.apSsid.c_str(), ch);
}

static void startSTA() {                                 // non-blocking, see wifiTick()
  if (client) client.stop();
  WiFi.softAPdisconnect(true);
  WiFi.setHostname(HOSTNAME);
  WiFi.mode(WIFI_STA);
  esp_wifi_set_bandwidth(WIFI_IF_STA, bwVal());
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
  WiFi.begin(cfg.staSsid.c_str(), cfg.staPass.c_str());
  applyPower();
  wst = W_STA_CONN; wT0 = millis();
  LOG("Wi-Fi: STA connecting to '%s'\n", cfg.staSsid.c_str());
}

static void startWiFi() { if (staEnabled()) startSTA(); else startAP(); }

static void radioOff() {
  if (client) client.stop();
  MDNS.end();
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  setCpuFrequencyMhz(80);
  radioOn = false;
  LOG("Radio off (RTC still running)\n");
}

// STA <-> AP cycle, each phase lasts sta_timeout (0 = 180 s)
static void wifiTick() {
  if (!radioOn) return;
  uint32_t now = millis();
  switch (wst) {
    case W_STA_CONN:
      if (WiFi.status() == WL_CONNECTED) {
        wst = W_STA_OK; startServices();
        configTzTime(cfg.tz.c_str(), NTP1, NTP2);      // SNTP, resyncs every hour
        LOG("Wi-Fi: STA %s\n", WiFi.localIP().toString().c_str());
      } else if (now - wT0 > cycleMs()) startAP();
      break;
    case W_STA_OK:
      if (WiFi.status() != WL_CONNECTED) { wst = W_STA_CONN; wT0 = now; }
      break;
    case W_AP:
      if (!staEnabled()) break;
      if (WiFi.softAPgetStationNum() > 0 || client.connected()) wT0 = now;  // client: stay
      else if (now - wT0 > cycleMs()) startSTA();
      break;
  }
}

static void wifiInfo(Stream& s) {
  bool sta = wst != W_AP;
  wifi_bandwidth_t b = WIFI_BW_HT20;
  esp_wifi_get_bandwidth(sta ? WIFI_IF_STA : WIFI_IF_AP, &b);
  static const char* st[] = {"sta (connecting)", "sta (connected)", "ap"};
  s.printf("mode=%s\n", radioOn ? st[wst] : "off");
  s.printf("ip=%s\n", (sta ? WiFi.localIP() : WiFi.softAPIP()).toString().c_str());
  s.printf("hostname=%s.local\n", HOSTNAME);
  s.printf("ap_ssid=%s\n", cfg.apSsid.c_str());
  s.printf("ap_password=%s\n", cfg.apPass.c_str());
  s.printf("sta_ssid=%s\n", staEnabled() ? cfg.staSsid.c_str() : "(off)");
  s.printf("sta_timeout=%u (%u s)\n", cfg.staTimeout, cycleS(cfg.staTimeout));
  if (wst == W_STA_OK) s.printf("sta_rssi=%d dBm\n", WiFi.RSSI());
  if (cfg.channel) s.printf("channel=%u", cfg.channel); else s.print("channel=auto");
  s.printf(" (current %u)\n", WiFi.channel());
  s.printf("power=%.2f dBm\n", actualPowerDbm());
  s.printf("bandwidth=%u MHz (set %u)\n", b == WIFI_BW_HT40 ? 40 : 20, cfg.bw);
  s.printf("radiooff=%u s%s\n", cfg.radioS, cfg.radioS ? "" : " (off)");
  s.printf("deepsleep=%u s%s\n", cfg.sleepS, cfg.sleepS ? "" : " (off)");
  s.printf("firmware_version=%s (%s %s)\n", FW_VERSION, __DATE__, __TIME__);
  reply(s, "OK\n");
}

// ---------------- ESP32 firmware update ----------------
static void fwUpdate(Stream& s, uint32_t size) {
  bool ok = Update.begin(size, U_FLASH);
  String err = ok ? "" : Update.errorString();
  uint32_t done = 0;
  ledSet(true);
  while (done < size) {                                  // always drain the payload
    size_t n = min((uint32_t)MAX_BYTES, size - done);
    if (!readN(s, tdiBuf, n, 10000)) {
      if (ok) Update.abort();
      s.printf("ERR timeout at %u/%u\n", done, size);
      return;
    }
    if (ok && Update.write(tdiBuf, n) != n) { ok = false; err = Update.errorString(); Update.abort(); }
    done += n;
    lastActivity = millis();
  }
  if (ok && !Update.end(true)) { ok = false; err = Update.errorString(); }
  if (!ok) { s.printf("ERR %s\n", err.c_str()); if (&s == &client) s.flush(); return; }
  s.printf("%u B written\n", size);
  rebootReply(s);
}

// ---------------- Text commands ----------------
// Reads until ':' (outside "[...]", or right after "]"). Returns false on timeout/overflow.
static bool readCmd(Stream& s, char* out, size_t len) {
  bool br = false;
  for (size_t i = 0; i < len - 1; i++) {
    uint8_t c;
    if (!readN(s, &c, 1)) return false;
    if (c == ':' && (!br || (i > 0 && out[i - 1] == ']'))) { out[i] = 0; return true; }
    if (c == '[') br = true;
    out[i] = c;
  }
  return false;
}

// "name[arg]" -> name, arg ; "name" -> name, nullptr
static bool splitCmd(char* cmd, char** arg) {
  char* b = strchr(cmd, '[');
  if (!b) { *arg = nullptr; return true; }
  size_t L = strlen(cmd);
  if (cmd[L - 1] != ']') return false;
  cmd[L - 1] = 0; *b = 0; *arg = b + 1;
  return true;
}

// "12k", "4096", "0x800" -> bytes; nullptr -> def; 0 = invalid
static uint32_t parseSize(const char* a, uint32_t def, uint32_t max) {
  if (!a) return def;
  char* e;
  uint32_t v = strtoul(a, &e, 0);
  if (*e == 'k' || *e == 'K') { v *= 1024; e++; }
  if (e == a || *e || v == 0 || v > max) return 0;
  return v;
}

static long parseNum(const char* a, long bad) {
  if (!a || !*a) return bad;
  char* e;
  long v = strtol(a, &e, 0);
  return *e ? bad : v;
}

static bool validSsid(const char* p) { size_t l = strlen(p); return l >= 1 && l <= 32; }
static bool validPass(const char* p) { size_t l = strlen(p); return l == 0 || (l >= 8 && l <= 63); }
static bool sleepOk(uint32_t t, uint16_t staTo) { return !t || t > 2 * cycleS(staTo); }

static void handleText(Stream& s, char* cmd) {
  char* arg;
  if (!splitCmd(cmd, &arg)) { reply(s, "ERR syntax\n"); return; }

  // --- I2C ---
  if (!strcmp(cmd, "i2cinfo")) { i2cInfo(s); return; }
  if (!strcmp(cmd, "i2cdump") || !strcmp(cmd, "i2cread")) {
    bool raw = cmd[3] == 'r';
    uint32_t len = parseSize(arg, CAPTURE_SIZE, CAPTURE_SIZE);
    if (!len) { if (!raw) reply(s, "bad size (1..32k)\n"); return; }
    fpgaRead(s, len, raw);
    return;
  }

  // --- AHT20/BMP280 ---
  if (!strcmp(cmd, "i2csens")) { sensInfo(s); return; }

  // --- RTC ---
  if (!strcmp(cmd, "rtcinfo")) { rtcInfo(s); return; }

  if (!strcmp(cmd, "rtcset")) {
    int Y, M, D, h, m, sec;
    if (!arg || sscanf(arg, "%d-%d-%d %d:%d:%d", &Y, &M, &D, &h, &m, &sec) != 6 ||
        Y < 2000 || Y > 2199 || M < 1 || M > 12 || D < 1 || D > 31 || h > 23 || m > 59 || sec > 59) {
      reply(s, "ERR use rtcset[YYYY-MM-DD HH:MM:SS]\n"); return;
    }
    struct tm t = {};
    t.tm_year = Y - 1900; t.tm_mon = M - 1; t.tm_mday = D;
    t.tm_hour = h; t.tm_min = m; t.tm_sec = sec; t.tm_isdst = -1;
    setEpoch(mktime(&t), "cmd");
    portENTER_CRITICAL(&rtcMux); rr[0x0F] &= ~0x80; portEXIT_CRITICAL(&rtcMux);
    rtcFill();
    reply(s, "OK\n"); return;
  }

  if (!strcmp(cmd, "rtcsave")) {
    long v = parseNum(arg, -1);
    if (v < 0 || v > 1440) { reply(s, "ERR use rtcsave[0..1440] (minutes)\n"); return; }
    cfg.rtcSaveMin = v; saveCfg();
    reply(s, "OK\n"); return;
  }

  if (!strcmp(cmd, "rtctz")) {
    if (!arg || !*arg || strlen(arg) > 48) { reply(s, "ERR use rtctz[POSIX TZ], e.g. rtctz[<-03>3]\n"); return; }
    cfg.tz = arg; saveCfg(); applyTz(); rtcFill();
    reply(s, "OK\n"); return;
  }

  if (!strcmp(cmd, "rtclog")) { rlDump(s); reply(s, "OK\n"); return; }

  if (!strcmp(cmd, "rtcmon")) {
    long v = parseNum(arg, -1);
    if (v != 0 && v != 1) { reply(s, "ERR use rtcmon[0|1]\n"); return; }
    monS = v ? &s : nullptr;
    reply(s, "OK\n"); return;
  }

  // --- Radio ---
  if (!strcmp(cmd, "radiooff")) {
    if (arg && !strcmp(arg, "force")) { radioOff(); reply(s, "Radio off.\n"); return; }
    long t = parseNum(arg, -1);
    if (t < 0 || t > MAX_SLEEP_S || !sleepOk(t, cfg.staTimeout)) {
      s.printf("ERR use radiooff[0|%u..%u]\n", 2 * cycleS(cfg.staTimeout) + 1, MAX_SLEEP_S); return;
    }
    cfg.radioS = t; saveCfg(); lastActivity = millis();
    s.printf("radiooff=%ld s (saved)\n", t);
    reply(s, "OK\n"); return;
  }

  if (!strcmp(cmd, "radioon")) {
    lastActivity = millis();
    if (!radioOn) { radioOn = true; startWiFi(); }
    reply(s, "OK\n"); return;
  }

  // --- Wi-Fi ---
  if (!strcmp(cmd, "wifiinfo")) { wifiInfo(s); return; }

  if (!strcmp(cmd, "wifiap")) {
    char* p = arg ? strchr(arg, ':') : nullptr;
    if (!p) { reply(s, "ERR use wifiap[ssid:password]\n"); return; }
    *p++ = 0;
    if (!validSsid(arg) || !validPass(p)) { reply(s, "ERR ssid 1..32, password empty or 8..63\n"); return; }
    cfg.apSsid = arg; cfg.apPass = p;
    saveCfg(); rebootReply(s); return;
  }

  if (!strcmp(cmd, "wifista")) {
    if (arg && !strcmp(arg, "off")) { cfg.staSsid = ""; cfg.staPass = ""; saveCfg(); rebootReply(s); return; }
    char* p1 = arg ? strchr(arg, ':') : nullptr;
    char* p2 = arg ? strrchr(arg, ':') : nullptr;
    if (!p1 || p1 == p2) { reply(s, "ERR use wifista[ssid:password:timeout] or wifista[off]\n"); return; }
    *p1 = 0; *p2 = 0;
    long to = parseNum(p2 + 1, -1);
    if ((to != 0 && (to < 5 || to > 3600)) || !validSsid(arg) || !validPass(p1 + 1)) {
      reply(s, "ERR ssid 1..32, password empty or 8..63, timeout 0|5..3600\n"); return;
    }
    if (!sleepOk(cfg.sleepS, to) || !sleepOk(cfg.radioS, to)) {
      s.printf("ERR deepsleeptime(%u s) / radiooff(%u s) must be > 2*timeout (%u s)\n", cfg.sleepS, cfg.radioS, 2 * cycleS(to));
      return;
    }
    cfg.staSsid = arg; cfg.staPass = p1 + 1; cfg.staTimeout = to;
    saveCfg(); rebootReply(s); return;
  }

  if (!strcmp(cmd, "wifichannel")) {
    long ch = (arg && !strcmp(arg, "auto")) ? 0 : parseNum(arg, -1);
    if (ch < 0 || ch > 13) { reply(s, "ERR use wifichannel[auto|1..13]\n"); return; }
    cfg.channel = ch; saveCfg();
    if (wst != W_AP) reply(s, "OK (used in AP mode)\n"); else rebootReply(s);
    return;
  }

  if (!strcmp(cmd, "wifibandwidth")) {
    long bw = parseNum(arg, -1);
    if (bw != 20 && bw != 40) { reply(s, "ERR use wifibandwidth[20|40]\n"); return; }
    cfg.bw = bw; saveCfg(); rebootReply(s); return;
  }

  if (!strcmp(cmd, "wifipower")) {
    if (!arg) {                                          // list supported levels
      s.print("levels:");
      for (int8_t l : PWR_LEVELS) s.printf(" %.2f", l / 4.0f);
      reply(s, " dBm\nOK\n"); return;
    }
    char* e = nullptr;
    float dbm = strtof(arg, &e);
    if (e == arg || *e || dbm < 2 || dbm > 20) { reply(s, "ERR use wifipower[2..20]\n"); return; }
    cfg.powerQ = nearestPower(dbm);
    applyPower(); saveCfg();
    s.printf("power=%.2f dBm (saved)\n", actualPowerDbm());
    reply(s, "OK\n"); return;
  }

  if (!strcmp(cmd, "wifiupdate")) {
    uint32_t size = parseSize(arg, 0, 4UL * 1024 * 1024);
    if (!size) { reply(s, "ERR use wifiupdate[size]\n"); return; }
    fwUpdate(s, size); return;
  }

  // --- Power ---
  if (!strcmp(cmd, "deepsleeptime")) {
    long t = parseNum(arg, -1);
    uint32_t minS = 2 * cycleS(cfg.staTimeout);
    if (t < 0 || t > MAX_SLEEP_S || !sleepOk(t, cfg.staTimeout)) {
      s.printf("ERR use deepsleeptime[0|%u..%u]\n", minS + 1, MAX_SLEEP_S); return;
    }
    cfg.sleepS = t; saveCfg(); lastActivity = millis();   // applied now and saved
    s.printf("deepsleep=%ld s (saved)\n", t);
    reply(s, "OK\n"); return;
  }

  reply(s, "ERR unknown command\n");
}

static void pwrPinInit() {
  pinMode(PIN_PWR, INPUT);
  gpio_pullup_dis(GPIO_NUM_5);
  gpio_pulldown_en(GPIO_NUM_5);
}

static void goSleep() {
  LOG("Deep sleep\n");
  if (timeValid) saveTime();
  if (client) client.stop();
  MDNS.end();
  WiFi.mode(WIFI_OFF);
  rtcEnd();
  ledSet(false);
  for (int p : {PIN_TMS, PIN_TCK, PIN_TDI, PIN_SDA, PIN_SCL, PIN_LED, RTC_SDA, RTC_SCL})
    pinMode(p, INPUT);                                   // release (PIN_PWR not here)

  pwrPinInit();
  bool on = digitalRead(PIN_PWR);
  if (on) {
    gpio_pulldown_dis((gpio_num_t)PIN_PWR);
    gpio_pullup_en((gpio_num_t)PIN_PWR);
    gpio_hold_en((gpio_num_t)PIN_PWR);   // optional: keeps the pull config during sleep
    esp_deep_sleep_enable_gpio_wakeup(1ULL << PIN_PWR, ESP_GPIO_WAKEUP_GPIO_LOW);
  }
  else {
    gpio_pullup_dis((gpio_num_t)PIN_PWR);
    gpio_pulldown_en((gpio_num_t)PIN_PWR);
    gpio_hold_en((gpio_num_t)PIN_PWR);   // optional: keeps the pull config during sleep
    esp_deep_sleep_enable_gpio_wakeup(1ULL << PIN_PWR, ESP_GPIO_WAKEUP_GPIO_HIGH);
  }
  esp_deep_sleep_start();
}

// ---------------- XVC ----------------
// Returns false on protocol/link error (caller should drop the session)
static bool handleXvc(Stream& s) {
  uint8_t c;
  if (!readN(s, &c, 1)) return false;

  if (c == 'g') {                                        // getinfo:
    uint8_t r[7];
    if (!readN(s, r, 7) || memcmp(r, "etinfo:", 7)) return false;
    static const char info[] = "xvcServer_v1.0:" STR(XVC_VECLEN) "\n";
    return writeN(s, (const uint8_t*)info, sizeof(info) - 1);
  }

  if (c == 'i' || c == 'w' || c == 'd' || c == 'r') {   // i2c*, wifi*, deepsleeptime, rtc*/radio*
    char cmd[CMD_LEN];
    cmd[0] = c;
    if (!readCmd(s, cmd + 1, sizeof(cmd) - 1)) return true;  // garbage: resync
    handleText(s, cmd);
    return true;
  }

  if (c != 's') return true;                             // skip stray byte (resync)

  uint8_t r[2];
  if (!readN(s, r, 2)) return false;

  if (!memcmp(r, "et", 2)) {                             // settck:
    uint8_t rest[4], p[4];
    if (!readN(s, rest, 4) || memcmp(rest, "tck:", 4)) return false;
    if (!readN(s, p, 4)) return false;
    return writeN(s, p, 4);                              // echo period
  }

  if (!memcmp(r, "hi", 2)) {                             // shift:
    uint8_t rest[3];
    if (!readN(s, rest, 3) || memcmp(rest, "ft:", 3)) return false;
    uint32_t bits;
    if (!readN(s, (uint8_t*)&bits, 4)) return false;
    uint32_t bytes = (bits + 7) / 8;
    if (bytes > MAX_BYTES) return false;
    if (bytes == 0) return true;
    if (!readN(s, tmsBuf, bytes) || !readN(s, tdiBuf, bytes)) return false;

    memset(tdoBuf, 0, bytes);
    for (uint32_t i = 0; i < bits; i++) {
      uint8_t m = 1 << (i & 7);
      if (clk(tmsBuf[i >> 3] & m, tdiBuf[i >> 3] & m)) tdoBuf[i >> 3] |= m;
      if ((i & 0x3FFF) == 0x3FFF) yield();
    }
    REG_WRITE(GPIO_OUT_W1TC_REG, M_TCK);

    if (&s == &client && bytes == 4 &&
        tdoBuf[0] == 0x37 && tdoBuf[1] == 0x4c &&
        tdoBuf[2] == 0x00 && tdoBuf[3] == 0x03)
      Serial.println("TAP reset detected (IDCODE seen)");

    return writeN(s, tdoBuf, bytes);
  }

  return false;                                          // unknown command
}

// ---------------- Setup / Loop ----------------
void setup() {
  Serial.setRxBufferSize(XVC_VECLEN + 128);  // > 2*MAX_BYTES
  Serial.setTxBufferSize(MAX_BYTES + 128);   // > MAX_BYTES
  Serial.begin(BAUD_RATE);
  Serial.setTxTimeoutMs(0);
  Serial.setTimeout(IO_TIMEOUT);
  delay(500);
  Serial.println("======> ESP-1013DW <======");

  pwrPinInit();
  delay(1);
  if (!digitalRead(PIN_PWR)) goSleep();   // equipment off: wait for HIGH

  pinMode(PIN_TCK, OUTPUT);
  pinMode(PIN_TMS, OUTPUT);
  pinMode(PIN_TDI, OUTPUT);
  pinMode(PIN_TDO, INPUT_PULLUP);
  digitalWrite(PIN_TCK, LOW);
  digitalWrite(PIN_TMS, HIGH);
  digitalWrite(PIN_TDI, LOW);
  pinMode(PIN_LED, OUTPUT);
  pinMode(PIN_BTN, INPUT_PULLUP);
  ledSet(false);

  setCpuFrequencyMhz(160);                   // Wi-Fi needs >= 80 MHz

  siPins();                                  // FPGA bus: software master

  loadCfg();
  rtcBegin();                               // NVS time + DS3231 slave on 0/10
  WiFi.persistent(false);                   // credentials live in our NVS namespace
  startWiFi();                              // STA (if set) <-> AP cycle

  tapReset();
  delay(500);
  flushIn(Serial);
  lastActivity = millis();
}

void loop() {
  if (radioOn) {
    ArduinoOTA.handle();
    WiFiClient nc = server.accept();
    if (nc) {
      if (client) client.stop();
      client = nc;
      client.setNoDelay(true);
      usbActive = false;
      lastActivity = millis();
      LOG("--------------------------------------------------------------\n");
      LOG("XVC client connected: %s\n", client.remoteIP().toString().c_str());
      LOG("Wi-Fi TX_POWER: %.2f dBm\n", actualPowerDbm());
      LOG("--------------------------------------------------------------\n");
      tapReset();                          // known state per session
    }
  }

  if (client && client.connected()) {
    while (client.available()) {
      lastActivity = millis();
      if (!handleXvc(client)) { client.stop(); LOG("XVC session dropped\n"); break; }
    }
  } else {
    if (client) { client.stop(); LOG("XVC client disconnected\n"); }
    while (Serial.available()) {
      usbActive = true;
      lastActivity = millis();
      if (!handleXvc(Serial)) { flushIn(Serial); break; }
    }
  }

  wifiTick();
  ledTick();
  rtcTick();
  ahtTick();

  if (monS && (monS != &client || client.connected())) rlDump(*monS);
  else if (monS == &client) monS = nullptr;            // Wi-Fi monitor closed

  static uint32_t btnSince = 0;
  if (!digitalRead(PIN_BTN)) {
    if (!btnSince) btnSince = millis();
    else if (millis() - btnSince > 50) {        // debounce
      LOG("Button: sleep\n");
      while (!digitalRead(PIN_BTN)) delay(10);  // wait for release
      delay(50);
      goSleep();
    }
  } else btnSince = 0;

  static uint32_t lowSince = 0;
  if (!digitalRead(PIN_PWR)) {
    if (!lowSince) lowSince = millis();
    else if (millis() - lowSince > 2000) { lowSince = 0; goSleep(); }
  } else lowSince = 0;

  uint32_t idle = millis() - lastActivity;
  if (radioOn && cfg.radioS && idle > cfg.radioS * 1000UL) radioOff();
  if (cfg.sleepS && idle > cfg.sleepS * 1000UL) goSleep();
  delay(0);
}


/*

#=== Terminal 1 ===
~/.platformio/penv/bin/pio run -e esp32c3 -t upload --port=/dev/ttyACM0
stty -F /dev/ttyACM0 raw -echo -hupcl clocal 2000000
sleep 2    # let the ESP finish booting
# TCP <-> USB
while true; do
  timeout 0.3 cat /dev/ttyACM0 > /dev/null
  socat TCP-LISTEN:2542,reuseaddr,nodelay FILE:/dev/ttyACM0,raw,echo=0,hupcl=0,clocal=1
done

#=== Terminal 2 - over USB ===
cd openFPGALoader/build
./openFPGALoader -c xvc-client --ip 127.0.0.1 --port 2542 --freq 1M -f /tmp/new\ FPGA\ firmware\ with\ ALL18\ for\ EF2\ and\ AL3\ FPGA/FPGA2014.bit
#     write to flash
#     detected xvcServer version v1.0 packet size 2048
#     freq 1000000 1000.000000 1000 0
#     e8 3 0 0
#     Parse file header end
#     DONE
#     Detail:
#     Jedec ID          : c8
#     memory type       : 42
#     memory capacity   : 13
#     flash chip unknown: use basic protection detection
#     start addr: 00000000, end_addr: 00030000
#     Erasing: [==================================================] 100.00%
#     Done
#     Writing: [==================================================] 100.00%
#     Done

#=== Terminal 2 - over Wi-Fi ===
cd openFPGALoader/build
./openFPGALoader -c xvc-client --ip 192.168.4.1 --port 2542 --freq 1M -f /tmp/new\ FPGA\ firmware\ with\ ALL18\ for\ EF2\ and\ AL3\ FPGA/FPGA2014.bit
#     write to flash
#     detected xvcServer version v1.0 packet size 2048
#     freq 1000000 1000.000000 1000 0
#     e8 3 0 0
#     Parse file header end
#     DONE
#     Detail:
#     Jedec ID          : c8
#     memory type       : 42
#     memory capacity   : 13
#     flash chip unknown: use basic protection detection
#     start addr: 00000000, end_addr: 00030000
#     Erasing: [==================================================] 100.00%
#     Done
#     Writing: [==================================================] 100.00%
#     Done


#_+_ _+_ _+_ _+_ _+_ _+_ _+_ _+_ _+_ _+_ Log  _+_ _+_ _+_ _+_ _+_ _+_ _+_ _+_ _+_ _+_

#=== Terminal 1 ===
socat -x -v TCP-LISTEN:2542,reuseaddr,nodelay FILE:/dev/ttyACM0,raw,echo=0,hupcl=0,clocal=1 2> usb.log
socat -x -v TCP-LISTEN:2542,reuseaddr,nodelay TCP:192.168.4.1:2542 2> wifi.log

#=== Terminal 2 ===
./openFPGALoader -c xvc-client --ip 127.0.0.1 --port 2542 --freq 1M -f /tmp/new\ FPGA\ firmware\ with\ ALL18\ for\ EF2\ and\ AL3\ FPGA/FPGA2014.bit


#_+_ _+_ _+_ _+_ _+_ _+_ _+_ _+_ _+_ _+_ Test  _+_ _+_ _+_ _+_ _+_ _+_ _+_ _+_ _+_ _+_

# Wi-Fi
echo -n "i2cinfo:"        | nc 192.168.4.1 2542 -w 3
echo -n "i2cdump:"        | nc 192.168.4.1 2542 -w 3   # 32 KiB (default)
echo -n "i2cdump[12k]:"   | nc 192.168.4.1 2542 -w 3   # 12288 B
echo -n "i2cdump[1000]:"  | nc 192.168.4.1 2542 -w 3   # decimal
echo -n "i2cdump[0x800]:" | nc 192.168.4.1 2542 -w 3   # hex
echo -n "i2cread[12k]:"   | nc 192.168.4.1 2542 -w 3 > dump.bin

# USB
echo -n "i2cinfo:"        | nc 127.0.0.1 2542 -w 3
echo -n "i2cdump:"        | nc 127.0.0.1 2542 -w 3   # 32 KiB (default)
echo -n "i2cdump[12k]:"   | nc 127.0.0.1 2542 -w 3   # 12288 B
echo -n "i2cdump[1000]:"  | nc 127.0.0.1 2542 -w 3   # decimal
echo -n "i2cdump[0x800]:" | nc 127.0.0.1 2542 -w 3   # hex
echo -n "i2cread[12k]:"   | nc 127.0.0.1 2542 -w 3 > dump.bin

*/
