# ESP-1013DW

Wireless (Wi-Fi) and USB **JTAG + I2C bridge + DS3231 RTC emulator** for the **FNIRSI-1013D**
oscilloscope, built on an **ESP32-C3 SuperMini** soldered inside the scope.

- Programs the Anlogic **EF2L45LG144B** FPGA **over the air** with
  [openFPGALoader](https://github.com/trabucayre/openFPGALoader), using the **Xilinx Virtual Cable (XVC)** protocol.
- Programs the FPGA **from the scope itself over I2C**, with a patched build of Atlan's updater (**v0.06mesp**). No PC is needed.
- Reads FPGA memory over **I2C**.
- Acts as a **DS3231 RTC** for the scope firmware. The time comes from NTP and is kept in NVS. The temperature comes from an **AHT20**.
- Reads an **AHT20 + BMP280** sensor (temperature, humidity and pressure).
- Sleeps when the scope is off, at about **0.2 mA**.

![ESP32-C3 SuperMini on the FNIRSI-1013D board](assets/ESP32-C3_on_board.jpg)

This project grew out of my earlier [ESP32_FPGA_Updater](https://github.com/JuniorPolegato/ESP32_FPGA_Updater).

## Demo videos

| FPGA update over Wi-Fi | FPGA update over USB |
|---|---|
| [![OTA](https://img.youtube.com/vi/p6Ic0kGyKH4/hqdefault.jpg)](https://youtu.be/p6Ic0kGyKH4) | [![USB](https://img.youtube.com/vi/Z-k6cikpUWA/hqdefault.jpg)](https://youtu.be/Z-k6cikpUWA) |
| [Local copy (MP4)](assets/ESP-1013DW_FPGA-OTA.mp4) | [Local copy (MP4)](assets/ESP-1013DW_FPGA-USB.mp4) |

| ESP32-C3 firmware OTA (v0.3) | FPGA OTA (v0.3) |
|---|---|
| [![ESP OTA](https://img.youtube.com/vi/hur-9sIUNOY/hqdefault.jpg)](https://youtu.be/hur-9sIUNOY) | [![FPGA OTA](https://img.youtube.com/vi/wd3hwjM1l9Y/hqdefault.jpg)](https://youtu.be/wd3hwjM1l9Y) |
| [Local copy (MP4)](assets/ESP_OTA.mp4) | [Local copy (MP4)](assets/FPGA_OTA.mp4) |

| FPGA update from the scope over I2C (v0.4 + updater v0.04esp) |
|---|
| [![FPGA via I2C](https://img.youtube.com/vi/WWOba-kq2JM/hqdefault.jpg)](https://www.youtube.com/watch?v=WWOba-kq2JM) |
| [Local copy (MP4)](assets/FPGA_via_I2C.mp4) |

---

## Table of Contents
- [What's new: updater v0.06mesp](#whats-new-updater-v006mesp)
- [What's new in v0.4: FPGA update over I2C](#whats-new-in-v04-fpga-update-over-i2c)
- [What's new in v0.3](#whats-new-in-v03)
- [Features](#features)
- [Hardware](#hardware)
  - [Location on the board](#location-on-the-board)
  - [JTAG connector (CON2)](#jtag-connector-con2)
  - [Wiring](#wiring)
  - [DS3231 emulation](#ds3231-emulation)
  - [AHT20 + BMP280 sensor](#aht20--bmp280-sensor)
  - [Power and low-Iq regulator (MCP1700)](#power-and-low-iq-regulator-mcp1700)
  - [Status LED](#status-led)
- [Power consumption](#power-consumption)
- [Repository layout](#repository-layout)
- [Build & flash](#build--flash-platformio)
- [Quick start (tested)](#quick-start-tested)
- [openFPGALoader (patched)](#openfpgaloader-patched)
- [Usage](#usage)
- [FPGA update from the scope over I2C (updater v0.06mesp)](#fpga-update-from-the-scope-over-i2c-updater-v006mesp)
  - [How it works](#how-it-works)
  - [Building the patched updater](#building-the-patched-updater)
  - [What the patch changes](#what-the-patch-changes)
  - [Running it on the scope](#running-it-on-the-scope)
  - [I2C protocol (registers 0x80–0x83)](#i2c-protocol-registers-0x800x83)
  - [JBIN stream format](#jbin-stream-format)
- [Commands](#commands)
  - [I2C commands](#i2c-commands)
  - [Sensor commands](#sensor-commands)
  - [RTC commands](#rtc-commands)
  - [Radio commands](#radio-commands)
  - [Wi-Fi commands](#wi-fi-commands)
  - [STA / AP cycle](#sta--ap-cycle)
  - [ESP32 firmware update (OTA)](#esp32-firmware-update-ota)
  - [Sleep and wake](#sleep-and-wake)
- [Scope firmware changes](#scope-firmware-changes)
- [FPGA test design](#fpga-test-design)
- [Test results](#test-results)
- [Troubleshooting](#troubleshooting)
- [Next steps](#next-steps)
- [Credits](#credits)
- [License](#license)

---

## What's new: updater v0.06mesp
- **Rebased on Atlan's updater v0.06m** (was v0.04). You get all of v0.06m's features (settings page, file manager, USB CDC terminal, 4/8 MB reserve, FPGA file list, and so on) plus the FPGA update through the ESP32-C3.
- **`updater.sh`** downloads, patches, builds and copies the updater to the SD card in one step. It lets you pick the volume when more than one is mounted (see [Building the patched updater](#building-the-patched-updater)).
- **The download can be pinned to a commit** with `REF`, because Atlan sometimes replaces the zip on `main` under the same name.
- **The RTC delay is now part of the patch:** `touchpanel.c` waits before the repeated START to the RTC address (`0x68`), so the ESP32-C3 has time to load its TX FIFO.
- **Link fix for `-Os`:** `updater_tools.c` gets `#pragma GCC optimize ("no-tree-loop-distribute-patterns")`. Without it, GCC turns the count loops in the keyboard and file-manager code into `strlen()` calls, and the build fails with *undefined reference to `strlen`* (`NO_STDLIB`).

## What's new in v0.4: FPGA update over I2C
- **The scope updates its own FPGA.** The patched updater reads `FPGA.svf` from the SD card. It compiles the file into a compact binary JTAG stream (**JBIN**) and sends it over the DS3231 I2C bus (`0x68`) to the ESP32-C3. The ESP32-C3 stores the stream in **LittleFS** (`/fpga.bin`), checks its CRC32, and then plays it to the EF2 over JTAG.
- **Deflate compression** (LZ77 + fixed Huffman, RFC 1951): large scans are sent as `OP_SHIFTZ`. The compressed form is used only when it is smaller than the plain one.
- **Identity check before writing:** the ESP32-C3 reports the FPGA's JTAG IDCODE in register `0x80`. The updater compares it with the IDCODE expected by `FPGA.svf` and refuses a wrong chip or file.
- **Flow control:** the scope checks the ESP32-C3's 8 KB RAM ring every 1 KB sent. It aborts (`ESP_CMD_ABORT`) on a timeout or on any error.
- **The RTC keeps working:** the new registers (`0x80`–`0x83`) sit above the DS3231 registers. The time registers `0x00`–`0x06` are never touched.

## What's new in v0.3
- **DS3231 emulation**: a hardware I2C slave at `0x68` on GPIO 10/0. It has 19 registers (0x00–0x12), and the time comes from NTP or NVS.
- **Reliable RTC reads**: the TX FIFO is preloaded again while the bus is idle, and the scope reads twice and compares (see [Scope firmware changes](#scope-firmware-changes)).
- **AHT20 + BMP280** on the soft I2C bus. The AHT20 temperature fills the DS3231 temperature registers (0x11/0x12).
- **Power-aware sleep**: it sleeps when the scope powers off and wakes when it powers on again. The BOOT button also puts it to sleep.
- **Radio off** after a period with no activity, while the RTC keeps running. The CPU drops to 80 MHz, so it draws about 25 mA.
- **MCP1700** low-Iq LDO, and the power LED is removed, which brings deep sleep down to about 0.2 mA.
- New commands: `i2csens`, `rtcinfo`, `rtcset`, `rtctz`, `rtcsave`, `rtclog`, `rtcmon`, `radiooff`, `radioon`.

## Features
- XVC server v1.0 over **Wi-Fi (TCP 2542)** or **USB CDC** (through `socat`)
- Flash and SRAM programming of EF2 FPGAs with openFPGALoader
- **FPGA programming from the scope** over I2C → LittleFS → JTAG (updater v0.06mesp)
- Software I2C master: bus recovery, scan, ACK test, FPGA memory dump at about 39 kB/s
- DS3231 RTC emulator with NTP sync (`a.st1.ntp.br`, `pool.ntp.org`), POSIX time zones and periodic saves to NVS
- AHT20 (temperature and humidity) and BMP280 (pressure)
- Wi-Fi **AP** or **STA** with an automatic **STA ⇄ AP cycle**, mDNS name `esp-1013dw.local`
- Configurable SSID and password, channel, bandwidth (HT20/HT40) and TX power
- All settings are stored in NVS
- **ESP32-C3 OTA**: `wifiupdate` or ArduinoOTA (`pio run -t upload`)
- Sleep that follows the scope's power, plus a sleep button
- All text commands share the XVC port

## Hardware

### Location on the board
![EF2L45 FPGA, CON2, EEPROM and 50 MHz oscillator](assets/con2_on_board.jpg)

### JTAG connector (CON2)
![CON2 pinout and EF2L45 JTAG schematic](assets/con2_schema.png)

| CON2 pin | Signal | CON2 pin | Signal |
|---|---|---|---|
| 1 | TMS | 2 | GND |
| 3 | TCK | 4 | +3V3 |
| 5 | TDO | 6 | TDI |

### Wiring

| ESP32-C3 | Signal | FNIRSI-1013D / module |
|---|---|---|
| GPIO 1 | TMS | CON2 pin 1 |
| GPIO 2 | TCK | CON2 pin 3 |
| GPIO 3 | TDO | CON2 pin 5 |
| GPIO 4 | TDI | CON2 pin 6 |
| GPIO 5 | PWR sense | Scope 3V3 rail (HIGH = scope on) |
| GPIO 6 | SDA (soft master) | EEPROM pin 5 → FPGA P2, AHT20/BMP280 SDA |
| GPIO 7 | SCL (soft master) | EEPROM pin 6 → FPGA P1, AHT20/BMP280 SCL |
| GPIO 10 | RTC SDA (slave) | DS3231 pad "D" (F1C100s PA2) |
| GPIO 0 | RTC SCL (slave) | DS3231 pad "C" (F1C100s PA3) |
| GPIO 8 | LED | SuperMini LED (active low) |
| GPIO 9 | BOOT button | Sleep button (active low) |
| 3V3 / GND | Power | MCP1700 output / board GND |

![I2C wiring](assets/I2C_connected.jpg)

> I/O is 3.3 V. The board's I2C pull-ups go to 2.8–3.0 V.

### DS3231 emulation
The scope firmware reads the time from a DS3231 at `0xD0`/`0xD1`, which is `0x68` in 7-bit form. The ESP32-C3 answers in its place:

- Registers 0x00–0x06 hold the time and date in BCD, with 12/24 h mode kept.
- 0x0E holds control (0x1C) and 0x0F holds the status. **OSF** is set until the time becomes valid.
- 0x11 and 0x12 hold the temperature from the AHT20, in 0.25 °C steps.
- Time written by the scope sets the system clock (source `bus`).
- The time source is shown as `ntp`, `nvs`, `cmd` or `bus`.
- Registers **0x80–0x83** are the FPGA update interface (see [I2C protocol](#i2c-protocol-registers-0x800x83)).

![DS3231 pads](assets/DS3231.jpg)

### AHT20 + BMP280 sensor
The module sits on the **soft I2C bus** (GPIO 6/7), together with the FPGA.

| Device | Address |
|---|---|
| AHT20 | `0x38` |
| BMP280 | `0x77` (`0x76` if SDO = GND) |
| FPGA test slave | `0x42` |

![AHT20 + BMP280](assets/AHT20_BMP280.jpg)

> Power the module from **3.3 V**; its pull-ups are tied to VDD. Mount it away from the ESP32 and the LDO,
> because self-heating can add 1–3 °C.

### Power and low-Iq regulator (MCP1700)
The ESP32-C3 runs from an **MCP1700-3302** LDO (about 1.6 µA quiescent current) fed from the battery rail. That way the RTC keeps running while the scope is off. The decoupling is **1000 µF / 16 V + 100 nF**. The SuperMini's red power LED (its resistor) was removed.

| MCP1700 | MCP1700 detail |
|---|---|
| ![MCP1700](assets/MCP1700.jpg) | ![MCP1700 detail](assets/MCP1700_2.jpg) |

> **USB programming:** disconnect the 3V3 feed (Dupont joint) before plugging in USB, so the two
> 3V3 sources are never connected together.

![USB programming](assets/programming_ESP32-C3.jpg)

### Status LED

| State | LED |
|---|---|
| STA connecting | Blinks 2 times per second |
| STA connected | Off |
| AP, no client | Blinks 1 time per second |
| AP, client connected | On |
| Firmware update | On |
| Radio off / deep sleep | Off |

## Power consumption

| State | Current |
|---|---|
| Wi-Fi on, active | 95–120 mA |
| Radio off (RTC + I2C, 80 MHz) | 25–30 mA |
| Deep sleep, PWR HIGH | ~0.21 mA |
| Deep sleep, PWR LOW | ~0.26 mA |

Deep sleep with the stock board and the power LED in place was about 0.5 mA.

## Repository layout
```text
ESP-1013DW/
├── platformio.ini
├── src/
│   └── main.cpp                   # XVC, soft I2C, DS3231 emulator, FPGA-over-I2C player, sensors, Wi-Fi, OTA, sleep
├── i2c_test/
│   ├── i2c_test.v / .adc / .al    # top module, pins, Anlogic TD project
│   ├── i2c_test.bit               # prebuilt bitstream (load to SRAM)
│   ├── i2c_mem.v / i2c_mem2.v     # I2C slave 0x42 with fake memory
│   ├── i2c_rtc_master*.v          # FPGA-side DS3231 master tests (with/without Sr)
│   ├── i2c_test.sdc               # timing constraints
│   └── pin_test.v / .adc          # pin test design
├── tests/
│   ├── DS3231_simulator*.cpp      # earlier DS3231 emulator versions
│   ├── DS3231_FPGA.cpp            # DS3231 test against the FPGA
│   └── i2c_mem2.cpp               # 1 MB hardware-Wire read test
├── fnirsi_1013d_updater_v0.06m_esp32-c3_i2c.patch  # Atlan's updater v0.06m -> v0.06mesp
├── updater.sh                     # download, patch, build and copy the updater to the SD card
├── fnirsi_1013d_scope_v1.01m0_esp32-c3_i2c.patch   # Atlan's scope firmware v1.01m0 -> v1.01esp
├── scope.sh                       # download, patch, build and copy the scope firmware to the SD card
├── openfpgaloader_juniorpolegato.patch
├── assets/                        # images and videos
├── LICENSE
└── README.md
```

## Build & flash (PlatformIO)
`platformio.ini` sets the version (`-DFW_VERSION="0.3.0"`) and these environments:

| Env | Use |
|---|---|
| `esp32c3` | USB flash (default) |
| `esp32c3_ota` | ArduinoOTA over Wi-Fi |
| `esp32s3` | ESP32-S3 N16R8 (experimental) |

The first flash must be done over USB (3V3 feed **disconnected**):
```bash
pio run -e esp32c3 -t upload --port=/dev/ttyACM0
```
To erase the whole flash first (this resets all settings and the saved time):
```bash
pio pkg exec -p tool-esptoolpy -- esptool.py --chip esp32c3 --port /dev/ttyACM0 erase_flash
```

## Quick start (tested)
**1. Flash over USB** (see above).

**2. Join the `ESP32-XVC` network** (password `xvc12345`):
```bash
avahi-resolve -4 -n esp-1013dw.local      # expect 192.168.4.1
avahi-browse -rt _xvc._tcp
```

**3. First config.** `wifipower` applies now; `wifibandwidth` and `wifichannel` reboot the ESP32.
```bash
echo -n "wifipower[20]:"     | nc esp-1013dw.local 2542 -w 3
echo -n "wifibandwidth[40]:" | nc esp-1013dw.local 2542 -w 3
echo -n "wifichannel[auto]:" | nc esp-1013dw.local 2542 -w 3
```

**4. Set your AP name and password** (this reboots the ESP32):
```bash
echo -n "wifiap[ESP-1013DW:secret123]:" | nc esp-1013dw.local 2542 -w 3
```

**5. Set your WLAN.** The password is not echoed, and the ESP32 reboots afterwards.
```bash
echo -n "WLAN SSID: "; read ssid; \
  echo -n "WLAN password: "; read -s passwd; echo; \
  echo -n "WLAN timeout (s, 0 = 180): "; read timeout; \
  echo -n "wifista[$ssid:$passwd:$timeout]:" | nc esp-1013dw.local 2542 -w 3
```

**6. Check the RTC and the sensors.** NTP syncs as soon as STA connects.
```bash
echo -n "wifiinfo:" | nc esp-1013dw.local 2542 -w 3
echo -n "rtcinfo:"  | nc esp-1013dw.local 2542 -w 3
echo -n "i2csens:"  | nc esp-1013dw.local 2542 -w 3
```

**7. Optional: turn the radio off after 10 minutes with no activity.**
```bash
echo -n "radiooff[600]:" | nc esp-1013dw.local 2542 -w 3
```

## openFPGALoader (patched)
```bash
git clone https://github.com/trabucayre/openFPGALoader
cd openFPGALoader
patch -p1 < ../openfpgaloader_juniorpolegato.patch
mkdir build && cd build
cmake .. -DCMAKE_POLICY_VERSION_MINIMUM=3.5
make -j"$(nproc)"
```

## Usage

### Wi-Fi
```bash
openFPGALoader -c xvc-client --ip esp-1013dw.local --port 2542 --freq 1M -f FPGA.bit
```

### USB
```bash
stty -F /dev/ttyACM0 raw -echo -hupcl clocal 2000000
sleep 2
while true; do
  timeout 0.3 cat /dev/ttyACM0 > /dev/null
  socat TCP-LISTEN:2542,reuseaddr,nodelay FILE:/dev/ttyACM0,raw,echo=0,hupcl=0,clocal=1
done
```
In another terminal:
```bash
openFPGALoader -c xvc-client --ip 127.0.0.1 --port 2542 --freq 1M -f FPGA.bit
```

## FPGA update from the scope over I2C (updater v0.06mesp)

This method programs the FPGA without a PC, Wi-Fi or USB. It uses Atlan's SD-card updater
([Atlan4/Fnirsi1013D](https://github.com/Atlan4/Fnirsi1013D)), patched so that it talks to the ESP32-C3
over the RTC I2C bus. The ESP32-C3 then drives CON2 over JTAG.

[![FPGA via I2C](https://img.youtube.com/vi/WWOba-kq2JM/hqdefault.jpg)](https://www.youtube.com/watch?v=WWOba-kq2JM)

[Local copy (MP4)](assets/FPGA_via_I2C.mp4) (recorded with v0.04esp; the flow is the same in v0.06mesp)

### How it works
```text
 SD card            F1C100s (scope, updater v0.06mesp)         ESP32-C3                    EF2L45
┌─────────┐   ┌───────────────────────────────────────┐   ┌──────────────────────┐   ┌──────────┐
│FPGA.svf │──►│1. parse SVF → JBIN (+deflate, CRC32)  │   │                      │   │          │
└─────────┘   │2. I2C 0x68, reg 0x82, 30 B chunks ────┼──►│ RAM ring 8 KB        │   │          │
              │   flow control via reg 0x83           │◄──┤  → LittleFS /fpga.bin│   │          │
              │3. START_PLAY, poll progress ──────────┼──►│ JBIN player ── JTAG ─┼──►│ CON2     │
              └───────────────────────────────────────┘   └──────────────────────┘   └──────────┘
```

| Session | On screen | What happens |
|---|---|---|
| 1/3 | *Compiling FPGA.svf to binary JTAG stream* | SVF → JBIN in scope RAM (4 MB buffer at offset 12 MB). Prints the size, the number of scans, how many were deflated, and the ratio to plain |
| 2/3 | *Sending binary to ESP32-C3 LittleFS over I2C* | `BEGIN_UP` → 30-byte chunks → wait for the ring to drain → `END_UP`. The bytes received and the **CRC32** are checked |
| 3/3 | *Programming EF2 FPGA from ESP32-C3 LittleFS* | `START_PLAY`. The scope shows the progress (%, bytes) for up to 120 s, then reads the FPGA version again |

### Building the patched updater
You need an `arm-none-eabi` GCC toolchain (the same one used for the FNIRSI firmware), plus `wget`, `unzip` and `patch`.

**With the script (recommended).** Mount the scope's SD card (USB disk mode), then run this from the repository folder:
```bash
./updater.sh
```
The script:
1. Downloads `fnirsi_1013d_updater v0.06m.zip` from Atlan's repository at `REF`.
2. Unzips it, applies `fnirsi_1013d_updater_v0.06m_esp32-c3_i2c.patch` and builds it.
3. Lists the volumes under `/run/media/$USER/` that have a `firmware Atlan & PECO` folder and asks which one to use.
4. Removes the old `updater v*esp.bin`, copies the new `updater v0.06mesp.bin`, runs `sync` and ejects the volume.
5. Deletes the temporary files.

To use a fixed version of the zip, set `REF` at the top of `updater.sh` to a commit hash instead of `main`:
```bash
REF='b72702ed4fa77297e50e63064bced9b4571cbf30'
```
The zip's history is listed at
[commits/main/…/fnirsi_1013d_updater v0.06m.zip](https://github.com/Atlan4/Fnirsi1013D/commits/main/Verzia%201.xxx/DSO%201.xxx/backup%20dso/fnirsi_1013d_updater%20v0.06m.zip).

**By hand:**
```bash
REF=main   # or a commit hash
wget "https://github.com/Atlan4/Fnirsi1013D/raw/$REF/Verzia%201.xxx/DSO%201.xxx/backup%20dso/fnirsi_1013d_updater%20v0.06m.zip" \
     -O 'fnirsi_1013d_updater v0.06m.zip'
unzip 'fnirsi_1013d_updater v0.06m.zip' -d 'fnirsi_1013d_updater v0.06m'
patch -p0 < fnirsi_1013d_updater_v0.06m_esp32-c3_i2c.patch
cd 'fnirsi_1013d_updater v0.06m/fnirsi_1013d_updater'
make clean && make build
cp dist/Debug/GNU_ARM-Linux/fnirsi_1013d_scope.bin '/path/of/sdcard/firmware Atlan & PECO/updater v0.06mesp.bin'
```

> If the patch fails on some hunks, the zip on `main` has changed. Use the commit the patch was made for (`REF`).

### What the patch changes

| File | Change |
|---|---|
| `DS3231.c` / `DS3231.h` | New `ds3231_write_reg()`, `ds3231_write_regs()` and `ds3231_read_regs()` on top of `tp_i2c_send_data()` / `tp_i2c_read_data()` at `RTC_DEVICE_ADDR` |
| `touchpanel.c` | `#include "DS3231.h"` and `tp_delay(100)` before the repeated START when the address is `RTC_DEVICE_ADDR` (gives the ESP32-C3 time to load its FIFO) |
| `update.c` | ESP32 detection (`"ESP3"` + IDCODE), SVF → JBIN compiler, deflate encoder, 3-session programmer with progress bars, flow control with abort on timeout |
| `update.c` | `fpga_svf_idcheck()` returns **3** (EF2 confirmed via ESP32) when direct JTAG doesn't answer but the ESP32-C3 does. The user is then asked to **Program / Cancel** |
| `update.c` | `my_strlen()` gets `__attribute__((optimize("no-tree-loop-distribute-patterns")))`, so GCC can't turn the loop into a `strlen()` call (`NO_STDLIB`) |
| `updater_tools.c` | `#pragma GCC optimize ("no-tree-loop-distribute-patterns")` for the whole file (count loops in `kb_cur_at`, `kb_field`, `kb_draw2`, `fm_keyboard`, `ut_tab_notes_again`) |
| `variables.h` | `VERSION_STRING` `"v0.06m"` → `"v0.06mesp"` |

### Running it on the scope
1. Copy `updater v0.06mesp.bin` to `firmware Atlan & PECO/` on the SD card (or use `updater.sh`), and put `FPGA.svf` where updater v0.06m expects it, or pick a `*.svf` in its FPGA file list.
2. Start the updater and open the FPGA section. Select the `.svf` file.
3. Direct JTAG shows *no answer*. The updater then finds the ESP32-C3 at `0x68` and shows the IDCODE it reports:
   - IDCODE = the one in the SVF → **EF2 confirmed via ESP32-C3 at I2C 0x68** → press **Program**.
   - A different IDCODE → *Wrong chip or wrong file: not allowed. Nothing was written.*
4. Wait for the 3 sessions to finish. **Do not switch off** while they run.
5. When it shows *Done! FPGA answers now: ...*, press **CLOSE** and then **EXIT**.

The result is also written to the updater's FPGA log on the SD card.

### I2C protocol (registers 0x80–0x83)
The device address is `0x68`, shared with the DS3231 emulator. All multi-byte values are little-endian.

| Reg | Dir | Size | Content |
|---|---|---|---|
| `0x80` ID | R | 8 | `'E' 'S' 'P' '3'` + JTAG IDCODE (u32) |
| `0x81` CTRL | W | 1 | `0x01` BEGIN_UP, `0x02` END_UP, `0x03` START_PLAY, `0x04` ABORT |
| `0x82` DATA | W | 1 + n | `n` (1–30), then `n` bytes of JBIN. They are queued in the 8 KB RAM ring |
| `0x83` STAT | R | 16 | `state`, `err`, `ring_free_pct`, `progress_pct`, `bytes_done` (u32), `bytes_total` (u32), `crc32` (u32) |

| `state` | Meaning |
|---|---|
| `0` | Idle |
| `1` | Uploading (`/fpga.bin` open) |
| `2` | Upload OK (closed, CRC ready) |
| `3` | Playing JTAG |
| `4` | Play OK |
| `0xFF` | Error (see `err`) |

| `err` | Meaning |
|---|---|
| `3` | RAM ring overflow |
| `4` | Unknown JBIN opcode |
| `8` | Short I2C data frame / out of memory for the inflate window |
| `9` | Invalid chunk length |

**Flow control:** before every 1 KB, the scope waits until `ring_free_pct ≥ 25` (about 400 ms at most). Before `END_UP`, it waits until the ring is 100 % free (about 1 s at most). If either wait times out, it sends `ABORT`.

### JBIN stream format
Header (16 bytes):

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | `"JBIN"` |
| 4 | 1 | Version: `1` = plain, `2` = contains `OP_SHIFTZ` |
| 5 | 3 | Reserved (0) |
| 8 | 4 | Payload length |
| 12 | 4 | CRC32 of the payload |

The CRC32 checked after the upload covers the **whole file** (header + payload).

| Opcode | Name | Arguments |
|---|---|---|
| `0x01` | RESET | — (go to Test-Logic-Reset) |
| `0x02` | GOTO | `state` (u8) |
| `0x03` | SHIFT | `flags` (u8), `bits` (u32), `nbytes` (u32), TDI[n], TDO[n]¹, MASK[n]² |
| `0x04` | RUNTEST | `run_state` (u8), `end_state` (u8), `tck` (u32), `ms` (u32) |
| `0x05` | FREQ | `hz` (u32) |
| `0x06` | SHIFTZ | `flags` (u8), `bits` (u32), `zlen` (u32), raw deflate (TDI/TDO/MASK interleaved when checking) |
| `0xFF` | END | — |

`flags`: bit0 = IR scan, bit1 = check TDO¹, bit2 = end in Run-Test/Idle, bit3 = explicit MASK².
A mask of all `0xFF` bytes is not sent. Scans under 256 bytes always stay plain `SHIFT`.

## Commands
Commands use the form `name:` or `name[args]:` on the XVC port. A command must start with
`i`, `w`, `d` or `r`. `HOST` is `192.168.4.1`, the STA IP, `esp-1013dw.local`, or `127.0.0.1` (USB).
Replies end with `OK` or `ERR <reason>`.

### I2C commands

| Command | Description |
|---|---|
| `i2cinfo:` | Bus recovery, scan, SDA/SCL swap test, 16-byte read check |
| `i2cdump[SIZE]:` | Read and verify `SIZE` bytes (`12k`, `1000`, `0x800`; default and max 32k) |
| `i2cread[SIZE]:` | Raw binary dump |

### Sensor commands

| Command | Description |
|---|---|
| `i2csens:` | AHT20 T/RH, BMP280 T/P, value in the DS3231 temperature register |

```text
aht20: T=26.41 C RH=58.2 %
bmp280: ok T=26.80 C P=948.37 hPa
ds3231 temp reg=26.50 C
OK
```

### RTC commands

| Command | Description |
|---|---|
| `rtcinfo:` | Time, epoch, TZ, source, last NTP, NTP lock, save interval, OSF, 12/24 h, radio state |
| `rtcset[YYYY-MM-DD HH:MM:SS]:` | Set the local time (clears OSF; locks NTP until reboot) |
| `rtctz[POSIX]:` | Time zone, e.g. `rtctz[<-03>3]` (default, São Paulo) |
| `rtcsave[min]:` | NVS save interval, 0–1440 min (`0` = only on set/NTP; default 10) |
| `rtclog:` | Dump the last 64 bus transactions (`W` = sent to scope, `R` = written by scope) |
| `rtcmon[0\|1]:` | Live bus monitor on this connection |

```bash
echo -n "rtcset[2026-11-30 21:44:00]:" | nc HOST 2542 -w 3
echo -n "rtcmon[1]:" | nc HOST 2542      # Ctrl+C to stop
```

### Radio commands

| Command | Description |
|---|---|
| `radiooff[s]:` | Turn Wi-Fi off after `s` s with no activity (`0` = never). Must be > 2 × `sta_timeout` |
| `radiooff[force]:` | Turn Wi-Fi off now |
| `radioon:` | Turn Wi-Fi on again (over USB) |

### Wi-Fi commands

| Command | Description | Applies |
|---|---|---|
| `wifiinfo:` | Mode, IP, SSIDs, channel, power, bandwidth, sleep, firmware version | — |
| `wifiap[ssid:password]:` | AP SSID and password (empty = open; otherwise 8–63 chars) | reboot |
| `wifista[ssid:password:timeout]:` | Join a WLAN; timeout `0` (= 180 s) or 5–3600 s | reboot |
| `wifista[off]:` | AP only | reboot |
| `wifiap[force]:` | Leave STA and start the AP now. The STA ⇄ AP cycle continues (back to STA after `timeout` with no client) | now |
| `wifista[force]:` | Leave the AP and try STA now. The cycle continues (back to AP if it fails for `timeout`) | now |
| `wifichannel[auto\|1..13]:` | AP channel (`auto` = least busy of 1/6/11) | reboot (AP) |
| `wifibandwidth[20\|40]:` | HT20 or HT40 | reboot |
| `wifipower[n]:` | 2–20 dBm, rounded to 2, 5, 7, 8.5, 11, 13, 14, 15, 16.5, 18, 20 | now |
| `wifipower:` | List the power levels | — |

Defaults: AP `ESP32-XVC` / `xvc12345`, channel 11, HT40, 2 dBm, STA off, radio off disabled, deep sleep off.

### STA / AP cycle
```text
        ┌──────────── fails for timeout ────────────┐
        │                                           ▼
 [STA connecting] ──connected──► [STA OK]      [AP, no client]
        ▲                          │ link lost        │
        │                          └──► STA connecting│
        └────────── no client for timeout ────────────┘
```

`wifiap[force]:` and `wifista[force]:` jump to the other phase immediately, without a reboot or an NVS write.
The cycle then continues as usual. `wifista[force]:` answers `ERR` when no STA is configured.
Over USB they also turn the radio back on.

```bash
echo -n "wifiap[force]:"  | nc esp-1013dw.local 2542 -w 3
echo -n "wifista[force]:" | nc esp-1013dw.local 2542 -w 3
```

**After switching, the host may change:** after `wifiap[force]:` the ESP is at `192.168.4.1` on its own AP, so you have to join `ESP32-XVC` (or current AP-SSID) to reach it. After `wifista[force]:` it's on your WLAN, through mDNS or the DHCP address. The `esp-1013dw.local` is expected to work for both cases.

### ESP32 firmware update (OTA)
Both methods write to the inactive OTA slot. If an update fails, the old firmware stays active.

**1. `wifiupdate[SIZE]:`** (needs only `nc`)
```bash
pio run -e esp32c3
FW=.pio/build/esp32c3/firmware.bin
{ printf 'wifiupdate[%d]:' "$(stat -c%s "$FW")"; cat "$FW"; } | nc HOST 2542 -w 10
```

**2. ArduinoOTA**
```bash
pio run -e esp32c3_ota -t upload                  # or --upload-port <IP>
```
Auth is `xvc54321`, using port 3232 on the ESP32 and TCP 3233 for the reply. Allow port 3233 in your firewall.

### Sleep and wake

| Trigger | Action |
|---|---|
| PWR (GPIO 5) LOW for 2 s (scope off) | Deep sleep; wakes when PWR goes HIGH |
| BOOT button (GPIO 9) | Deep sleep; wakes on the next PWR change |
| `deepsleeptime[s]:` with no activity | Deep sleep (`0` = off; must be > 2 × `sta_timeout`; max 604800) |

The current time is saved to NVS before sleeping. After waking, the time is restored from NVS and synced again by NTP once STA connects.

## Scope firmware changes
The FNIRSI firmware drives I2C by bit-banging, with no clock stretching. To make the RTC reads reliable:

1. In `touchpanel.c`, add `#include "DS3231.h"`, then put a delay before the repeated START (already included in the updater patch):
   ```c
   if (adr_dev == RTC_DEVICE_ADDR) tp_delay(100);   // give ESP time to load FIFO
   tp_i2c_send_start();
   ```
2. In `DS3231.c`, added functions to operate with FPGA/JTAG via I2C.

For the FPGA update from the scope, see [updater v0.06mesp](#fpga-update-from-the-scope-over-i2c-updater-v006mesp).

### Patched scope firmware (v1.01m0 → v1.01esp)
`fnirsi_1013d_scope_v1.01m0_esp32-c3_i2c.patch` applies change 1 to Atlan's scope firmware v1.01m0:

| File | Change |
|---|---|
| `touchpanel.c` | `#include "DS3231.h"` and `tp_delay(100)` before the repeated START to `RTC_DEVICE_ADDR` |
| `nbproject/Makefile-Debug.mk` | `-fno-tree-loop-distribute-patterns`, so GCC can't emit `strlen`/`memset` calls (`NO_STDLIB`) |
| `variables.h` | `VERSION_STRING` → `"v1.01esp"` |

Mount the SD card, then run:
```bash
./scope.sh
```
It works the same way as `updater.sh`: it downloads at `REF`, patches, builds, asks which volume to use, and replaces `scope v*esp.bin` in `firmware Atlan & PECO/`.

## FPGA test design
`i2c_test/i2c_mem.v` is an I2C slave at **0x42** with a 15-bit auto-increment pointer:

```math
x = (a \cdot \mathrm{0x6D2B}) \bmod 2^{16},\quad d = (x \gg 8) \oplus (x \mathbin{\&} \mathrm{0xFF})
```

Load it into **SRAM**; it is lost on power-off, so the stock firmware stays safe:
```bash
openFPGALoader -c xvc-client --ip HOST --port 2542 -m i2c_test/i2c_test.bit
echo -n "i2cinfo:" | nc HOST 2542 -w 3
```

## Test results

| Link | 32 KiB dump | Errors |
|---|---|---|
| USB | 836 ms (39.2 kB/s) | 0 |
| Wi-Fi | 848 ms (38.6 kB/s) | 0 |

## Troubleshooting

| Symptom | Fix |
|---|---|
| `openFPGALoader` hangs over USB | Restart the `socat` loop |
| `i2cinfo` shows `none` | Load `i2c_test.bit` and check SDA/SCL (`swapped=1` means they are reversed) |
| Scan shows no `0x38` / `0x77` | Check the module's VDD (3.3 V) and that SDA/SCL go to GPIO 6/7 |
| `bmp280: not found` | Try `0x76` (`BMP_ADDR`) |
| Scope time wrong now and then | Apply the [scope firmware changes](#scope-firmware-changes); check with `rtcmon[1]:` |
| `osf=1` in `rtcinfo` | No valid time yet: join a WLAN (NTP) or use `rtcset` |
| Temperature stuck at 25 °C | AHT20 not answering; check `i2csens:` |
| ESP doesn't answer, LED off | Radio is off or it's asleep: use `radioon:` over USB, or power-cycle the scope |
| Deep sleep current > 0.3 mA | Power LED still fitted, or a high-Iq LDO |
| `radiooff` / `deepsleeptime` answers `ERR` | The value must be > 2 × `sta_timeout` |
| `espota` times out | Check the IP, `--auth`, and TCP 3233 in the firewall |
| Build: *undefined reference to `strlen`* (or `memset`/`memcpy`) | GCC turned a loop into a library call. Use the current patch (`no-tree-loop-distribute-patterns`) or add `-fno-tree-loop-distribute-patterns` to the C flags |
| `patch`: *Hunk FAILED* | The zip on `main` changed. Set `REF` to the commit the patch was made for |
| `updater.sh`: no volume listed | The SD card isn't mounted under `/run/media/$USER/`, or it has no `firmware Atlan & PECO` folder |
| Linux: `device descriptor read/64, error -71` | Try another cable or port (or a USB 2.0 hub), or boot the previous kernel |
| Updater: *ESP32 emulator at 0x68: not detected* | ESP32-C3 firmware too old (no `0x80` registers), asleep, or RTC wires (GPIO 10/0) not connected |
| Updater: *IDCODE (no FPGA answer)* | Check CON2 wiring (TMS/TCK/TDO/TDI/GND) on the ESP32 side |
| Updater: *ESP32-C3 ring buffer full (timeout)* | LittleFS writes too slow or flash full. Check the partition size (`/fpga.bin` must fit) |
| Updater: *Verify failed ... CRC got / exp* | Noise on the RTC bus. Shorten the wires and check the pull-ups, then retry |
| Updater: *SVF compile failed: ... exceeds 4 MB* | The SVF is too large for the scope RAM buffer |
| Everything is misconfigured | Erase the flash over USB and flash again |

## Next steps
- Integrate I2C into the full FPGA source so it returns **real ADC sample data** (wait for or start a capture, freeze, send the data, unlock).
- Show humidity and pressure on the scope screen.

## Credits
- [trabucayre/openFPGALoader](https://github.com/trabucayre/openFPGALoader)
- **Atlan** ([Atlan4/Fnirsi1013D](https://github.com/Atlan4/Fnirsi1013D)): scope firmware and updater v0.06m, the base of v0.06mesp. See also the [EEVblog FNIRSI-1013D thread](https://www.eevblog.com/forum/testgear/fnirsi-1013d-100mhz-tablet-oscilloscope/msg6428991/#msg6428991)
- Previous project: [JuniorPolegato/ESP32_FPGA_Updater](https://github.com/JuniorPolegato/ESP32_FPGA_Updater)

## License
[MIT](LICENSE)

