/*
 * DS18B20 Tester — Counterfeit Detection & Health Check Stand
 * --------------------------------------------------------------
 * A simple stand for verifying DS18B20 temperature sensors:
 *   - Reads temperature and full scratchpad
 *   - Validates ROM CRC and family code (0x28 = DS18B20)
 *   - Shows full diagnostics on a 128x64 OLED
 *   - Dumps raw scratchpad bytes to Serial for counterfeit analysis
 *   - Supports hot-plug: connect/disconnect sensors without resetting
 *
 * Hardware:
 *   - ESP8266 (NodeMCU / Wemos D1 Mini / generic ESP-12)
 *   - SSD1306 128x64 I2C OLED display
 *   - DS18B20 temperature sensor (the device under test)
 *   - 4.7 kΩ resistor (1-Wire pull-up)
 *
 * Wiring:
 *   I2C OLED:  SDA = GPIO14 (D5),  SCL = GPIO12 (D6)
 *   1-Wire:    DQ  = GPIO4  (D2),  pull-up 4.7 kΩ from DQ to 3.3V
 *
 * Libraries required (install via Arduino Library Manager):
 *   - Adafruit GFX Library
 *   - Adafruit SSD1306
 *   - OneWire           (Paul Stoffregen)
 *   - DallasTemperature (Miles Burton)
 *   - U8g2_for_Adafruit_GFX (olikraus) — provides Hebrew font for splash
 *
 * License: MIT — see LICENSE file in the repository root.
 */

#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <U8g2_for_Adafruit_GFX.h>
#include <OneWire.h>
#include <DallasTemperature.h>

// ====== CONFIG ======
#define SCREEN_WIDTH    128
#define SCREEN_HEIGHT   64
#define OLED_RESET      -1          // No reset pin used
#define OLED_ADDR       0x3C        // Try 0x3D if 0x3C fails (some modules use it)
#define PIN_SDA         14          // D5 on NodeMCU
#define PIN_SCL         12          // D6 on NodeMCU
#define PIN_ONEWIRE     4           // D2 on NodeMCU

#define READ_INTERVAL   1000        // ms between measurements when sensor is connected
#define PROBE_INTERVAL  500         // ms between bus scans when waiting for a sensor
#define SPLASH_MS       3000        // Splash screen duration

// Set to 0 to disable the Hebrew splash screen and skip the U8g2 dependency on it.
// (Library include is still required, but no Hebrew text will be rendered.)
#define ENABLE_HEBREW_SPLASH 1

Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, OLED_RESET);
U8G2_FOR_ADAFRUIT_GFX u8g2_hebrew;
OneWire oneWire(PIN_ONEWIRE);
DallasTemperature sensors(&oneWire);

// ====== STATE MACHINE ======
// STATE_WAITING — no sensor on bus; probe periodically.
// STATE_READING — sensor present; read at READ_INTERVAL and watch for disconnect.
enum State { STATE_WAITING, STATE_READING };
State state = STATE_WAITING;

DeviceAddress sensorAddr;
uint32_t readCount = 0;
uint32_t crcErrors = 0;
uint32_t consecutiveFails = 0;      // Used to detect sensor disconnect

// ============================================================
// UTILITIES
// ============================================================

// Print 8-byte ROM address as 16 hex chars to a stream
void printAddr(const DeviceAddress a, Stream &s) {
    for (uint8_t i = 0; i < 8; i++) {
        if (a[i] < 16) s.print('0');
        s.print(a[i], HEX);
    }
}

// Convert ROM address to uppercase hex string
String addrToString(const DeviceAddress a) {
    String out = "";
    for (uint8_t i = 0; i < 8; i++) {
        if (a[i] < 16) out += '0';
        out += String(a[i], HEX);
    }
    out.toUpperCase();
    return out;
}

// Decode resolution from scratchpad config byte (byte 4)
// Bits 6:5 → 00=9bit, 01=10bit, 10=11bit, 11=12bit
const char* resolutionText(uint8_t cfgByte) {
    switch ((cfgByte >> 5) & 0x03) {
        case 0: return "9b";
        case 1: return "10b";
        case 2: return "11b";
        case 3: return "12b";
    }
    return "?";
}

// Reverse a UTF-8 string by code points.
// Needed because u8g2 renders strings left-to-right and has no BiDi support.
// For Hebrew (RTL) we manually reverse the codepoint order so the LTR engine
// produces visually correct output.
String reverseUTF8(const char *s) {
    String chars[32];
    int n = 0;
    size_t i = 0, len = strlen(s);
    while (i < len && n < 32) {
        uint8_t b = (uint8_t)s[i];
        int cl = 1;
        if ((b & 0xE0) == 0xC0) cl = 2;          // 2-byte sequence
        else if ((b & 0xF0) == 0xE0) cl = 3;     // 3-byte sequence
        else if ((b & 0xF8) == 0xF0) cl = 4;     // 4-byte sequence
        chars[n++] = String(s).substring(i, i + cl);
        i += cl;
    }
    String out = "";
    for (int k = n - 1; k >= 0; k--) out += chars[k];
    return out;
}

// ============================================================
// SPLASH SCREEN (personalization — see README)
// ============================================================

#if ENABLE_HEBREW_SPLASH
void drawHebrewSplash() {
    display.clearDisplay();
    u8g2_hebrew.setFont(u8g2_font_6x13_t_hebrew);
    u8g2_hebrew.setForegroundColor(SSD1306_WHITE);
    u8g2_hebrew.setFontMode(1);

    // "Lior ata ben adam tov" — a greeting for the friend this stand was built for.
    // Strings are reversed because u8g2 renders LTR but Hebrew reads RTL.
    String line1 = reverseUTF8("ליאור אתה");
    String line2 = reverseUTF8("בן אדם טוב");

    int w1 = u8g2_hebrew.getUTF8Width(line1.c_str());
    int w2 = u8g2_hebrew.getUTF8Width(line2.c_str());

    u8g2_hebrew.setCursor((SCREEN_WIDTH - w1) / 2, 28);
    u8g2_hebrew.print(line1);

    u8g2_hebrew.setCursor((SCREEN_WIDTH - w2) / 2, 48);
    u8g2_hebrew.print(line2);

    display.display();
    delay(SPLASH_MS);
}
#endif

// ============================================================
// OLED SCREENS
// ============================================================

// "Waiting for sensor" screen with animated dots so the user
// can tell the MCU is alive while no sensor is attached.
void drawWaiting() {
    display.clearDisplay();
    display.setTextColor(SSD1306_WHITE);

    display.setTextSize(1);
    display.setCursor(0, 0);
    display.println(F("DS18B20 TESTER"));
    display.drawLine(0, 10, SCREEN_WIDTH - 1, 10, SSD1306_WHITE);

    display.setTextSize(2);
    display.setCursor(10, 20);
    display.println(F("WAITING"));

    display.setTextSize(1);
    display.setCursor(0, 44);
    display.println(F("Connect sensor:"));
    display.setCursor(0, 54);
    display.println(F("VDD GND D2+4k7"));

    // Animated dots in top-right of the "WAITING" line
    static uint8_t dots = 0;
    dots = (dots + 1) % 4;
    display.setCursor(92, 20);
    display.setTextSize(2);
    for (uint8_t i = 0; i < dots; i++) display.print('.');

    display.display();
}

// Main reading screen — shows temperature, raw value, resolution,
// CRC error counter, and ROM address (truncated to fit).
void drawReading(float tempC, int16_t raw, uint8_t cfg,
                 bool crcOk, const DeviceAddress a) {
    display.clearDisplay();
    display.setTextColor(SSD1306_WHITE);

    // Header with reading counter
    display.setTextSize(1);
    display.setCursor(0, 0);
    display.print(F("DS18B20  #"));
    display.println(readCount);
    display.drawLine(0, 10, SCREEN_WIDTH - 1, 10, SSD1306_WHITE);

    // Large temperature value (or CRC error indicator)
    display.setTextSize(2);
    display.setCursor(0, 16);
    if (crcOk) {
        display.print(tempC, 2);
        display.print((char)247);        // Degree symbol in built-in Adafruit font
        display.print('C');
    } else {
        display.print(F("CRC ERR"));
    }

    // Raw 16-bit value + current resolution
    display.setTextSize(1);
    display.setCursor(0, 36);
    display.print(F("raw:0x"));
    if ((uint16_t)raw < 0x1000) display.print('0');
    if ((uint16_t)raw < 0x0100) display.print('0');
    if ((uint16_t)raw < 0x0010) display.print('0');
    display.print((uint16_t)raw, HEX);
    display.print(F("  "));
    display.print(resolutionText(cfg));

    // Cumulative CRC error counter — useful for detecting flaky wiring
    display.setCursor(0, 46);
    display.print(F("crc err: "));
    display.print(crcErrors);

    // ROM address: family byte + first 6 bytes of the serial
    display.setCursor(0, 56);
    display.print(F("ROM:"));
    String rom = addrToString(a);
    display.print(rom.substring(0, 2));
    display.print(' ');
    display.print(rom.substring(2, 14));

    display.display();
}

// Brief "sensor detected" screen shown once when a sensor first appears
void drawSensorFound() {
    display.clearDisplay();
    display.setTextSize(1);
    display.setTextColor(SSD1306_WHITE);
    display.setCursor(0, 0);
    display.println(F("SENSOR FOUND"));
    display.drawLine(0, 10, SCREEN_WIDTH - 1, 10, SSD1306_WHITE);
    display.setCursor(0, 16);
    display.print(F("Family: 0x"));
    display.println(sensorAddr[0], HEX);
    display.setCursor(0, 32);
    display.println(F("ROM:"));
    display.setCursor(0, 44);
    display.println(addrToString(sensorAddr).substring(0, 8));
    display.setCursor(0, 54);
    display.println(addrToString(sensorAddr).substring(8));
    display.display();
    delay(1500);
}

// ============================================================
// SENSOR PROBE (non-blocking, called periodically while WAITING)
// ============================================================

bool probeSensor() {
    // sensors.begin() must be called every probe because DallasTemperature
    // caches the device count internally. Without re-scanning, a sensor
    // connected after startup would never be detected.
    sensors.begin();
    uint8_t count = sensors.getDeviceCount();
    if (count == 0) return false;

    if (!sensors.getAddress(sensorAddr, 0)) return false;

    // Validate ROM CRC: byte 7 is CRC-8 of bytes 0..6.
    // A garbage address from a noisy bus would fail this check.
    if (OneWire::crc8(sensorAddr, 7) != sensorAddr[7]) {
        Serial.println(F("ROM CRC bad, ignoring"));
        return false;
    }

    Serial.print(F("Sensor attached. ROM: "));
    printAddr(sensorAddr, Serial);
    Serial.printf("  Family: 0x%02X", sensorAddr[0]);

    // Identify chip family from the first ROM byte
    switch (sensorAddr[0]) {
        case 0x28: Serial.println(F(" (DS18B20)")); break;
        case 0x10: Serial.println(F(" (DS18S20 — older variant, different format!)")); break;
        case 0x22: Serial.println(F(" (DS1822)")); break;
        default:   Serial.println(F(" (UNKNOWN family — likely counterfeit)")); break;
    }

    // Force 12-bit resolution for best accuracy (0.0625 °C LSB)
    sensors.setResolution(sensorAddr, 12);
    return true;
}

// ============================================================
// READ ATTEMPT (called periodically while READING)
// ============================================================
// Returns true if communication succeeded (data may still be flagged as CRC-fail).
// Returns false on transport-level failure → triggers disconnect detection.
bool tryRead() {
    sensors.requestTemperatures();

    uint8_t sp[9];
    if (!sensors.readScratchPad(sensorAddr, sp)) return false;

    // Classic "sensor unplugged" signature — bus pulled high by pull-up,
    // every byte reads as 0xFF.
    bool allOnes = true;
    for (uint8_t i = 0; i < 9; i++) {
        if (sp[i] != 0xFF) { allOnes = false; break; }
    }
    if (allOnes) return false;

    // Verify scratchpad CRC (byte 8 is CRC-8 of bytes 0..7)
    uint8_t crcCalc = OneWire::crc8(sp, 8);
    bool crcOk = (crcCalc == sp[8]);

    // Temperature: signed 16-bit, 1/16 °C per LSB
    int16_t raw = ((int16_t)sp[1] << 8) | sp[0];
    if (raw == (int16_t)0xFFFF) return false;

    if (!crcOk) {
        crcErrors++;
        Serial.printf("[%lu] CRC FAIL  SP:", readCount);
        for (uint8_t i = 0; i < 9; i++) Serial.printf(" %02X", sp[i]);
        Serial.println();
        drawReading(NAN, raw, sp[4], false, sensorAddr);
        readCount++;
        // CRC error is a data problem, not a transport problem.
        // Return true so we don't trip the disconnect detector.
        return true;
    }

    float tempC = (float)raw / 16.0f;

    // Full scratchpad dump — handy for counterfeit analysis.
    // Bytes 0..1: temperature  2..3: TH/TL  4: config  5..7: reserved  8: CRC
    Serial.printf("[%lu] SP:", readCount);
    for (uint8_t i = 0; i < 9; i++) Serial.printf(" %02X", sp[i]);
    Serial.printf("  T=%.4f  cfg=0x%02X  CRC=OK\n", tempC, sp[4]);

    drawReading(tempC, raw, sp[4], true, sensorAddr);
    readCount++;
    return true;
}

// ============================================================
// SETUP / LOOP
// ============================================================

void setup() {
    Serial.begin(115200);
    delay(100);
    Serial.println(F("\n=== DS18B20 Tester ==="));

    // Initialize I2C on the chosen pins (mandatory on ESP8266 —
    // default Wire pins differ between boards).
    Wire.begin(PIN_SDA, PIN_SCL);
    Wire.setClock(400000);              // 400 kHz Fast Mode

    if (!display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR)) {
        Serial.println(F("OLED init failed — halting"));
        while (true) delay(1000);
    }

    // Attach the u8g2 wrapper to the Adafruit display.
    // After this, both rendering engines can draw on the same buffer.
    u8g2_hebrew.begin(display);

#if ENABLE_HEBREW_SPLASH
    drawHebrewSplash();
#endif

    Serial.printf("1-Wire on GPIO%d — waiting for sensor...\n", PIN_ONEWIRE);
    drawWaiting();
}

void loop() {
    static uint32_t lastAction = 0;
    uint32_t now = millis();

    if (state == STATE_WAITING) {
        if (now - lastAction >= PROBE_INTERVAL) {
            lastAction = now;
            if (probeSensor()) {
                // Transition: WAITING → READING
                state = STATE_READING;
                consecutiveFails = 0;
                readCount = 0;
                crcErrors = 0;
                drawSensorFound();
            } else {
                drawWaiting();          // Keep animation going
            }
        }
        return;
    }

    // STATE_READING
    if (now - lastAction >= READ_INTERVAL) {
        lastAction = now;
        if (tryRead()) {
            consecutiveFails = 0;
        } else {
            consecutiveFails++;
            Serial.printf("Read failed (%lu consecutive)\n", consecutiveFails);
            // Three consecutive transport failures → assume disconnect.
            // Avoids flapping on a single noise-induced glitch.
            if (consecutiveFails >= 3) {
                Serial.println(F("Sensor disconnected — returning to WAITING"));
                state = STATE_WAITING;
                drawWaiting();
            }
        }
    }
}
