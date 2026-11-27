// ---------------------------------------------------------------------------
// Wi-Fi transfer: add and delete books from a web page (wifi_page.h)
//
// Opened by holding MENU on the book list. Joins the home network named in
// /wifi.txt on the TF card:
//     line 1: network name
//     line 2: password
// or, without that file, SECRET_HOME_SSID / SECRET_HOME_PASSWORD from
// arduino_secrets.h, and shows http://<SECRET_MDNS_NAME>.local. With neither,
// or if it can't connect, it makes its own network instead (SECRET_AP_SSID /
// SECRET_AP_PASSWORD) at http://192.168.4.1.
// Press MENU to finish; Wi-Fi is switched off again to save power.
// ---------------------------------------------------------------------------

static_assert(sizeof(SECRET_AP_PASSWORD) - 1 >= 8,
              "SECRET_AP_PASSWORD in arduino_secrets.h needs at least 8 characters");

const char *WIFI_FILE = "/wifi.txt";
const char *AP_SSID = SECRET_AP_SSID;
const char *AP_PASSWORD = SECRET_AP_PASSWORD;
const char *MDNS_NAME = SECRET_MDNS_NAME;
const uint32_t WIFI_CONNECT_MS = 15000;

WebServer server(80);
bool serverRoutesAdded = false;
bool wifiStation = false;            // true = on the home network, false = own network
String wifiTriedSsid;                // home network from wifi.txt ("" = none)

// Upload in progress
File uploadFile;
String uploadPath;
String uploadName;
String uploadError;
bool uploadOk = false;
uint32_t uploadBytes = 0;
int filesReceived = 0;
uint8_t uploadBuf[8192];             // gather chunks so the card gets bigger writes
size_t uploadBufLen = 0;

// ---------------------------------------------------------------------------
// Screen
// ---------------------------------------------------------------------------
const int W_STATUS_Y = 118, W_DETAIL_Y = 138;

void drawWifiStatus(const char *big, const char *detail, uint16_t col) {
  tft.setTextSize(2);
  tft.setTextColor(col, COL_BG);
  tft.setCursor(6, W_STATUS_Y);
  printPadded(big, 25);
  tft.setTextSize(1);
  tft.setTextColor(COL_DIM, COL_BG);
  tft.setCursor(6, W_DETAIL_Y);
  printPadded(detail, 51);
}

void drawWifiScreen() {
  tft.fillScreen(COL_BG);
  drawHeader("ADD BOOKS");
  tft.setTextSize(1);
  tft.setTextColor(COL_DIM, COL_BG);
  tft.setCursor(6, 32);

  if (wifiStation) {
    tft.print("On a phone or computer on the same Wi-Fi, open:");
    tft.setTextSize(2);
    tft.setTextColor(COL_SELECT, COL_BG);
    tft.setCursor(6, 46);
    tft.printf("http://%s.local", MDNS_NAME);
    tft.setTextSize(1);
    tft.setTextColor(COL_DIM, COL_BG);
    tft.setCursor(6, 68);
    tft.printf("or http://%s", WiFi.localIP().toString().c_str());
    tft.setCursor(6, 80);
    tft.print("Wi-Fi: ");
    printPadded(wifiTriedSsid.c_str(), 44);
  } else {
    tft.print(wifiTriedSsid.length() ? "Couldn't join home Wi-Fi. Join this one instead:"
                                     : "On a phone or computer, join this Wi-Fi:");
    tft.setTextSize(2);
    tft.setTextColor(COL_TEXT, COL_BG);
    tft.setCursor(6, 44);
    tft.print(AP_SSID);
    tft.setCursor(6, 62);
    tft.printf("password: %s", AP_PASSWORD);
    tft.setTextSize(1);
    tft.setTextColor(COL_DIM, COL_BG);
    tft.setCursor(6, 84);
    tft.print("then open:");
    tft.setTextSize(2);
    tft.setTextColor(COL_SELECT, COL_BG);
    tft.setCursor(6, 96);
    tft.printf("http://%s", WiFi.softAPIP().toString().c_str());
  }

  drawWifiStatus("Ready", "Waiting for files...", COL_ON);
  drawFooter("Press MENU when you're done");
}

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------
// Book and file names: no path characters, not hidden, not too long
bool isSafeName(const String &s) {
  if (s.length() == 0 || s.length() > 100 || s[0] == '.') return false;
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if ((uint8_t)c < 0x20 || strchr("\\/:*?\"<>|", c)) return false;
  }
  return true;
}

String jsonString(const String &s) {
  String out = "\"";
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '"' || c == '\\') {
      out += '\\';
      out += c;
    } else if ((uint8_t)c < 0x20) {
      out += ' ';
    } else {
      out += c;
    }
  }
  return out + "\"";
}

void readWifiFile(String &ssid, String &password) {
  ssid = "";
  password = "";
  File f = SD.open(WIFI_FILE);
  if (!f) return;
  ssid = f.readStringUntil('\n');
  password = f.readStringUntil('\n');
  f.close();
  ssid.trim();
  password.trim();
}

bool flushUpload() {
  if (uploadBufLen == 0) return true;
  bool ok = uploadFile.write(uploadBuf, uploadBufLen) == uploadBufLen;
  uploadBufLen = 0;
  return ok;
}

void abandonUpload(const char *why) {
  if (uploadFile) {
    uploadFile.close();
    SD.remove(uploadPath);           // don't leave half a chapter behind
  }
  uploadBufLen = 0;
  uploadError = why;
  Serial.printf("Upload failed: %s (%s)\n", why, uploadName.c_str());
  drawWifiStatus("Upload failed", why, COL_WARN);
}

// ---------------------------------------------------------------------------
// Web handlers
// ---------------------------------------------------------------------------
void handleRoot() {
  server.send_P(200, "text/html", WIFI_PAGE);
}

// {"free":..,"total":..,"books":[{"name":"..","files":3,"bytes":123}, ...]}
void handleBookList() {
  std::vector<String> names;
  File dir = SD.open(BOOKS_DIR);
  if (dir && dir.isDirectory()) {
    while (true) {
      File f = dir.openNextFile();
      if (!f) break;
      String name = f.name();
      if (f.isDirectory() && name.length() > 0 && name[0] != '.') names.push_back(name);
      f.close();
    }
  }
  if (dir) dir.close();
  std::sort(names.begin(), names.end(), naturalLess);

  char num[96];   // room for two 20-digit numbers plus the JSON around them
  uint64_t total = SD.totalBytes();
  snprintf(num, sizeof(num), "{\"free\":%llu,\"total\":%llu,\"books\":[", total - SD.usedBytes(), total);
  String json = num;
  for (size_t i = 0; i < names.size(); i++) {
    int files = 0;
    uint64_t bytes = 0;
    File book = SD.open(String(BOOKS_DIR) + "/" + names[i]);
    while (book) {
      File f = book.openNextFile();
      if (!f) break;
      if (!f.isDirectory() && isMp3Name(String(f.name()))) {
        files++;
        bytes += f.size();
      }
      f.close();
    }
    if (book) book.close();
    if (i > 0) json += ",";
    json += "{\"name\":" + jsonString(names[i]);
    snprintf(num, sizeof(num), ",\"files\":%d,\"bytes\":%llu}", files, bytes);
    json += num;
  }
  json += "]}";
  server.send(200, "application/json", json);
}

// {"files":[{"name":"..","size":123}, ...]} for one book (empty if it doesn't
// exist yet). The page uses it to skip files that are already on the card.
void handleFileList() {
  String book = server.arg("book");
  if (!isSafeName(book)) {
    server.send(400, "text/plain", "Bad book name");
    return;
  }
  String json = "{\"files\":[";
  bool first = true;
  File dir = SD.open(String(BOOKS_DIR) + "/" + book);
  while (dir && dir.isDirectory()) {
    File f = dir.openNextFile();
    if (!f) break;
    if (!f.isDirectory()) {
      if (!first) json += ",";
      first = false;
      char num[32];
      snprintf(num, sizeof(num), ",\"size\":%lu}", (unsigned long)f.size());
      json += "{\"name\":" + jsonString(String(f.name())) + num;
    }
    f.close();
  }
  if (dir) dir.close();
  json += "]}";
  server.send(200, "application/json", json);
}

// Called repeatedly while a file arrives
void handleUploadChunk() {
  HTTPUpload &up = server.upload();

  if (up.status == UPLOAD_FILE_START) {
    uploadOk = false;
    uploadError = "";
    uploadBytes = 0;
    uploadBufLen = 0;
    uploadName = up.filename;
    int slash = max(uploadName.lastIndexOf('/'), uploadName.lastIndexOf('\\'));
    if (slash >= 0) uploadName = uploadName.substring(slash + 1);

    String book = server.arg("book");
    book.trim();
    if (!isSafeName(book)) return abandonUpload("Bad book name");
    if (!isSafeName(uploadName) || !isMp3Name(uploadName)) return abandonUpload("Only .mp3 files");

    String dir = String(BOOKS_DIR) + "/" + book;
    if (!SD.exists(dir)) SD.mkdir(dir);
    uploadPath = dir + "/" + uploadName;
    uploadFile = SD.open(uploadPath, FILE_WRITE);
    if (!uploadFile) return abandonUpload("Can't create the file");
    Serial.printf("Receiving %s\n", uploadPath.c_str());
    drawWifiStatus("Receiving...", uploadName.c_str(), COL_PRESSED);

  } else if (up.status == UPLOAD_FILE_WRITE) {
    if (!uploadFile) return;
    size_t pos = 0;
    while (pos < up.currentSize) {
      size_t n = min(up.currentSize - pos, sizeof(uploadBuf) - uploadBufLen);
      memcpy(uploadBuf + uploadBufLen, up.buf + pos, n);
      uploadBufLen += n;
      pos += n;
      if (uploadBufLen == sizeof(uploadBuf) && !flushUpload()) {
        char why[48];
        snprintf(why, sizeof(why), "card write error at %.1f MB", uploadBytes / 1048576.0f);
        return abandonUpload(why);
      }
    }
    uploadBytes += up.currentSize;
    static uint32_t lastDrawMs = 0;
    if (millis() - lastDrawMs > 500) {
      lastDrawMs = millis();
      char buf[64];
      snprintf(buf, sizeof(buf), "%.1f MB  %s", uploadBytes / 1048576.0f, uploadName.c_str());
      drawWifiStatus("Receiving...", buf, COL_PRESSED);
    }

  } else if (up.status == UPLOAD_FILE_END) {
    if (!uploadFile) return;
    if (!flushUpload()) return abandonUpload("card write error at the end of the file");
    uploadFile.close();
    uploadOk = true;
    filesReceived++;
    Serial.printf("Saved %s (%lu bytes)\n", uploadPath.c_str(), (unsigned long)uploadBytes);
    char big[32];
    snprintf(big, sizeof(big), "Received %d file%s", filesReceived, filesReceived == 1 ? "" : "s");
    drawWifiStatus(big, uploadName.c_str(), COL_ON);

  } else if (up.status == UPLOAD_FILE_ABORTED) {
    abandonUpload("Upload interrupted");
  }
}

// Called once the whole request has arrived
void handleUploadDone() {
  if (uploadOk) {
    server.send(200, "text/plain", "OK");
  } else {
    server.send(500, "text/plain", uploadError.length() ? uploadError : String("Upload failed"));
  }
}

void handleDelete() {
  String book = server.arg("book");
  if (!isSafeName(book)) {
    server.send(400, "text/plain", "Bad book name");
    return;
  }
  String dirPath = String(BOOKS_DIR) + "/" + book;
  File dir = SD.open(dirPath);
  if (!dir || !dir.isDirectory()) {
    server.send(404, "text/plain", "No such book");
    return;
  }
  std::vector<String> files;
  while (true) {
    File f = dir.openNextFile();
    if (!f) break;
    if (!f.isDirectory()) files.push_back(dirPath + "/" + f.name());
    f.close();
  }
  dir.close();
  for (size_t i = 0; i < files.size(); i++) SD.remove(files[i]);
  if (!SD.rmdir(dirPath)) {
    server.send(500, "text/plain", "Couldn't remove the folder (does it contain sub-folders?)");
    return;
  }
  Serial.printf("Deleted book %s\n", book.c_str());
  drawWifiStatus("Deleted", book.c_str(), COL_PRESSED);
  server.send(200, "text/plain", "OK");
}

void handleNotFound() {
  server.send(404, "text/plain", "Not found");
}

// ---------------------------------------------------------------------------
// Mode entry, loop, exit
// ---------------------------------------------------------------------------
void enterWifiTransfer() {
  if (!startSD()) {
    showMessage("ADD BOOKS", "No TF card found.", "Insert one, try again");
    return;
  }
  if (!SD.exists(BOOKS_DIR)) SD.mkdir(BOOKS_DIR);

  mode = MODE_WIFI;
  filesReceived = 0;
  noteActivity();
  Serial.println();
  Serial.println("== Add books over Wi-Fi ==  MENU = done");

  String password;
  readWifiFile(wifiTriedSsid, password);
  if (wifiTriedSsid.length() == 0) {   // no wifi.txt: fall back to arduino_secrets.h
    wifiTriedSsid = SECRET_HOME_SSID;
    password = SECRET_HOME_PASSWORD;
  }
  wifiStation = false;

  tft.fillScreen(COL_BG);
  drawHeader("ADD BOOKS");
  tft.setTextSize(2);
  tft.setTextColor(COL_TEXT, COL_BG);
  tft.setCursor(6, 56);
  tft.print("Starting Wi-Fi...");

  if (wifiTriedSsid.length()) {
    tft.setTextSize(1);
    tft.setTextColor(COL_DIM, COL_BG);
    tft.setCursor(6, 84);
    tft.print("Joining ");
    printPadded(wifiTriedSsid.c_str(), 43);
    Serial.printf("Joining %s ", wifiTriedSsid.c_str());

    WiFi.mode(WIFI_STA);
    WiFi.setHostname(MDNS_NAME);
    WiFi.begin(wifiTriedSsid.c_str(), password.c_str());
    uint32_t t0 = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - t0 < WIFI_CONNECT_MS) {
      delay(250);
      Serial.print(".");
    }
    Serial.println();
    wifiStation = (WiFi.status() == WL_CONNECTED);
    if (!wifiStation) {
      Serial.println("Couldn't join; making our own network instead");
      WiFi.disconnect(true);
    }
  }

  if (wifiStation) {
    WiFi.setSleep(false);            // faster uploads
    if (MDNS.begin(MDNS_NAME)) MDNS.addService("http", "tcp", 80);
    Serial.printf("Open http://%s.local or http://%s\n", MDNS_NAME, WiFi.localIP().toString().c_str());
  } else {
    WiFi.mode(WIFI_AP);
    WiFi.softAP(AP_SSID, AP_PASSWORD);
    Serial.printf("Join Wi-Fi \"%s\" (password \"%s\"), then open http://%s\n", AP_SSID, AP_PASSWORD,
                  WiFi.softAPIP().toString().c_str());
  }

  if (!serverRoutesAdded) {
    server.on("/", HTTP_GET, handleRoot);
    server.on("/api/books", HTTP_GET, handleBookList);
    server.on("/api/files", HTTP_GET, handleFileList);
    server.on("/api/upload", HTTP_POST, handleUploadDone, handleUploadChunk);
    server.on("/api/delete", HTTP_POST, handleDelete);
    server.onNotFound(handleNotFound);
    serverRoutesAdded = true;
  }
  server.begin();
  drawWifiScreen();
}

void stopWifiTransfer() {
  server.stop();
  if (uploadFile) abandonUpload("Stopped");
  if (wifiStation) MDNS.end();
  WiFi.disconnect(true);
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_OFF);
  Serial.printf("Wi-Fi off. %d file(s) received.\n", filesReceived);
}

void wifiLoop() {
  server.handleClient();
  if (gotEvent(BTN_MENU, EV_PRESS)) {
    stopWifiTransfer();
    enterBookList();
    return;
  }
  delay(2);
}
