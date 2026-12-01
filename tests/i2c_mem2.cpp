#include <Arduino.h>
#include <Wire.h>

#define PIN_SDA    6          // 5-EEPROM -> FPGA P2
#define PIN_SCL    7          // 6-EEPROM -> FPGA P1
#define FPGA_ADDR  0x42
#define I2C_FREQ   400000

static constexpr uint32_t TOTAL_BYTES = 1024UL * 1024UL;  // 1 MB (32 x 32 KiB)
static constexpr size_t   CHUNK_SIZE  = 128;

static inline uint8_t expectedByte(uint32_t offset) {
    uint16_t ptr = static_cast<uint16_t>(offset & 0x7FFFU);
    uint16_t x   = static_cast<uint16_t>(ptr * 0x6D2BU);
    return static_cast<uint8_t>((x >> 8) ^ (x & 0xFFU));
}

static bool setFpgaPointer(uint16_t ptr15, bool sendStop) {
    Wire.beginTransmission(FPGA_ADDR);
    Wire.write(static_cast<uint8_t>((ptr15 >> 8) & 0x7FU));
    Wire.write(static_cast<uint8_t>(ptr15 & 0xFFU));
    return Wire.endTransmission(sendStop) == 0;
}

static void runMemTest() {
    uint8_t buf[CHUNK_SIZE];
    uint32_t errors = 0;
    uint32_t firstErrOffset = 0;
    uint8_t  firstExpected = 0;
    uint8_t  firstActual = 0;

    // Set 15-bit pointer to 0x0000 and hold bus for Repeated START (Sr)
    if (!setFpgaPointer(0x0000, false)) {
        Serial.println("[ERR] FPGA 0x42 did not ACK pointer write.");
        return;
    }

    uint32_t t0 = micros();

    for (uint32_t offset = 0; offset < TOTAL_BYTES; offset += CHUNK_SIZE) {
        size_t got = Wire.requestFrom(
            static_cast<uint8_t>(FPGA_ADDR),
            static_cast<uint8_t>(CHUNK_SIZE),
            static_cast<uint8_t>(true)
        );
        if (got != CHUNK_SIZE) {
            Serial.printf("[ERR] Short read at offset %lu: got %u/%u bytes\n",
                          static_cast<unsigned long>(offset),
                          static_cast<unsigned>(got),
                          static_cast<unsigned>(CHUNK_SIZE));
            return;
        }

        Wire.readBytes(buf, CHUNK_SIZE);

        for (size_t i = 0; i < CHUNK_SIZE; ++i) {
            uint8_t exp = expectedByte(offset + i);
            if (buf[i] != exp) {
                if (errors == 0) {
                    firstErrOffset = offset + i;
                    firstExpected  = exp;
                    firstActual    = buf[i];
                }
                ++errors;
            }
        }
    }

    uint32_t elapsedUs = micros() - t0;
    double elapsedSec  = elapsedUs / 1e6;
    double kbps        = (TOTAL_BYTES / 1024.0) / elapsedSec;

    if (errors == 0) {
        Serial.printf("[OK] Verified %lu bytes (0 errors) in %.3f s (%.1f KB/s)\n",
                      static_cast<unsigned long>(TOTAL_BYTES), elapsedSec, kbps);
    } else {
        Serial.printf("[FAIL] %lu byte mismatches in %.3f s | first @ %lu: exp 0x%02X, got 0x%02X\n",
                      static_cast<unsigned long>(errors), elapsedSec,
                      static_cast<unsigned long>(firstErrOffset),
                      firstExpected, firstActual);
    }
}

void setup() {
    Serial.begin(115200);
    delay(500);

    Wire.setBufferSize(256);
    Wire.begin(PIN_SDA, PIN_SCL, I2C_FREQ);
    Wire.setTimeOut(50);

    Serial.printf("ESP32-C3 I2C Master ready (SDA=GPIO%d -> P2, SCL=GPIO%d -> P1, %lu Hz)\n",
                  PIN_SDA, PIN_SCL, static_cast<unsigned long>(I2C_FREQ));
}

void loop() {
    runMemTest();
    delay(2000);
}
