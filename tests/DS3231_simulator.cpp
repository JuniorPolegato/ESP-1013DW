#include <Arduino.h>
#include <Wire.h>
#include <string.h>
#include "soc/i2c_struct.h"
#include "hal/i2c_ll.h"

#define RTC_ADDR 0x68
#define RTC_SDA  10
#define RTC_SCL  0

// DS3231 register map (0x00..0x12)
static uint8_t ds3231_regs[19] = {
    0x33, 0x22, 0x12, 0x06, 0x28, 0x11, 0x26, // 0x00..0x06 Time/Date (BCD)
    0x00, 0x00, 0x00, 0x00,                   // 0x07..0x0A Alarm 1
    0x00, 0x00, 0x00,                         // 0x0B..0x0D Alarm 2
    0x1C, 0x00,                               // 0x0E Control, 0x0F Status
    0x00, 0x19, 0x00                          // 0x10 Aging, 0x11..0x12 Temp (25.00 C)
};

static portMUX_TYPE rtc_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile uint8_t reg_ptr = 0x00;

static uint8_t wr_snap[7]          = {0};
static volatile uint8_t wr_start_reg = 0;
static volatile uint8_t wr_len       = 0;
static volatile bool wr_flag         = false;

static uint8_t rd_snap[7]          = {0};
static volatile uint8_t rd_start_reg = 0;
static volatile uint8_t rd_len       = 0;
static volatile bool rd_flag         = false;

static uint32_t last_tick_ms = 0;
static uint32_t rx_count     = 0;
static uint32_t tx_count     = 0;

static uint8_t bcd2bin(uint8_t val) { return (val & 0x0F) + ((val >> 4) * 10); }
static uint8_t bin2bcd(uint8_t val) { return ((val / 10) << 4) | (val % 10); }

// Flush any unread bytes from the ESP32-C3 hardware TX FIFO and load fresh register bytes
static void stageTxRegisters(uint8_t start_idx) {
    uint8_t idx = (start_idx < sizeof(ds3231_regs)) ? start_idx : 0;
    uint8_t avail = sizeof(ds3231_regs) - idx;
    uint8_t len = (avail > 7) ? 7 : avail;

    // Reset hardware TX FIFO on I2C0 so partial previous reads never shift subsequent reads
    i2c_ll_txfifo_rst(&I2C0);

    if (len > 0) {
        Wire.slaveWrite(ds3231_regs + idx, len);
    }
}

static void onReceive(int numBytes) {
    if (numBytes <= 0 || !Wire.available()) return;

    uint8_t start_reg = static_cast<uint8_t>(Wire.read());
    uint8_t ptr = (start_reg < sizeof(ds3231_regs)) ? start_reg : 0;
    reg_ptr = ptr;

    uint8_t idx = 0;
    while (Wire.available()) {
        uint8_t val = static_cast<uint8_t>(Wire.read());
        if (ptr < sizeof(ds3231_regs)) {
            ds3231_regs[ptr++] = val;
            if (idx < 7) {
                wr_snap[idx++] = val;
            }
        }
    }

    if (idx > 0) {
        reg_ptr = (ptr < sizeof(ds3231_regs)) ? ptr : 0;
        wr_start_reg = start_reg;
        wr_len = idx;
        wr_flag = true;
    }

    // Flush stale TX bytes and stage the newly addressed registers immediately
    stageTxRegisters(reg_ptr);
}

static void onRequest() {
    uint8_t idx = (reg_ptr < sizeof(ds3231_regs)) ? reg_ptr : 0;
    uint8_t avail = sizeof(ds3231_regs) - idx;
    uint8_t len = (avail > 7) ? 7 : avail;

    memcpy(rd_snap, ds3231_regs + idx, len);
    rd_start_reg = idx;
    rd_len = len;
    rd_flag = true;

    // Wrap pointer to 0x00 after a read burst, matching DS3231 behavior
    reg_ptr = 0;
    stageTxRegisters(0);
}

static void tickOneSecond() {
    portENTER_CRITICAL(&rtc_mux);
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
    ds3231_regs[0] = (ds3231_regs[0] & 0x80) | bin2bcd(sec);
    ds3231_regs[1] = (ds3231_regs[1] & 0x80) | bin2bcd(min);
    ds3231_regs[2] = (ds3231_regs[2] & 0xC0) | bin2bcd(hour);
    portEXIT_CRITICAL(&rtc_mux);
}

static void printBytesHex(const char *tag, uint8_t start_reg, const uint8_t *buf, uint8_t len, uint32_t seq) {
    Serial.printf("%s #%lu reg=0x%02X len=%u bytes=[",
                  tag,
                  static_cast<unsigned long>(seq),
                  start_reg,
                  len);
    for (uint8_t i = 0; i < len; ++i) {
        Serial.printf("%02X%s", buf[i], (i + 1 < len) ? " " : "");
    }
    Serial.println("]");
}

void setup() {
    Serial.begin(2000000);
    delay(2000);

    Wire.onReceive(onReceive);
    Wire.onRequest(onRequest);
    Wire.begin(RTC_ADDR, RTC_SDA, RTC_SCL, 100000);

    stageTxRegisters(0x00);

    last_tick_ms = millis();
    Serial.printf("ESP32-C3 DS3231 Slave (0x%02X) ready on SDA=GPIO%d, SCL=GPIO%d\n",
                  RTC_ADDR, RTC_SDA, RTC_SCL);
}

void loop() {
    uint32_t now = millis();
    // if (now - last_tick_ms >= 1000) {
    //     last_tick_ms += 1000;
    //     tickOneSecond();
    // }

    if (wr_flag) {
        uint8_t buf[7] = {0}, sreg = 0, len = 0;
        portENTER_CRITICAL(&rtc_mux);
        wr_flag = false;
        sreg = wr_start_reg;
        len = wr_len;
        memcpy(buf, wr_snap, len);
        portEXIT_CRITICAL(&rtc_mux);

        ++rx_count;
        printBytesHex("[MPU WR <- MASTER]", sreg, buf, len, rx_count);
    }

    if (rd_flag) {
        uint8_t buf[7] = {0}, sreg = 0, len = 0;
        portENTER_CRITICAL(&rtc_mux);
        rd_flag = false;
        sreg = rd_start_reg;
        len = rd_len;
        memcpy(buf, rd_snap, len);
        portEXIT_CRITICAL(&rtc_mux);

        ++tx_count;
        printBytesHex("[MPU RD -> MASTER]", sreg, buf, len, tx_count);
    }
}
