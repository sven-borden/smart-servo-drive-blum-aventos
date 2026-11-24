/*
 * Bluetooth LE check for the Blum SERVO-DRIVE switch and drive.
 *
 * Question it answers: does the switch (Nordic nRF52805) or the drive send
 * any Bluetooth LE advertisement? The scan is passive: the board only listens
 * and transmits nothing.
 *
 * It runs without a computer. Powered from a charger or power bank it starts
 * scanning and records what it finds to its own flash; the recordings are
 * read back later with the "d" command. The LED and the BOOT button stand in
 * for the screen and the keyboard. Holding BOOT for two seconds switches on a
 * Wi-Fi network with a web page for a phone: live events, marks, downloads.
 *
 * Board:   any ESP32-C6 board.
 * Core:    esp32 Arduino core 3.3.x (compiled with 3.3.13; not for 4.x).
 * Monitor: 115200 baud, line ending "Newline".
 *
 * Output lines after the baseline:
 *   NEW    a device that was not there during the baseline
 *   AGAIN  a NEW device that transmits again after a silence that its own
 *          advertising interval and usual pace do not explain
 *   NEAR   any device, baseline or not, received very strongly
 *   MARK   a BOOT button press or a note you typed
 *
 * Commands: l = list devices, b = redo the baseline, r = recording on/off,
 * d = dump the recordings, erase = delete them, w = Wi-Fi page on/off,
 * h = help, other text = MARK.
 * Procedure and interpretation: README.md.
 */

#include <Arduino.h>

#if !defined(ESP_ARDUINO_VERSION_MAJOR) || ESP_ARDUINO_VERSION_MAJOR != 3
#error "ble_scan needs the esp32 Arduino core 3.3.x. Core 4.x replaced the BLE API: install 3.3.13 in the Boards Manager."
#elif ESP_ARDUINO_VERSION < ESP_ARDUINO_VERSION_VAL(3, 3, 0)
#error "ble_scan needs the esp32 Arduino core 3.3.0 or newer (3.3.13 recommended)."
#endif

#include <BLEDevice.h>
#include <BLEScan.h>
#include <BLEAdvertisedDevice.h>
#include <LittleFS.h>
#include <WiFi.h>
#include <WebServer.h>

// ---------------------------------------------------------------- settings

static const uint32_t BASELINE_MS = 30000;  // time spent learning the devices already around
static const int PRINT_RSSI = -70;          // dBm; weaker devices are tabulated but not printed
static const int NEAR_RSSI = -45;           // dBm; "within a hand's width of the board"
static const uint32_t QUIET_MS = 3000;      // silence after which the next advert counts as a new burst
static const uint32_t MAX_PERIODS = 5;      // a silence of up to this many of a beacon's own intervals is normal
static const uint32_t PERIOD_TOLERANCE_MS = 60;  // allowed timing error per interval
static const uint32_t CHATTER_FACTOR = 10;  // a silence must be this many times a device's usual gap to count
static const uint32_t SCAN_CHUNK_S = 30;    // the scan restarts this often so the library frees its results
static const uint32_t STATUS_MS = 30000;    // interval of the "still listening" line
static const uint32_t SNAPSHOT_MS = 60000;  // interval of the recorded device table
static const size_t MAX_DEVICES = 256;
static const size_t MAX_ADV_LEN = 62;       // legacy advert (31 bytes) plus scan response (31 bytes)
static const size_t QUEUE_LEN = 256;

static const size_t LOG_MAX_BYTES = 256 * 1024;   // one recording stops growing at this size
static const size_t MIN_FREE_BYTES = 400 * 1024;  // a new recording needs this much free flash
static const size_t MAX_SESSIONS = 200;

// Wi-Fi page for a phone. Off until BOOT is held or "w" is typed: the board has
// one radio, so while Wi-Fi is on it listens for Bluetooth only half the time.
static const uint32_t LONG_PRESS_MS = 1500;
static const char *const WIFI_SSID = "blum-scan";
static const char *const WIFI_PASSWORD = "blumscan";  // 8 characters or more; change it if you like
static const int WIFI_CHANNEL = 11;                   // clear of the three Bluetooth advertising channels
static const uint16_t WIFI_SCAN_WINDOW_MS = 50;       // of every 100 ms while Wi-Fi is on

// ------------------------------------------------------------------- types

// One received advertisement, copied out of the Bluetooth task.
struct AdvReport {
  uint32_t ms;
  char addr[18];  // "aa:bb:cc:dd:ee:ff"
  uint8_t addrType;
  uint8_t advType;
  int8_t rssi;
  uint8_t len;
  uint8_t data[MAX_ADV_LEN];
};

// Everything known about one address.
struct Device {
  char addr[18];
  uint8_t addrType;
  uint8_t advType;
  int8_t lastRssi;
  int8_t maxRssi;
  uint32_t count;
  uint32_t firstMs;
  uint32_t lastMs;
  uint32_t minGapMs;  // shortest time between two adverts: the device's advertising interval
  uint32_t usualGapMs;  // running average of the gaps that were not long silences
  bool baseline;      // first seen during the baseline
  bool shown;     // a NEW line was printed for it
  bool isNear;    // currently above NEAR_RSSI
  bool hasCompany;
  uint16_t company;
  char name[32];
  uint8_t len;
  uint8_t data[MAX_ADV_LEN];
};

// ------------------------------------------------------------------- state

static QueueHandle_t advQueue = nullptr;
static volatile uint32_t droppedReports = 0;

static Device devices[MAX_DEVICES];
static size_t deviceCount = 0;
static uint32_t totalReports = 0;

static bool baselineDone = false;
static uint32_t baselineStartMs = 0;
static uint32_t lastStatusMs = 0;

static BLEScan *scan = nullptr;

static char lineBuf[80];
static size_t lineLen = 0;
static uint32_t lastCharMs = 0;
static bool lastWasCR = false;

// Recording to flash. One session = one power-up (or one "r" command).
static bool storageOk = false;  // the file system is mounted
static bool hostAtBoot = false; // a computer or phone was on the USB port at power-up
static bool recording = false;
static bool logFull = false;
static bool storageLow = false; // recording refused: not enough free flash
static unsigned sessionNo = 0;
static File logFile;
static size_t logBytes = 0;
static uint32_t lastSnapshotMs = 0;
static uint32_t markCount = 0;

static uint32_t eventFlashUntil = 0;
static uint32_t markFlashUntil = 0;
static uint32_t wifiFlashUntil = 0;

static WebServer server(80);
static bool wifiOn = false;
static bool clockLogged = false;  // the phone's clock was noted in this recording

// The most recent event lines, for the web page. Always NUL-terminated.
static char recent[8193];
static size_t recentLen = 0;

// ---------------------------------------------------------- BLE task side

// Runs in the Bluetooth task: copy the report into the queue and return.
class ReportCollector : public BLEAdvertisedDeviceCallbacks {
  void onResult(BLEAdvertisedDevice dev) override {
    AdvReport r;
    r.ms = millis();
    strlcpy(r.addr, dev.getAddress().toString().c_str(), sizeof(r.addr));
    r.addrType = dev.getAddressType();
    r.advType = dev.getAdvType();

    int rssi = dev.getRSSI();
    if (rssi < -127) rssi = -127;
    if (rssi > 20) rssi = 20;
    r.rssi = (int8_t)rssi;

    const uint8_t *payload = dev.getPayload();
    size_t len = (payload == nullptr) ? 0 : dev.getPayloadLength();
    if (len > MAX_ADV_LEN) len = MAX_ADV_LEN;
    r.len = (uint8_t)len;
    if (len > 0) memcpy(r.data, payload, len);

    if (xQueueSend(advQueue, &r, 0) != pdTRUE) {
      droppedReports = droppedReports + 1;
    }
  }
};

static ReportCollector collector;

// ------------------------------------------------------------------ output

static void rememberText(const uint8_t *buf, size_t size) {
  const size_t capacity = sizeof(recent) - 1;
  if (size > capacity / 2) return;
  if (recentLen + size > capacity) {
    // Drop the older half, cutting at the end of a line.
    size_t drop = capacity / 2;
    while (drop < recentLen && recent[drop - 1] != '\n') drop++;
    memmove(recent, recent + drop, recentLen - drop);
    recentLen -= drop;
  }
  memcpy(recent + recentLen, buf, size);
  recentLen += size;
  recent[recentLen] = '\0';
}

// Event lines go to the serial port, to the web page's recent-events buffer
// and, while recording, to the session log.
class EventOut : public Print {
public:
  size_t write(uint8_t c) override {
    return write(&c, 1);
  }
  size_t write(const uint8_t *buf, size_t size) override {
    Serial.write(buf, size);
    rememberText(buf, size);
    if (recording && !logFull && logFile) {
      if (logFile.write(buf, size) == size) {
        logBytes += size;
      } else {
        logFull = true;
      }
    }
    return size;
  }
};

static EventOut out;

// Call after each complete event line: makes it survive a power cut.
static void endEvent() {
  if (!recording || !logFile) return;
  if (!logFull && logBytes >= LOG_MAX_BYTES) {
    logFile.println("# recording is full, later events are not stored");
    logFull = true;
  }
  logFile.flush();
}

static void setLed(uint8_t r, uint8_t g, uint8_t b) {
#ifdef RGB_BUILTIN
  static uint32_t shown = 0xFFFFFFFF;
  uint32_t wanted = ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
  if (wanted == shown) return;
  shown = wanted;
  rgbLedWrite(RGB_BUILTIN, r, g, b);
#else
  (void)r;
  (void)g;
  (void)b;
#endif
}

// white flash: NEW / AGAIN / NEAR      purple flash: MARK taken
// blue blinking: baseline              green blip: listening and recording
// yellow blip: listening, not recording   red blip: flash full, not recording
// cyan flash: Wi-Fi switched           dim blue between blips: Wi-Fi is on
static void updateLed(uint32_t now) {
  if (now < wifiFlashUntil) {
    setLed(0, 50, 50);
  } else if (now < eventFlashUntil) {
    setLed(60, 60, 60);
  } else if (now < markFlashUntil) {
    setLed(50, 0, 50);
  } else if (!baselineDone) {
    if ((now / 500) % 2 == 0) setLed(0, 0, 40);
    else setLed(0, 0, 0);
  } else if (now % 2000 >= 100) {
    setLed(0, 0, wifiOn ? 6 : 0);
  } else if (recording && !logFull) {
    setLed(0, 40, 0);
  } else if (storageLow || logFull || !storageOk) {
    setLed(50, 0, 0);
  } else {
    setLed(40, 25, 0);
  }
}

// ------------------------------------------------------------- formatting

static const char *addressKind(const Device &d) {
  if (d.addrType == 0 || d.addrType == 2) return "public";
  // Random address: the two top bits of the first byte give the sub-type.
  unsigned firstByte = (unsigned)strtoul(d.addr, nullptr, 16);
  switch (firstByte >> 6) {
    case 3: return "rand-static";   // fixed per device, typical for Nordic firmware
    case 1: return "rand-private";  // rotates every few minutes, typical for phones
    case 0: return "rand-nonres";
    default: return "random";
  }
}

static const char *advTypeName(uint8_t type) {
  switch (type) {
    case 0: return "connectable";
    case 1: return "directed";
    case 2: return "scannable";
    case 3: return "non-connectable";
    case 4: return "scan-response";
    default: return "other";
  }
}

static const char *companyName(uint16_t id) {
  switch (id) {
    case 0x004C: return "Apple";
    case 0x0006: return "Microsoft";
    case 0x0075: return "Samsung";
    case 0x00E0: return "Google";
    case 0x0059: return "Nordic Semiconductor";
    default: return nullptr;
  }
}

static void printStamp(Print &o, uint32_t ms, const char *tag) {
  o.printf("[%7.1fs] %-5s ", ms / 1000.0, tag);
}

static void printNameAndCompany(Print &o, const Device &d) {
  if (d.name[0] != '\0') o.printf("  name=\"%s\"", d.name);
  if (d.hasCompany) {
    o.printf("  company=0x%04X", (unsigned)d.company);
    const char *known = companyName(d.company);
    if (known != nullptr) o.printf(" (%s)", known);
  }
}

static void printData(Print &o, const Device &d) {
  o.print("  data=");
  for (size_t i = 0; i < d.len; i++) o.printf("%02X", (unsigned)d.data[i]);
}

static void printDevice(Print &o, const char *tag, const Device &d, uint32_t silentMs) {
  printStamp(o, d.lastMs, tag);
  o.printf("%s  %-12s %4d dBm  %-15s n=%lu", d.addr, addressKind(d), (int)d.lastRssi, advTypeName(d.advType), (unsigned long)d.count);
  if (silentMs > 0) o.printf("  after %.1f s silence", silentMs / 1000.0);
  printNameAndCompany(o, d);
  printData(o, d);
  o.println();
}

static void printHelp() {
  Serial.println();
  Serial.println("Blum BLE check: passive Bluetooth LE scan (the board only listens).");
  Serial.println("  l + Enter      list all devices, strongest signal at the bottom");
  Serial.println("  b + Enter      forget everything and redo the baseline");
  Serial.println("  r + Enter      start or stop recording to flash");
  Serial.println("  d + Enter      dump all recordings");
  Serial.println("  erase + Enter  delete all recordings");
  Serial.println("  w + Enter      Wi-Fi page for a phone on or off (or hold BOOT for 2 s)");
  Serial.println("  h + Enter      this help");
  Serial.println("  text + Enter   put a MARK line in the log, e.g. \"press 1\"");
  Serial.println("  BOOT button    MARK (and starts a recording if none is running)");
  Serial.println();
}

// ------------------------------------------------------------ device table

// Walks the AD structures (length, type, value) of an advertising payload
// and keeps the local name and the manufacturer's company ID.
static void parseAdData(const uint8_t *data, size_t len, Device &d) {
  size_t i = 0;
  while (i + 1 < len) {
    size_t fieldLen = data[i];
    if (fieldLen == 0 || i + 1 + fieldLen > len) break;
    uint8_t type = data[i + 1];
    const uint8_t *value = data + i + 2;
    size_t valueLen = fieldLen - 1;

    if ((type == 0x08 || type == 0x09) && valueLen > 0) {  // shortened or complete local name
      size_t n = valueLen < sizeof(d.name) - 1 ? valueLen : sizeof(d.name) - 1;
      for (size_t k = 0; k < n; k++) {
        d.name[k] = (value[k] >= 0x20 && value[k] <= 0x7E) ? (char)value[k] : '?';
      }
      d.name[n] = '\0';
    } else if (type == 0xFF && valueLen >= 2) {  // manufacturer specific data
      d.company = (uint16_t)(value[0] | (value[1] << 8));
      d.hasCompany = true;
    }
    i += 1 + fieldLen;
  }
}

// True when a silence is explained by the device's own advertising interval.
// A beacon that sends every 2 s and loses one advert is silent for 4 s: that
// is not a new burst. A person pressing a switch does not hit such a multiple
// to within a few hundredths of a second.
static bool explainedByInterval(uint32_t gapMs, uint32_t intervalMs) {
  if (intervalMs == 0) return false;
  uint32_t periods = (gapMs + intervalMs / 2) / intervalMs;  // nearest whole number of intervals
  if (periods < 1 || periods > MAX_PERIODS) return false;
  uint32_t expected = periods * intervalMs;
  uint32_t error = gapMs > expected ? gapMs - expected : expected - gapMs;
  return error <= periods * PERIOD_TOLERANCE_MS;
}

static Device *findDevice(const char *addr) {
  for (size_t i = 0; i < deviceCount; i++) {
    if (strcmp(devices[i].addr, addr) == 0) return &devices[i];
  }
  return nullptr;
}

static Device *addDevice(const AdvReport &r) {
  Device *d;
  if (deviceCount < MAX_DEVICES) {
    d = &devices[deviceCount++];
  } else {
    // Table full: reuse the entry that has been silent the longest.
    d = &devices[0];
    for (size_t i = 1; i < MAX_DEVICES; i++) {
      if (devices[i].lastMs < d->lastMs) d = &devices[i];
    }
  }
  memset(d, 0, sizeof(*d));
  strlcpy(d->addr, r.addr, sizeof(d->addr));
  d->firstMs = r.ms;
  d->maxRssi = -128;
  d->baseline = !baselineDone;
  return d;
}

static void handleReport(const AdvReport &r) {
  totalReports++;

  Device *d = findDevice(r.addr);
  uint32_t silentMs = 0;
  bool longSilence = false;
  if (d == nullptr) {
    d = addDevice(r);
  } else {
    silentMs = r.ms - d->lastMs;
    // A long silence is one that neither the device's advertising interval nor
    // its usual pace explains. A device that chatters about once a second and
    // is not heard for 3 s has only lost a few adverts; a device that sends
    // bursts 0.1 s apart and then nothing for 10 s has started a new burst.
    // A device heard only once per press never gets a usual gap, so each of
    // its transmissions counts.
    const bool explained = explainedByInterval(silentMs, d->minGapMs) || (d->usualGapMs != 0 && silentMs < CHATTER_FACTOR * d->usualGapMs);
    longSilence = silentMs >= QUIET_MS && !explained;
    if (silentMs > 0) {
      if (d->minGapMs == 0 || silentMs < d->minGapMs) d->minGapMs = silentMs;
      if (!longSilence) d->usualGapMs = d->usualGapMs == 0 ? silentMs : (d->usualGapMs * 7 + silentMs) / 8;
    }
  }

  d->addrType = r.addrType;
  d->advType = r.advType;
  d->lastRssi = r.rssi;
  if (r.rssi > d->maxRssi) d->maxRssi = r.rssi;
  d->lastMs = r.ms;
  d->count++;
  d->len = r.len;
  memcpy(d->data, r.data, r.len);
  parseAdData(r.data, r.len, *d);

  if (!baselineDone) return;

  const bool loud = r.rssi >= PRINT_RSSI;
  const bool nearNow = r.rssi >= NEAR_RSSI;

  const char *tag = nullptr;
  if (!d->baseline && !d->shown && loud) {
    tag = "NEW";
    silentMs = 0;
  } else if (nearNow && !d->isNear) {
    tag = "NEAR";
    silentMs = 0;
  } else if (!d->baseline && d->shown && loud && longSilence) {
    tag = "AGAIN";
  }

  if (nearNow) {
    d->isNear = true;
  } else if (r.rssi < NEAR_RSSI - 10) {
    d->isNear = false;
  }

  if (tag != nullptr) {
    if (!d->baseline) d->shown = true;
    printDevice(out, tag, *d, silentMs);
    endEvent();
    eventFlashUntil = millis() + 500;
  }
}

// Prints the table, weakest first. withData adds the last raw advert of each device.
static void listDevices(Print &o, bool withData) {
  static uint16_t order[MAX_DEVICES];
  for (size_t i = 0; i < deviceCount; i++) order[i] = (uint16_t)i;
  for (size_t i = 1; i < deviceCount; i++) {  // insertion sort, weakest first
    uint16_t key = order[i];
    size_t j = i;
    while (j > 0 && devices[order[j - 1]].maxRssi > devices[key].maxRssi) {
      order[j] = order[j - 1];
      j--;
    }
    order[j] = key;
  }

  o.println("address            kind          max last   count  first s   last s  gap ms  base  advert type");
  for (size_t i = 0; i < deviceCount; i++) {
    const Device &d = devices[order[i]];
    o.printf(
      "%s  %-12s %4d %4d %7lu %8.1f %8.1f %7lu  %-4s  %-15s", d.addr, addressKind(d), (int)d.maxRssi, (int)d.lastRssi, (unsigned long)d.count,
      d.firstMs / 1000.0, d.lastMs / 1000.0, (unsigned long)d.minGapMs, d.baseline ? "yes" : "no", advTypeName(d.advType)
    );
    printNameAndCompany(o, d);
    if (withData) printData(o, d);
    o.println();
  }
  o.printf(
    "%u devices, %lu adverts, %lu dropped. Strongest signal is at the bottom.\n", (unsigned)deviceCount, (unsigned long)totalReports, (unsigned long)droppedReports
  );
}

static void startBaseline() {
  deviceCount = 0;
  totalReports = 0;
  baselineDone = false;
  baselineStartMs = millis();
  lastStatusMs = baselineStartMs;
  printStamp(out, baselineStartMs, "INFO");
  out.printf("baseline: learning the devices already around for %lu s. Leave the Blum switch and drive alone.\n", (unsigned long)(BASELINE_MS / 1000));
  endEvent();
}

// --------------------------------------------------------------- recording

static void sessionPath(char *buf, size_t size, unsigned no, const char *ext) {
  snprintf(buf, size, "/s%03u.%s", no, ext);
}

// Fills nums[] with the numbers of the stored sessions, oldest first.
static size_t listSessions(unsigned *nums, size_t maxCount) {
  size_t n = 0;
  File root = LittleFS.open("/");
  if (!root) return 0;
  for (File f = root.openNextFile(); f; f = root.openNextFile()) {
    const char *name = f.name();
    if (name[0] == '/') name++;
    unsigned no = 0;
    char ext[4] = "";
    if (sscanf(name, "s%u.%3s", &no, ext) == 2 && strcmp(ext, "log") == 0 && n < maxCount) nums[n++] = no;
  }
  for (size_t i = 1; i < n; i++) {  // insertion sort
    unsigned key = nums[i];
    size_t j = i;
    while (j > 0 && nums[j - 1] > key) {
      nums[j] = nums[j - 1];
      j--;
    }
    nums[j] = key;
  }
  return n;
}

static size_t freeBytes() {
  size_t total = LittleFS.totalBytes();
  size_t used = LittleFS.usedBytes();
  return used < total ? total - used : 0;
}

static void printStorage() {
  if (!storageOk) {
    Serial.println("storage: the flash file system could not be mounted, nothing is recorded.");
    return;
  }
  static unsigned nums[MAX_SESSIONS];
  size_t n = listSessions(nums, MAX_SESSIONS);
  Serial.printf(
    "storage: %u recordings, %u of %u KB used. d = dump, erase = delete all.\n", (unsigned)n, (unsigned)(LittleFS.usedBytes() / 1024),
    (unsigned)(LittleFS.totalBytes() / 1024)
  );
}

// Old recordings are never deleted automatically: with too little room left,
// recording is refused until the recordings are dumped and erased.
static void startRecording(const char *why) {
  if (!storageOk || recording) return;
  if (freeBytes() < MIN_FREE_BYTES) {
    storageLow = true;
    Serial.println("storage: not enough free flash for a new recording. Dump (d), then erase.");
    return;
  }
  static unsigned nums[MAX_SESSIONS];
  size_t n = listSessions(nums, MAX_SESSIONS);
  sessionNo = (n > 0 ? nums[n - 1] : 0) + 1;

  char path[24];
  sessionPath(path, sizeof(path), sessionNo, "log");
  logFile = LittleFS.open(path, FILE_APPEND);
  if (!logFile) {
    Serial.println("storage: could not create the recording file.");
    return;
  }
  logBytes = 0;
  logFull = false;
  storageLow = false;
  markCount = 0;
  clockLogged = false;
  recording = true;
  lastSnapshotMs = millis();

  logFile.printf("# ble_scan recording %u, started %.1f s after power-up (%s)\n", sessionNo, millis() / 1000.0, why);
  logFile.printf("# power: %s\n", hostAtBoot ? "a computer or phone was on the USB port" : "no USB host (charger or power bank)");
  logFile.printf("# esp32 core %s, sketch built %s %s\n", ESP_ARDUINO_VERSION_STR, __DATE__, __TIME__);
  logFile.flush();
  Serial.printf("storage: recording %u started.\n", sessionNo);
}

static void stopRecording() {
  if (!recording) return;
  if (logFile) logFile.close();
  recording = false;
  Serial.printf("storage: recording %u stopped.\n", sessionNo);
}

// Stores the device table next to the log. Written to a temporary file first,
// so a power cut during the write leaves the previous table intact.
static void writeSnapshot() {
  if (!recording || logFull) return;
  char tmp[24], tab[24];
  sessionPath(tmp, sizeof(tmp), sessionNo, "tmp");
  sessionPath(tab, sizeof(tab), sessionNo, "tab");

  File f = LittleFS.open(tmp, FILE_WRITE);
  if (!f) return;
  f.printf("# device table of recording %u at %.1f s, %s\n", sessionNo, millis() / 1000.0, baselineDone ? "baseline done" : "during the baseline");
  listDevices(f, true);
  f.close();

  if (!LittleFS.rename(tmp, tab)) {
    LittleFS.remove(tab);
    LittleFS.rename(tmp, tab);
  }
  lastSnapshotMs = millis();
}

// Writes all of buf to the serial port, waiting while the computer is slow to read.
static bool serialWriteAll(const uint8_t *buf, size_t size) {
  size_t done = 0;
  int stalls = 0;
  while (done < size) {
    size_t n = Serial.write(buf + done, size - done);
    if (n > 0) {
      done += n;
      stalls = 0;
    } else {
      if (++stalls > 200) return false;
      delay(5);
    }
  }
  return true;
}

static void dumpFile(const char *path) {
  File f = LittleFS.open(path, FILE_READ);
  if (!f) return;
  Serial.printf("=== BEGIN %s %u bytes ===\n", path, (unsigned)f.size());
  uint8_t buf[256];
  while (f.available() > 0) {
    size_t n = f.read(buf, sizeof(buf));
    if (n == 0 || !serialWriteAll(buf, n)) break;
  }
  f.close();
  Serial.printf("\n=== END %s ===\n", path);
}

// The running recording is closed while its files are read and reopened afterwards.
static bool pauseLog() {
  if (!recording) return false;
  writeSnapshot();
  logFile.close();
  return true;
}

static void resumeLog(bool wasPaused) {
  if (!wasPaused) return;
  char path[24];
  sessionPath(path, sizeof(path), sessionNo, "log");
  logFile = LittleFS.open(path, FILE_APPEND);
  if (!logFile) recording = false;
}

static void dumpRecordings() {
  if (!storageOk) {
    printStorage();
    return;
  }
  const bool paused = pauseLog();

  static unsigned nums[MAX_SESSIONS];
  size_t n = listSessions(nums, MAX_SESSIONS);
  Serial.printf("=== DUMP %u recordings ===\n", (unsigned)n);
  for (size_t i = 0; i < n; i++) {
    char path[24];
    sessionPath(path, sizeof(path), nums[i], "log");
    dumpFile(path);
    sessionPath(path, sizeof(path), nums[i], "tab");
    if (LittleFS.exists(path)) dumpFile(path);
  }
  Serial.println("=== DUMP END ===");
  resumeLog(paused);
}

static void eraseRecordings() {
  if (!storageOk) return;
  const bool wasRecording = recording;
  if (wasRecording) {
    logFile.close();
    recording = false;
  }
  static unsigned nums[MAX_SESSIONS];
  size_t n = listSessions(nums, MAX_SESSIONS);
  for (size_t i = 0; i < n; i++) {
    static const char *const exts[] = {"log", "tab", "tmp"};
    for (size_t k = 0; k < 3; k++) {
      char path[24];
      sessionPath(path, sizeof(path), nums[i], exts[k]);
      if (LittleFS.exists(path)) LittleFS.remove(path);
    }
  }
  storageLow = false;
  Serial.printf("storage: %u recordings deleted.\n", (unsigned)n);
  if (wasRecording) startRecording("restarted after erase");
}

static void addMark(const char *text) {
  // A mark means "I am doing the test now": make sure it is being recorded.
  if (!recording) startRecording("started by a mark");
  markCount++;
  uint32_t now = millis();
  printStamp(out, now, "MARK");
  out.printf("%lu %s\n", (unsigned long)markCount, text);
  endEvent();
  markFlashUntil = now + 400;
}

// -------------------------------------------------------------- Wi-Fi page

static const char PAGE_HTML[] PROGMEM = R"HTML(<!doctype html>
<html><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Blum BLE check</title>
<style>
body{font:15px -apple-system,sans-serif;margin:12px;background:#111;color:#eee}
h3,h4{margin:14px 0 6px}
pre{font:11px ui-monospace,Menlo,monospace;background:#000;padding:8px;overflow:auto;border-radius:6px;margin:0}
#log{height:42vh}
#tab{max-height:50vh}
button,input{font-size:16px;padding:8px 10px;border-radius:6px;border:1px solid #555;background:#222;color:#eee}
input{width:55%}
.row{margin:8px 0}
#status{color:#9c9}
a{color:#7cf}
</style></head><body>
<h3>Blum BLE check</h3>
<div id="status">connecting</div>
<div class="row"><input id="t" placeholder="note, e.g. press 1"> <button onclick="mark()">Mark</button></div>
<div class="row"><button onclick="rec(1)">Start recording</button> <button onclick="rec(0)">Stop</button></div>
<h4>Events</h4><pre id="log"></pre>
<h4>Devices <button onclick="table()">Refresh</button></h4><pre id="tab"></pre>
<h4>Recordings <button onclick="files()">Refresh</button></h4><div id="files"></div>
<div class="row"><button onclick="erase()">Delete all recordings</button></div>
<script>
const $=id=>document.getElementById(id);
const get=u=>fetch(u).then(r=>r.text());
const clock=()=>get('/time?t='+encodeURIComponent(new Date().toString()));
function poll(){
  get('/status').then(t=>$('status').textContent=t).catch(()=>$('status').textContent='no answer from the board');
  get('/tail').then(t=>{const l=$('log');const stick=l.scrollTop+l.clientHeight>=l.scrollHeight-20;l.textContent=t;if(stick)l.scrollTop=l.scrollHeight;}).catch(()=>{});
}
function mark(){get('/mark?t='+encodeURIComponent($('t').value||'page')).then(poll);}
function rec(on){get('/rec?on='+on).then(()=>{if(on)clock();poll();files();});}
function table(){get('/table').then(t=>$('tab').textContent=t);}
function files(){get('/files').then(t=>{$('files').innerHTML=t.trim().split('\n').filter(x=>x).map(x=>{const p=x.split(' ');return '<div><a href="/file?n='+p[0]+'" download="'+p[0]+'">'+p[0]+'</a> '+p[1]+' bytes</div>';}).join('')||'none';});}
function erase(){if(confirm('Delete all recordings?'))fetch('/erase',{method:'POST'}).then(files);}
clock().then(()=>{poll();table();files();});
setInterval(poll,2000);
</script></body></html>)HTML";

// Sends printed text to the browser in chunks.
class WebOut : public Print {
  char buf[512];
  size_t len = 0;

public:
  size_t write(uint8_t c) override {
    buf[len++] = (char)c;
    if (len == sizeof(buf)) flush();
    return 1;
  }
  size_t write(const uint8_t *data, size_t size) override {
    for (size_t i = 0; i < size; i++) write(data[i]);
    return size;
  }
  void flush() override {
    if (len > 0) server.sendContent(buf, len);
    len = 0;
  }
};

static void beginChunkedText() {
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "text/plain", "");
}

// Copies a request argument, keeping printable ASCII only.
static void cleanArg(const char *name, char *buf, size_t size) {
  String value = server.arg(name);
  const char *v = value.c_str();
  size_t n = 0;
  for (; v[n] != '\0' && n < size - 1; n++) buf[n] = (v[n] >= 0x20 && v[n] <= 0x7E) ? v[n] : '?';
  buf[n] = '\0';
}

static void handleRoot() {
  server.send(200, "text/html", PAGE_HTML);
}

static void handleStatus() {
  char rec[48];
  if (recording && !logFull) snprintf(rec, sizeof(rec), "recording %u (%u KB)", sessionNo, (unsigned)(logBytes / 1024));
  else if (logFull) snprintf(rec, sizeof(rec), "recording %u is FULL", sessionNo);
  else if (storageLow) snprintf(rec, sizeof(rec), "NOT recording: flash full");
  else snprintf(rec, sizeof(rec), "not recording");

  char buf[240];
  snprintf(
    buf, sizeof(buf), "up %lu s | %s | %s | %u devices, %lu adverts, %lu dropped | flash %u of %u KB", (unsigned long)(millis() / 1000),
    baselineDone ? "baseline done" : "baseline running", rec, (unsigned)deviceCount, (unsigned long)totalReports, (unsigned long)droppedReports,
    storageOk ? (unsigned)(LittleFS.usedBytes() / 1024) : 0, storageOk ? (unsigned)(LittleFS.totalBytes() / 1024) : 0
  );
  server.send(200, "text/plain", buf);
}

static void handleTail() {
  server.send(200, "text/plain", recent);
}

static void handleTable() {
  beginChunkedText();
  WebOut w;
  listDevices(w, false);
  w.flush();
  server.sendContent("");
}

static void handleMark() {
  char text[64];
  cleanArg("t", text, sizeof(text));
  addMark(text[0] != '\0' ? text : "page");
  server.send(200, "text/plain", "ok");
}

static void handleRec() {
  char on[4];
  cleanArg("on", on, sizeof(on));
  if (on[0] == '1') startRecording("started from the page");
  else stopRecording();
  server.send(200, "text/plain", recording ? "recording" : "stopped");
}

// One line per stored file: "s001.log 406".
static void handleFiles() {
  beginChunkedText();
  WebOut w;
  if (storageOk) {
    if (recording) logFile.flush();
    static unsigned nums[MAX_SESSIONS];
    size_t n = listSessions(nums, MAX_SESSIONS);
    static const char *const exts[] = {"log", "tab"};
    for (size_t i = 0; i < n; i++) {
      for (size_t k = 0; k < 2; k++) {
        char path[24];
        sessionPath(path, sizeof(path), nums[i], exts[k]);
        File f = LittleFS.open(path, FILE_READ);
        if (!f) continue;
        w.printf("%s %u\n", path + 1, (unsigned)f.size());
        f.close();
      }
    }
  }
  w.flush();
  server.sendContent("");
}

static void handleFile() {
  // Only names of the form s<number>.log or s<number>.tab are served; the
  // path is rebuilt from the parsed number, never taken from the request.
  char name[24];
  cleanArg("n", name, sizeof(name));
  unsigned no = 0;
  char ext[4] = "";
  char extra = 0;
  if (sscanf(name, "s%u.%3s%c", &no, ext, &extra) != 2 || (strcmp(ext, "log") != 0 && strcmp(ext, "tab") != 0)) {
    server.send(400, "text/plain", "bad file name");
    return;
  }
  char path[24];
  sessionPath(path, sizeof(path), no, ext);

  const bool paused = (recording && no == sessionNo) ? pauseLog() : false;
  File f = storageOk ? LittleFS.open(path, FILE_READ) : File();
  if (f) {
    server.streamFile(f, "text/plain");
    f.close();
  } else {
    server.send(404, "text/plain", "no such recording");
  }
  resumeLog(paused);
}

static void handleErase() {
  eraseRecordings();
  server.send(200, "text/plain", "ok");
}

// The phone's clock, noted once per recording, turns the log's seconds into time of day.
static void handleTime() {
  if (!clockLogged && server.hasArg("t")) {
    char text[80];
    cleanArg("t", text, sizeof(text));
    printStamp(out, millis(), "INFO");
    out.printf("phone clock: %s\n", text);
    endEvent();
    clockLogged = true;
  }
  server.send(200, "text/plain", "ok");
}

static void setWifi(bool on) {
  if (on == wifiOn) return;
  if (on) {
    WiFi.mode(WIFI_AP);
    if (!WiFi.softAP(WIFI_SSID, WIFI_PASSWORD, WIFI_CHANNEL, 0, 2)) {
      WiFi.mode(WIFI_OFF);
      printStamp(out, millis(), "ERROR");
      out.println("could not start the Wi-Fi network");
      endEvent();
      return;
    }
    server.begin();
    scan->setWindow(WIFI_SCAN_WINDOW_MS);
  } else {
    server.stop();
    WiFi.softAPdisconnect(true);
    WiFi.mode(WIFI_OFF);
    scan->setWindow(100);
  }
  wifiOn = on;
  scan->stop();  // the loop restarts the scan with the new listening window

  uint32_t now = millis();
  printStamp(out, now, "WIFI");
  if (on) {
    out.printf("on: join \"%s\" and open http://%s  Bluetooth listening drops to about half.\n", WIFI_SSID, WiFi.softAPIP().toString().c_str());
  } else {
    out.println("off: Bluetooth listening is back to full time.");
  }
  endEvent();
  wifiFlashUntil = now + 600;
}

static void setupWebServer() {
  server.on("/", HTTP_GET, handleRoot);
  server.on("/status", HTTP_GET, handleStatus);
  server.on("/tail", HTTP_GET, handleTail);
  server.on("/table", HTTP_GET, handleTable);
  server.on("/mark", HTTP_GET, handleMark);
  server.on("/rec", HTTP_GET, handleRec);
  server.on("/files", HTTP_GET, handleFiles);
  server.on("/file", HTTP_GET, handleFile);
  server.on("/time", HTTP_GET, handleTime);
  server.on("/erase", HTTP_POST, handleErase);
}

// ------------------------------------------------------------------- input

static void handleLine(const char *line) {
  if (strcmp(line, "l") == 0) {
    Serial.println();
    listDevices(Serial, false);
    Serial.println();
  } else if (strcmp(line, "b") == 0) {
    startBaseline();
  } else if (strcmp(line, "r") == 0) {
    if (recording) stopRecording();
    else startRecording("started by the r command");
  } else if (strcmp(line, "d") == 0) {
    dumpRecordings();
  } else if (strcmp(line, "erase") == 0) {
    eraseRecordings();
  } else if (strcmp(line, "w") == 0) {
    setWifi(!wifiOn);
  } else if (strcmp(line, "h") == 0 || strcmp(line, "?") == 0) {
    printHelp();
    printStorage();
  } else {
    addMark(line[0] != '\0' ? line : "(no text)");
  }
}

static void finishLine() {
  lineBuf[lineLen] = '\0';
  lineLen = 0;
  handleLine(lineBuf);
}

static void readSerial() {
  while (Serial.available() > 0) {
    char c = (char)Serial.read();
    lastCharMs = millis();
    if (c == '\n' && lastWasCR) {  // second half of CR LF
      lastWasCR = false;
      continue;
    }
    lastWasCR = (c == '\r');
    if (c == '\n' || c == '\r') {
      finishLine();
    } else if (lineLen < sizeof(lineBuf) - 1) {
      lineBuf[lineLen++] = c;
    }
  }
  // A monitor set to "No line ending" never sends Enter: accept the text after a pause.
  if (lineLen > 0 && millis() - lastCharMs > 300) finishLine();
}

// BOOT button: a short press puts a MARK in the log when it is released;
// holding it switches the Wi-Fi page on or off.
static void readButton(uint32_t now) {
  static bool lastRaw = false;
  static bool pressed = false;
  static bool longDone = false;
  static uint32_t changedMs = 0;
  static uint32_t pressedMs = 0;

  bool raw = digitalRead(BOOT_PIN) == LOW;
  if (raw != lastRaw) {
    lastRaw = raw;
    changedMs = now;
  }
  if (raw != pressed && now - changedMs >= 30) {  // stable for 30 ms
    pressed = raw;
    if (pressed) {
      pressedMs = now;
      longDone = false;
    } else if (!longDone) {
      addMark("button");
    }
  }
  if (pressed && !longDone && now - pressedMs >= LONG_PRESS_MS) {
    longDone = true;
    setWifi(!wifiOn);
  }
}

// True while a computer or phone is on the native USB port.
static bool usbHostPresent() {
#if defined(ARDUINO_USB_MODE) && ARDUINO_USB_MODE && ARDUINO_USB_CDC_ON_BOOT
  return HWCDC::isPlugged();
#else
  return false;  // the console is a UART: no way to tell, so record
#endif
}

// ------------------------------------------------------------ setup / loop

void setup() {
  Serial.begin(115200);
  pinMode(BOOT_PIN, INPUT_PULLUP);
  setLed(0, 0, 40);

  // Give a computer up to 3 s to open the port; without one, go on after 1.5 s.
  uint32_t waitStart = millis();
  while (millis() - waitStart < 3000) {
    if (usbHostPresent()) hostAtBoot = true;
    if (Serial) break;
    if (!hostAtBoot && millis() - waitStart >= 1500) break;
    delay(10);
  }

  advQueue = xQueueCreate(QUEUE_LEN, sizeof(AdvReport));
  if (advQueue == nullptr) {
    Serial.println("Out of memory for the report queue.");
    while (true) delay(1000);
  }

  storageOk = LittleFS.begin(true);  // formats the flash partition on first use

  // If Bluetooth fails to start, the loop reports "could not start the scan".
  BLEDevice::init("");
  scan = BLEDevice::getScan();
  // wantDuplicates = true: report every advertisement, not only the first per device.
  // shouldParse = false: keep the raw payload only; this sketch parses it itself.
  scan->setAdvertisedDeviceCallbacks(&collector, true, false);
  scan->setActiveScan(false);  // passive: never transmit, and report each advert at once
  scan->setInterval(100);
  scan->setWindow(100);  // window = interval: the receiver is on all the time

  setupWebServer();

  printHelp();
  printStorage();
  if (hostAtBoot) {
    Serial.println("A computer or phone is on the USB port: not recording. r + Enter or the BOOT button starts a recording.");
  } else {
    startRecording("power-up without a USB host");
  }
  startBaseline();
}

void loop() {
  if (!scan->isScanning() && !scan->start(SCAN_CHUNK_S, nullptr, false)) {
    printStamp(Serial, millis(), "ERROR");
    Serial.println("could not start the scan, retrying");
    delay(1000);
  }

  AdvReport r;
  while (xQueueReceive(advQueue, &r, 0) == pdTRUE) handleReport(r);

  uint32_t now = millis();
  if (!baselineDone && now - baselineStartMs >= BASELINE_MS) {
    baselineDone = true;
    printStamp(out, now, "INFO");
    out.printf("baseline done: %u devices around. NEW, AGAIN and NEAR lines follow; type l to list.\n", (unsigned)deviceCount);
    endEvent();
    writeSnapshot();
  }
  if (now - lastStatusMs >= STATUS_MS) {
    lastStatusMs = now;
    printStamp(out, now, "INFO");
    out.printf("listening: %u devices, %lu adverts, %lu dropped\n", (unsigned)deviceCount, (unsigned long)totalReports, (unsigned long)droppedReports);
    endEvent();
  }
  if (recording && now - lastSnapshotMs >= SNAPSHOT_MS) writeSnapshot();

  if (wifiOn) server.handleClient();
  readSerial();
  readButton(now);
  updateLed(millis());
  delay(5);
}
