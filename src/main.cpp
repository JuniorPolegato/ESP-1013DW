#include <Arduino.h>
#include <WiFi.h>
#include <Wire.h>
#include <esp_wifi.h>
#include <driver/gpio.h>
#include "soc/gpio_reg.h"

// ---------------- Pins ----------------
#define PIN_TMS 1
#define PIN_TCK 2
#define PIN_TDO 3
#define PIN_TDI 4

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
#define BAUD_RATE   2000000            // Serial baud rate at 2 Mbps for USB performance

static_assert(XVC_VECLEN == 2 * MAX_BYTES, "XVC_VECLEN must be 2*MAX_BYTES");

static bool usbActive = false;
#define LOG(...) do { if (!usbActive) Serial.printf(__VA_ARGS__); } while (0)

#define STR_(x) #x
#define STR(x)  STR_(x)

#define AP_SSID   "ESP32-XVC"
#define AP_PASS   "xvc12345"        // min 8 chars
#define XVC_PORT  2542
#define TX_POWER  WIFI_POWER_2dBm

#define CAPTURE_SIZE  32768
#define CHUNK         128                 // Arduino-ESP32 Wire buffer limit

static uint8_t tmsBuf[MAX_BYTES], tdiBuf[MAX_BYTES], tdoBuf[MAX_BYTES];

WiFiServer server(XVC_PORT);
WiFiClient client;
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;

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

// --- Blind read of 0x50..0x57, 1-byte and 2-byte word address ---
static void eepromProbe(Stream& s) {
  for (uint8_t a = 0x50; a <= 0x57; a++) {
    for (int aw = 1; aw <= 2; aw++) {            // 24C01-16: 1 byte, 24C32+: 2 bytes
      Wire.beginTransmission(a);
      if (aw == 2) Wire.write(0x00);
      Wire.write(0x00);
      uint8_t err = Wire.endTransmission(true);
      uint8_t n = Wire.requestFrom(a, (uint8_t)16);
      s.printf("0x%02X aw=%d err=%u n=%u:", a, aw, err, n);
      while (Wire.available()) s.printf(" %02X", Wire.read());
      s.print("\n");
    }
  }
}

// --- Dump 256 bytes from 0x50 (only if it answered) ---
static void eepromDump(Stream& s, uint8_t a = 0x50) {
  Wire.beginTransmission(a); Wire.write(0x00);
  if (Wire.endTransmission(true) != 0) { s.print("dump: no ACK\n"); return; }
  for (int off = 0; off < 256; off += 16) {
    Wire.requestFrom(a, (uint8_t)16);
    s.printf("%03X:", off);
    while (Wire.available()) s.printf(" %02X", Wire.read());
    s.print("\n");
  }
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
  // Wire.end(); Wire.begin(PIN_SDA, PIN_SCL, 10000); Wire.setTimeOut(20);
  // eepromProbe(s);
  // eepromDump(s);
  // Wire.end(); Wire.begin(PIN_SDA, PIN_SCL, I2C_FREQ); Wire.setTimeOut(10);
  // s.print("OK\n");
  // if (&s == &client) s.flush();
  // for (uint8_t a = 0x50; a <= 0x57; a++)
  //   s.printf("bb 0x%02X normal=%d swapped=%d\n", a,
  //           bbAck(PIN_SDA, PIN_SCL, a << 1), bbAck(PIN_SCL, PIN_SDA, a << 1));
  Wire.begin(PIN_SDA, PIN_SCL, I2C_FREQ); Wire.setTimeOut(20);  // bbAck ended Wire
  fpgaTest(s);
  s.print("OK\n");
  if (&s == &client) s.flush();
}

// Reads bytes until ':' (max len-1 chars). Returns false on timeout or overflow.
static bool readCmd(Stream& s, char* out, size_t len) {
  for (size_t i = 0; i < len - 1; i++) {
    uint8_t c;
    if (!readN(s, &c, 1)) return false;
    if (c == ':') { out[i] = 0; return true; }
    out[i] = c;
  }
  return false;
}

// Parses "[12k]", "[4096]", "[0x800]" -> bytes. No brackets -> def.
// Returns 0 if the size is invalid.
static uint32_t parseSize(const char* p, uint32_t def) {
  if (*p == 0) return def;
  if (*p != '[') return 0;
  char* e;
  uint32_t v = strtoul(p + 1, &e, 0);
  if (*e == 'k' || *e == 'K') { v *= 1024; e++; }
  if (*e != ']' || e[1] != 0 || v == 0 || v > CAPTURE_SIZE) return 0;
  return v;
}

// raw=false: verify and print stats; raw=true: send the binary to the client
static void fpgaRead(Stream& s, uint32_t len, bool raw) {
  Wire.setClock(I2C_FREQ);
  Wire.setTimeOut(20);
  Wire.beginTransmission(FPGA_ADDR);
  Wire.write(0x00); Wire.write(0x00);          // ptr = 0
  if (Wire.endTransmission() != 0) { if (!raw) s.print("no ACK\n"); return; }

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

  if (c == 'i') {
    char cmd[24];
    if (!readCmd(s, cmd, sizeof(cmd))) return true;       // garbage: resync
    if (!strcmp(cmd, "2cinfo")) { i2cInfo(s); return true; }

    bool dump = !strncmp(cmd, "2cdump", 6);
    bool read = !strncmp(cmd, "2cread", 6);
    if (dump || read) {
      uint32_t len = parseSize(cmd + 6, CAPTURE_SIZE);
      if (!len) { if (dump) s.print("bad size (1..32k)\n"); return true; }
      fpgaRead(s, len, read);
    }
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

  WiFi.mode(WIFI_AP);
  WiFi.softAP(AP_SSID, AP_PASS, 11);                         // IP 192.168.4.1
  esp_wifi_set_bandwidth(WIFI_IF_AP, WIFI_BW_HT40);          // Set 40 MHz bandwidth
  WiFi.setSleep(false);                                      // low latency
  WiFi.setTxPower(TX_POWER);
  server.begin();
  server.setNoDelay(true);

  tapReset();
  delay(500);
  flushIn(Serial);
}

void loop() {
  WiFiClient nc = server.accept();
  if (nc) {
    if (client) client.stop();
    client = nc;
    client.setNoDelay(true);
    usbActive = false;
    LOG("--------------------------------------------------------------\n");
    LOG("XVC client connected: %s\n", client.remoteIP().toString().c_str());
    LOG("Wi-Fi TX_POWER: %i\n", WiFi.getTxPower());
    LOG("--------------------------------------------------------------\n");
    // flushIn(client);
    tapReset();                                          // known state per session
  }

  if (client && client.connected()) {
    while (client.available()) {
      if (!handleXvc(client)) { client.stop(); LOG("XVC session dropped\n"); break; }
    }
  } else {
    if (client) { client.stop(); LOG("XVC client disconnected\n"); }
    while (Serial.available()) {
      usbActive = true;
      if (!handleXvc(Serial)) { flushIn(Serial); break; }
    }
  }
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
