// Annie Audio: MP3 audiobook player for the Waveshare ESP32-C6-LCD-1.47.
// Hardware, build settings and operation: see README.md.

#include <ESP_I2S.h>
#include <SPI.h>
#include <SD.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7789.h>
#include <MP3DecoderHelix.h>
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <math.h>
#include <vector>
#include <algorithm>

using namespace libhelix;

#include "wifi_page.h"

// Wi-Fi names and passwords. Copy arduino_secrets.example.h to
// arduino_secrets.h and fill it in; without it the build uses the template.
#if __has_include("arduino_secrets.h")
#include "arduino_secrets.h"
#else
#warning "arduino_secrets.h not found: using arduino_secrets.example.h (default passwords)"
#include "arduino_secrets.example.h"
#endif

#if !ARDUINO_USB_CDC_ON_BOOT
#error "Set Tools > USB CDC On Boot > Enabled. GPIO17 (RXD) is used for a button, so Serial must use USB."
#endif

// ---------------------------------------------------------------------------
// Pin map (from annie-audio-netlist.md). Change here if the wiring changes.
// ---------------------------------------------------------------------------
const int PIN_BTN_PLAY = 17;  // U1-RXD  -> SW2
const int PIN_BTN_NEXT = 3;   // U1-IO3  -> SW3
const int PIN_BTN_PREV = 0;   // U1-IO0  -> SW4
const int PIN_BTN_MENU = 23;  // U1-IO23 -> SW5

const int PIN_VOL = 1;        // U1-IO1: wiper of the volume pot (J1-2)
const int PIN_VBAT = 2;       // U1-IO2: battery divider R1 200k / R2 100k

const int PIN_I2S_BCK = 18;   // U1-IO18 -> U2-BCK
const int PIN_I2S_WS = 19;    // U1-IO19 -> U2-WSEL
const int PIN_I2S_DOUT = 20;  // U1-IO20 -> U2-DIN

// Built-in ST7789 LCD and TF card slot on the Waveshare ESP32-C6-LCD-1.47
// (fixed on the module; the LCD and the card share one SPI bus)
const int PIN_LCD_MOSI = 6;
const int PIN_LCD_SCLK = 7;
const int PIN_LCD_MISO = 5;   // only the TF card uses MISO
const int PIN_LCD_CS = 14;
const int PIN_LCD_DC = 15;
const int PIN_LCD_RST = 21;
const int PIN_LCD_BL = 22;    // backlight, HIGH = on
const int PIN_SD_CS = 4;      // TF card chip select

// ---------------------------------------------------------------------------
// Settings
// ---------------------------------------------------------------------------
const uint32_t SAMPLE_RATE = 44100;  // test tone and menus (audiobooks use the MP3's own rate)
const float DIVIDER_RATIO = 3.0f;    // (200k + 100k) / 100k
const float VBAT_LOW = 4.0f;         // 4 x AA NiMH empty: 1.0 V per cell
const uint32_t DEBOUNCE_MS = 30;
const uint32_t LONG_PRESS_MS = 800;  // hold this long for a "hold" action
const uint32_t SCREEN_SLEEP_MS = 30000;  // backlight off after this long idle (0 = never)
const float VOLUME_WAKE_STEP = 0.04f;    // knob change (0..1) that counts as activity
const int SECRET_PRESSES = 5;            // MENU presses that open the hardware test ...
const uint32_t SECRET_WINDOW_MS = 15000; // ... if made this soon after power-on

// ---------------------------------------------------------------------------
// Types (kept here, before any function, so the Arduino IDE's automatic
// prototypes can see them from every tab)
// ---------------------------------------------------------------------------
enum ButtonId { BTN_PLAY, BTN_NEXT, BTN_PREV, BTN_MENU, NUM_BUTTONS };

// What a button did during this pass of loop()
enum ButtonEvent {
  EV_NONE,
  EV_PRESS,   // just went down
  EV_SHORT,   // released before LONG_PRESS_MS
  EV_LONG     // still held at LONG_PRESS_MS (fires once; no EV_SHORT follows)
};

struct Button {
  const char *name;
  int pin;
  bool stableState;      // true = released (HIGH)
  bool lastReading;
  uint32_t lastChangeMs;
  uint32_t downMs;
  bool longFired;
  ButtonEvent event;
};

enum Mode { MODE_HW_TEST, MODE_BOOK_LIST, MODE_PLAYER, MODE_MESSAGE, MODE_WIFI };

// ---------------------------------------------------------------------------
// Shared state
// ---------------------------------------------------------------------------
Button buttons[NUM_BUTTONS] = {
  {"PLAY", PIN_BTN_PLAY, true, true, 0, 0, false, EV_NONE},
  {"NEXT", PIN_BTN_NEXT, true, true, 0, 0, false, EV_NONE},
  {"PREV", PIN_BTN_PREV, true, true, 0, 0, false, EV_NONE},
  {"MENU", PIN_BTN_MENU, true, true, 0, 0, false, EV_NONE},
};

Mode mode = MODE_BOOK_LIST;
float volume = 0.0f;                 // latest knob reading, 0..1

I2SClass i2s;
uint32_t i2sRate = 0;                // sample rate I2S is running at (0 = stopped)

Adafruit_ST7789 tft(&SPI, PIN_LCD_CS, PIN_LCD_DC, PIN_LCD_RST);

const uint16_t COL_BG = ST77XX_BLACK;
const uint16_t COL_TEXT = ST77XX_WHITE;
const uint16_t COL_DIM = 0x8410;      // mid grey
const uint16_t COL_PANEL = 0x2104;    // dark grey
const uint16_t COL_HEADER = 0x0011;   // dark blue
const uint16_t COL_ON = ST77XX_GREEN;
const uint16_t COL_PRESSED = ST77XX_YELLOW;
const uint16_t COL_SELECT = ST77XX_CYAN;
const uint16_t COL_WARN = ST77XX_RED;

// Layout shared by every screen (landscape: 320 wide, 172 high)
const int HEADER_H = 24;
const int FOOTER_Y = 158;
float shownBattery = -1.0f;

bool screenOn = true;                // backlight on
uint32_t lastActivityMs = 0;         // last button press or knob change

// ---------------------------------------------------------------------------
// Buttons: active LOW with internal pull-ups, simple debounce
// ---------------------------------------------------------------------------
void pollButtons() {
  uint32_t now = millis();
  bool wasAsleep = !screenOn;
  for (int i = 0; i < NUM_BUTTONS; i++) {
    Button &b = buttons[i];
    b.event = EV_NONE;
    bool reading = digitalRead(b.pin);
    if (reading != b.lastReading) {
      b.lastReading = reading;
      b.lastChangeMs = now;
    }
    if ((now - b.lastChangeMs) > DEBOUNCE_MS && reading != b.stableState) {
      b.stableState = reading;
      if (b.stableState == LOW) {
        b.downMs = now;
        b.longFired = false;
        b.event = EV_PRESS;
      } else if (!b.longFired) {
        b.event = EV_SHORT;
      }
    } else if (b.stableState == LOW && !b.longFired && (now - b.downMs) >= LONG_PRESS_MS) {
      b.longFired = true;
      b.event = EV_LONG;
    }

    if (b.event == EV_PRESS && wasAsleep) {
      // This press only wakes the screen: swallow it, and its release / hold too
      b.event = EV_NONE;
      b.longFired = true;
      noteActivity();
    } else if (b.event != EV_NONE) {
      noteActivity();
    }
  }
}

bool gotEvent(int id, ButtonEvent ev) {
  return buttons[id].event == ev;
}

bool anyPressed() {
  for (int i = 0; i < NUM_BUTTONS; i++) {
    if (buttons[i].event == EV_PRESS) return true;
  }
  return false;
}

// ---------------------------------------------------------------------------
// Analog inputs
// ---------------------------------------------------------------------------
// Average several readings: the battery divider is high-impedance and the
// pot wiper can be a little noisy.
uint32_t readMilliVoltsAvg(int pin, int samples = 16) {
  uint32_t sum = 0;
  for (int i = 0; i < samples; i++) {
    sum += analogReadMilliVolts(pin);
  }
  return sum / samples;
}

float readVolume() {           // 0.0 .. 1.0 from the pot (0 .. 3.3 V)
  float v = readMilliVoltsAvg(PIN_VOL) / 3300.0f;
  if (v < 0.02f) v = 0.0f;     // dead zone at the bottom so "off" is really off
  if (v > 1.0f) v = 1.0f;
  return v;
}

float readBatteryVolts() {
  return readMilliVoltsAvg(PIN_VBAT, 32) * DIVIDER_RATIO / 1000.0f;
}

// Read the knob about 20 times a second; report real changes
void serviceVolume() {
  static uint32_t lastMs = 0;
  static int lastReportedPercent = -1;
  if (millis() - lastMs < 50) return;
  lastMs = millis();
  volume = readVolume();
  int percent = (int)(volume * 100.0f + 0.5f);
  if (abs(percent - lastReportedPercent) >= 5) {
    lastReportedPercent = percent;
    Serial.printf("Volume knob %d %%\n", percent);
  }
}

// ---------------------------------------------------------------------------
// Audio output: PCM5102 over I2S
// ---------------------------------------------------------------------------
// (Re)start I2S at a sample rate. Does nothing if it is already running at it.
bool startI2S(uint32_t rate) {
  if (rate == i2sRate) return true;
  if (i2sRate != 0) i2s.end();
  i2s.setPins(PIN_I2S_BCK, PIN_I2S_WS, PIN_I2S_DOUT);
  if (!i2s.begin(I2S_MODE_STD, rate, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO)) {
    Serial.printf("ERROR: I2S failed to start at %lu Hz\n", (unsigned long)rate);
    i2sRate = 0;
    return false;
  }
  i2sRate = rate;
  return true;
}

// Screens with no sound still feed the DAC silence: it keeps the output quiet
// and paces loop() the same way in every mode.
int16_t silenceBuffer[256 * 2];   // stereo, all zero

void sendSilence() {
  if (i2sRate == 0) {
    delay(5);
    return;
  }
  i2s.write((uint8_t *)silenceBuffer, sizeof(silenceBuffer));
}

// ---------------------------------------------------------------------------
// Display helpers: built-in 1.47" ST7789 (172 x 320), used in landscape
// ---------------------------------------------------------------------------
void initDisplay() {
  pinMode(PIN_LCD_BL, OUTPUT);
  digitalWrite(PIN_LCD_BL, LOW);             // keep dark until the panel is ready
  pinMode(PIN_SD_CS, OUTPUT);
  digitalWrite(PIN_SD_CS, HIGH);             // keep the TF card off the shared bus

  SPI.begin(PIN_LCD_SCLK, PIN_LCD_MISO, PIN_LCD_MOSI, PIN_LCD_CS);
  tft.init(172, 320);
  tft.setSPISpeed(40000000);
  tft.setRotation(1);                        // landscape, USB on the right
  tft.fillScreen(COL_BG);

  digitalWrite(PIN_LCD_BL, HIGH);            // backlight on
}

// Print s cut to maxChars, padded with spaces so a shorter text fully covers
// a longer one drawn before it (set the text colour with a background first)
void printPadded(const char *s, int maxChars) {
  int n = 0;
  for (; s[n] && n < maxChars; n++) tft.print(s[n]);
  for (; n < maxChars; n++) tft.print(' ');
}

void drawBattery(float vbat) {
  char buf[12];
  snprintf(buf, sizeof(buf), "%5.2fV", vbat);
  tft.setTextSize(2);
  tft.setTextColor(vbat < VBAT_LOW ? COL_WARN : COL_TEXT, COL_HEADER);
  tft.setCursor(320 - 6 - 6 * 12, 5);
  tft.print(buf);
  shownBattery = vbat;
}

void drawHeader(const char *title) {
  tft.fillRect(0, 0, 320, HEADER_H, COL_HEADER);
  tft.setTextSize(2);
  tft.setTextColor(COL_TEXT, COL_HEADER);
  tft.setCursor(6, 5);
  tft.print(title);
  drawBattery(readBatteryVolts());
}

void drawFooter(const char *text) {
  tft.setTextSize(1);
  tft.setTextColor(COL_DIM, COL_BG);
  tft.setCursor(6, FOOTER_Y);
  printPadded(text, 51);
}

// ---------------------------------------------------------------------------
// Screen sleep: only the backlight is switched off (it uses most of the LCD's
// power). The panel keeps its picture and is still drawn to while dark, so it
// is up to date the moment it wakes.
// ---------------------------------------------------------------------------
void setScreen(bool on) {
  if (on == screenOn) return;
  screenOn = on;
  digitalWrite(PIN_LCD_BL, on ? HIGH : LOW);
  Serial.println(on ? "Screen on" : "Screen asleep");
}

void noteActivity() {
  lastActivityMs = millis();
  setScreen(true);
}

void serviceScreen() {
  static float volumeAtActivity = -1.0f;
  if (fabsf(volume - volumeAtActivity) >= VOLUME_WAKE_STEP) {
    volumeAtActivity = volume;
    noteActivity();
  }
  // Stay awake on the Wi-Fi screen: it shows the address and upload progress
  if (mode == MODE_WIFI) lastActivityMs = millis();
  if (screenOn && SCREEN_SLEEP_MS > 0 && millis() - lastActivityMs > SCREEN_SLEEP_MS) {
    setScreen(false);
  }
}

// Check the battery every 10 s and update the header
void serviceBattery() {
  static uint32_t lastMs = 0;
  if (millis() - lastMs < 10000) return;
  lastMs = millis();
  float vbat = readBatteryVolts();
  if (vbat < VBAT_LOW) {
    Serial.printf("Battery LOW: %.2f V\n", vbat);
  }
  if (fabsf(vbat - shownBattery) >= 0.01f) drawBattery(vbat);
}

void drawSplash(const char *line) {
  tft.fillScreen(COL_BG);
  tft.setTextSize(3);
  tft.setTextColor(COL_TEXT, COL_BG);
  tft.setCursor(61, 60);
  tft.print("ANNIE AUDIO");
  tft.setTextSize(2);
  tft.setTextColor(COL_DIM, COL_BG);
  tft.setCursor(6, 140);
  tft.print(line);
}

// ---------------------------------------------------------------------------
// Message screen: shows a problem (no card, no books ...). Any button goes
// back to the book list, which also retries the card.
// ---------------------------------------------------------------------------
void showMessage(const char *title, const char *line1, const char *line2) {
  mode = MODE_MESSAGE;
  Serial.printf("%s: %s %s\n", title, line1, line2);
  noteActivity();                  // a problem should be seen, even if it happened while dark

  tft.fillScreen(COL_BG);
  drawHeader(title);
  tft.setTextSize(2);
  tft.setTextColor(COL_TEXT, COL_BG);
  tft.setCursor(6, 56);
  printPadded(line1, 25);
  tft.setTextColor(COL_PRESSED, COL_BG);
  tft.setCursor(6, 84);
  printPadded(line2, 25);
  drawFooter("Press any button to go back");
}

void messageLoop() {
  if (anyPressed()) {
    enterBookList();
    return;
  }
  sendSilence();
}

// ---------------------------------------------------------------------------
// Hidden hardware test: MENU pressed SECRET_PRESSES times within
// SECRET_WINDOW_MS of power-on
// ---------------------------------------------------------------------------
void checkSecretEntry() {
  static int presses = 0;
  if (mode == MODE_HW_TEST || millis() > SECRET_WINDOW_MS) return;
  if (!gotEvent(BTN_MENU, EV_PRESS)) return;

  presses++;
  Serial.printf("MENU %d/%d\n", presses, SECRET_PRESSES);
  if (presses < SECRET_PRESSES) return;

  presses = 0;
  if (mode == MODE_PLAYER) leavePlayer();         // save the place in the book
  if (mode == MODE_WIFI) stopWifiTransfer();
  buttons[BTN_MENU].event = EV_NONE;              // this press only opens the test ...
  buttons[BTN_MENU].longFired = true;             // ... and holding it doesn't close it again
  enterHardwareTest();
}

// ---------------------------------------------------------------------------
void setup() {
  Serial.begin(115200);

  // Screen first, so there is something to see straight after power-on
  initDisplay();
  drawSplash("starting...");

  delay(1500);  // give the USB serial port time to appear
  Serial.println();
  Serial.println("Annie Audio");
  Serial.println("Display started (ST7789 172x320).");

  for (int i = 0; i < NUM_BUTTONS; i++) {
    pinMode(buttons[i].pin, INPUT_PULLUP);
  }

  analogReadResolution(12);
  analogSetPinAttenuation(PIN_VOL, ADC_11db);   // full 0 .. ~3.1 V range
  analogSetPinAttenuation(PIN_VBAT, ADC_11db);

  if (!startI2S(SAMPLE_RATE)) {
    drawSplash("ERROR: I2S failed to start");
    while (true) delay(1000);
  }
  Serial.println("I2S started (BCK 18, WS 19, DIN 20).");

  volume = readVolume();
  noteActivity();                  // start the sleep timer
  enterBookList();
}

void loop() {
  pollButtons();
  serviceVolume();
  serviceScreen();
  serviceBattery();
  checkSecretEntry();

  switch (mode) {
    case MODE_HW_TEST:   hardwareTestLoop(); break;
    case MODE_BOOK_LIST: bookListLoop(); break;
    case MODE_PLAYER:    playerLoop(); break;
    case MODE_MESSAGE:   messageLoop(); break;
    case MODE_WIFI:      wifiLoop(); break;
  }
}
