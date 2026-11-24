/*
 * Bluetooth LE check for the Blum SERVO-DRIVE switch and drive.
 *
 * Question it answers: does the switch (Nordic nRF52805) or the drive send
 * any Bluetooth LE advertisement? The scan is passive: the board only listens
 * and transmits nothing.
 *
 * Board:   any ESP32-C6 board.
 * Core:    esp32 Arduino core 3.3.x (compiled with 3.3.13; not for 4.x).
 * Monitor: 115200 baud, line ending "Newline".
 *
 * Output lines after the baseline:
 *   NEW    a device that was not there during the baseline
 *   AGAIN  a NEW device that transmits again after a silence
 *   NEAR   any device, baseline or not, received very strongly
 *   MARK   a note you typed, to line the log up with what you did
 *
 * Commands: l = list all devices, b = redo the baseline, h = help,
 * any other text = MARK. Procedure and interpretation: README.md.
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

// ---------------------------------------------------------------- settings

static const uint32_t BASELINE_MS = 30000;  // time spent learning the devices already around
static const int PRINT_RSSI = -70;          // dBm; weaker devices are tabulated but not printed
static const int NEAR_RSSI = -50;           // dBm; "held next to the board"
static const uint32_t QUIET_MS = 3000;      // silence after which the next advert counts as a new burst
static const uint32_t SCAN_CHUNK_S = 30;    // the scan restarts this often so the library frees its results
static const uint32_t STATUS_MS = 30000;    // interval of the "still listening" line
static const size_t MAX_DEVICES = 256;
static const size_t MAX_ADV_LEN = 62;       // legacy advert (31 bytes) plus scan response (31 bytes)
static const size_t QUEUE_LEN = 64;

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
  bool baseline;  // first seen during the baseline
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

static void printStamp(uint32_t ms, const char *tag) {
  Serial.printf("[%7.1fs] %-5s ", ms / 1000.0, tag);
}

static void printNameAndCompany(const Device &d) {
  if (d.name[0] != '\0') Serial.printf("  name=\"%s\"", d.name);
  if (d.hasCompany) {
    Serial.printf("  company=0x%04X", (unsigned)d.company);
    const char *known = companyName(d.company);
    if (known != nullptr) Serial.printf(" (%s)", known);
  }
}

static void printDevice(const char *tag, const Device &d, uint32_t silentMs) {
  printStamp(d.lastMs, tag);
  Serial.printf("%s  %-12s %4d dBm  %-15s n=%lu", d.addr, addressKind(d), (int)d.lastRssi, advTypeName(d.advType), (unsigned long)d.count);
  if (silentMs > 0) Serial.printf("  after %.1f s silence", silentMs / 1000.0);
  printNameAndCompany(d);
  Serial.print("  data=");
  for (size_t i = 0; i < d.len; i++) Serial.printf("%02X", (unsigned)d.data[i]);
  Serial.println();
}

static void printHelp() {
  Serial.println();
  Serial.println("Blum BLE check: passive Bluetooth LE scan (the board only listens).");
  Serial.println("  l + Enter     list all devices, strongest signal at the bottom");
  Serial.println("  b + Enter     forget everything and redo the baseline");
  Serial.println("  h + Enter     this help");
  Serial.println("  text + Enter  put a MARK line in the log, e.g. \"press 1\"");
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
  if (d == nullptr) {
    d = addDevice(r);
  } else {
    silentMs = r.ms - d->lastMs;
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
  } else if (!d->baseline && d->shown && loud && silentMs >= QUIET_MS) {
    tag = "AGAIN";
  }

  if (nearNow) {
    d->isNear = true;
  } else if (r.rssi < NEAR_RSSI - 10) {
    d->isNear = false;
  }

  if (tag != nullptr) {
    if (!d->baseline) d->shown = true;
    printDevice(tag, *d, silentMs);
  }
}

static void listDevices() {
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

  Serial.println();
  Serial.println("address            kind          max last   count  first s   last s  base  advert type");
  for (size_t i = 0; i < deviceCount; i++) {
    const Device &d = devices[order[i]];
    Serial.printf(
      "%s  %-12s %4d %4d %7lu %8.1f %8.1f  %-4s  %-15s", d.addr, addressKind(d), (int)d.maxRssi, (int)d.lastRssi, (unsigned long)d.count, d.firstMs / 1000.0,
      d.lastMs / 1000.0, d.baseline ? "yes" : "no", advTypeName(d.advType)
    );
    printNameAndCompany(d);
    Serial.println();
  }
  Serial.printf(
    "%u devices, %lu adverts, %lu dropped. Strongest signal is at the bottom.\n\n", (unsigned)deviceCount, (unsigned long)totalReports,
    (unsigned long)droppedReports
  );
}

static void startBaseline() {
  deviceCount = 0;
  totalReports = 0;
  baselineDone = false;
  baselineStartMs = millis();
  lastStatusMs = baselineStartMs;
  printStamp(baselineStartMs, "INFO");
  Serial.printf("baseline: learning the devices already around for %lu s. Leave the Blum switch and drive alone.\n", (unsigned long)(BASELINE_MS / 1000));
}

// ------------------------------------------------------------ serial input

static void handleLine(const char *line) {
  if (strcmp(line, "l") == 0) {
    listDevices();
  } else if (strcmp(line, "b") == 0) {
    startBaseline();
  } else if (strcmp(line, "h") == 0 || strcmp(line, "?") == 0) {
    printHelp();
  } else {
    printStamp(millis(), "MARK");
    Serial.println(line[0] != '\0' ? line : "(no text)");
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

// ------------------------------------------------------------ setup / loop

void setup() {
  Serial.begin(115200);
  uint32_t waitStart = millis();
  while (!Serial && millis() - waitStart < 3000) delay(10);

  advQueue = xQueueCreate(QUEUE_LEN, sizeof(AdvReport));
  if (advQueue == nullptr) {
    Serial.println("Out of memory for the report queue.");
    while (true) delay(1000);
  }

  // If Bluetooth fails to start, the loop reports "could not start the scan".
  BLEDevice::init("");
  scan = BLEDevice::getScan();
  // wantDuplicates = true: report every advertisement, not only the first per device.
  // shouldParse = false: keep the raw payload only; this sketch parses it itself.
  scan->setAdvertisedDeviceCallbacks(&collector, true, false);
  scan->setActiveScan(false);  // passive: never transmit, and report each advert at once
  scan->setInterval(100);
  scan->setWindow(100);  // window = interval: the receiver is on all the time

  printHelp();
  startBaseline();
}

void loop() {
  if (!scan->isScanning() && !scan->start(SCAN_CHUNK_S, nullptr, false)) {
    printStamp(millis(), "ERROR");
    Serial.println("could not start the scan, retrying");
    delay(1000);
  }

  AdvReport r;
  while (xQueueReceive(advQueue, &r, 0) == pdTRUE) handleReport(r);

  uint32_t now = millis();
  if (!baselineDone && now - baselineStartMs >= BASELINE_MS) {
    baselineDone = true;
    printStamp(now, "INFO");
    Serial.printf("baseline done: %u devices around. NEW, AGAIN and NEAR lines follow; type l to list.\n", (unsigned)deviceCount);
  }
  if (now - lastStatusMs >= STATUS_MS) {
    lastStatusMs = now;
    printStamp(now, "INFO");
    Serial.printf("listening: %u devices, %lu adverts, %lu dropped\n", (unsigned)deviceCount, (unsigned long)totalReports, (unsigned long)droppedReports);
  }

  readSerial();
  delay(5);
}
