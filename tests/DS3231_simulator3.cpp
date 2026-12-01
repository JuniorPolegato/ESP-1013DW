#include <Arduino.h>
#include "driver/i2c.h"
#include "hal/i2c_ll.h"
#include "soc/i2c_struct.h"

#define RTC_ADDR     0x68
#define RTC_SDA      10
#define RTC_SCL      0
#define I2C_SLV_PORT I2C_NUM_0
#define NREG         19

static uint8_t regs[NREG] = {
  0x00, 0x00, 0x12, 0x06, 0x28, 0x11, 0x26,   // time/date (BCD)
  0x00, 0x00, 0x00, 0x00,                     // alarm 1
  0x00, 0x00, 0x00,                           // alarm 2
  0x1C, 0x00,                                 // control, status
  0x00, 0x19, 0x00                            // aging, temp 25.00 C
};

struct WrEvt { uint8_t reg, n, d[NREG]; };
static QueueHandle_t logQ;

static uint8_t b2i(uint8_t v) { return (v & 0x0F) + (v >> 4) * 10; }
static uint8_t i2b(uint8_t v) { return ((v / 10) << 4) | (v % 10); }

// Load the reply straight into the hardware FIFO (32 bytes on the C3).
// The driver's software TX buffer is never used, so no stale bytes.
static void preload(uint8_t p) {
  uint8_t len = NREG - p;                     // up to 19 bytes, fits the FIFO
  i2c_ll_txfifo_rst(&I2C0);
  i2c_ll_write_txfifo(&I2C0, regs + p, len);
}

static void tick() {
  uint8_t s = b2i(regs[0] & 0x7F) + 1, m = b2i(regs[1] & 0x7F), h = b2i(regs[2] & 0x3F);
  if (s >= 60) { s = 0; if (++m >= 60) { m = 0; if (++h >= 24) h = 0; } }
  regs[0] = i2b(s); regs[1] = i2b(m); regs[2] = (regs[2] & 0xC0) | i2b(h);
}

static void i2cTask(void*) {
  uint8_t ptr = 0, rx[32];
  uint32_t lastTick = millis();
  preload(ptr);

  for (;;) {
    int n = i2c_slave_read_buffer(I2C_SLV_PORT, rx, 1, pdMS_TO_TICKS(5));
    if (n == 1) {
      ptr = rx[0] % NREG;
      preload(ptr);                           // answer a repeated-START read ASAP

      // Collect the rest of a write (it may arrive in pieces)
      int k = 0, r;
      while (k < (int)sizeof(rx) &&
             (r = i2c_slave_read_buffer(I2C_SLV_PORT, rx + k, sizeof(rx) - k, 1)) > 0) k += r;

      if (k > 0) {                            // register write
        WrEvt e = { ptr, 0, {} };
        for (int i = 0; i < k; i++) {
          regs[ptr] = rx[i];
          if (e.n < NREG) e.d[e.n++] = rx[i];
          ptr = (ptr + 1) % NREG;
        }
        xQueueSend(logQ, &e, 0);              // never block here
        preload(ptr);
      }
    }

    if (millis() - lastTick >= 1000) {
      lastTick += 1000;
      tick();
      if (ptr == 0) preload(0);               // keep the time current
    }
  }
}

void setup() {
  Serial.begin(2000000);
  delay(2000);
  logQ = xQueueCreate(16, sizeof(WrEvt));

  i2c_config_t c = {};
  c.mode = I2C_MODE_SLAVE;
  c.sda_io_num = RTC_SDA;  c.scl_io_num = RTC_SCL;
  c.sda_pullup_en = GPIO_PULLUP_ENABLE;
  c.scl_pullup_en = GPIO_PULLUP_ENABLE;
  c.slave.slave_addr = RTC_ADDR;
  c.slave.maximum_speed = 400000;
  ESP_ERROR_CHECK(i2c_param_config(I2C_SLV_PORT, &c));
  ESP_ERROR_CHECK(i2c_driver_install(I2C_SLV_PORT, c.mode, 128, 128, ESP_INTR_FLAG_IRAM));
  i2c_ll_set_rxfifo_full_thr(&I2C0, 1);       // interrupt on every received byte

  xTaskCreate(i2cTask, "i2c_slv", 4096, nullptr, configMAX_PRIORITIES - 1, nullptr);
  Serial.printf("DS3231 slave 0x%02X ready (SDA=%d SCL=%d)\n", RTC_ADDR, RTC_SDA, RTC_SCL);
}

void loop() {
  WrEvt e;
  while (xQueueReceive(logQ, &e, pdMS_TO_TICKS(50))) {
    Serial.printf("[WR] reg=0x%02X len=%u:", e.reg, e.n);
    for (int i = 0; i < e.n; i++) Serial.printf(" %02X", e.d[i]);
    Serial.println();
  }
}
