# ESP-1013DW

Wireless (Wi-Fi) and USB **JTAG + I2C bridge** for the **FNIRSI-1013D** oscilloscope,
built on an **ESP32-C3 SuperMini** soldered inside the scope. It programs the Anlogic
**EF2L45LG144B** FPGA **over the air** with
[openFPGALoader](https://github.com/trabucayre/openFPGALoader) using the
**Xilinx Virtual Cable (XVC)** protocol, and it reads FPGA memory over **I2C**.

![ESP32-C3 SuperMini on the FNIRSI-1013D board](assets/ESP32-C3_on_board.jpg)

This project grew out of my earlier [ESP32_FPGA_Updater](https://github.com/JuniorPolegato/ESP32_FPGA_Updater),
which used an **ESP32-S3** as a USB-to-JTAG bridge. ESP-1013DW adds **OTA FPGA updates over Wi-Fi**,
an **I2C link** for reading sample data, **Wi-Fi management** and **OTA updates of its own firmware**.

## Demo videos

| FPGA update over Wi-Fi (OTA) [~1 min] | FPGA update over USB [~0.5 min] |
|---|---|
| [![OTA](https://img.youtube.com/vi/p6Ic0kGyKH4/hqdefault.jpg)](https://youtu.be/p6Ic0kGyKH4) | [![USB](https://img.youtube.com/vi/Z-k6cikpUWA/hqdefault.jpg)](https://youtu.be/Z-k6cikpUWA) |
| [Local copy (MP4)](assets/ESP-1013DW_FPGA-OTA.mp4) | [Local copy (MP4)](assets/ESP-1013DW_FPGA-USB.mp4) |

---

## Table of Contents
- [Features](#features)
- [Hardware](#hardware)
  - [Location on the board](#location-on-the-board)
  - [JTAG connector (CON2)](#jtag-connector-con2)
  - [Wiring](#wiring)
  - [Power: the red wire](#power-the-red-wire)
  - [Status LED](#status-led)
- [Repository layout](#repository-layout)
- [Build & flash](#build--flash-platformio)
- [Quick start (tested)](#quick-start-tested)
- [openFPGALoader (patched)](#openfpgaloader-patched)
- [Usage](#usage)
- [Commands](#commands)
  - [I2C commands](#i2c-commands)
  - [Wi-Fi commands](#wi-fi-commands)
  - [STA / AP cycle](#sta--ap-cycle)
  - [ESP32 firmware update (OTA)](#esp32-firmware-update-ota)
  - [Deep sleep](#deep-sleep)
- [FPGA test design](#fpga-test-design)
- [Test results](#test-results)
- [Troubleshooting](#troubleshooting)
- [Next steps](#next-steps)
- [Credits](#credits)
- [License](#license)

---

## Features
- XVC server v1.0 over **Wi-Fi (TCP 2542)** or **USB CDC** (via `socat`)
- Flash and SRAM programming of EF2 FPGAs with openFPGALoader
- I2C diagnostics: bus recovery, scan, bit-banged ACK test, read check
- I2C memory dump with selectable size: about **39 kB/s at 400 kHz**
- Wi-Fi **AP** or **STA**, with an automatic **STA ⇄ AP cycle**, mDNS name `esp-1013dw.local`
- Configurable SSID/password, channel (fixed or auto), bandwidth (HT20/HT40) and TX power
- All settings stored in flash (NVS), so they survive reboots
- **ESP32-C3 firmware OTA**: `wifiupdate` (Wi-Fi/USB) or ArduinoOTA (`pio run -t upload`)
- Optional **deep sleep** after a period with no activity
- Status LED for the Wi-Fi state
- XVC and all text commands share one port

## Hardware

### Location on the board
The EF2L45 FPGA, the CON2 JTAG header, the SOIC-8 EEPROM and the 50 MHz oscillator are close together,
next to the F1C100s and the analog front-end shields.

![EF2L45 FPGA, CON2, EEPROM and 50 MHz oscillator](assets/con2_on_board.jpg)

### JTAG connector (CON2)

![CON2 pinout and EF2L45 JTAG schematic](assets/con2_schema.png)

| CON2 pin | Signal | CON2 pin | Signal |
|---|---|---|---|
| 1 | TMS | 2 | GND |
| 3 | TCK | 4 | +3V3 |
| 5 | TDO | 6 | TDI |

### Wiring
The ESP32-C3 SuperMini is soldered directly onto CON2 and the board's I2C bus. It has a
**1000 µF / 16 V + 100 nF (104)** decoupling pair and a common GND.

| ESP32-C3 | Signal | FNIRSI-1013D |
|---|---|---|
| GPIO 1 | TMS | CON2 pin 1 |
| GPIO 2 | TCK | CON2 pin 3 |
| GPIO 3 | TDO | CON2 pin 5 |
| GPIO 4 | TDI | CON2 pin 6 |
| GPIO 6 | SDA | EEPROM pin 5 → FPGA P2 |
| GPIO 5 | SCL | EEPROM pin 6 → FPGA P1 |
| 3V3 | +3V3 | CON2 pin 4 (red wire) |
| GND | GND | Board GND |

![I2C wiring](assets/I2C_connected.jpg)

> I/O is 3.3 V. The board's I2C pull-ups go to 2.8–3.0 V.

### Power: the red wire

| Red wire connected (powered by the scope) | Red wire disconnected (powered over USB) |
|---|---|
| ![Connected](assets/ESP32-C3_on_board.jpg) | ![USB powered](assets/programming_ESP32-C3.jpg) |

> **Red wire (3V3):** it has a Dupont joint so it can be unplugged. When it's plugged in, the ESP32-C3
> runs from the JTAG 3V3 pin. **Unplug it** before programming the ESP32 or using it over USB, so the
> scope's 3V3 and the USB 3V3 are never connected together.

### Status LED
The SuperMini's onboard LED (GPIO 8, active low) shows the Wi-Fi state:

| State | LED |
|---|---|
| STA connecting | Blinks 2 times per second |
| STA connected | Off |
| AP, no client | Blinks 1 time per second |
| AP, client connected | On |
| Firmware update | On |
| Deep sleep | Off |

## Repository layout
```text
ESP-1013DW/
├── platformio.ini
├── src/
│   └── main.cpp                         # XVC server, I2C tools, Wi-Fi management, OTA
├── i2c_test/
│   ├── i2c_mem.v                        # I2C slave test design (0x42)
│   ├── i2c_test.v                       # top module
│   ├── i2c_test.adc                     # pin constraints
│   ├── i2c_test.al                      # Anlogic TD project
│   ├── i2c_test.bit                     # prebuilt bitstream
│   └── pin_test.v / pin_test.adc        # pin test design
├── openfpgaloader_juniorpolegato.patch  # openFPGALoader patch
├── assets/                              # images and videos
└── README.md
```

## Build & flash (PlatformIO)
The first flash must be done over USB (red wire **disconnected**):
```bash
pio run -e esp32c3 -t upload --port=/dev/ttyACM0
```
To erase the whole flash first (this also resets all settings to the defaults):
```bash
pio pkg exec -p tool-esptoolpy -- esptool.py --chip esp32c3 --port /dev/ttyACM0 erase_flash
```
After that, update over the air (see [ESP32 firmware update](#esp32-firmware-update-ota)).
The partition table needs two OTA app slots. The default 4 MB table has them:
```ini
board_build.partitions = default.csv
```

## Quick start (tested)

**1. First flash over USB** (red wire **disconnected**). Erasing also clears NVS, so all settings go back to the defaults.
```bash
~/.platformio/penv/bin/pio pkg exec -p tool-esptoolpy -- esptool.py --chip esp32c3 --port /dev/ttyACM0 erase_flash
~/.platformio/penv/bin/pio run -e esp32c3 -t upload --port=/dev/ttyACM0
```

**2. Connect to the `ESP32-XVC` Wi-Fi network** (password `xvc12345`) and check that the ESP32 is reachable:
```bash
avahi-resolve -4 -n esp-1013dw.local      # expect 192.168.4.1
avahi-browse -rt _xvc._tcp                # finds the XVC service
```

**3. Update the ESP32-C3 over Wi-Fi (espota).** It reboots when the update finishes.
```bash
~/.platformio/penv/bin/pio run -e esp32c3_ota -t upload --upload-port esp-1013dw.local
```

**4. Reconnect to `ESP32-XVC`** and check again:
```bash
avahi-resolve -4 -n esp-1013dw.local      # expect 192.168.4.1
avahi-browse -rt _xvc._tcp
```

**5. First config.** `wifipower` takes effect now; `wifibandwidth` reboots the ESP32.
```bash
echo -n "wifiinfo:"           | nc esp-1013dw.local 2542 -w 3
echo -n "wifipower[20]:"      | nc esp-1013dw.local 2542 -w 3
echo -n "wifibandwidth[40]:"  | nc esp-1013dw.local 2542 -w 3
```

**6. Reconnect to `ESP32-XVC`** and set the channel (this reboots the ESP32):
```bash
echo -n "wifiinfo:"           | nc esp-1013dw.local 2542 -w 3
echo -n "wifichannel[auto]:"  | nc esp-1013dw.local 2542 -w 3
```

**7. Reconnect to `ESP32-XVC`** and set your own AP name and password (this reboots the ESP32):
```bash
echo -n "wifiinfo:"                     | nc esp-1013dw.local 2542 -w 3
echo -n "wifiap[ESP-1013DW:secret123]:" | nc esp-1013dw.local 2542 -w 3
```

**8. Connect to the new `ESP-1013DW` network:**
```bash
avahi-resolve -4 -n esp-1013dw.local      # expect 192.168.4.1
avahi-browse -rt _xvc._tcp
```

**9. Set your WLAN.** The password is not echoed, and the ESP32 reboots afterwards.
```bash
echo -n "wifiinfo:" | nc esp-1013dw.local 2542 -w 3
echo -n "WLAN SSID: "; read ssid; \
    echo -n "WLAN password: "; read -s passwd; echo; \
    echo -n "WLAN timeout (s, 0 = 180): "; read timeout; \
    echo -n "wifista[$ssid:$passwd:$timeout]:" | nc esp-1013dw.local 2542 -w 3
```

**10. Connect your PC to your WLAN.** The ESP32 should join it within `timeout`:
```bash
avahi-resolve -4 -n esp-1013dw.local      # expect a WLAN IP
avahi-browse -rt _xvc._tcp
```

**11. Done:**
```bash
echo -n "wifiinfo:" | nc esp-1013dw.local 2542 -w 3
```

> If the ESP32 can't join the WLAN, it falls back to the `ESP-1013DW` AP after `timeout`.
> See [STA / AP cycle](#sta--ap-cycle).

## openFPGALoader (patched)
```bash
git clone https://github.com/trabucayre/openFPGALoader
cd openFPGALoader
patch -p1 < ../openfpgaloader_juniorpolegato.patch
mkdir build && cd build
cmake .. -DCMAKE_POLICY_VERSION_MINIMUM=3.5
make -j"$(nproc)"
```
In the examples below, `openFPGALoader` means `openFPGALoader/build/openFPGALoader`.

## Usage

### Wi-Fi (OTA)
By default the ESP32 starts an AP named **`ESP32-XVC`** (password `xvc12345`). The server runs at `192.168.4.1:2542`.
```bash
openFPGALoader -c xvc-client --ip 192.168.4.1 --port 2542 --freq 1M -f FPGA.bit
```
In **STA** mode, use the IP that `wifiinfo:` shows, or resolve the mDNS name:
```bash
avahi-resolve -4 -n esp-1013dw.local
```

### USB
The red wire must be **disconnected**.
```bash
stty -F /dev/ttyACM0 raw -echo -hupcl clocal 2000000
sleep 2   # let the ESP finish booting
while true; do
  timeout 0.3 cat /dev/ttyACM0 > /dev/null
  socat TCP-LISTEN:2542,reuseaddr,nodelay FILE:/dev/ttyACM0,raw,echo=0,hupcl=0,clocal=1
done
```
In another terminal:
```bash
openFPGALoader -c xvc-client --ip 127.0.0.1 --port 2542 --freq 1M -f FPGA.bit
```

Expected output when writing to flash:
```text
detected xvcServer version v1.0 packet size 2048
Jedec ID          : c8
memory type       : 42
memory capacity   : 13
Erasing: [==================================================] 100.00%
Writing: [==================================================] 100.00%
Done
```

## Commands
All commands are sent over the XVC port, in the form `name:` or `name[args]:`.
`HOST` is `192.168.4.1` (AP), the STA IP, `esp-1013dw.local`, or `127.0.0.1` (USB through `socat`).
Text commands answer with `OK` or with `ERR <reason>`. All settings are **saved in flash**.

### I2C commands

| Command | Description |
|---|---|
| `i2cinfo:` | Bus recovery, scan, ACK test, read check |
| `i2cdump:` | Read and verify 32 KiB, print stats |
| `i2cdump[SIZE]:` | Same, with size like `12k`, `1000`, `0x800` (max 32k) |
| `i2cread[SIZE]:` | Raw binary dump to stdout |

```bash
echo -n "i2cinfo:"      | nc HOST 2542 -w 3
echo -n "i2cdump[12k]:" | nc HOST 2542 -w 3
echo -n "i2cread[12k]:" | nc HOST 2542 -w 3 > dump.bin
```

### Wi-Fi commands

| Command | Description | Applies |
|---|---|---|
| `wifiinfo:` | Mode, IP, AP SSID/password, STA SSID/timeout, channel, power, bandwidth, deep sleep, firmware version | — |
| `wifiap[ssid:password]:` | AP SSID and password (empty password = open AP; otherwise 8–63 chars) | reboot |
| `wifista[ssid:password:timeout]:` | Join a network. `timeout` is `0` (= 180 s) or 5–3600 s. See [STA / AP cycle](#sta--ap-cycle) | reboot |
| `wifista[off]:` | Turn STA off (AP only) | reboot |
| `wifichannel[auto\|n]:` | AP channel `1`–`13`, or `auto` (least busy of 1/6/11) | reboot (in AP mode) |
| `wifibandwidth[20\|40]:` | HT20 or HT40 | reboot |
| `wifipower[n]:` | TX power in dBm (2–20), rounded to the nearest level: 2, 5, 7, 8.5, 11, 13, 14, 15, 16.5, 18, 20 | now |
| `wifipower:` | List the supported power levels | — |

Defaults: AP `ESP32-XVC` / `xvc12345`, channel 11, HT40, 2 dBm, STA off, timeout 0 (180 s), deep sleep off.

```bash
echo -n "wifiinfo:"                      | nc HOST 2542 -w 3
echo -n "wifiap[MyScope:secret123]:"     | nc HOST 2542 -w 3
echo -n "wifista[HomeNet:pass1234:0]:"   | nc HOST 2542 -w 3
echo -n "wifista[off]:"                  | nc HOST 2542 -w 3
echo -n "wifichannel[auto]:"             | nc HOST 2542 -w 3
echo -n "wifibandwidth[20]:"             | nc HOST 2542 -w 3
echo -n "wifipower[8.5]:"                | nc HOST 2542 -w 3
echo -n "wifipower:"                     | nc HOST 2542 -w 3
```

Example `wifiinfo:` output:
```text
mode=ap
ip=192.168.4.1
hostname=esp-1013dw.local
ap_ssid=ESP32-XVC
ap_password=xvc12345
sta_ssid=(off)
sta_timeout=0 (180 s)
channel=11 (current 11)
power=2.00 dBm
bandwidth=40 MHz (set 40)
deepsleep=0 s (off)
firmware_version=1.2.0 (Nov 26 2026 00:41:50)
OK
```

> **Rules for arguments:** the SSID can't contain `:`, and the password can't contain `]:`.
> A TX power of 2 dBm is only enough at short range. Increase it if you use STA with a distant router.

### STA / AP cycle
When STA is set, the ESP32 alternates between the two modes. Each phase lasts `sta_timeout` (`0` = 180 s):

```text
        ┌──────────── fails for timeout ────────────┐
        │                                           ▼
 [STA connecting] ──connected──► [STA OK]      [AP, no client]
        ▲                          │ link lost        │
        │                          └──► STA connecting│
        └────────── no client for timeout ────────────┘
```

- **STA connecting:** if it can't connect within `sta_timeout`, it switches to AP.
- **STA OK:** if the link drops, it goes back to *connecting* and the timer restarts.
- **AP:** while a client is connected (a Wi-Fi station or an XVC session), it stays in AP.
  After `sta_timeout` with no client, it tries STA again.
- With STA **off**, the ESP32 stays in AP mode.

### ESP32 firmware update (OTA)
Both methods write to the inactive OTA slot and verify the image. If an update fails, the old firmware stays active.

**1. `wifiupdate[SIZE]:` (Wi-Fi or USB, needs only `nc`)**
The command must be followed by exactly `SIZE` bytes of the firmware. The ESP32 answers `OK rebooting` and restarts.
```bash
pio run -e esp32c3
FW=.pio/build/esp32c3/firmware.bin
{ printf 'wifiupdate[%d]:' "$(stat -c%s "$FW")"; cat "$FW"; } | nc HOST 2542 -w 10
```

**2. ArduinoOTA (Wi-Fi, from PlatformIO)**
`platformio.ini` already has this env:
```ini
[env:esp32c3_ota]
extends = env:esp32c3
upload_protocol = espota
upload_port = esp-1013dw.local       ; or 192.168.4.1 (AP) / the STA IP
upload_flags =
    --auth=xvc54321                  ; = OTA_PASS in main.cpp
    --port=3232
    --host_port=3233                 ; fixed reply port (firewall)
```
Then:
```bash
pio run -e esp32c3_ota -t upload
```
It uses port 3232 on the ESP32 and port 3233 for the reply. Allow TCP 3233 in your firewall.

### Deep sleep

| Command | Description | Applies |
|---|---|---|
| `deepsleeptime[s]:` | Sleep after `s` seconds with no commands or XVC traffic. `0` = off (default). Must be **> 2 × sta_timeout** (default: > 360 s), maximum 604800 | now |

```bash
echo -n "deepsleeptime[600]:" | nc HOST 2542 -w 3
```
The 2× rule makes sure there is a full STA + AP cycle before the ESP32 sleeps. `wifista` also checks this rule
when you change the timeout. Before sleeping, the ESP32 releases the JTAG, I2C and LED pins (high-Z).
Only a **reset or power cycle** wakes it (for example, turning the scope off and on again).

## FPGA test design
`i2c_test/i2c_mem.v` is an I2C slave at **0x42** with a 15-bit auto-increment pointer.
Write 2 bytes to set the pointer, then read sequentially. The data is a fake pattern used to check reads:

```math
x = (a \cdot \mathrm{0x6D2B}) \bmod 2^{16},\quad d = (x \gg 8) \oplus (x \mathbin{\&} \mathrm{0xFF})
```

To rebuild it, open `i2c_test/i2c_test.al` in **Anlogic TD**, apply `i2c_test.adc`, and run Generate Bitstream.
A prebuilt `i2c_test.bit` is included. Load it into **SRAM**; it is lost on power-off, so the stock firmware stays safe:
```bash
openFPGALoader -c xvc-client --ip HOST --port 2542 -m i2c_test/i2c_test.bit
```

## Test results

| Link | 32 KiB dump | Errors |
|---|---|---|
| USB | 836 ms (39.2 kB/s) | 0 |
| Wi-Fi | 848 ms (38.6 kB/s) | 0 |

<details>
<summary><b>USB log</b></summary>

```text
$ echo -n "i2cinfo:" | nc 127.0.0.1 2542 -w 3
recover: SDA=1 SCL=1
SDA=6 SCL=5  idle: SDA=1 SCL=1
  0x42
bb 0x42 normal=1 swapped=0
err=0 n=16: 00 46 8C C6 18 F6 8D D1 31 55 ED 69 1A A4 A2 E0 OK
OK
$ echo -n "i2cdump:" | nc 127.0.0.1 2542 -w 3
32768 B in 836 ms = 39.2 kB/s, sum=003FBE80, errors=0 OK
$ echo -n "i2cdump[12k]:" | nc 127.0.0.1 2542 -w 3
12288 B in 313 ms = 39.2 kB/s, sum=0017E6D0, errors=0 OK
$ echo -n "i2cdump[1000]:" | nc 127.0.0.1 2542 -w 3
1000 B in 25 ms = 39.1 kB/s, sum=0001F030, errors=0 OK
$ echo -n "i2cdump[0x800]:" | nc 127.0.0.1 2542 -w 3
2048 B in 52 ms = 39.2 kB/s, sum=0003FB08, errors=0 OK
$ echo -n "i2cread[12k]:" | nc 127.0.0.1 2542 -w 3 > dump.bin
$ hexdump dump.bin | head -4
0000000 4600 c68c f618 d18d 5531 69ed a41a e0a2
0000010 e462 2bab 73db 13d3 9a34 0a48 8244 0dc1
0000020 99c5 0dc9 f056 2c56 98b6 6fe7 bfa7 ef27
0000030 de68 2e34 7e90 4915 dd89 c105 3c82 481a
```
</details>

<details>
<summary><b>Wi-Fi log</b></summary>

```text
$ echo -n "i2cinfo:" | nc 192.168.4.1 2542 -w 3
recover: SDA=1 SCL=1
SDA=6 SCL=5  idle: SDA=1 SCL=1
  0x42
bb 0x42 normal=1 swapped=0
err=0 n=16: 00 46 8C C6 18 F6 8D D1 31 55 ED 69 1A A4 A2 E0 OK
OK
$ echo -n "i2cdump:" | nc 192.168.4.1 2542 -w 3
32768 B in 848 ms = 38.6 kB/s, sum=003FBE80, errors=0 OK
$ echo -n "i2cdump[12k]:" | nc 192.168.4.1 2542 -w 3
12288 B in 314 ms = 39.0 kB/s, sum=0017E6D0, errors=0 OK
$ echo -n "i2cdump[1000]:" | nc 192.168.4.1 2542 -w 3
1000 B in 25 ms = 39.1 kB/s, sum=0001F030, errors=0 OK
$ echo -n "i2cdump[0x800]:" | nc 192.168.4.1 2542 -w 3
2048 B in 77 ms = 26.3 kB/s, sum=0003FB08, errors=0 OK
$ echo -n "i2cread[12k]:" | nc 192.168.4.1 2542 -w 3 > dump.bin
$ hexdump dump.bin | head -4
0000000 4600 c68c f618 d18d 5531 69ed a41a e0a2
0000010 e462 2bab 73db 13d3 9a34 0a48 8244 0dc1
0000020 99c5 0dc9 f056 2c56 98b6 6fe7 bfa7 ef27
0000030 de68 2e34 7e90 4915 dd89 c105 3c82 481a
```
</details>

## Troubleshooting

| Symptom | Fix |
|---|---|
| `openFPGALoader` hangs over USB | Restart the `socat` loop; it flushes stale bytes on each restart |
| `i2cinfo` shows `none` | Make sure `i2c_test.bit` is loaded into SRAM, and check SDA/SCL (`swapped=1` means they are reversed) |
| `idle: SDA=0` | Bus stuck; `i2cinfo:` runs a 9-clock recovery first |
| ESP32 resets or Wi-Fi drops | Check the 1000 µF + 100 nF caps; keep the TX power low |
| Weird behavior on USB | Unplug the red wire |
| Can't find the ESP after `wifista` | Watch the LED. A fast blink means it's still trying STA; a slow blink means it's in AP mode. Or run `wifiinfo:` over USB |
| Forgot the AP password | Run `wifiinfo:` over USB, or set a new one with `wifiap[...]` |
| STA connects but the link is weak | Raise the power, e.g. `wifipower[11]:` |
| `deepsleeptime` answers `ERR` | The value must be greater than 2 × `sta_timeout` |
| `wifiupdate` answers `ERR` | Check the `SIZE` value and the partition table (it needs two OTA slots) |
| `espota` times out | Check the IP, `--auth`, and the firewall (port 3232 plus TCP 3233) |
| ESP doesn't answer, LED off | It may be in deep sleep: power-cycle the scope, then send `deepsleeptime[0]:` |
| Everything is misconfigured | Erase the flash over USB and flash again (see [Quick start](#quick-start-tested)) |

## Next steps
Integrate I2C into the full FPGA source so it returns **real ADC sample data**:
1. If a capture is in progress, wait for it to finish, then freeze.
2. If no capture is running and fresh data is requested, start a capture, then freeze.
3. If no capture is running and fresh data is not needed, freeze right away.
4. Send the data over I2C.
5. Unlock.

## Credits
- [trabucayre/openFPGALoader](https://github.com/trabucayre/openFPGALoader)
- **Atlan** and the [EEVblog FNIRSI-1013D thread](https://www.eevblog.com/forum/testgear/fnirsi-1013d-100mhz-tablet-oscilloscope/msg6262084/#msg6262084) for ALL18 / FPGA2014
- Previous project: [JuniorPolegato/ESP32_FPGA_Updater](https://github.com/JuniorPolegato/ESP32_FPGA_Updater)

## License
[MIT](LICENSE)
