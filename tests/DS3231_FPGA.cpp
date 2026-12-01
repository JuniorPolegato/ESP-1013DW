#include <Arduino.h>
#include <Wire.h>

#define RTC_ADDR 0x68
#define ECHO_REG 0x20
#define RTC_SDA  6      // Connected to FPGA P2
#define RTC_SCL  5      // Connected to FPGA P1

// DS3231 register map (0x00..0x12)
static uint8_t ds3231_regs[19] = {
    0x00, 0x00, 0x12, 0x06, 0x28, 0x11, 0x26, // 0x00..0x06 Time/Date
    0x00, 0x00, 0x00, 0x00,                   // 0x07..0x0A Alarm 1
    0x00, 0x00, 0x00,                         // 0x0B..0x0D Alarm 2
    0x1C, 0x00,                               // 0x0E Control, 0x0F Status
    0x00, 0x19, 0x00                          // 0x10 Aging, 0x11..0x12 Temp (25.00 C)
};

static volatile uint8_t reg_ptr = 0x00;
static uint8_t tx_sent_snap[7]  = {0};
static uint8_t wr_rx_snap[7]    = {0};
static uint8_t echo_rx_snap[7]  = {0};
static volatile uint8_t echo_rx_len = 0;

static volatile bool time_updated_flag  = false;
static volatile bool echo_received_flag = false;

static uint32_t last_tick_ms = 0;
static uint32_t cycle_count  = 0;
static uint32_t error_count  = 0;

static uint8_t bcd2bin(uint8_t val) { return (val & 0x0F) + ((val >> 4) * 10); }
static uint8_t bin2bcd(uint8_t val) { return ((val / 10) << 4) | (val % 10); }

static void onReceive(int numBytes) {
    if (numBytes <= 0) return;

    uint8_t addr = static_cast<uint8_t>(Wire.read());

    // Echo packet from FPGA (reg 0x20 + 7 bytes read by FPGA)
    if (addr == ECHO_REG) {
        uint8_t i = 0;
        while (Wire.available()) {
            uint8_t val = static_cast<uint8_t>(Wire.read());
            if (i < 7) {
                echo_rx_snap[i++] = val;
            }
        }
        echo_rx_len = i;
        echo_received_flag = true;
        return;
    }

    reg_ptr = (addr < sizeof(ds3231_regs)) ? addr : 0;

    uint8_t ptr = reg_ptr;
    bool wrote_data = false;
    while (Wire.available()) {
        uint8_t val = static_cast<uint8_t>(Wire.read());
        if (ptr < sizeof(ds3231_regs)) {
            ds3231_regs[ptr++] = val;
            wrote_data = true;
        }
    }

    if (wrote_data) {
        memcpy(wr_rx_snap, ds3231_regs, 7);
        time_updated_flag = true;
    }
}

// Called synchronously in ISR when FPGA sends S 0x68 R (while hardware stretches SCL)
static void onRequest() {
    uint8_t idx = (reg_ptr < sizeof(ds3231_regs)) ? reg_ptr : 0;
    uint8_t len = sizeof(ds3231_regs) - idx;
    if (len > 7) len = 7;

    if (idx == 0) {
        memcpy(tx_sent_snap, ds3231_regs, 7);
    }

    Wire.slaveWrite(ds3231_regs + idx, len);
    reg_ptr = 0;
}

static void tickOneSecond() {
    noInterrupts();
    uint8_t sec  = bcd2bin(ds3231_regs[0] & 0x7F) + 1;
    uint8_t min  = bcd2bin(ds3231_regs[1] & 0x7F);
    uint8_t hour = bcd2bin(ds3231_regs[2] & 0x3F);
    if (sec >= 60) {
        sec = 0;
        if (++min >= 60) {
            min = 0;
            if (++hour >= 24) hour = 0;
        }
    }
    ds3231_regs[0] = bin2bcd(sec);
    ds3231_regs[1] = bin2bcd(min);
    ds3231_regs[2] = bin2bcd(hour);
    interrupts();
}

static void printRtcLine(const char *tag, const uint8_t r[7], const char *suffix) {
    Serial.printf("%s %02X/%02X/20%02X (dow=%X) %02X:%02X:%02X | raw=[%02X %02X %02X %02X %02X %02X %02X]%s\n",
                  tag,
                  r[4], r[5], r[6], r[3], r[2], r[1], r[0],
                  r[0], r[1], r[2], r[3], r[4], r[5], r[6],
                  suffix);
}

void setup() {
    Serial.begin(115200);
    delay(300);

    Wire.onReceive(onReceive);
    Wire.onRequest(onRequest);
    Wire.begin(RTC_ADDR, RTC_SDA, RTC_SCL, 100000);

    last_tick_ms = millis();
    Serial.println("ESP32-C3 DS3231 Slave (0x68) @ 400 kHz ready (SDA=GPIO6, SCL=GPIO5)");
}

void loop() {
    uint32_t now = millis();
    if (now - last_tick_ms >= 1000) {
        last_tick_ms += 1000;
        tickOneSecond();
    }

    if (time_updated_flag) {
        uint8_t wr[7];
        noInterrupts();
        time_updated_flag = false;
        memcpy(wr, wr_rx_snap, 7);
        interrupts();

        Serial.println("--------------------------------------------------------------------------------");
        printRtcLine("[10.0s SET  RX <- FPGA]", wr, "  <-- New date/time written by FPGA");
    }

    if (echo_received_flag) {
        uint8_t sent[7], echo[7], len;
        noInterrupts();
        echo_received_flag = false;
        len = echo_rx_len;
        memcpy(sent, tx_sent_snap, 7);
        memcpy(echo, echo_rx_snap, 7);
        interrupts();

        ++cycle_count;
        bool ok = (len == 7) && (memcmp(sent, echo, 7) == 0);
        if (!ok) ++error_count;

        char status_buf[64];
        snprintf(status_buf, sizeof(status_buf), "  [%s | pass=%lu err=%lu]",
                 ok ? "MATCH" : "MISMATCH!",
                 static_cast<unsigned long>(cycle_count),
                 static_cast<unsigned long>(error_count));

        printRtcLine("[0.5s  READ TX -> FPGA]", sent, "");
        printRtcLine("[0.5s  ECHO RX <- FPGA]", echo, status_buf);
    }
}
