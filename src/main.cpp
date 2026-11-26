#include <Arduino.h>
#include <WiFi.h>
#include <Wire.h>
#include <Preferences.h>
#include <Update.h>
#include <ESPmDNS.h>
#include <ArduinoOTA.h>
#include <esp_wifi.h>
#include <esp_sleep.h>
#include <driver/gpio.h>
#include "soc/gpio_reg.h"

#ifndef FW_VERSION
#define FW_VERSION "dev"
#endif

// ---------------- Pins ----------------
#define PIN_TMS 1
#define PIN_TCK 2
#define PIN_TDO 3
#define PIN_TDI 4
#define PIN_LED 8             // SuperMini blue LED, active low

#define M_TCK (1UL << PIN_TCK)
#define M_TMS (1UL << PIN_TMS)
#define M_TDI (1UL << PIN_TDI)

#define PIN_SDA    6          // 5-EEPROM -> FPGA P2
#define PIN_SCL    5          // 6-EEPROM -> FPGA P1
#define FPGA_ADDR  0x42
#define I2C_FREQ   400000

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

#define CAPTURE_SIZE  32768
#define CHUNK         128                 // Arduino-ESP32 Wire buffer limit

static uint8_t tmsBuf[MAX_BYTES], tdiBuf[MAX_BYTES], tdoBuf[MAX_BYTES];

WiFiServer server(XVC_PORT);
WiFiClient client;
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;

// ---------------- Settings ----------------
struct Config {
  String apSsid, apPass, staSsid, staPass;
  uint16_t staTimeout;   // 0 = DEF_CYCLE_S
  uint8_t  channel;      // 0 = auto
  uint8_t  bw;           // 20 | 40
  int8_t   powerQ;       // quarter-dBm
  uint32_t sleepS;       // 0 = off
} cfg;

static Preferences prefs;

enum WState { W_STA_CONN, W_STA_OK, W_AP };
static WState wst = W_AP;
static uint32_t wT0 = 0, lastActivity = 0;

static void loadCfg() {
  prefs.begin("esp1013dw", true);
  cfg.apSsid     = prefs.getString("ap_ssid", DEF_AP_SSID);
  cfg.apPass     = prefs.getString("ap_pass", DEF_AP_PASS);
  cfg.staSsid    = prefs.getString("sta_ssid", "");
  cfg.staPass    = prefs.getString("sta_pass", "");
  cfg.staTimeout = prefs.getUShort("sta_to", 0);
  cfg.channel    = prefs.getUChar("chan", DEF_CHANNEL);
  cfg.bw         = prefs.getUChar("bw", DEF_BW);
  cfg.powerQ     = prefs.getChar("pwr", DEF_POWER_Q);
  cfg.sleepS     = prefs.getUInt("sleep", 0);
  prefs.end();
}

static void saveCfg() {
  prefs.begin("esp1013dw", false);
  prefs.putString("ap_ssid", cfg.apSsid);
  prefs.putString("ap_pass", cfg.apPass);
  prefs.putString("sta_ssid", cfg.staSsid);
  prefs.putString("sta_pass", cfg.staPass);
  prefs.putUShort("sta_to", cfg.staTimeout);
  prefs.putUChar("chan", cfg.channel);
  prefs.putUChar("bw", cfg.bw);
  prefs.putChar("pwr", cfg.powerQ);
  prefs.putUInt("sleep", cfg.sleepS);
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
  uint32_t half;                                         // toggle period (ms), 0 = steady
  bool steady = false;
  switch (wst) {
    case W_STA_CONN: half = 250; break;                  // 2 blinks/s
    case W_STA_OK:   half = 0; steady = false; break;    // off
    default:
      if (WiFi.softAPgetStationNum() > 0 || client.connected()) { half = 0; steady = true; }
      else half = 500;                                   // 1 blink/s
  }
  ledSet(half ? (millis() / half) & 1 : steady);
}

// ---------------- I2C ----------------
static inline uint8_t fakeMem(uint16_t a) {
  uint16_t x = (uint16_t)(a * 0x6D2B);
  return (x >> 8) ^ (x & 0xFF);
}

static int scanBus(Stream& s, int sda, int scl) {
  Wire.end();
  pinMode(sda, INPUT_PULLUP); pinMode(scl, INPUT_PULLUP);
  delay(2);
  s.printf("SDA=%d SCL=%d  idle: SDA=%d SCL=%d\n",
           sda, scl, digitalRead(sda), digitalRead(scl));
  Wire.begin(sda, scl, I2C_FREQ);
  Wire.setTimeOut(10);
  int found = 0;
  for (uint8_t a = 0x08; a < 0x78; a++) {
    Wire.beginTransmission(a);
    if (Wire.endTransmission() == 0) { found++; s.printf("  0x%02X\n", a); }
  }
  if (!found) s.print("  none\n");
  return found;
}

// --- Free a stuck bus: 9 SCL pulses + STOP ---
static void i2cRecover(Stream& s) {
  Wire.end();
  pinMode(PIN_SDA, INPUT_PULLUP);
  pinMode(PIN_SCL, OUTPUT_OPEN_DRAIN);
  digitalWrite(PIN_SCL, HIGH);
  for (int i = 0; i < 9 && !digitalRead(PIN_SDA); i++) {
    digitalWrite(PIN_SCL, LOW);  delayMicroseconds(20);
    digitalWrite(PIN_SCL, HIGH); delayMicroseconds(20);
  }
  pinMode(PIN_SDA, OUTPUT_OPEN_DRAIN);          // STOP: SDA low->high while SCL high
  digitalWrite(PIN_SDA, LOW);  delayMicroseconds(20);
  digitalWrite(PIN_SDA, HIGH); delayMicroseconds(20);
  pinMode(PIN_SDA, INPUT_PULLUP); pinMode(PIN_SCL, INPUT_PULLUP);
  s.printf("recover: SDA=%d SCL=%d\n", digitalRead(PIN_SDA), digitalRead(PIN_SCL));
  Wire.begin(PIN_SDA, PIN_SCL, 10000);           // slow 10 kHz
  Wire.setTimeOut(20);
}

static int bbAck(int sda, int scl, uint8_t addr8) {
  Wire.end();
  pinMode(sda, OUTPUT_OPEN_DRAIN); pinMode(scl, OUTPUT_OPEN_DRAIN);
  auto d = [](){ delayMicroseconds(50); };
  digitalWrite(sda, HIGH); digitalWrite(scl, HIGH); d();
  digitalWrite(sda, LOW); d(); digitalWrite(scl, LOW); d();      // START
  for (int i = 7; i >= 0; i--) {
    digitalWrite(sda, (addr8 >> i) & 1); d();
    digitalWrite(scl, HIGH); d(); digitalWrite(scl, LOW); d();
  }
  digitalWrite(sda, HIGH); pinMode(sda, INPUT_PULLUP); d();      // release SDA
  digitalWrite(scl, HIGH); d();
  int ack = !digitalRead(sda);                                   // 1 = ACK
  digitalWrite(scl, LOW); d();
  pinMode(sda, OUTPUT_OPEN_DRAIN); digitalWrite(sda, LOW); d();
  digitalWrite(scl, HIGH); d(); digitalWrite(sda, HIGH); d();    // STOP
  return ack;
}

static void fpgaTest(Stream& s) {
  Wire.beginTransmission(FPGA_ADDR);
  Wire.write(0x00); Wire.write(0x00);                    // ptr = 0
  uint8_t err = Wire.endTransmission(true);
  uint8_t n = Wire.requestFrom((uint8_t)FPGA_ADDR, (uint8_t)16);
  int bad = 0;
  s.printf("err=%u n=%u:", err, n);
  for (int i = 0; i < n; i++) {
    uint8_t v = Wire.read();
    s.printf(" %02X", v);
    if (v != fakeMem(i)) bad++;
  }
  s.printf(" %s\n", (err == 0 && n == 16 && !bad) ? "OK" : "FAIL");
}

static void i2cInfo(Stream& s) {
  i2cRecover(s);                       // also re-inits Wire at 10 kHz
  scanBus(s, PIN_SDA, PIN_SCL);        // should list 0x42
  s.printf("bb 0x42 normal=%d swapped=%d\n",
           bbAck(PIN_SDA, PIN_SCL, FPGA_ADDR << 1),
           bbAck(PIN_SCL, PIN_SDA, FPGA_ADDR << 1));
  Wire.begin(PIN_SDA, PIN_SCL, I2C_FREQ); Wire.setTimeOut(20);  // bbAck ended Wire
  fpgaTest(s);
  reply(s, "OK\n");
}

// raw=false: verify and print stats; raw=true: send the binary to the client
static void fpgaRead(Stream& s, uint32_t len, bool raw) {
  Wire.setClock(I2C_FREQ);
  Wire.setTimeOut(20);
  Wire.beginTransmission(FPGA_ADDR);
  Wire.write(0x00); Wire.write(0x00);          // ptr = 0
  if (Wire.endTransmission() != 0) { if (!raw) reply(s, "no ACK\n"); return; }

  static uint8_t buf[CHUNK];
  uint32_t bad = 0, sum = 0, t0 = micros();
  for (uint32_t off = 0; off < len; off += CHUNK) {
    uint8_t want = min((uint32_t)CHUNK, len - off);
    uint8_t n = Wire.requestFrom((uint8_t)FPGA_ADDR, want);
    if (n != want) { if (!raw) s.printf("short read at %u (n=%u)\n", off, n); return; }
    Wire.readBytes(buf, want);
    if (raw) { if (!writeN(s, buf, want)) return; continue; }
    for (int i = 0; i < want; i++) {
      sum += buf[i];
      if (buf[i] != fakeMem(off + i)) {
        if (bad < 8) s.printf("  @%04X got %02X exp %02X\n", off + i, buf[i], fakeMem(off + i));
        bad++;
      }
    }
  }
  uint32_t us = micros() - t0;
  if (!raw) {
    s.printf("%u B in %u ms = %.1f kB/s, sum=%08X, errors=%u %s\n",
             len, us / 1000, len * 1000.0f / us, sum, bad, bad ? "FAIL" : "OK");
    if (&s == &client) s.flush();
  }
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

// STA <-> AP cycle, each phase lasts sta_timeout (0 = 180 s)
static void wifiTick() {
  uint32_t now = millis();
  switch (wst) {
    case W_STA_CONN:
      if (WiFi.status() == WL_CONNECTED) {
        wst = W_STA_OK; startServices();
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
  s.printf("mode=%s\n", st[wst]);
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
static bool sleepOk(uint32_t sleepS, uint16_t staTo) { return !sleepS || sleepS > 2 * cycleS(staTo); }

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
    if (!sleepOk(cfg.sleepS, to)) {
      s.printf("ERR deepsleeptime (%u s) must be > 2*timeout (%u s)\n", cfg.sleepS, 2 * cycleS(to));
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

static void goSleep() {
  LOG("Deep sleep\n");
  if (client) client.stop();
  MDNS.end();
  WiFi.mode(WIFI_OFF);
  Wire.end();
  ledSet(false);
  for (int p : {PIN_TMS, PIN_TCK, PIN_TDI, PIN_SDA, PIN_SCL, PIN_LED}) pinMode(p, INPUT);  // release
  esp_deep_sleep_start();                                // wake: reset or power cycle only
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

  if (c == 'i' || c == 'w' || c == 'd') {                // i2c*, wifi*, deepsleeptime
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
  pinMode(PIN_TCK, OUTPUT);
  pinMode(PIN_TMS, OUTPUT);
  pinMode(PIN_TDI, OUTPUT);
  pinMode(PIN_TDO, INPUT_PULLUP);
  digitalWrite(PIN_TCK, LOW);
  digitalWrite(PIN_TMS, HIGH);
  digitalWrite(PIN_TDI, LOW);
  pinMode(PIN_LED, OUTPUT);
  ledSet(false);

  setCpuFrequencyMhz(160);                               // Wi-Fi needs >= 80 MHz

  Serial.setRxBufferSize(XVC_VECLEN + 128);  // > 2*MAX_BYTES
  Serial.setTxBufferSize(MAX_BYTES + 128);   // > MAX_BYTES
  Serial.begin(BAUD_RATE);
  Serial.setTxTimeoutMs(0);
  Serial.setTimeout(IO_TIMEOUT);

  Wire.begin(PIN_SDA, PIN_SCL, I2C_FREQ);
  Wire.setTimeOut(10);                     // ms, so a stuck bus can't block XVC
  gpio_pullup_en((gpio_num_t)PIN_SDA);    // use the board's 2.9 V pull-ups
  gpio_pullup_en((gpio_num_t)PIN_SCL);

  loadCfg();
  WiFi.persistent(false);                  // credentials live in our NVS namespace
  startWiFi();                             // STA (if set) <-> AP cycle

  tapReset();
  delay(500);
  flushIn(Serial);
  lastActivity = millis();
}

void loop() {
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
    tapReset();                                          // known state per session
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

  if (cfg.sleepS && millis() - lastActivity > cfg.sleepS * 1000UL) goSleep();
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
