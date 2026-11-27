// ---------------------------------------------------------------------------
// Audiobook player: MP3 files from the TF card, decoded with libhelix
//
// /books/<Book name>/*.mp3   one folder per book, files play in name order
// /books/<Book name>/_resume.txt   chapter file, byte position, bit rate
// /books/_last.txt                 the last book played (selected in the list)
// ---------------------------------------------------------------------------

const char *BOOKS_DIR = "/books";
const char *RESUME_FILE = "_resume.txt";
const char *LAST_BOOK_FILE = "/books/_last.txt";

// Loudness. Speech is played at full level (times BOOK_MAX_GAIN at the top of
// the knob) and a limiter turns down only the loud peaks so the output never
// goes above BOOK_LIMIT, where the LM386 starts to clip (R5 = 470 ohm).
const float BOOK_MAX_GAIN = 2.0f;      // gain at the top of the knob. Higher = louder,
                                       // but more peaks are squashed (sounds "pumpy")
const float BOOK_LIMIT = 0.30f;        // output ceiling, 0..1 of the DAC's full scale.
                                       // Raise only if the amp still sounds clean
const float LIMITER_RELEASE_S = 0.15f; // how fast the limiter lets go after a peak
const int SKIP_SECONDS = 30;           // NEXT / PREV tap
const int RESTART_SECONDS = 10;        // PREV hold: restart the chapter if past this,
                                       // otherwise go to the previous chapter
const int RESUME_REWIND_SECONDS = 3;   // replay a little when a book is reopened
const uint32_t SAVE_EVERY_MS = 60000;  // save the position while playing
const uint32_t SD_SPI_HZ = 20000000;

// ---------------------------------------------------------------------------
// TF card and file lists
// ---------------------------------------------------------------------------
bool sdReady = false;
std::vector<String> bookNames;       // folders in /books, sorted
std::vector<String> chapterFiles;    // .mp3 files in the open book, sorted
int bookIndex = 0;                   // selected / playing book

// Try the card at falling SPI speeds: some cards (often big SDXC ones) won't
// start at full speed in SPI mode
bool startSD() {
  if (sdReady) return true;
  const uint32_t speeds[] = {SD_SPI_HZ, 10000000, 4000000, 1000000};
  for (uint32_t hz : speeds) {
    digitalWrite(PIN_LCD_CS, HIGH);              // LCD off the shared bus
    if (SD.begin(PIN_SD_CS, SPI, hz)) {
      const char *types[] = {"none", "MMC", "SD", "SDHC/SDXC", "unknown"};
      uint8_t t = SD.cardType();
      Serial.printf("TF card: %s, %llu MB, SPI %lu Hz\n", types[t <= 4 ? t : 4],
                    SD.cardSize() / (1024ULL * 1024ULL), (unsigned long)hz);
      sdReady = true;
      return true;
    }
    Serial.printf("TF card: no response at %lu Hz\n", (unsigned long)hz);
    SD.end();
    delay(50);
  }
  Serial.println("TF card: not found. Check it is pushed fully in and FAT32; try another card.");
  return false;
}

void stopSD() {
  SD.end();
  sdReady = false;
}

// Compare names the way people expect: "Chapter 2" before "Chapter 10",
// upper / lower case ignored
int naturalCompare(const char *p, const char *q) {
  while (*p && *q) {
    if (isdigit((unsigned char)*p) && isdigit((unsigned char)*q)) {
      while (*p == '0') p++;
      while (*q == '0') q++;
      const char *ps = p, *qs = q;
      while (isdigit((unsigned char)*p)) p++;
      while (isdigit((unsigned char)*q)) q++;
      int lenP = p - ps, lenQ = q - qs;
      if (lenP != lenQ) return lenP - lenQ;     // more digits = bigger number
      int c = strncmp(ps, qs, lenP);
      if (c != 0) return c;
    } else {
      int c = tolower((unsigned char)*p) - tolower((unsigned char)*q);
      if (c != 0) return c;
      p++;
      q++;
    }
  }
  return (*p != 0) - (*q != 0);
}

bool naturalLess(const String &a, const String &b) {
  return naturalCompare(a.c_str(), b.c_str()) < 0;
}

// ".mp3" files, skipping hidden ones such as the "._name.mp3" files macOS adds
bool isMp3Name(const String &name) {
  return name.length() > 4 && name[0] != '.' &&
         name.substring(name.length() - 4).equalsIgnoreCase(".mp3");
}

String bookPath(int b) {
  return String(BOOKS_DIR) + "/" + bookNames[b];
}

bool loadBookList() {
  bookNames.clear();
  File dir = SD.open(BOOKS_DIR);
  if (!dir || !dir.isDirectory()) return false;
  while (true) {
    File f = dir.openNextFile();
    if (!f) break;
    String name = f.name();
    if (f.isDirectory() && name.length() > 0 && name[0] != '.') bookNames.push_back(name);
    f.close();
  }
  dir.close();
  std::sort(bookNames.begin(), bookNames.end(), naturalLess);
  return true;
}

bool loadChapters(int b) {
  chapterFiles.clear();
  File dir = SD.open(bookPath(b));
  if (!dir || !dir.isDirectory()) return false;
  while (true) {
    File f = dir.openNextFile();
    if (!f) break;
    String name = f.name();
    if (!f.isDirectory() && isMp3Name(name)) chapterFiles.push_back(name);
    f.close();
  }
  dir.close();
  std::sort(chapterFiles.begin(), chapterFiles.end(), naturalLess);
  return !chapterFiles.empty();
}

String readLastBook() {
  File f = SD.open(LAST_BOOK_FILE);
  if (!f) return "";
  String name = f.readStringUntil('\n');
  f.close();
  name.trim();
  return name;
}

void saveLastBook() {
  File f = SD.open(LAST_BOOK_FILE, FILE_WRITE);
  if (!f) return;
  f.println(bookNames[bookIndex]);
  f.close();
}

// ---------------------------------------------------------------------------
// Book list screen
// ---------------------------------------------------------------------------
const int LIST_Y = 30, LIST_ROW_H = 25, LIST_ROWS = 5;
int listTop = 0;                     // first book shown

void drawBookRow(int row) {
  int i = listTop + row;
  int y = LIST_Y + row * LIST_ROW_H;
  if (i >= (int)bookNames.size()) {
    tft.fillRect(0, y, 320, LIST_ROW_H, COL_BG);
    return;
  }
  bool selected = (i == bookIndex);
  uint16_t bg = selected ? COL_SELECT : COL_BG;
  tft.fillRect(0, y, 320, LIST_ROW_H, bg);
  tft.setTextSize(2);
  tft.setTextColor(selected ? ST77XX_BLACK : COL_TEXT, bg);
  tft.setCursor(10, y + 5);
  printPadded(bookNames[i].c_str(), 25);
}

void drawBookListFooter() {
  char buf[60];
  snprintf(buf, sizeof(buf), "NEXT/PREV move  PLAY open  hold MENU: Wi-Fi  %d/%d",
           bookIndex + 1, (int)bookNames.size());
  drawFooter(buf);
}

void drawBookList() {
  tft.fillScreen(COL_BG);
  drawHeader("AUDIOBOOKS");
  if (bookNames.empty()) {
    tft.setTextSize(2);
    tft.setTextColor(COL_TEXT, COL_BG);
    tft.setCursor(6, 50);
    tft.print("No books yet.");
    tft.setTextColor(COL_DIM, COL_BG);
    tft.setCursor(6, 80);
    tft.print("Hold MENU to add books");
    tft.setCursor(6, 100);
    tft.print("over Wi-Fi.");
    drawFooter("hold MENU: add books over Wi-Fi");
    return;
  }
  for (int r = 0; r < LIST_ROWS; r++) drawBookRow(r);
  drawBookListFooter();
}

void enterBookList() {
  // Keep the current book selected; on the first visit, the last one played
  String keep = (bookIndex < (int)bookNames.size()) ? bookNames[bookIndex] : String("");

  if (!startSD()) {
    showMessage("AUDIOBOOKS", "No TF card found.", "Insert one, try again");
    return;
  }
  if (!loadBookList()) {
    // No /books folder yet: make one (an empty list offers Wi-Fi upload)
    if (!SD.mkdir(BOOKS_DIR) || !loadBookList()) {
      stopSD();                      // card may have been swapped: start fresh next time
      showMessage("AUDIOBOOKS", "Can't read the card.", "Is it FAT32?");
      return;
    }
  }

  if (keep.length() == 0) keep = readLastBook();
  bookIndex = 0;
  for (int i = 0; i < (int)bookNames.size(); i++) {
    if (bookNames[i] == keep) bookIndex = i;
  }
  listTop = bookIndex - LIST_ROWS / 2;
  if (listTop > (int)bookNames.size() - LIST_ROWS) listTop = (int)bookNames.size() - LIST_ROWS;
  if (listTop < 0) listTop = 0;

  mode = MODE_BOOK_LIST;
  Serial.println();
  Serial.printf("== Audiobooks (%d) ==  NEXT/PREV = move, PLAY = open, hold MENU = Wi-Fi\n",
                (int)bookNames.size());
  for (int i = 0; i < (int)bookNames.size(); i++) {
    Serial.printf("  %s %s\n", i == bookIndex ? ">" : " ", bookNames[i].c_str());
  }
  drawBookList();
}

void bookListLoop() {
  if (gotEvent(BTN_MENU, EV_LONG)) {
    enterWifiTransfer();
    return;
  }
  int n = (int)bookNames.size();
  if (n == 0) {
    sendSilence();
    return;
  }
  int old = bookIndex;
  if (gotEvent(BTN_NEXT, EV_PRESS)) bookIndex = (bookIndex + 1) % n;
  if (gotEvent(BTN_PREV, EV_PRESS)) bookIndex = (bookIndex + n - 1) % n;

  if (bookIndex != old) {
    int oldTop = listTop;
    if (bookIndex < listTop) listTop = bookIndex;
    if (bookIndex >= listTop + LIST_ROWS) listTop = bookIndex - LIST_ROWS + 1;
    if (listTop != oldTop) {
      for (int r = 0; r < LIST_ROWS; r++) drawBookRow(r);
    } else {
      drawBookRow(old - listTop);
      drawBookRow(bookIndex - listTop);
    }
    drawBookListFooter();
    Serial.printf("> %s\n", bookNames[bookIndex].c_str());
  }

  if (gotEvent(BTN_PLAY, EV_PRESS)) {
    enterPlayer(bookIndex);
    return;
  }
  sendSilence();
}

// ---------------------------------------------------------------------------
// Player: decoding
// ---------------------------------------------------------------------------
void mp3DataCallback(MP3FrameInfo &info, short *pcm, size_t len, void *ref);
MP3DecoderHelix mp3(mp3DataCallback);

File bookFile;
int chapterIndex = 0;
uint32_t dataStart = 0;              // first byte after the ID3 tag
uint32_t bitrate = 0;                // average bit rate of this chapter, bits/s (0 = unknown yet)
bool playing = false;
bool bookFinished = false;
float bookGain = 0.0f;               // smoothed volume, avoids clicks
float limiterGain = 1.0f;            // peak limiter: 1 = not limiting
uint32_t lastSaveMs = 0;

uint8_t mp3In[512];                  // small reads keep the buttons responsive
int16_t pcmOut[1152 * 2];            // one MP3 frame, stereo

// Called by the decoder for every decoded frame: apply the volume and the
// limiter, and send it to the DAC (mono books go to both channels)
void mp3DataCallback(MP3FrameInfo &info, short *pcm, size_t len, void *ref) {
  if (info.samprate > 0 && (uint32_t)info.samprate != i2sRate) {
    Serial.printf("Sample rate %d Hz, %d channel(s)\n", info.samprate, info.nChans);
    startI2S(info.samprate);
  }
  if (info.bitrate > 0) {
    bitrate = (bitrate == 0) ? info.bitrate : (bitrate * 15 + info.bitrate) / 16;
  }

  int channels = info.nChans > 0 ? info.nChans : 1;
  size_t frames = len / channels;
  float target = volume * BOOK_MAX_GAIN;
  const float limit = BOOK_LIMIT * 32767.0f;
  const float release = 1.0f / (LIMITER_RELEASE_S * (float)(i2sRate ? i2sRate : 44100));
  size_t out = 0;
  for (size_t i = 0; i < frames; i++) {
    bookGain += (target - bookGain) * 0.002f;
    float left = pcm[i * channels] * bookGain;
    float right = (channels > 1) ? pcm[i * channels + 1] * bookGain : left;

    // Peak limiter: instant attack, smooth release
    float peak = fabsf(left) > fabsf(right) ? fabsf(left) : fabsf(right);
    limiterGain += (1.0f - limiterGain) * release;
    if (peak * limiterGain > limit) limiterGain = limit / peak;

    pcmOut[out++] = (int16_t)(left * limiterGain);    // never above the limit, so no overflow
    pcmOut[out++] = (int16_t)(right * limiterGain);
    if (out == sizeof(pcmOut) / sizeof(pcmOut[0])) {
      i2s.write((uint8_t *)pcmOut, out * sizeof(int16_t));
      out = 0;
    }
  }
  if (out > 0) i2s.write((uint8_t *)pcmOut, out * sizeof(int16_t));
}

// Size of an ID3v2 tag at the start of the file (cover art can be big), 0 if none
uint32_t id3TagSize(File &f) {
  uint8_t h[10];
  f.seek(0);
  if (f.read(h, 10) != 10) return 0;
  if (h[0] != 'I' || h[1] != 'D' || h[2] != '3') return 0;
  uint32_t size = ((uint32_t)(h[6] & 0x7F) << 21) | ((uint32_t)(h[7] & 0x7F) << 14) |
                  ((uint32_t)(h[8] & 0x7F) << 7) | (uint32_t)(h[9] & 0x7F);
  size += 10;
  if (h[5] & 0x10) size += 10;       // footer present
  return size;
}

// Seconds into the chapter, estimated from the byte position (-1 = unknown)
long chapterElapsed() {
  if (!bookFile || bitrate == 0) return -1;
  uint32_t pos = bookFile.position();
  if (pos < dataStart) return 0;
  return (long)((uint64_t)(pos - dataStart) * 8 / bitrate);
}

long chapterLength() {
  if (!bookFile || bitrate == 0) return -1;
  return (long)((uint64_t)(bookFile.size() - dataStart) * 8 / bitrate);
}

bool openChapter(int idx, uint32_t pos) {
  if (bookFile) bookFile.close();
  chapterIndex = idx;
  String path = bookPath(bookIndex) + "/" + chapterFiles[idx];
  bookFile = SD.open(path);
  if (!bookFile) {
    Serial.printf("ERROR: can't open %s\n", path.c_str());
    playing = false;
    mp3.end();
    stopSD();
    showMessage("PLAYER", "Can't open file:", chapterFiles[idx].c_str());
    return false;
  }
  dataStart = id3TagSize(bookFile);
  if (pos < dataStart || pos >= bookFile.size()) pos = dataStart;
  bookFile.seek(pos);
  mp3.end();
  mp3.begin();
  bitrate = 0;
  Serial.printf("Chapter %d/%d: %s (from byte %lu)\n", idx + 1, (int)chapterFiles.size(),
                chapterFiles[idx].c_str(), (unsigned long)pos);
  return true;
}

void saveResume() {
  if (!bookFile) return;
  File f = SD.open(bookPath(bookIndex) + "/" + RESUME_FILE, FILE_WRITE);
  lastSaveMs = millis();
  if (!f) {
    Serial.println("Could not save the position");
    return;
  }
  f.println(chapterFiles[chapterIndex]);
  f.println((unsigned long)bookFile.position());
  f.println((unsigned long)bitrate);
  f.close();
}

void loadResume(int &chapter, uint32_t &pos) {
  chapter = 0;
  pos = 0;
  File f = SD.open(bookPath(bookIndex) + "/" + RESUME_FILE);
  if (!f) return;
  String name = f.readStringUntil('\n');
  String posText = f.readStringUntil('\n');
  String rateText = f.readStringUntil('\n');
  f.close();
  name.trim();
  uint32_t savedPos = strtoul(posText.c_str(), nullptr, 10);
  uint32_t savedRate = strtoul(rateText.c_str(), nullptr, 10);

  for (int i = 0; i < (int)chapterFiles.size(); i++) {
    if (chapterFiles[i] == name) {
      uint32_t back = (uint32_t)RESUME_REWIND_SECONDS * savedRate / 8;
      chapter = i;
      pos = (savedPos > back) ? savedPos - back : 0;
      return;
    }
  }
}

// ---------------------------------------------------------------------------
// Player: screen
// ---------------------------------------------------------------------------
const int P_TITLE_Y = 32, P_CHAPTER_Y = 54, P_FILE_Y = 78;
const int P_BAR_X = 6, P_BAR_Y = 92, P_BAR_W = 308, P_BAR_H = 14;
const int P_TIME_Y = 114;
const int P_VOL_Y = 139, P_VOL_X = 36, P_VOL_W = 230, P_VOL_H = 10;

long shownSeconds = -2;
long shownLength = -2;
int shownBarFill = -1;
int shownBookVol = -100;

void formatTime(char *buf, size_t n, long s) {
  if (s < 0) {
    snprintf(buf, n, "--:--");
  } else if (s >= 3600) {
    snprintf(buf, n, "%ld:%02ld:%02ld", s / 3600, (s / 60) % 60, s % 60);
  } else {
    snprintf(buf, n, "%ld:%02ld", s / 60, s % 60);
  }
}

void drawPlayerChapter() {
  tft.setTextSize(2);
  tft.setTextColor(COL_TEXT, COL_BG);
  tft.setCursor(6, P_TITLE_Y);
  printPadded(bookNames[bookIndex].c_str(), 25);

  char buf[32];
  snprintf(buf, sizeof(buf), "Chapter %d of %d", chapterIndex + 1, (int)chapterFiles.size());
  tft.setTextColor(COL_DIM, COL_BG);
  tft.setCursor(6, P_CHAPTER_Y);
  printPadded(buf, 25);

  String file = chapterFiles[chapterIndex];
  file = file.substring(0, file.length() - 4);   // drop ".mp3"
  tft.setTextSize(1);
  tft.setCursor(6, P_FILE_Y);
  printPadded(file.c_str(), 51);
}

void drawPlayerProgress(bool force) {
  if (!bookFile) return;
  uint32_t size = bookFile.size();
  uint32_t pos = bookFile.position();
  int inner = P_BAR_W - 4;
  int fill = 0;
  if (size > dataStart && pos > dataStart) {
    fill = (int)((uint64_t)(pos - dataStart) * inner / (size - dataStart));
    if (fill > inner) fill = inner;
  }
  long elapsed = chapterElapsed();
  long length = chapterLength();
  if (!force && fill == shownBarFill && elapsed == shownSeconds && length == shownLength) return;

  tft.fillRect(P_BAR_X + 2, P_BAR_Y + 2, fill, P_BAR_H - 4, COL_ON);
  tft.fillRect(P_BAR_X + 2 + fill, P_BAR_Y + 2, inner - fill, P_BAR_H - 4, COL_BG);

  char a[12], b[12], buf[28];
  formatTime(a, sizeof(a), elapsed);
  formatTime(b, sizeof(b), length);
  snprintf(buf, sizeof(buf), "%s / %s", a, b);
  tft.setTextSize(2);
  tft.setTextColor(COL_TEXT, COL_BG);
  tft.setCursor(6, P_TIME_Y);
  printPadded(buf, 17);

  shownBarFill = fill;
  shownSeconds = elapsed;
  shownLength = length;
}

void drawPlayerState() {
  const char *text;
  uint16_t col;
  if (bookFinished) {
    text = "THE END";
    col = COL_DIM;
  } else if (playing) {
    text = "PLAYING";
    col = COL_ON;
  } else {
    text = "PAUSED ";
    col = COL_PRESSED;
  }
  tft.setTextSize(2);
  tft.setTextColor(col, COL_BG);
  tft.setCursor(320 - 6 - 7 * 12, P_TIME_Y);
  tft.print(text);
}

void drawPlayerVolume(int percent) {
  int inner = P_VOL_W - 2;
  int fill = inner * percent / 100;
  tft.fillRect(P_VOL_X + 1, P_VOL_Y + 1, fill, P_VOL_H - 2, COL_ON);
  tft.fillRect(P_VOL_X + 1 + fill, P_VOL_Y + 1, inner - fill, P_VOL_H - 2, COL_BG);

  char buf[8];
  snprintf(buf, sizeof(buf), "%3d%%", percent);
  tft.setTextSize(1);
  tft.setTextColor(COL_TEXT, COL_BG);
  tft.setCursor(P_VOL_X + P_VOL_W + 8, P_VOL_Y + 1);
  tft.print(buf);
  shownBookVol = percent;
}

void drawPlayerScreen() {
  tft.fillScreen(COL_BG);
  drawHeader("NOW PLAYING");
  tft.drawRect(P_BAR_X, P_BAR_Y, P_BAR_W, P_BAR_H, COL_DIM);
  tft.drawRect(P_VOL_X, P_VOL_Y, P_VOL_W, P_VOL_H, COL_DIM);
  tft.setTextSize(1);
  tft.setTextColor(COL_DIM, COL_BG);
  tft.setCursor(6, P_VOL_Y + 1);
  tft.print("VOL");

  drawPlayerChapter();
  drawPlayerProgress(true);
  drawPlayerState();
  drawPlayerVolume((int)(volume * 100.0f + 0.5f));
  drawFooter("PLAY:pause  NEXT/PREV:30s (hold:chapter)  MENU:back");
}

// ---------------------------------------------------------------------------
// Player: controls
// ---------------------------------------------------------------------------
void changeChapter(int idx) {
  if (!openChapter(idx, 0)) return;
  bookFinished = false;
  saveResume();
  drawPlayerChapter();
  drawPlayerProgress(true);
  drawPlayerState();
}

void seekBy(int seconds) {
  if (!bookFile) return;
  uint32_t rate = bitrate ? bitrate : 64000;     // a guess until the first frame is decoded
  int64_t pos = (int64_t)bookFile.position() + (int64_t)seconds * rate / 8;
  if (pos >= (int64_t)bookFile.size()) {
    if (chapterIndex + 1 < (int)chapterFiles.size()) {
      changeChapter(chapterIndex + 1);
      return;
    }
    pos = bookFile.size();                        // end of the book
  }
  if (pos < (int64_t)dataStart) pos = dataStart;
  bookFile.seek((uint32_t)pos);
  mp3.end();
  mp3.begin();                                    // drop the half-decoded frame
  Serial.printf("Skip %+d s\n", seconds);
  drawPlayerProgress(true);
}

void finishBook() {
  Serial.println("Book finished");
  playing = false;
  if (!openChapter(0, 0)) return;
  bookFinished = true;
  saveResume();                                   // next time starts from the beginning
  drawPlayerChapter();
  drawPlayerProgress(true);
  drawPlayerState();
}

void leavePlayer() {
  saveResume();
  if (bookFile) bookFile.close();
  mp3.end();
  playing = false;
}

void enterPlayer(int b) {
  bookIndex = b;
  Serial.println();
  Serial.printf("== Book: %s ==\n", bookNames[b].c_str());
  if (!loadChapters(b)) {
    showMessage("AUDIOBOOKS", "No MP3 files in:", bookNames[b].c_str());
    return;
  }
  Serial.printf("%d chapter file(s)\n", (int)chapterFiles.size());
  Serial.println("PLAY = pause, NEXT/PREV = 30 s (hold = chapter), MENU = back");

  int chapter;
  uint32_t pos;
  loadResume(chapter, pos);
  saveLastBook();

  mode = MODE_PLAYER;
  playing = true;
  bookFinished = false;
  bookGain = 0.0f;                                // fade in
  if (!openChapter(chapter, pos)) return;
  lastSaveMs = millis();
  drawPlayerScreen();
}

void playerLoop() {
  if (gotEvent(BTN_MENU, EV_PRESS)) {
    leavePlayer();
    enterBookList();
    return;
  }

  if (gotEvent(BTN_PLAY, EV_PRESS)) {
    if (bookFinished) {
      bookFinished = false;
      playing = true;
    } else {
      playing = !playing;
    }
    if (playing) {
      bookGain = 0.0f;                            // fade in, no click
    } else {
      saveResume();
    }
    Serial.println(playing ? "Play" : "Pause");
    drawPlayerState();
  }

  if (gotEvent(BTN_NEXT, EV_SHORT)) seekBy(SKIP_SECONDS);
  if (gotEvent(BTN_PREV, EV_SHORT)) seekBy(-SKIP_SECONDS);
  if (gotEvent(BTN_NEXT, EV_LONG) && chapterIndex + 1 < (int)chapterFiles.size()) {
    changeChapter(chapterIndex + 1);
  }
  if (gotEvent(BTN_PREV, EV_LONG)) {
    if (chapterElapsed() > RESTART_SECONDS || chapterIndex == 0) {
      changeChapter(chapterIndex);                // back to the start of this chapter
    } else {
      changeChapter(chapterIndex - 1);
    }
  }
  if (mode != MODE_PLAYER) return;                // a file failed to open

  if (playing) {
    int n = bookFile.read(mp3In, sizeof(mp3In));
    if (n > 0) {
      mp3.write(mp3In, n);                        // decodes; the callback sends the audio
    } else if (chapterIndex + 1 < (int)chapterFiles.size()) {
      changeChapter(chapterIndex + 1);
    } else {
      finishBook();
    }
    if (mode != MODE_PLAYER) return;
    if (millis() - lastSaveMs > SAVE_EVERY_MS) saveResume();
  } else {
    sendSilence();
  }

  static uint32_t lastDrawMs = 0;
  if (millis() - lastDrawMs > 250) {
    lastDrawMs = millis();
    drawPlayerProgress(false);
    int percent = (int)(volume * 100.0f + 0.5f);
    if (abs(percent - shownBookVol) >= 2 || (percent == 0 && shownBookVol != 0) ||
        (percent == 100 && shownBookVol != 100)) {
      drawPlayerVolume(percent);
    }
  }
}
