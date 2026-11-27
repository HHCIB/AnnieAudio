// ---------------------------------------------------------------------------
// Hardware test
//
// Tests, one at a time, with results printed to the Serial Monitor and shown
// on the LCD:
//   * the four buttons (prints which GPIO went low, so you can confirm the wiring)
//   * the volume pot on J1 (prints its voltage and the volume it sets)
//   * the battery voltage (R1 200k / R2 100k divider on IO2)
//   * the speakers: a sine test tone through the PCM5102 DAC and the LM386
//
// Screen:
//   header   : title + battery voltage (red when low)
//   TONE     : ON / OFF and the current note
//   VOL      : bar + percent of the knob
//   buttons  : PLAY / NEXT / PREV / MENU boxes, lit while held down
//   footer   : the last button pressed
// ---------------------------------------------------------------------------

const float TONE_MAX_VOLUME = 1.00f; // 0..1 of full scale. Raised to full scale for
                                     // circuit testing: with R5 = 470 ohm the LM386
                                     // clips (distorts) above roughly 30 %. Set back
                                     // to 0.30f once the audio path is confirmed.

// Notes for NEXT / PREV: C4 to C6
const float NOTES[] = {261.63f, 293.66f, 329.63f, 349.23f, 392.00f, 440.00f,
                       493.88f, 523.25f, 659.25f, 783.99f, 1046.50f};
const char *NOTE_NAMES[] = {"C4", "D4", "E4", "F4", "G4", "A4",
                            "B4", "C5", "E5", "G5", "C6"};
const int NUM_NOTES = sizeof(NOTES) / sizeof(NOTES[0]);

const int FRAMES_PER_BUFFER = 256;   // about 5.8 ms of audio at 44.1 kHz
int16_t toneBuffer[FRAMES_PER_BUFFER * 2];  // stereo: left, right, left, right ...

bool toneOn = false;
int noteIndex = 5;                   // start on A4 (440 Hz)
float phase = 0.0f;
float toneGain = 0.0f;               // smoothed volume, avoids clicks

// Layout
const int TONE_Y = 32;
const int VOL_Y = 68;
const int BAR_X = 70, BAR_W = 190, BAR_H = 24;
const int BTN_Y = 104, BTN_W = 74, BTN_H = 44, BTN_GAP = 4, BTN_X0 = 6;

// What is currently on the screen, so we only redraw what changed
bool shownToneOn = false;
int shownNote = -1;
int shownVolPercent = -100;
bool shownPressed[NUM_BUTTONS];

// ---------------------------------------------------------------------------
// Audio: sine tone
// ---------------------------------------------------------------------------
void fillAndSendTone(float targetGain) {
  const float twoPi = 2.0f * (float)M_PI;
  const float step = twoPi * NOTES[noteIndex] / SAMPLE_RATE;
  for (int i = 0; i < FRAMES_PER_BUFFER; i++) {
    // glide towards the target volume so changes don't click
    toneGain += (targetGain - toneGain) * 0.002f;
    int16_t s = (int16_t)(sinf(phase) * toneGain * 32767.0f);
    toneBuffer[2 * i] = s;      // left
    toneBuffer[2 * i + 1] = s;  // right (R3/R4 mix both into the mono amplifier)
    phase += step;
    if (phase >= twoPi) phase -= twoPi;
  }
  // write() blocks until the DMA buffer has room, which also paces the loop
  i2s.write((uint8_t *)toneBuffer, sizeof(toneBuffer));
}

// ---------------------------------------------------------------------------
// Display
//
// Only the part of the screen that changed is redrawn, and text is drawn with
// a background colour so nothing has to be cleared first. Each update takes a
// few milliseconds, well inside the I2S DMA buffer, so the tone doesn't stutter.
// ---------------------------------------------------------------------------
void drawTone() {
  tft.setTextSize(3);
  tft.setTextColor(toneOn ? COL_ON : COL_DIM, COL_BG);
  tft.setCursor(70, TONE_Y - 4);
  tft.print(toneOn ? "ON " : "OFF");

  char buf[16];
  snprintf(buf, sizeof(buf), "%s %4.0f Hz", NOTE_NAMES[noteIndex], NOTES[noteIndex]);
  tft.setTextSize(2);
  tft.setTextColor(COL_TEXT, COL_BG);
  tft.setCursor(150, TONE_Y);
  tft.print(buf);

  shownToneOn = toneOn;
  shownNote = noteIndex;
}

void drawTestVolume(int percent) {
  int inner = BAR_W - 4;
  int fill = inner * percent / 100;
  tft.fillRect(BAR_X + 2, VOL_Y + 2, fill, BAR_H - 4, COL_ON);
  tft.fillRect(BAR_X + 2 + fill, VOL_Y + 2, inner - fill, BAR_H - 4, COL_BG);

  char buf[8];
  snprintf(buf, sizeof(buf), "%3d%%", percent);
  tft.setTextSize(2);
  tft.setTextColor(COL_TEXT, COL_BG);
  tft.setCursor(BAR_X + BAR_W + 8, VOL_Y + 4);
  tft.print(buf);

  shownVolPercent = percent;
}

void drawTestButton(int i) {
  bool pressed = (buttons[i].stableState == LOW);
  int x = BTN_X0 + i * (BTN_W + BTN_GAP);
  uint16_t fillCol = pressed ? COL_PRESSED : COL_PANEL;
  uint16_t textCol = pressed ? ST77XX_BLACK : COL_TEXT;

  tft.fillRoundRect(x, BTN_Y, BTN_W, BTN_H, 6, fillCol);
  tft.drawRoundRect(x, BTN_Y, BTN_W, BTN_H, 6, pressed ? COL_PRESSED : COL_DIM);

  tft.setTextColor(textCol);                 // transparent background, box is already filled
  tft.setTextSize(2);
  tft.setCursor(x + (BTN_W - 4 * 12) / 2, BTN_Y + 8);
  tft.print(buttons[i].name);

  char buf[10];
  snprintf(buf, sizeof(buf), "GPIO%d", buttons[i].pin);
  tft.setTextSize(1);
  tft.setCursor(x + (BTN_W - (int)strlen(buf) * 6) / 2, BTN_Y + 30);
  tft.print(buf);

  shownPressed[i] = pressed;
}

// Footer: last button on the left (30 characters), exit hint on the right
void drawLastPressed(const char *text) {
  tft.setTextSize(1);
  tft.setTextColor(COL_DIM, COL_BG);
  tft.setCursor(6, FOOTER_Y);
  printPadded(text, 30);
  tft.setCursor(320 - 6 - 15 * 6, FOOTER_Y);
  tft.print("hold MENU: exit");
}

// Full screen: header, labels, and every live value
void drawTestScreen() {
  tft.fillScreen(COL_BG);
  drawHeader("HARDWARE TEST");

  tft.setTextSize(2);
  tft.setTextColor(COL_DIM, COL_BG);
  tft.setCursor(6, TONE_Y);
  tft.print("TONE");
  tft.setCursor(6, VOL_Y + 4);
  tft.print("VOL");
  tft.drawRect(BAR_X, VOL_Y, BAR_W, BAR_H, COL_DIM);

  drawTone();
  drawTestVolume((int)(volume * 100.0f + 0.5f));
  for (int i = 0; i < NUM_BUTTONS; i++) drawTestButton(i);
  drawLastPressed("Press a button...");
}

// Call every loop: redraws only what changed since the last call
void updateTestScreen() {
  if (toneOn != shownToneOn || noteIndex != shownNote) drawTone();

  int percent = (int)(volume * 100.0f + 0.5f);
  if (abs(percent - shownVolPercent) >= 2 || (percent == 0 && shownVolPercent != 0) ||
      (percent == 100 && shownVolPercent != 100)) {
    drawTestVolume(percent);
  }

  for (int i = 0; i < NUM_BUTTONS; i++) {
    if ((buttons[i].stableState == LOW) != shownPressed[i]) drawTestButton(i);
  }
}

// ---------------------------------------------------------------------------
// Reports
// ---------------------------------------------------------------------------
void printStatus() {
  float vol = readVolume();
  float vbat = readBatteryVolts();
  Serial.println();
  Serial.println("---- Status ----");
  Serial.printf("Tone:     %s, %.0f Hz\n", toneOn ? "ON" : "off", NOTES[noteIndex]);
  Serial.printf("Volume:   pot %4lu mV -> %3.0f %% of knob -> %3.0f %% of full scale\n",
                (unsigned long)readMilliVoltsAvg(PIN_VOL), vol * 100.0f, vol * TONE_MAX_VOLUME * 100.0f);
  Serial.printf("Battery:  %.2f V  (IO2 %lu mV)%s\n", vbat,
                (unsigned long)readMilliVoltsAvg(PIN_VBAT, 32),
                vbat < VBAT_LOW ? "  <-- LOW: replace or recharge the AA cells" : "");
  Serial.print("Buttons:  ");
  for (int i = 0; i < NUM_BUTTONS; i++) {
    Serial.printf("%s(GPIO%d)=%s  ", buttons[i].name, buttons[i].pin,
                  digitalRead(buttons[i].pin) == LOW ? "PRESSED" : "up");
  }
  Serial.println();
  Serial.println("----------------");
}

// ---------------------------------------------------------------------------
// Mode entry and loop
// ---------------------------------------------------------------------------
void enterHardwareTest() {
  mode = MODE_HW_TEST;
  startI2S(SAMPLE_RATE);           // the player may have changed the rate
  toneOn = false;
  toneGain = 0.0f;
  phase = 0.0f;

  Serial.println();
  Serial.println("== Hardware test ==");
  Serial.println("PLAY = tone on/off, NEXT/PREV = change note, MENU = status, knob = volume.");
  Serial.println("Hold MENU to leave the test.");

  drawTestScreen();
  printStatus();
}

void hardwareTestLoop() {
  for (int i = 0; i < NUM_BUTTONS; i++) {
    if (buttons[i].event != EV_PRESS) continue;
    Serial.printf("Button %s pressed (GPIO%d)\n", buttons[i].name, buttons[i].pin);
    if (i == BTN_PLAY) {
      toneOn = !toneOn;
      Serial.printf("  tone %s\n", toneOn ? "ON" : "off");
    } else if (i == BTN_NEXT) {
      noteIndex = (noteIndex + 1) % NUM_NOTES;
      Serial.printf("  note %.0f Hz\n", NOTES[noteIndex]);
    } else if (i == BTN_PREV) {
      noteIndex = (noteIndex + NUM_NOTES - 1) % NUM_NOTES;
      Serial.printf("  note %.0f Hz\n", NOTES[noteIndex]);
    } else if (i == BTN_MENU) {
      printStatus();
      drawTestScreen();               // full redraw, also refreshes the battery
    }
    char buf[40];
    snprintf(buf, sizeof(buf), "Last pressed: %s (GPIO%d)", buttons[i].name, buttons[i].pin);
    drawLastPressed(buf);
  }

  if (gotEvent(BTN_MENU, EV_LONG)) {
    toneOn = false;
    enterBookList();
    return;
  }

  updateTestScreen();

  // Audio: always keep feeding the DAC (silence when the tone is off)
  fillAndSendTone(toneOn ? volume * TONE_MAX_VOLUME : 0.0f);
}
