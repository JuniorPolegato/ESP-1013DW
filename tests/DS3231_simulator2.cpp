#include <Arduino.h>
#include <string.h>
#include "driver/i2c.h"

#define RTC_ADDR     0x68
#define RTC_SDA      10
#define RTC_SCL      0
#define I2C_SLV_PORT I2C_NUM_0

// DS3231 register map (0x00..0x12)
static uint8_t ds3231_regs[19] = {
    0x00, 0x00, 0x12, 0x06, 0x28, 0x11, 0x26, // 0x00..0x06 Time/Date (BCD)
    0x00, 0x00, 0x00, 0x00,                   // 0x07..0x0A Alarm 1
    0x00, 0x00, 0x00,                         // 0x0B..0x0D Alarm 2
    0x1C, 0x00,                               // 0x0E Control, 0x0F Status
    0x00, 0x19, 0x00                          // 0x10 Aging, 0x11..0x12 Temp (25.00 C)
};

static uint8_t reg_ptr = 0x00;
static uint32_t last_tick_ms = 0;
static uint32_t rx_count = 0;
static uint32_t tx_count = 0;

static uint8_t bcd2bin(uint8_t val) { return (val & 0x0F) + ((val >> 4) * 10); }
static uint8_t bin2bcd(uint8_t val) { return ((val / 10) << 4) | (val % 10); }

// Flush the entire TX ring buffer + hardware FIFO and load exact registers starting at start_idx
static void loadTxFromReg(uint8_t start_idx) {
    uint8_t idx = (start_idx < sizeof(ds3231_regs)) ? start_idx : 0;
    uint8_t len = sizeof(ds3231_regs) - idx; // Load remaining map (up to 19 bytes)

    i2c_reset_tx_fifo(I2C_SLV_PORT);
    if (len > 0) {
        i2c_slave_write_buffer(I2C_SLV_PORT, ds3231_regs + idx, len, 0);
    }
}

static void tickOneSecond() {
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

    // Refresh TX buffer if pointer is currently at 0x00 so time stays current
    if (reg_ptr == 0x00) {
        loadTxFromReg(0x00);
    }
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

// High-priority FreeRTOS task dedicated to handling I2C slave frames immediately
static void i2cSlaveTask(void *arg) {
    uint8_t rx_buf[32];

    // Pre-load register 0x00 for any immediate read
    loadTxFromReg(0x00);

    while (true) {
        // Wait up to 10 ms for master write data (e.g. [0x11] before Repeated START read)
        int len = i2c_slave_read_buffer(I2C_SLV_PORT, rx_buf, sizeof(rx_buf), pdMS_TO_TICKS(10));
        if (len > 0) {
            uint8_t start_reg = rx_buf[0];
            uint8_t ptr = (start_reg < sizeof(ds3231_regs)) ? start_reg : 0;
            reg_ptr = ptr;

            // If master wrote register values ([reg_addr, data...]), update register map
            if (len > 1) {
                uint8_t wr_len = 0;
                uint8_t wr_snap[19];
                for (int i = 1; i < len; ++i) {
                    if (ptr < sizeof(ds3231_regs)) {
                        ds3231_regs[ptr++] = rx_buf[i];
                        wr_snap[wr_len++] = rx_buf[i];
                    }
                }
                reg_ptr = (ptr < sizeof(ds3231_regs)) ? ptr : 0;
                ++rx_count;
                printBytesHex("[MPU WR <- MASTER]", start_reg, wr_snap, wr_len, rx_count);
            }

            // Flush stale TX ring buffer and load exact bytes starting at reg_ptr!
            loadTxFromReg(reg_ptr);
        }
    }
}

void setup() {
    Serial.begin(2000000);
    delay(2000);

    i2c_config_t conf = {};
    conf.mode = I2C_MODE_SLAVE;
    conf.sda_io_num = RTC_SDA;
    conf.scl_io_num = RTC_SCL;
    conf.sda_pullup_en = GPIO_PULLUP_ENABLE;
    conf.scl_pullup_en = GPIO_PULLUP_ENABLE;
    conf.slave.addr_10bit_en = 0;
    conf.slave.slave_addr = RTC_ADDR;
    conf.slave.maximum_speed = 186000;

    ESP_ERROR_CHECK(i2c_param_config(I2C_SLV_PORT, &conf));
    ESP_ERROR_CHECK(i2c_driver_install(I2C_SLV_PORT, conf.mode, 128, 128, 0));

    last_tick_ms = millis();
    Serial.printf("ESP32-C3 DS3231 Slave (0x%02X) ready on SDA=GPIO%d, SCL=GPIO%d\n",
                  RTC_ADDR, RTC_SDA, RTC_SCL);

    // Run I2C slave handler at high priority (priority 5)
    xTaskCreate(i2cSlaveTask, "i2c_slv", 4096, nullptr, configMAX_PRIORITIES - 1, nullptr);
}

void loop() {
    uint32_t now = millis();
    if (now - last_tick_ms >= 1000) {
        last_tick_ms += 1000;
        tickOneSecond();
    }
    vTaskDelay(pdMS_TO_TICKS(10));
}
