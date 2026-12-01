# ESP-1013DW

Wireless (Wi-Fi) and USB **JTAG + I2C bridge + DS3231 RTC emulator** for the **FNIRSI-1013D**
oscilloscope, built on an **ESP32-C3 SuperMini** soldered inside the scope.

- Programs the Anlogic **EF2L45LG144B** FPGA **over the air** with
  [openFPGALoader](https://github.com/trabucayre/openFPGALoader), using the **Xilinx Virtual Cable (XVC)** protocol.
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

| ESP32-C3 firmware OTA (new in v0.3) | FPGA OTA (v0.3) |
|---|---|
| [![ESP OTA](https://img.youtube.com/vi/hur-9sIUNOY/hqdefault.jpg)](https://youtu.be/hur-9sIUNOY) | [![FPGA OTA](https://img.youtube.com/vi/wd3hwjM1l9Y/hqdefault.jpg)](https://youtu.be/wd3hwjM1l9Y) |
| [Local copy (MP4)](assets/ESP_OTA.mp4) | [Local copy (MP4)](assets/FPGA_OTA.mp4) |

---

## Table of Contents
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
│   └── main.cpp                   # XVC, soft I2C, DS3231 emulator, sensors, Wi-Fi, OTA, sleep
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
│   ├── i2c_mem2.cpp               # 1 MB hardware-Wire read test
│   └── main.cpp                   # previous firmware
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
| `rtcinfo:` | Time, epoch, TZ, source, last NTP, save interval, OSF, 12/24 h, radio state |
| `rtcset[YYYY-MM-DD HH:MM:SS]:` | Set the local time (clears OSF) |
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

1. In `touchpanel.c`, add `#include "DS3231.h"`, then put a delay before the repeated START:
   ```c
   if (adr_dev == RTC_DEVICE_ADDR) tp_delay(100);   // give ESP time to load FIFO
   tp_i2c_send_start();
   ```
2. In `DS3231.c`, read twice and compare before using the result:
   ```c
   static int rtc_read_ok(uint8 *b, uint32 n)
   {
     uint8 c[7]; int k; uint32 i;
     for (k = 0; k < 3; k++) {
       tp_i2c_read_data(RTC_DEVICE_ADDR, 0x00, b, n);
       tp_i2c_read_data(RTC_DEVICE_ADDR, 0x00, c, n);
       for (i = 0; i < n && b[i] == c[i]; i++);
       if (i == n && (b[0] & 0x0F) < 10 && b[0] < 0x60) return 1;
     }
     return 0;
   }
   ```
   Use it in `readtime()`, `readnameRTC()` and `get_fattime()`. If it fails, keep the previous time.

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
| Everything is misconfigured | Erase the flash over USB and flash again |

## Next steps
- Integrate I2C into the full FPGA source so it returns **real ADC sample data** (wait for or start a capture, freeze, send the data, unlock).
- Show humidity and pressure on the scope screen.

## Credits
- [trabucayre/openFPGALoader](https://github.com/trabucayre/openFPGALoader)
- **Atlan** and the [EEVblog FNIRSI-1013D thread](https://www.eevblog.com/forum/testgear/fnirsi-1013d-100mhz-tablet-oscilloscope/msg6262084/#msg6262084)
- Previous project: [JuniorPolegato/ESP32_FPGA_Updater](https://github.com/JuniorPolegato/ESP32_FPGA_Updater)

## License
[MIT](LICENSE)
