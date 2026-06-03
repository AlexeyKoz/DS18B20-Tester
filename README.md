# DS18B20 Tester

A simple ESP8266-based test stand for verifying DS18B20 temperature sensors — built to quickly detect counterfeit chips, broken sensors, and wiring issues before they end up in a production batch.

The stand reads the sensor, validates the ROM CRC, decodes the full scratchpad, and shows the result on a 128×64 OLED. The same data is dumped to the serial port in a format suitable for comparing against the known-counterfeit database at [cpetrich/counterfeit_DS18B20](https://github.com/cpetrich/counterfeit_DS18B20).

## Why this exists

DS18B20 sensors are heavily counterfeited. Many clones still implement the 1-Wire protocol and report plausible temperatures at room conditions, but exhibit:

- Large fixed offsets (5–15 °C off)
- Poor linearity outside 20–30 °C
- Missing or zero trim values in the scratchpad reserved bytes
- Non-standard scratchpad behavior (config register, power-on state, etc.)

Visual identification helps (markings like `18B20` without `DS` prefix, or `+` on its own line are red flags), but the only reliable check is to read the chip electrically and compare against expected values.

## Features

- Reads temperature with full 12-bit resolution (0.0625 °C LSB)
- Validates ROM CRC and family code
- Shows live diagnostics on a 128×64 OLED
- Dumps the full 9-byte scratchpad to serial for offline analysis
- **Hot-plug**: connect or disconnect sensors without resetting the board
- Detects "sensor disconnected" via 3 consecutive read failures and returns to the WAITING screen
- Tracks cumulative CRC errors per sensor (a useful signal for bus quality and clone behavior)

## Hardware

| Component | Notes |
|---|---|
| ESP8266 board | Tested on NodeMCU 1.0 (ESP-12E). Wemos D1 Mini works too. |
| SSD1306 OLED | 128×64, I²C, address `0x3C` (some modules use `0x3D`) |
| 4.7 kΩ resistor | 1-Wire pull-up — required, not optional |
| DS18B20 | The device under test |

A ZIF socket or three pogo pins on a 3D-printed jig is recommended for batch testing — alligator clips work for one-off checks.

## Wiring

```
                    +3.3V (from NodeMCU)
                      │
                      ├──────────┐
                      │          │
                      │         ┌┴┐
                      │         │ │  4.7 kΩ
                      │         │ │  pull-up
                      │         └┬┘
                      │          │
   DS18B20 (TO-92)    │          │
   ┌──────────┐       │          │
   │  DALLAS  │       │          │
   │  18B20   │       │          │
   └──┬──┬──┬─┘       │          │
      │  │  │         │          │
     GND DQ VDD       │          │
      │  │  │         │          │
      │  │  └─────────┘          │
      │  └───────────────────────┼──── GPIO4 (D2) on NodeMCU
      │                          │
      └──────── GND ─────────────┴──── GND on NodeMCU
```

**DS18B20 TO-92 pinout** (flat side facing you, leads pointing down):
- Pin 1 (left) — **GND**
- Pin 2 (middle) — **DQ** (data)
- Pin 3 (right) — **VDD**

| Signal | NodeMCU Pin | GPIO |
|---|---|---|
| OLED SDA | D5 | GPIO14 |
| OLED SCL | D6 | GPIO12 |
| 1-Wire DQ | D2 | GPIO4 |
| Sensor VDD | 3V3 | — |
| Sensor GND | GND | — |

**Power note:** Both the OLED and the DS18B20 are powered from 3.3 V. The ESP8266 is not officially 5 V tolerant, and powering the sensor from 3.3 V protects the GPIO in case of an internal short.

**Pull-up note:** Use 4.7 kΩ exactly. 10 kΩ may work for a single short-lead sensor but fails reliably on longer wires or multiple sensors.

## Software setup

### Arduino IDE board configuration

1. Install the ESP8266 board package: `File → Preferences → Additional Board Manager URLs` add:
   ```
   https://arduino.esp8266.com/stable/package_esp8266com_index.json
   ```
2. `Tools → Board → Boards Manager`, search `esp8266`, install (3.1.2 or newer).
3. Select board: **NodeMCU 1.0 (ESP-12E Module)** for NodeMCU, or **LOLIN(WEMOS) D1 R2 & mini** for D1 Mini.
4. CPU Frequency: `80 MHz`. Flash Size: `4MB (FS:2MB OTA:~1019KB)`. Upload Speed: `115200`.

### Required libraries

Install via `Sketch → Include Library → Manage Libraries`:

- **Adafruit GFX Library**
- **Adafruit SSD1306**
- **OneWire** (Paul Stoffregen)
- **DallasTemperature** (Miles Burton)
- **U8g2_for_Adafruit_GFX** (olikraus) — for the splash screen font

### Build and flash

1. Open `ds18b20_tester/ds18b20_tester.ino` in Arduino IDE.
2. Verify the pin defines at the top of the file match your wiring.
3. Compile and upload.
4. Open Serial Monitor at **115200 baud**.

## Usage

### Display

After the splash screen, the OLED shows `WAITING` with animated dots. Connect a sensor — within ~0.5 s the display switches to:

```
DS18B20  #1
─────────────────
 26.37°C
raw:0x01A6  12b
crc err: 0
ROM:28 1A2B3C4D5E6F
```

- **Reading counter** increments on every measurement.
- **Temperature** is shown to 0.01 °C resolution.
- **raw** is the signed 16-bit scratchpad value in hex (divide by 16 to get °C).
- **12b** indicates the configured resolution.
- **crc err** is a cumulative counter; healthy bus = 0.
- **ROM** shows the family byte (`28` for a genuine DS18B20) and the first 6 serial bytes.

Disconnect the sensor and the stand returns to `WAITING` after 3 consecutive read failures (~3 seconds).

### Serial output

Every successful read prints a full scratchpad dump:

```
[42] SP: A6 01 4B 46 7F FF 0C 10 C9  T=26.3750  cfg=0x7F  CRC=OK
```

Byte layout:

| Offset | Meaning |
|---|---|
| 0–1 | Temperature (LSB, MSB), signed 16-bit, 1/16 °C |
| 2 | TH register (alarm high) |
| 3 | TL register (alarm low) |
| 4 | Configuration register (resolution bits 6:5) |
| 5 | Reserved (typically `0xFF` on genuine parts) |
| 6 | Reserved (typically `0x0C` on genuine parts) |
| 7 | Reserved (typically `0x10` on genuine parts) |
| 8 | CRC-8 of bytes 0..7 |

### Counterfeit detection workflow

1. **Family code** must be `0x28`. Anything else (`0x10` DS18S20, `0x22` DS1822, or unknown) tells you the chip is not what was claimed.
2. **Reserved bytes (5, 6, 7)** on genuine Maxim/ADI parts typically read `FF 0C 10`. Clones often have `00 00 00` or other constants — this alone catches most fakes.
3. **Resolution byte** (`cfg`) should be `0x7F` after the firmware sets 12-bit mode. If it reads back different, the chip is ignoring the configuration write.
4. **Ice bath test**: place the sensor in a slurry of crushed ice and water, stir, wait 30 s. A genuine DS18B20 reads `0.0 ± 0.2 °C`. Clones often show fixed offsets of −0.5 to −15 °C.
5. **Boiling water test** (accounting for altitude): genuine ≈ 99.9 °C at sea level. Combine with the ice bath to check linearity.
6. **Cross-reference the ROM** against the known-counterfeit ROM ranges catalogued at [cpetrich/counterfeit_DS18B20](https://github.com/cpetrich/counterfeit_DS18B20).

## Configuration

All tunable values live near the top of the `.ino` file:

```cpp
#define OLED_ADDR       0x3C        // Try 0x3D if 0x3C doesn't work
#define PIN_SDA         14          // D5
#define PIN_SCL         12          // D6
#define PIN_ONEWIRE     4           // D2
#define READ_INTERVAL   1000        // ms between measurements
#define PROBE_INTERVAL  500         // ms between scans when no sensor
#define ENABLE_HEBREW_SPLASH 1      // 1 = show splash, 0 = skip it
```

### About the splash screen

The startup splash displays a personal greeting in Hebrew for the colleague this stand was originally built for. Set `ENABLE_HEBREW_SPLASH` to `0` to skip it, or edit the strings inside `drawHebrewSplash()` to customize.

If you want a different language, the `U8g2_for_Adafruit_GFX` library bundles fonts for many scripts. Replace `u8g2_font_6x13_t_hebrew` with another `_t_` (Unicode-transparent) font from the [u8g2 font catalog](https://github.com/olikraus/u8g2/wiki/fntlistall).

## Troubleshooting

**OLED stays blank.**
Check that you installed `U8g2_for_Adafruit_GFX`. Verify the I²C address — open Serial Monitor and watch for `OLED init failed`. Try `0x3D` if `0x3C` fails. Confirm SDA/SCL aren't swapped.

**`WAITING` never goes away after connecting a sensor.**
Verify the 4.7 kΩ pull-up is between DQ and VDD (not GND). Check VDD is actually 3.3 V at the sensor pin. Make sure DQ is on GPIO4 (D2) and not a nearby pin.

**Temperature reads `+85.0` exactly.**
This is the DS18B20 power-on reset value. The sensor has power but conversion didn't complete in time — usually caused by a weak pull-up, brown-out on a long cable, or pull-up tied to the wrong rail.

**Temperature reads `-127.0`.**
Communication failed (CRC error or timeout). Check wiring continuity, pull-up resistor value, and sensor orientation.

**`crc err` counter keeps climbing.**
Bus noise or wiring problem. Shorten leads, tighten alligator clips, try a fresh 4.7 kΩ resistor. On a clean stand with a good sensor this should stay at 0 for thousands of reads.

## License

MIT — see [LICENSE](LICENSE).

## Credits

- Counterfeit identification methodology and reference data: [Chris Petrich's counterfeit_DS18B20 project](https://github.com/cpetrich/counterfeit_DS18B20)
- 1-Wire library: Paul Stoffregen
- DallasTemperature library: Miles Burton
- OLED libraries: Adafruit
- Hebrew font support: olikraus / u8g2
