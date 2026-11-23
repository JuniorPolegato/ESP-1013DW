# ESP-1013DW

Wireless (Wi-Fi) and USB **JTAG + I2C bridge** for the **FNIRSI-1013D** oscilloscope,
built on an **ESP32-C3 SuperMini** soldered inside the scope. It programs the Anlogic
**EF2L45LG144B** FPGA **over the air** with
[openFPGALoader](https://github.com/trabucayre/openFPGALoader) using the
**Xilinx Virtual Cable (XVC)** protocol, and it reads FPGA memory over **I2C**.

![ESP32-C3 SuperMini on the FNIRSI-1013D board](assets/ESP32-C3_on_board.jpg)

This project grew out of my earlier [ESP32_FPGA_Updater](https://github.com/JuniorPolegato/ESP32_FPGA_Updater),
which used an **ESP32-S3** as a USB-to-JTAG bridge. ESP-1013DW adds **OTA FPGA updates over Wi-Fi**
and an **I2C link** for reading sample data and more.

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
- [Repository layout](#repository-layout)
- [Build & flash](#build--flash-platformio)
- [openFPGALoader (patched)](#openfpgaloader-patched)
- [Usage](#usage)
- [I2C commands](#i2c-commands)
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
- Wi-Fi AP mode, HT40, low TX power (2 dBm) for bench use
- XVC and I2C commands share one port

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

## Repository layout
```text
ESP-1013DW/
├── platformio.ini
├── src/
│   └── main.cpp                         # XVC server + I2C tools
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
```bash
pio run -e esp32c3 -t upload --port=/dev/ttyACM0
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
In the examples below, `openFPGALoader` means `openFPGALoader/build/openFPGALoader`.

## Usage

### Wi-Fi (OTA)
Connect to the AP **`ESP32-XVC`** (password `xvc12345`). The server runs at `192.168.4.1:2542`.
```bash
openFPGALoader -c xvc-client --ip 192.168.4.1 --port 2542 --freq 1M -f FPGA.bit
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

## I2C commands
These are sent over the same port as XVC (`HOST` = `192.168.4.1` for Wi-Fi or `127.0.0.1` for USB).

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

## FPGA test design
`i2c_test/i2c_mem.v` is an I2C slave at **0x42** with a 15-bit auto-increment pointer.
Write 2 bytes to set the pointer, then read sequentially. The data is a fake pattern used to check reads:

```math
x = (a \cdot \mathrm{0x6D2B}) \bmod 2^{16},\quad d = (x \gg 8) \oplus (x \mathbin{\&} \mathrm{0xFF})
```

To rebuild it, open `i2c_test/i2c_test.al` in **Anlogic TD**, apply `i2c_test.adc`, and run Generate Bitstream.
A prebuilt `i2c_test.bit` is included. Load it into **SRAM**; it is lost on power-off, so the stock firmware stays safe:
```bash
# connected to the ESP AP (or on the same WLAN, using its IP)
openFPGALoader -c xvc-client --ip 192.168.4.1 --port 2542 -m i2c_test/i2c_test.bit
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
