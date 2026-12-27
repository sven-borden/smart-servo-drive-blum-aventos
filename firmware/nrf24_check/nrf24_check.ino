/*
 * nrf24_check: tests the nRF24L01 radio on the ESP32-C6 perfboard, and runs
 * three guided tests at the Blum cabinet: the cabinet test (can it hear Blum at
 * all?), the talk test (can it talk to the drive?) and the repeat test (does
 * one recorded "close" keep working, and what does it do to a closed flap?).
 *
 * Board:   MuseLab nanoESP32-C6. Flash through the USB-C port marked ESP32C6
 *          (native USB), not the one marked CH343. Serial monitor at 115200 baud.
 * Library: RF24 by TMRh20 (1.4.8 or newer; written against 1.6.2).
 * Wiring:  docs/stage1-wiring.html
 *
 *   Module A (soldered next to the right header): CE GPIO1, CSN GPIO7,
 *     SCK GPIO10, MOSI GPIO0, MISO GPIO11, 3V3, GND. IRQ not connected.
 *   Module B (optional, only for "self"): CE GPIO22, CSN GPIO23, same SPI wires.
 *   All on the right header, away from GPIO12/13 (native USB) and the strapping
 *   pins 4, 5, 8, 9, 15.
 *
 * It works without a computer. Powered from a charger or a power bank, it opens
 * the Wi-Fi network "blum-radio" (password "blumradio"); on a phone, join it
 * and open http://192.168.4.1. Every line it prints is also kept in a recording
 * on the board's flash, one file per power-up (rNNN.log), and every raw radio
 * capture goes to cNNN.bin, so a test can be analysed later without going back.
 *
 * Blum's drive 23.A001 transmits on three channels: 4, 10 and 52 (2404, 2410
 * and 2452 MHz, FCC test report of W95-23A001), Nordic Enhanced ShockBurst.
 *
 * Commands, from the page or typed in the serial monitor (Enter to send):
 *
 *   repeat     The guided repeat test, about 4 minutes (also: hold BOOT 2 s)
 *   count      Count the switch's presses on channel 4, for hours if you like, and
 *              the ones missed (from the switch's own counter); "count 52" likewise
 *   talk       The guided talk test, about 3 minutes
 *   test       The guided cabinet test, about 5 minutes
 *   skip       Go to the next step of the test
 *   confirm    When the talk or repeat test asks: send the recorded "close" now
 *              (the page's Send close button; a short press on BOOT does the same)
 *   i          Is each module there, and what does it report?
 *   scan       Which 2.4 GHz channels are busy, about 11 s (carrier detect)
 *   watch      Report every moment a signal appears on channel 4, 10 or 52
 *   sniff      Listen for Blum frames on channel 4 and print them
 *   sniff 52   The same on another channel; "sniff all" hops over 4, 10 and 52;
 *              add "2m" for 2 Mbps ("sniff all 2m")
 *   stop       End the test, watch or sniff (Enter alone does too)
 *   any        Manual sniff: also print frames whose address does not start with 0xDD
 *   exact      Listen on Blum's own addresses only (DD 51 A7 F3 xx) on channel 4
 *   exact 52   The same on another channel
 *   txtest     Do the module's sends finish? 960 one-byte frames to E7 E7 E7 E7 E7
 *              (no Blum device listens there), about 12 s; "txtest nowifi" with
 *              Wi-Fi off. Each send that does not finish is explained.
 *   self       Clone check, needs module B: one module sends, the other reads
 *              the NO_ACK bit on air
 *   m <text>   Put a mark in the recording ("m press 1"). A short press on the
 *              BOOT button does the same.
 *   files      List the recordings
 *   dump <f>   Print a recording to the serial port only ("dump r004.log",
 *              "dump c004.bin" as hex lines)
 *   erase      Delete all recordings
 *
 * The nRF24L01 sends only in four places. During "self", on channel 80 (2480 MHz)
 * at the lowest power. During "txtest", one-byte frames to E7 E7 E7 E7 E7. During
 * the talk test: one-byte frames that carry no Blum command to ask the drive for
 * an acknowledgement, each after a check frame to E7 E7 E7 E7 E7, and the
 * switch's recorded "close" message, only after the user confirms. The repeat
 * test sends the same two kinds of frames. The board's own Wi-Fi uses
 * Wi-Fi channel 13 (2461-2483 MHz, nRF channels 61-83), clear of Blum's 2404,
 * 2410 and 2452 MHz.
 */
#include <SPI.h>
#include <RF24.h>
#include <WiFi.h>
#include <WebServer.h>
#include <LittleFS.h>
#include <esp_system.h>
#include <esp_wifi.h>
#include <stdarg.h>
#include "esb.h"
#include "cabinet.h"
#include "self_result.h"
#include "talk.h"
#include "repeat.h"
#include "talk_types.h"

static const uint8_t A_CE = 1, A_CSN = 7;
static const uint8_t B_CE = 22, B_CSN = 23;
static const uint8_t PIN_SCK = 10, PIN_MISO = 11, PIN_MOSI = 0;
static const uint32_t SPI_HZ = 4000000;        // 4 MHz: safe with hand-wired perfboard leads
static const uint32_t SPI_SLOW_HZ = 1000000;   // used if the wiring check sees errors at 4 MHz

static const uint8_t SELF_CH = 80;        // 2480 MHz: inside the 2.4 GHz band, away from Blum (4, 10, 52) and Wi-Fi 13

static const char *const WIFI_SSID = "blum-radio";
static const char *const WIFI_PASSWORD = "blumradio";  // 8 characters or more; change it if you like
static const int WIFI_CHANNEL = 13;                    // 2472 MHz, 20 MHz above Blum's 2452 MHz
static const int WIFI_FALLBACK_CHANNEL = 6;            // 2437 MHz, if channel 13 does not start
static const uint32_t WIFI_OFF_AT_S = 6;               // Wi-Fi-off step: seconds of warning first

static const size_t LOG_MAX_BYTES = 256 * 1024;   // one recording stops growing at this size
static const size_t RAW_MAX_BYTES = 1024 * 1024;  // one raw capture file stops growing at this size
static const size_t RAW_TEST_BYTES = 1100 * 1024; // free flash the cabinet test wants for its raw captures
static const size_t MIN_FREE_BYTES = 128 * 1024;  // a new recording needs this much free flash
static const int SCAN_SWEEPS = 100;
static const int ENV_SWEEPS = 50;                 // quiet step: surroundings scan, about 5 s
static const uint32_t HOP_DWELL_US = 4000;        // time on each channel when hopping
static const uint32_t RX_SETTLE_US = 170;         // 130 us PLL settling + 40 us for the power detector

RF24 radioA(A_CE, A_CSN, SPI_HZ);
RF24 radioAslow(A_CE, A_CSN, SPI_SLOW_HZ);
RF24 radioB(B_CE, B_CSN, SPI_HZ);
RF24 *modA = &radioA;     // module A, at 4 MHz unless the wiring check chose 1 MHz
bool okA = false, okB = false;

enum Mode { IDLE, SCAN, WATCH, LISTEN, EXACT };
Mode mode = IDLE;
bool sniffAny = false;

uint16_t scanHits[126];
int scanSweep = 0;          // sweeps done in the running scan
int scanTarget = SCAN_SWEEPS;
bool scanDone = false;      // scanHits holds a complete scan
bool scanForTest = false;   // the running scan is the cabinet test's surroundings scan

uint32_t watchSince = 0, watchEvents = 0;
uint16_t watchThreshold[cab::NCH];     // samples per 250 ms window that count as a burst
static const uint32_t WATCH_LEARN_MS = 5000;
uint32_t watchLastHit[cab::NCH];
uint16_t watchCount[cab::NCH];
uint32_t watchWindowStart = 0;

// Listening (sniffing), on one channel or hopping over Blum's three.
bool listenHop = false, listen2M = false;
int listenIdx = 0;            // index into cab::CHANNELS while hopping
uint8_t listenCh = 4;
uint32_t hopAtUs = 0, settleUntilUs = 0, lastAcctUs = 0;
bool rpdLast = false;
uint32_t listenRaw = 0, listenFrames = 0, listenSince = 0, lastReport = 0;
uint32_t lastHealthMs = 0, moduleFaults = 0;
cab::AddrBook book;

// Exact listening (talk test, "exact"): Blum's own addresses, whole frames.
uint8_t exactCh = 4;
uint8_t exactExtra[5];      // pipe 0's address, in air order
uint32_t exactFrames = 0, exactDamaged = 0;
bool countOn = false;       // exact listening only counts the switch's presses ("count")
uint32_t countSince = 0;
rep::PressCounter presses;  // the switch's presses, in the repeat test and in "count"

WebServer server(80);
bool wifiOn = false;
int wifiChannel = 0;
bool clockLogged = false;

bool storageOk = false;
File logFile;
unsigned sessionNo = 0;
size_t logBytes = 0;
bool logFull = false;

File rawFile;
size_t rawBytes = 0, rawCap = 0;
bool rawTried = false, rawFull = false;
uint8_t rawBuf[4000];       // 100 records of 40 bytes
size_t rawLen = 0;

uint32_t flashFrameUntil = 0, flashMarkUntil = 0;
const char *bootReason = "unknown";
bool bootWarn = false;

// The most recent lines, for the web page. Always NUL-terminated.
static char recent[8193];
static size_t recentLen = 0;

// ---------- output: serial, the page, and the recording ----------

static void rememberText(const uint8_t *buf, size_t size) {
  const size_t capacity = sizeof(recent) - 1;
  if (size > capacity / 2) return;
  if (recentLen + size > capacity) {
    size_t drop = capacity / 2;
    while (drop < recentLen && recent[drop - 1] != '\n') drop++;
    memmove(recent, recent + drop, recentLen - drop);
    recentLen -= drop;
  }
  memcpy(recent + recentLen, buf, size);
  recentLen += size;
  recent[recentLen] = '\0';
}

class EventOut : public Print {
public:
  size_t write(uint8_t c) override { return write(&c, 1); }
  size_t write(const uint8_t *buf, size_t size) override {
    Serial.write(buf, size);
    rememberText(buf, size);
    if (logFile && !logFull) {
      if (logFile.write(buf, size) == size) logBytes += size;
      else logFull = true;
    }
    return size;
  }
};
static EventOut out;

// After each complete line: makes the recording survive a power cut.
static void endLine() {
  if (!logFile) return;
  if (!logFull && logBytes >= LOG_MAX_BYTES) {
    logFile.println("# recording is full, later lines are not stored");
    logFull = true;
  }
  logFile.flush();
}

static void stamp() { out.printf("[%8.3f s] ", millis() / 1000.0); }

static void printHex(const uint8_t *b, int n) {
  for (int i = 0; i < n; i++) out.printf("%02X%s", b[i], i + 1 < n ? " " : "");
}

static const char *blumType(uint8_t t) {
  switch (t) {
    case 0x02: return "discover (pairing)";
    case 0x82: return "discover answer (pairing)";
    case 0x03: return "sync answer";
    case 0x23: return "power-on";
    case 0x25: return "wake";
    case 0x26: return "move";
    case 0x27: return "sync button / identify";
    case 0x42: return "reset / unlink";
    case 0xA5: return "acknowledge";
    default: return nullptr;
  }
}

static void readBootReason() {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON: bootReason = "power-on (normal)"; break;
    case ESP_RST_SW: bootReason = "software restart (normal after flashing)"; break;
    case ESP_RST_USB: bootReason = "USB restart (normal after flashing)"; break;
    case ESP_RST_EXT: bootReason = "reset button"; break;
    case ESP_RST_DEEPSLEEP: bootReason = "wake from sleep"; break;
    case ESP_RST_BROWNOUT: bootReason = "BROWNOUT: the supply voltage dipped"; bootWarn = true; break;
    case ESP_RST_PANIC: bootReason = "CRASH (software panic)"; bootWarn = true; break;
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT: bootReason = "WATCHDOG: the program hung"; bootWarn = true; break;
    default: bootReason = "other"; break;
  }
}

// ---------- recordings on flash ----------
// rNNN.log: every line printed, as text. cNNN.bin: raw captures, 40 bytes each:
//   0-3  millis() at capture, little-endian
//   4    channel
//   5    bit 7: 2 Mbps; bit 6: power detector was on; bits 0-1: pipe
//        (0: noise+preamble 00 AA, 1: preamble+first byte AA DD, 2: AA 00)
//        bit 5: exact listening (talk test), then bits 0-2: pipe 0-5
//   6    test step: 1-7 cabinet test, 11-16 talk test, 21-25 repeat test,
//        0 = not in a test
//   7    exact listening: how many bytes the module handed over; else 0
//   8-39 the bytes the module handed over (pipe 1: they follow AA DD; exact
//        listening: they follow the 5-byte address, the rest is 0)

static void sessionPath(char *buf, size_t size, unsigned no) { snprintf(buf, size, "/r%03u.log", no); }
static void rawPath(char *buf, size_t size, unsigned no) { snprintf(buf, size, "/c%03u.bin", no); }

// Highest recording number on flash, 0 if none.
static unsigned lastSession() {
  unsigned best = 0;
  File root = LittleFS.open("/");
  if (!root) return 0;
  for (File f = root.openNextFile(); f; f = root.openNextFile()) {
    unsigned no = 0;
    char kind = 0, extra = 0;
    const char *name = f.name();
    if (name[0] == '/') name++;
    if (sscanf(name, "%c%u.%c", &kind, &no, &extra) == 3 && (kind == 'r' || kind == 'c') && no > best) best = no;
  }
  return best;
}

static void startRecording() {
  if (!storageOk) return;
  if (LittleFS.totalBytes() - LittleFS.usedBytes() < MIN_FREE_BYTES) {
    out.println("Flash nearly full: not recording. Delete recordings from the page or type erase.");
    return;
  }
  sessionNo = lastSession() + 1;
  char path[24];
  sessionPath(path, sizeof(path), sessionNo);
  logFile = LittleFS.open(path, FILE_APPEND);
  logBytes = 0;
  logFull = false;
  clockLogged = false;
  if (logFile) {
    out.printf("Recording to %s\n", path + 1);
    endLine();
  }
}

static void rawFlush() {
  if (!rawFile || !rawLen) { rawLen = 0; return; }
  if (rawFile.write(rawBuf, rawLen) == rawLen) rawBytes += rawLen;
  rawFile.flush();
  rawLen = 0;
}

// Opens cNNN.bin at the first capture of a power-up, if the flash has room.
static bool rawOpen() {
  if (rawFile) return true;
  if (rawTried || !storageOk || !sessionNo) return false;
  rawTried = true;
  size_t freeBytes = LittleFS.totalBytes() - LittleFS.usedBytes();
  if (freeBytes < MIN_FREE_BYTES * 2) {
    stamp();
    out.println("Flash nearly full: raw captures are not stored (frames are still printed).");
    endLine();
    return false;
  }
  rawCap = freeBytes - MIN_FREE_BYTES;
  if (rawCap > RAW_MAX_BYTES) rawCap = RAW_MAX_BYTES;
  char path[24];
  rawPath(path, sizeof path, sessionNo);
  rawFile = LittleFS.open(path, FILE_APPEND);
  rawBytes = 0;
  if (rawFile) {
    stamp();
    out.printf("Raw captures go to %s (up to %u KB)\n", path + 1, (unsigned)(rawCap / 1024));
    endLine();
  }
  return (bool)rawFile;
}

// Before the cabinet test: deletes raw files of earlier power-ups, oldest
// first, until the test has room (text logs are kept), then gives this
// power-up's raw file a fresh allowance. Returns the allowance in bytes.
static size_t rawMakeRoom() {
  if (!storageOk) return 0;
  rawFlush();
  for (unsigned no = 1; no < sessionNo; no++) {
    if (LittleFS.totalBytes() - LittleFS.usedBytes() >= RAW_TEST_BYTES + MIN_FREE_BYTES) break;
    char path[24];
    rawPath(path, sizeof path, no);
    if (!LittleFS.exists(path)) continue;
    LittleFS.remove(path);
    out.printf("Deleted %s, an older raw capture file, to make room.\n", path + 1);
  }
  size_t freeBytes = LittleFS.totalBytes() - LittleFS.usedBytes();
  size_t allowance = freeBytes > MIN_FREE_BYTES ? freeBytes - MIN_FREE_BYTES : 0;
  if (allowance > RAW_MAX_BYTES) allowance = RAW_MAX_BYTES;
  rawFull = false;
  if (rawFile) rawCap = rawBytes + allowance;
  else rawTried = false;   // rawOpen() works out the same allowance
  return allowance;
}

static void rawAppend(const uint8_t *raw, uint8_t n, uint8_t ch, uint8_t flags, uint8_t step, uint8_t width) {
  if (rawFull || !rawOpen()) return;
  if (rawBytes + rawLen + 40 > rawCap) {
    rawFlush();
    rawFull = true;
    stamp();
    out.println("Raw capture file is full; frames are still printed.");
    endLine();
    return;
  }
  uint8_t *r = rawBuf + rawLen;
  uint32_t ms = millis();
  r[0] = ms & 0xFF; r[1] = (ms >> 8) & 0xFF; r[2] = (ms >> 16) & 0xFF; r[3] = ms >> 24;
  r[4] = ch;
  r[5] = flags;
  r[6] = step;
  r[7] = width;
  memset(r + 8, 0, 32);
  memcpy(r + 8, raw, n > 32 ? 32 : n);
  rawLen += 40;
  if (rawLen + 40 > sizeof rawBuf) rawFlush();
}

static void eraseRecordings() {
  if (logFile) logFile.close();
  if (rawFile) rawFile.close();
  rawLen = 0;
  unsigned last = lastSession();
  for (unsigned no = 1; no <= last; no++) {
    char path[24];
    sessionPath(path, sizeof(path), no);
    if (LittleFS.exists(path)) LittleFS.remove(path);
    rawPath(path, sizeof(path), no);
    if (LittleFS.exists(path)) LittleFS.remove(path);
  }
  rawTried = rawFull = false;
  out.println("All recordings deleted.");
  startRecording();
}

// ---------- radio helpers ----------

// Puts a module back into a known state. Returns false if it does not answer.
static bool fresh(RF24 &r) {
  if (!r.begin(&SPI)) return false;   // SPI is started once in setup() on our own pins
  r.setPALevel(RF24_PA_MIN);
  r.setDataRate(RF24_1MBPS);
  return r.isChipConnected();
}

static RF24 *listener() { return okA ? modA : (okB ? &radioB : nullptr); }
static uint8_t listenerCe() { return okA ? A_CE : B_CE; }

static void countReport();
static void idleAll() {
  if (countOn) {
    countOn = false;
    countReport();
  }
  if (okA) { modA->stopListening(); modA->powerDown(); }
  if (okB) { radioB.stopListening(); radioB.powerDown(); }
  rawFlush();
  mode = IDLE;
}

static bool needModule() {
  if (listener()) return true;
  out.println("No module answers. Run i to check the wiring.");
  endLine();
  return false;
}

// Writes and reads back the channel register 252 times. Any mismatch means
// the SPI wires are unreliable at this speed.
static uint16_t spiErrors(RF24 &r) {
  uint16_t errors = 0;
  for (int pass = 0; pass < 2; pass++) {
    for (uint8_t i = 0; i < 126; i++) {
      uint8_t v = pass ? (uint8_t)(125 - i) : i;
      r.setChannel(v);
      if (r.getChannel() != v) errors++;
    }
  }
  return errors;
}

// ---------- i: info ----------

static void infoOne(RF24 &r, const char *name, bool ok) {
  out.printf("\nModule %s: ", name);
  if (!ok) {
    out.println("no answer. No module there, a wiring fault, or no 3.3 V.");
    return;
  }
  out.println(r.isPVariant()
                  ? "answers, and reports itself as an nRF24L01+ (clones usually report the same)."
                  : "answers, and reports itself as the old nRF24L01 (non-plus), or a clone that acts like one.");
  static char buf[900];
  buf[0] = 0;
  r.sprintfPrettyDetails(buf);
  out.println(buf);
}

static void cmdInfo() {
  idleAll();
  okA = fresh(*modA);
  okB = fresh(radioB);
  infoOne(*modA, modA == &radioA ? "A (CE 1, CSN 7)" : "A (CE 1, CSN 7), SPI at 1 MHz", okA);
  infoOne(radioB, "B (CE 22, CSN 23), optional", okB);
  idleAll();
  out.println("\nThe chip type cannot be read from a register: \"self\" checks how a clone behaves.");
  endLine();
}

// ---------- scan: carrier detect over all channels, one sweep per loop() ----------

static void startScan(int sweeps) {
  RF24 *r = listener();
  fresh(*r);
  r->setAutoAck(false);
  r->stopListening();
  memset(scanHits, 0, sizeof scanHits);
  scanSweep = 0;
  scanTarget = sweeps;
  scanDone = false;
  scanForTest = false;
  mode = SCAN;
}

static void cmdScan() {
  idleAll();
  if (!needModule()) return;
  startScan(SCAN_SWEEPS);
  stamp();
  out.printf("Scanning channels 0-125 (2400-2525 MHz), %d sweeps, about 11 s. Press the Blum switch now.\n", SCAN_SWEEPS);
  endLine();
}

static bool isBlumChannel(int ch) { return cab::channelIndex((uint8_t)ch) >= 0; }

static void scanReport() {
  stamp();
  out.printf("Scan done. Channels with a signal stronger than about -64 dBm (count out of %d sweeps):\n", scanTarget);
  int shown = 0;
  for (int ch = 0; ch < 126; ch++) {
    if (!scanHits[ch]) continue;
    out.printf("  ch %3d  %4d MHz  %3u  ", ch, 2400 + ch, scanHits[ch]);
    for (int k = 0; k < scanHits[ch] && k < 50; k += 2) out.print('#');
    if (isBlumChannel(ch)) out.print("   <- Blum channel");
    out.println();
    shown++;
  }
  if (!shown) out.println("  none");
  out.printf("This board's own Wi-Fi shows around ch %d-%d. Your home Wi-Fi shows as another wide block.\n",
             wifiChannel ? 2407 + 5 * wifiChannel - 11 - 2400 : 61, wifiChannel ? 2407 + 5 * wifiChannel + 11 - 2400 : 83);
  endLine();
}

static void testScanDone();   // the cabinet test continues after its surroundings scan

static void scanStep() {
  RF24 *r = listener();
  for (int ch = 0; ch < 126; ch++) {
    r->setChannel(ch);
    r->startListening();
    delayMicroseconds(130);
    r->stopListening();
    if (r->testRPD()) scanHits[ch]++;
  }
  if (++scanSweep >= scanTarget) {
    scanDone = true;
    if (scanForTest) { scanForTest = false; testScanDone(); return; }
    idleAll();
    scanReport();
  }
}

// ---------- watch: hop between Blum's channels, report any signal ----------
// Uses only the chip's received-power detector (stronger than about -64 dBm),
// so it works whatever the frame format and whatever the clone does with it.
// It catches long transmissions well and short single frames only sometimes:
// the cabinet test relies on frames first and on this detector second.

static void cmdWatch() {
  idleAll();
  if (!needModule()) return;
  RF24 *r = listener();
  fresh(*r);
  r->setAutoAck(false);
  r->stopListening();
  watchSince = watchWindowStart = millis();
  watchEvents = 0;
  for (int i = 0; i < cab::NCH; i++) { watchCount[i] = 0; watchLastHit[i] = 0; watchThreshold[i] = 1; }
  mode = WATCH;
  stamp();
  out.println("Watch: learning the background on channels 4, 10 and 52 for 5 s. Do not press the switch yet.");
  endLine();
}

static void watchStep() {
  RF24 *r = listener();
  for (int k = 0; k < 30; k++) {          // about 12 ms per call
    for (int i = 0; i < cab::NCH; i++) {
      r->setChannel(cab::CHANNELS[i]);
      r->startListening();
      delayMicroseconds(130);
      r->stopListening();
      if (r->testRPD()) watchCount[i]++;
    }
  }
  uint32_t now = millis();
  if (now - watchWindowStart < 250) return;
  bool learning = now - watchSince < WATCH_LEARN_MS;
  for (int i = 0; i < cab::NCH; i++) {
    uint16_t n = watchCount[i];
    watchCount[i] = 0;
    if (learning) {
      // Background: a burst must beat the busiest quiet window seen while learning.
      if (n + 1 > watchThreshold[i]) watchThreshold[i] = n + 1;
      continue;
    }
    if (n < watchThreshold[i]) continue;
    if (now - watchLastHit[i] > 1000) {   // a new burst after 1 s of quiet
      stamp();
      out.printf("signal on ch %u (%u MHz), %u samples (background up to %u)\n", cab::CHANNELS[i],
                 2400 + cab::CHANNELS[i], n, watchThreshold[i] - 1);
      endLine();
      watchEvents++;
      flashFrameUntil = now + 150;
    }
    watchLastHit[i] = now;
  }
  if (learning && now - watchSince + 250 >= WATCH_LEARN_MS) {
    stamp();
    out.printf("Watching. Background: up to %u samples on ch 4, %u on ch 10, %u on ch 52 per 250 ms. "
               "Press the Blum switch now.\n", watchThreshold[0] - 1, watchThreshold[1] - 1, watchThreshold[2] - 1);
    endLine();
  }
  watchWindowStart = now;
}

// ---------- cabinet test state (the steps are listed further down) ----------

static void wifiStart();
static void wifiStop();

enum { S_CHECK, S_QUIET, S_HOP, S_BEST, S_2M, S_NOWIFI, S_PUSH, S_SUMMARY, S_COUNT };
enum { T_CHECK, T_L4, T_L52, T_PUSH, T_PROBE, T_REPLAY, T_SUMMARY, T_COUNT };
enum { U_CHECK, U_ROUND1, U_SUMMARY = U_ROUND1 + rep::N_ROUNDS, U_COUNT };
static const int MAX_STEPS = S_COUNT;
static_assert(T_COUNT <= MAX_STEPS && U_COUNT <= MAX_STEPS, "the per-step arrays hold every test");

bool testOn = false, testDone = false;
TestId testId = TEST_CABINET;     // the running (or last) test
static const char *testName() {
  return testId == TEST_REPEAT ? "repeat" : (testId == TEST_TALK ? "talk" : "cabinet");
}
const cab::StepDef *stepList = nullptr;
int stepCount = 0;
int testStep = -1;
uint32_t stepStartMs = 0;
const cab::StepDef *curDef = nullptr;
bool prompted[cab::MAX_PROMPTS];
cab::StepStats st;
uint16_t timeline[cab::NCH][200];   // detector events per 250 ms window, this step

// Results kept for the summary.
bool checkModuleOk = false, slowSpi = false, rate2ok = false;
uint16_t spiErr = 0;
int envLowPct = 0, envHighPct = 0;
double quietRate[cab::NCH];
double quietCapsPerSec = 0;
uint32_t quietBlum = 0, quietOther = 0;
int bestIdx = 0;
bool best2M = false;
bool stepRan[MAX_STEPS], stepSkipped[MAX_STEPS], skippedByHand[MAX_STEPS];
uint8_t energyMask[MAX_STEPS][cab::MAX_PROMPTS];    // channels with a clear signal after each prompt
uint16_t framesNear[MAX_STEPS][cab::MAX_PROMPTS];   // frames of any address after each prompt
uint16_t emptyNear[MAX_STEPS][cab::MAX_PROMPTS];    // of those: empty Blum frames (acknowledgements)
// Switch presses per channel: how many were listened to, how many the detector saw.
int switchPrompts[cab::NCH], switchSignals[cab::NCH];
uint32_t quietListenMs = 0;   // when the quiet step started listening (raw captures kept for 10 s)
uint32_t foundBlum = 0, foundBlumNear = 0, foundAcks = 0, foundNoAck = 0;
uint32_t foundByRate[2], foundByCh[cab::NCH];
uint8_t foundAddr[5];
bool foundHaveAddr = false;
uint16_t foundTypes[8];   // 0x100 | message type for the switch's frames, else the command byte
int foundNTypes = 0;
int movedYes = 0, movedNo = 0;
String summaryText;

static bool framesFound() { return foundBlum > 0 || book.repeated() > 0; }

// Talk test results.
static const int MAX_HEARD = 96;
talk::Heard heard[MAX_HEARD];     // every frame exact listening decoded in the talk test
int nHeard = 0;
uint32_t heardDropped = 0;
struct ExactCount {
  uint16_t whole, cut, damaged, empty, sw0A, sw0B, other;
  uint16_t byPipe[6];
  uint16_t nearPrompt[cab::MAX_PROMPTS];   // whole frames after each prompt
  uint16_t emptyNearPrompt[cab::MAX_PROMPTS];
};
ExactCount exCount[MAX_STEPS];

// Acknowledgement check: one-byte frames to addresses where the drive may
// listen, each sent until acknowledged or PROBE_BUDGET_MS have passed,
// cycling over channels 4, 52 and 10.
struct ProbeAddr {
  const char *name;
  uint32_t id;
  uint8_t last;
};
static const ProbeAddr PROBE_ADDRS[] = {
    {"link, pipe 01 (the switch's frames go here)", talk::LINK_ID, 0x01},
    {"link, pipe 02", talk::LINK_ID, 0x02},
    {"FC 0B 48, pipe 01 (named in the switch's frame)", talk::NAMED_ID, 0x01},
    {"FC 0B 48, pipe 02", talk::NAMED_ID, 0x02},
    {"F4 DC 92, pipe 01 (the switch's own number)", talk::SWITCH_ID, 0x01},
};
static const int N_PROBE = sizeof PROBE_ADDRS / sizeof PROBE_ADDRS[0];
static const int PROBE_ROUNDS = 4;            // low, high, low, high power
static const uint32_t PROBE_BUDGET_MS = 120;
static const uint8_t TX_ORDER[cab::NCH] = {4, 52, 10};
struct ProbeCell {
  uint16_t rounds, acked, tries, arcSum, faults;
  uint16_t ackByCh[cab::NCH];
  uint8_t ackLen;              // payload of the last acknowledgement that carried one
  uint8_t ackPayload[32];
};
ProbeCell probe[N_PROBE][2];   // [address][0: low power, 1: high power]

// The last send that did not finish: the module's registers right after it
// (RF24 encodeRadioDetails() layout), whether the status read FF, and every
// such fault in this test or txtest by cause (talk::TxFault).
uint8_t txFaultRegs[talk::REG_IMAGE_LEN];
bool txFaultAllOnes = false;
uint16_t txFaultKinds[talk::TXF_COUNT];

// txtest: how often the module fails to finish a send, by the way it is started.
static const int TXT_WAYS = 4, TXT_GROUPS = 20, TXT_FRAMES = 12, TXT_SHOWN = 6;
static const char *const TXT_WAY_NAME[TXT_WAYS] = {
    "old way (status cleared at every look, as up to af13a2d)", "fresh start for each group, low power",
    "fresh start for each group, high power", "no restart between groups"};
bool txtOn = false, txtWifiWas = false, txtNoWifi = false;
int txtWay = 0, txtGroup = 0, txtShown = 0;
uint16_t txtFrames[TXT_WAYS], txtStarts[TXT_WAYS], txtFirst[TXT_WAYS], txtLater[TXT_WAYS];
uint16_t txtKinds[TXT_WAYS][talk::TXF_COUNT];
int probeRound = 0, probeAddrNext = 0;
uint32_t probeNextMs = 0;

// Replay of "close": the switch's recorded frames, sent once the user confirms.
static const uint32_t R_OPEN_MS = 16000, R_GATE_MS = 90000, R_ASK_MS = 30000, R_END_MS = 12000;
ReplayState rState = R_OPEN;
uint32_t rStateMs = 0;
bool rConfirm = false;
talk::Replay plan;
bool replayPlanned = false, replaySent = false, replayTimedOut = false, replaySkipped = false;
int replayMoved = -1;          // what the user reported after sending: 1 moved, 0 not, -1 nothing
bool replayHeardOpen = false;  // the switch was heard during this step's open prompt
SendResult rShort, rLong;

// The repeat test: rounds of legs (repeat.h), one step per round.
static const uint32_t Q_PROMPT_MS = 5000;      // from the start of a leg to its prompt
static const uint32_t Q_NO_PRESS_MS = 20000;   // no press heard this long after the prompt: go on
static const uint32_t Q_MOVE_MS = 6000;        // the flap's own time, after a press was heard
static const uint32_t Q_SEND_MS = 700, Q_AFTER_MS = 1500, Q_ASK_MS = 40000;
static const uint32_t Q_END_MS = 3000, Q_END_CLOSE_MS = 15000;
static const uint32_t STATE_BUDGET_MS = 200, ROUND_BUDGET_MS = 250;
RoundState qState = Q_PRESS;
uint32_t qStateMs = 0;
int qLeg = 0;
bool qPrompted = false, qConfirm = false;
bool qLastHeard = false;       // the last press asked for was heard
uint32_t qHeardMs = 0;
int qAsked = 0, qAskedHeard = 0;   // presses asked for (and confirmed by a send after them), and heard
int qAskedNow = 0, qHeardNow = 0;  // the same since the last send, not confirmed yet
int qMoved = -1;               // the answer to the last send
bool qFlapOpen = false;        // where the flap is, by the user's own word
bool qTimedOut = false, qNotSent = false, qFresh = false;
bool qAck = false, qHigh = false;  // the drive answered the state question; at high power only
rep::Sent sentLog[rep::N_ROUNDS * 2];
int nSent = 0;
rep::Sample samples[rep::MAX_SAMPLES];
int nSamples = 0;

// Which prompt window the present moment falls in, or -1 (also outside the test).
static int testPrompt() {
  if (!testOn || !curDef) return -1;
  return cab::nearPrompt(millis() - stepStartMs, curDef->promptSec, curDef->nPrompts);
}

static cab::Win *testWin(int c) {
  if (!testOn || !curDef || c < 0) return nullptr;
  int p = testPrompt();
  return p >= 0 ? &st.near[p][c] : &st.away[c];
}

// The step number stored with each raw capture: 1-7 in the cabinet test,
// 11-16 in the talk test, 21-25 in the repeat test, 0 outside a test.
static uint8_t stepTag() { return testOn ? (uint8_t)((int)testId * 10 + testStep + 1) : 0; }

// What a frame on a Blum address is, as far as known: one of the switch's
// messages, a drive command as Port-Net's library names them, or an empty
// frame (an acknowledgement). n payload bytes are at hand, len on air.
static void printBlumKind(const uint8_t *p, int n, int len) {
  if (len == 0) {
    out.print("  <- empty (an acknowledgement)");
    return;
  }
  if (n >= 5 && p[4] == 0x02) {
    out.printf("  <- switch message 0x%02X", p[3]);
    if (p[3] == 0x0B && n >= 13) out.printf(", byte 12 = 0x%02X", p[12]);
    return;
  }
  if (n >= 6 && p[4] == 0x01) {
    const char *t = blumType(p[5]);
    if (t) out.printf("  <- drive command: %s", t);
    else out.printf("  <- drive command 0x%02X", p[5]);
    if (p[5] == 0x26 && n >= 13) out.printf(", byte 12 = 0x%02X", p[12]);
  }
}

// ---------- listen (sniff): promiscuous ESB capture ----------
// The chip is set to a 2-byte address with its own CRC off, so it hands over
// 32 raw bytes whenever those two bytes go by, and esb::decode() keeps the
// captures that hold a frame with a valid CRC-16. Three pipes:
//   pipe 0, on air 00 AA: the noise and preamble in front of any frame
//          (Travis Goodspeed's method, 2011); catches every address.
//   pipe 1, on air AA DD: the preamble and the first byte of a Blum address;
//          does not depend on what the transmitter sends before its preamble.
//   pipe 2, on air AA 00: pipe 0 again, for a chip that sends the low byte first.
// The chip sends the address high byte first (nRF24L01+ datasheet; MouseJack
// research), so the register value 0xAADD goes on air as AA, then DD. Pipe 2
// shares pipe 1's high byte, as the chip requires.

static bool setupListen(RF24 &r, uint8_t ch, bool twoM) {
  if (!fresh(r)) return false;
  r.setDataRate(twoM ? RF24_2MBPS : RF24_1MBPS);
  r.setAutoAck(false);
  r.disableDynamicPayloads();
  r.disableCRC();
  r.setPayloadSize(32);
  r.setAddressWidth(2);
  const uint8_t p0[2] = {0xAA, 0x00};   // register 0x00AA (RF24 takes the low byte first)
  const uint8_t p1[2] = {0xDD, 0xAA};   // register 0xAADD
  const uint8_t p2[1] = {0x00};         // register 0xAA00, high byte from pipe 1
  r.openReadingPipe(0, p0);
  r.openReadingPipe(1, p1);
  r.openReadingPipe(2, p2);
  r.setChannel(ch);
  r.startListening();
  return true;
}

static void beginListen(bool hop, uint8_t ch, bool twoM) {
  RF24 *r = listener();
  listenHop = hop;
  listen2M = twoM;
  listenIdx = 0;
  listenCh = hop ? cab::CHANNELS[0] : ch;
  setupListen(*r, listenCh, twoM);
  uint32_t now = micros();
  settleUntilUs = now + RX_SETTLE_US;
  hopAtUs = now + HOP_DWELL_US;
  rpdLast = false;
  listenRaw = listenFrames = 0;
  listenSince = lastReport = lastHealthMs = millis();
  mode = LISTEN;
}

static void noteBlumFrame(const esb::Frame &f, int c, bool near) {
  foundBlum++;
  if (near) foundBlumNear++;
  foundByRate[listen2M ? 1 : 0]++;
  if (c >= 0) foundByCh[c]++;
  if (f.len == 0) foundAcks++;
  if (f.noAck) foundNoAck++;
  if (f.len > 0 && !foundHaveAddr) {
    memcpy(foundAddr, f.addr, 5);
    foundHaveAddr = true;
  }
  // The switch's frames carry 0x02 at byte 4 and their type at byte 3;
  // Port-Net's drive-to-drive frames carry 0x01 at byte 4 and the command at byte 5.
  int t = -1;
  if (f.len >= 5 && f.payload[4] == 0x02) t = 0x100 | f.payload[3];
  else if (f.len >= 6 && f.payload[4] == 0x01) t = f.payload[5];
  if (t >= 0) {
    bool known = false;
    for (int i = 0; i < foundNTypes; i++) known |= foundTypes[i] == t;
    if (!known && foundNTypes < 8) foundTypes[foundNTypes++] = (uint16_t)t;
  }
}

static void handleCapture(const uint8_t *raw, uint8_t pipe, bool rpd) {
  listenRaw++;
  if (testOn && pipe < 3) st.captures[pipe]++;
  // In the test, raw captures are kept around the prompts and for the first
  // 10 s of quiet listening: the rest is noise and would fill the flash.
  bool keep = !testOn || testPrompt() >= 0 ||
              (curDef && curDef->kind == cab::STEP_QUIET && millis() - quietListenMs < 10000);
  if (keep)
    rawAppend(raw, 32, listenCh, (listen2M ? 0x80 : 0) | (rpd ? 0x40 : 0) | (pipe & 3), stepTag(), 0);
  esb::Frame f;
  bool ok;
  if (pipe == 1) {
    uint8_t buf[33];
    buf[0] = 0xDD;               // the byte the address match consumed
    memcpy(buf + 1, raw, 32);
    ok = esb::decode(buf, 33, f, 5, 0, 0xDD);
  } else {
    ok = esb::decode(raw, 32, f, 5, 16, -1);
  }
  if (!ok) return;
  bool blum = f.addr[0] == 0xDD;
  int c = cab::channelIndex(listenCh);
  int p = testPrompt();
  bool plain = !blum && cab::plainAddress(f.addr);
  int slot = blum || plain ? -1 : book.note(f.addr, p >= 0 ? testStep * 2 + p : -1);
  cab::Win *w = testWin(c);
  if (w) {
    if (blum) w->blum++;
    else if (slot >= 0 && book.windows(slot) >= 2) w->other++;   // see cab::AddrBook
  }
  if (blum) noteBlumFrame(f, c, p >= 0);
  if (blum && f.len == 0 && testOn && p >= 0) emptyNear[testStep][p]++;
  if (!blum && !sniffAny && !testOn) return;
  listenFrames++;
  flashFrameUntil = millis() + 150;
  stamp();
  out.printf("ch %u %s p%u  ", listenCh, listen2M ? "2M" : "1M", pipe);
  printHex(f.addr, 5);
  out.printf("  pid %u  %s  len %2u", f.pid, f.noAck ? "no-ack" : "ack-req", f.len);
  if (f.len) { out.print("  "); printHex(f.payload, f.len); }
  if (blum) printBlumKind(f.payload, f.len, f.len);
  if (plain) out.print("  <- noise-like address, ignored");
  else if (!blum)
    out.printf("  <- other address, seen %u time%s, after %d different press%s%s", book.count[slot],
               book.count[slot] == 1 ? "" : "s", book.windows(slot), book.windows(slot) == 1 ? "" : "es",
               book.windows(slot) < 2 ? " (noise makes one now and then; it counts after two presses)" : "");
  if (p >= 0) out.printf("  [press %d]", p + 1);
  out.println();
  endLine();
}

static void drainFifo(RF24 *r) {
  uint8_t pipe = 0;
  uint8_t raw[32];
  for (int guard = 0; guard < 6 && r->available(&pipe); guard++) {
    r->read(raw, 32);
    handleCapture(raw, pipe, rpdLast);
  }
}

// Hops with CE only: the chip stays in receive mode, so a hop costs one
// register write and 130 us of settling instead of a full stop and start.
static void hopNext(RF24 *r) {
  drainFifo(r);                // captures still in the FIFO belong to the old channel
  listenIdx = (listenIdx + 1) % cab::NCH;
  listenCh = cab::CHANNELS[listenIdx];
  uint8_t ce = listenerCe();
  digitalWrite(ce, LOW);
  r->setChannel(listenCh);
  digitalWrite(ce, HIGH);
  uint32_t now = micros();
  settleUntilUs = now + RX_SETTLE_US;
  hopAtUs = now + HOP_DWELL_US;
  rpdLast = false;
}

// About 5 ms of listening per call; loop() serves the page in between.
static void listenStep() {
  RF24 *r = listener();
  uint32_t start = micros();
  lastAcctUs = start;
  while (micros() - start < 5000) {
    drainFifo(r);
    uint32_t now = micros();
    if ((int32_t)(now - settleUntilUs) >= 0) {
      int c = cab::channelIndex(listenCh);
      cab::Win *w = testWin(c);
      if (w) w->dwellUs += now - lastAcctUs;
      bool rpd = r->testRPD();
      if (rpd && !rpdLast && w) {
        w->events++;
        uint32_t slot = (millis() - stepStartMs) / 250;
        if (slot < 200) timeline[c][slot]++;
      }
      rpdLast = rpd;
    }
    lastAcctUs = now;
    if (listenHop && (int32_t)(now - hopAtUs) >= 0) hopNext(r);
  }
  if (!testOn && millis() - lastReport > 30000) {
    lastReport = millis();
    stamp();
    out.printf("still sniffing: %lu raw captures, %lu frames\n", (unsigned long)listenRaw, (unsigned long)listenFrames);
    endLine();
  }
}

static void cmdSniff(bool hop, uint8_t ch, bool twoM) {
  idleAll();
  if (!needModule()) return;
  beginListen(hop, ch, twoM);
  stamp();
  if (hop) out.printf("Sniffing channels 4, 10 and 52 (hopping) at %s", twoM ? "2 Mbps" : "1 Mbps");
  else out.printf("Sniffing channel %u (%u MHz) at %s", ch, 2400 + ch, twoM ? "2 Mbps" : "1 Mbps");
  out.printf("%s. Press the Blum switch.\n", sniffAny ? ", all addresses" : "");
  endLine();
}

// ---------- exact listening: Blum's own addresses, whole frames ----------
// The talk test listens only to the addresses the switch and drive use, with
// a 5-byte address match, so every capture is a real frame and starts at its
// first payload bit. The chip's own CRC check stays off (the CRC is checked
// here) and so does its auto-acknowledge: the board never answers anything.
// Pipes 1-5: DD 51 A7 F3 01, 02, 00, 03, 04. Pipe 0: one more address.

static bool setupExact(RF24 &r, uint8_t ch, const uint8_t extra[5]) {
  if (!fresh(r)) return false;
  r.setAutoAck(false);
  r.disableDynamicPayloads();
  r.disableCRC();
  r.setAddressWidth(5);
  r.setPayloadSize(talk::WIDTH);
  for (int pipe = 0; pipe < 6; pipe++) {
    uint8_t air[5], reg[5];
    talk::pipeAddr(extra, pipe, air);
    talk::toRegister(air, reg);
    r.openReadingPipe(pipe, reg);   // pipes 2-5: RF24 writes reg[0] only, the last byte on air
  }
  r.setChannel(ch);
  r.startListening();
  return true;
}

static void beginExact(uint8_t ch, const uint8_t extra[5]) {
  RF24 *r = listener();
  exactCh = ch;
  memcpy(exactExtra, extra, 5);
  setupExact(*r, ch, extra);
  exactFrames = exactDamaged = 0;
  listenSince = lastReport = lastHealthMs = millis();
  mode = EXACT;
}

// Counts the switch's presses; the repeat test also waits for them.
static void roundPressHeard();
static void notePress(const talk::Heard &h) {
  static const uint8_t ID[3] = {(uint8_t)(talk::SWITCH_ID >> 16), (uint8_t)(talk::SWITCH_ID >> 8), (uint8_t)talk::SWITCH_ID};
  if (h.pipe != 1 || talk::kindOf(h) != talk::K_SWITCH || memcmp(h.payload, ID, 3) != 0) return;
  bool isNew = presses.note(h);
  if (h.full && h.len == 14)
    out.printf("    press counter %02X, held %u ms, battery %u mV; so far %u presses heard, %u missed\n", h.payload[11],
               rep::heldMs(h.payload), rep::batteryMv(h.payload), presses.heard, presses.missed);
  if (isNew && testOn) roundPressHeard();
}

static void handleExact(const uint8_t *raw, uint8_t pipe) {
  if (pipe > 5) return;
  uint8_t addr[5];
  talk::pipeAddr(exactExtra, pipe, addr);
  rawAppend(raw, talk::WIDTH, exactCh, (uint8_t)(0x20 | pipe), stepTag(), talk::WIDTH);
  talk::Heard h;
  memset(&h, 0, sizeof h);
  int d = talk::decodeExact(addr, raw, talk::WIDTH, h);
  ExactCount *ec = testOn ? &exCount[testStep] : nullptr;
  if (d == talk::NOT_A_FRAME) {   // the address matched, the CRC did not: a damaged frame
    exactDamaged++;
    if (ec) ec->damaged++;
    return;
  }
  int p = testPrompt();
  h.ms = millis();
  h.ch = exactCh;
  h.pipe = pipe;
  h.step = (int8_t)(testOn ? testStep : -1);
  h.prompt = (int8_t)p;
  h.closePress = p >= 0 && curDef->promptKind[p] == cab::PROMPT_CLOSE;
  exactFrames++;
  if (ec) {
    if (!h.full) ec->cut++;   // longer than the capture, or a damaged length field: not counted as heard
    else {
      ec->byPipe[pipe]++;
      ec->whole++;
      int type = talk::switchType(h);
      if (h.len == 0) ec->empty++;
      else if (type == 0x0A) ec->sw0A++;
      else if (type == 0x0B) ec->sw0B++;
      else ec->other++;
      if (p >= 0) {
        ec->nearPrompt[p]++;
        if (h.len == 0) ec->emptyNearPrompt[p]++;
      }
    }
  }
  if (testOn && testId != TEST_CABINET) {
    if (nHeard < MAX_HEARD) heard[nHeard++] = h;
    else heardDropped++;
    if (curDef->kind == cab::STEP_REPLAY && p == 0 && talk::kindOf(h) == talk::K_SWITCH) replayHeardOpen = true;
  }
  flashFrameUntil = millis() + 150;
  stamp();
  out.printf("ch %u x%u  ", exactCh, pipe);
  printHex(addr, 5);
  out.printf("  pid %u  %s  len %2u", h.pid, h.noAck ? "no-ack" : "ack-req", h.len);
  if (h.n) {
    out.print("  ");
    printHex(h.payload, h.n);
  }
  if (!h.full) out.printf("  (cut: %u of %u bytes captured, CRC not checked)", h.n, h.len);
  printBlumKind(h.payload, h.n, h.len);
  if (p >= 0) out.printf("  [press %d]", p + 1);
  out.println();
  if (countOn || (testOn && testId == TEST_REPEAT)) notePress(h);
  endLine();
}

// About 5 ms of listening per call; loop() serves the page in between.
static void exactStep() {
  RF24 *r = listener();
  uint32_t start = micros();
  while (micros() - start < 5000) {
    uint8_t pipe = 0;
    uint8_t raw[32];
    for (int guard = 0; guard < 6 && r->available(&pipe); guard++) {
      r->read(raw, talk::WIDTH);
      handleExact(raw, pipe);
    }
  }
  if (!testOn && !countOn && millis() - lastReport > 30000) {
    lastReport = millis();
    stamp();
    out.printf("still listening on channel %u: %lu frames, %lu damaged\n", exactCh, (unsigned long)exactFrames,
               (unsigned long)exactDamaged);
    endLine();
  }
}

static void cmdExact(uint8_t ch) {
  idleAll();
  if (!needModule()) return;
  uint8_t extra[5];
  talk::addrFromId(talk::SWITCH_ID, 1, extra);
  beginExact(ch, extra);
  stamp();
  out.printf("Listening on channel %u (%u MHz) to DD 51 A7 F3 01, 02, 00, 03, 04 and DD 92 DC F4 01 only. "
             "The board never answers. Press the Blum switch.\n", ch, 2400 + ch);
  endLine();
}

// ---------- count: the switch's presses, over hours ----------
// Exact listening on one channel. Byte 11 of the switch's 14-byte frame goes
// up by one per press, so a jump shows how many presses were not heard, with
// nobody watching.

static void countReport() {
  uint32_t min = (millis() - countSince) / 60000;
  stamp();
  out.printf("Presses counted on channel %u in %lu h %02lu min: %u heard (%u whole, %u by the 7-byte frame only, %u by "
             "the 14-byte frame only), %u missed by the switch's own counter.\n", exactCh, (unsigned long)(min / 60),
             (unsigned long)(min % 60), presses.heard, presses.whole, presses.shortOnly(), presses.longOnly,
             presses.missed);
  if (presses.jumps) out.printf("  (the counter jumped %u time(s): a new battery in the switch?)\n", presses.jumps);
  endLine();
}

static void cmdCount(uint8_t ch) {
  idleAll();
  if (!needModule()) return;
  uint8_t extra[5];
  talk::addrFromId(talk::SWITCH_ID, 1, extra);
  beginExact(ch, extra);
  presses.clear();
  countSince = millis();
  countOn = true;
  stamp();
  out.printf("Counting the switch's presses on channel %u. The board only listens. Use the flap as usual, for hours if "
             "you like, then tap Stop.\n", ch);
  endLine();
}

// ---------- module health ----------
// While listening: the channel and data-rate registers must read back what was
// written. While idle: a written channel must read back. A mismatch means a
// loose wire or a supply dip; the module is restarted and the event recorded.

static void healthCheck(uint32_t now) {
  static uint32_t lastIdle = 0;
  if (mode == LISTEN || mode == EXACT) {
    if (now - lastHealthMs < 1000) return;
    lastHealthMs = now;
    RF24 *r = listener();
    uint8_t ch = r->getChannel();
    rf24_datarate_e dr = r->getDataRate();
    uint8_t wantCh = mode == LISTEN ? listenCh : exactCh;
    bool want2M = mode == LISTEN && listen2M;
    if (ch == wantCh && dr == (want2M ? RF24_2MBPS : RF24_1MBPS)) return;
    moduleFaults++;
    stamp();
    out.printf("MODULE FAULT: channel register reads %u (expected %u). A loose wire or a supply dip. "
               "Restarting the module.\n", ch, wantCh);
    endLine();
    bool ok = mode == LISTEN ? setupListen(*r, listenCh, listen2M) : setupExact(*r, exactCh, exactExtra);
    if (!ok) {
      stamp();
      out.println("The module does not answer any more.");
      endLine();
    }
    settleUntilUs = micros() + RX_SETTLE_US;
    hopAtUs = micros() + HOP_DWELL_US;
  } else if (mode == IDLE) {
    if (txtOn || now - lastIdle < 5000) return;
    lastIdle = now;
    modA->setChannel(77);
    bool ok = modA->getChannel() == 77;
    if (ok == okA) return;
    if (ok) ok = fresh(*modA);
    okA = ok;
    if (ok) modA->powerDown();
    stamp();
    out.println(ok ? "Module A answers again." : "MODULE A STOPPED ANSWERING: a loose wire or no 3.3 V.");
    endLine();
  }
}

static void heartbeat(uint32_t now) {
  static uint32_t last = 0;
  if (!testOn && mode != LISTEN && mode != EXACT) { last = now; return; }
  if (now - last < (countOn ? 3600000UL : 60000UL)) return;   // hourly while counting: the log must last for days
  last = now;
  if (countOn) countReport();
  stamp();
  out.printf("alive: free memory %u KB, module faults %lu, raw captures %u KB, phones on Wi-Fi %d\n",
             (unsigned)(ESP.getFreeHeap() / 1024), (unsigned long)moduleFaults,
             (unsigned)((rawBytes + rawLen) / 1024), wifiOn ? (int)WiFi.softAPgetStationNum() : -1);
  endLine();
}

// ---------- the cabinet test ----------
// Every step records what it heard near each prompt and away from it; the
// summary turns that into a verdict. Steps that only help when nothing was
// found yet are skipped once frames are found. At most 10 flap moves, the
// limit Blum gives for its drive (10 per 10 minutes).

static const cab::StepDef STEPS[S_COUNT] = {
  {"Check the module and the board",
   "Nothing to do. The board checks the radio module, its wiring and its own supply.",
   cab::STEP_CHECK, cab::RUN_ALWAYS, cab::CH_HOP, cab::RATE_1M, false, 3, 0, {0, 0}, {0, 0}, {nullptr, nullptr}},
  {"Quiet: learn the background",
   "Do not touch the switch or the flap. The board measures what it hears without Blum: "
   "first all channels, then Blum's channels 4, 10 and 52.",
   cab::STEP_QUIET, cab::RUN_ALWAYS, cab::CH_HOP, cab::RATE_1M, false, 25, 0, {0, 0}, {0, 0}, {nullptr, nullptr}},
  {"Switch on channels 4, 10 and 52",
   "Press the switch each time the screen says so. The board hops over Blum's three channels.",
   cab::STEP_LISTEN, cab::RUN_ALWAYS, cab::CH_HOP, cab::RATE_1M, false, 40, 2, {6, 24},
   {cab::PROMPT_SWITCH, cab::PROMPT_CLOSE}, {"Press the switch (the flap opens)", "Press the switch (the flap closes)"}},
  {"Switch on the busiest channel",
   "Same again. The board now stays on the channel where the switch showed up, to catch every frame.",
   cab::STEP_LISTEN, cab::RUN_ALWAYS, cab::CH_BEST, cab::RATE_1M, false, 40, 2, {6, 24},
   {cab::PROMPT_SWITCH, cab::PROMPT_CLOSE}, {"Press the switch (the flap opens)", "Press the switch (the flap closes)"}},
  {"Switch at 2 Mbps",
   "No frame was found at 1 Mbps, so the board now listens at the faster data rate.",
   cab::STEP_LISTEN, cab::RUN_IF_NO_FRAMES, cab::CH_HOP, cab::RATE_2M, false, 40, 2, {6, 24},
   {cab::PROMPT_SWITCH, cab::PROMPT_CLOSE}, {"Press the switch (the flap opens)", "Press the switch (the flap closes)"}},
  {"Switch with the board's Wi-Fi off",
   "Still no frame. In 6 s the board turns its Wi-Fi off until the end of this step. This page then "
   "keeps counting down and beeping on its own, and the board's LED turns green when to press. "
   "The page reconnects by itself.",
   cab::STEP_LISTEN, cab::RUN_IF_NO_FRAMES, cab::CH_HOP, cab::RATE_1M, true, 46, 2, {12, 30},
   {cab::PROMPT_SWITCH, cab::PROMPT_CLOSE}, {"Press the switch (the flap opens)", "Press the switch (the flap closes)"}},
  {"Push on the front",
   "Does the drive transmit when the flap is pushed open? Push the front when told, then close the flap with the switch.",
   cab::STEP_LISTEN, cab::RUN_ALWAYS, cab::CH_HOP, cab::RATE_BEST, false, 40, 2, {6, 24},
   {cab::PROMPT_FRONT, cab::PROMPT_CLOSE}, {"Push the front (the flap opens)", "Press the switch (the flap closes)"}},
  {"Summary", "The result is below. Everything stays recorded on the board.",
   cab::STEP_SUMMARY, cab::RUN_ALWAYS, cab::CH_HOP, cab::RATE_1M, false, 0, 0, {0, 0}, {0, 0}, {nullptr, nullptr}},
};

// The talk test: listen to Blum's own addresses, ask the drive for an
// acknowledgement, then replay the switch's "close" once the user confirms.
// 8 flap moves: open and close in each listening step and in the replay step.
static const cab::StepDef TALK[T_COUNT] = {
  {"Check the module and the board",
   "Nothing to do. The board checks the radio module, its wiring and its own supply.",
   cab::STEP_CHECK, cab::RUN_ALWAYS, cab::CH_HOP, cab::RATE_1M, false, 3, 0, {0, 0}, {0, 0}, {nullptr, nullptr}},
  {"Listen on channel 4",
   "Press the switch each time the screen says so. The board listens only to Blum's own addresses on channel 4 "
   "and records every frame and every acknowledgement whole. It never answers.",
   cab::STEP_EXACT, cab::RUN_ALWAYS, cab::CH_BEST, cab::RATE_1M, false, 34, 2, {6, 20},
   {cab::PROMPT_SWITCH, cab::PROMPT_CLOSE}, {"Press the switch (the flap opens)", "Press the switch (the flap closes)"}},
  {"Listen on channel 52",
   "Same again on channel 52, the other channel the switch used in the first test.",
   cab::STEP_EXACT, cab::RUN_ALWAYS, cab::CH_BEST, cab::RATE_1M, false, 34, 2, {6, 20},
   {cab::PROMPT_SWITCH, cab::PROMPT_CLOSE}, {"Press the switch (the flap opens)", "Press the switch (the flap closes)"}},
  {"Push on the front",
   "Push the front when told (the flap opens), then close it with the switch. The board listens on channel 52, "
   "where one frame showed up after a push in the first test.",
   cab::STEP_EXACT, cab::RUN_ALWAYS, cab::CH_BEST, cab::RATE_1M, false, 34, 2, {6, 20},
   {cab::PROMPT_FRONT, cab::PROMPT_CLOSE}, {"Push the front (the flap opens)", "Press the switch (the flap closes)"}},
  {"Ask the drive for an acknowledgement",
   "Nothing to press, keep away from the flap. The board sends one-byte frames that carry no Blum command to the "
   "drive's addresses and counts the acknowledgements: this shows whether this module can talk to the drive. If "
   "the flap moves anyway, tap The flap moved.",
   cab::STEP_PROBE, cab::RUN_ALWAYS, cab::CH_HOP, cab::RATE_1M, false, 12, 0, {0, 0}, {0, 0}, {nullptr, nullptr}},
  {"Replay \"close\"",
   "Open the flap with the switch when the screen says so. The board then asks you before it sends the switch's "
   "recorded close message.",
   cab::STEP_REPLAY, cab::RUN_ALWAYS, cab::CH_BEST, cab::RATE_1M, false, 0, 1, {6, 0},
   {cab::PROMPT_SWITCH, cab::PROMPT_SWITCH}, {"Press the switch (the flap opens)", nullptr}},
  {"Summary", "The result is below. Everything stays recorded on the board.",
   cab::STEP_SUMMARY, cab::RUN_ALWAYS, cab::CH_HOP, cab::RATE_1M, false, 0, 0, {0, 0}, {0, 0}, {nullptr, nullptr}},
};

// The repeat test: the switch's "close" of 27.12.2026 again and again, with
// real presses in between, once on a closed flap. At most 10 flap moves.
#define ROUND_STEP(title, text) \
  {title, text, cab::STEP_ROUND, cab::RUN_ALWAYS, cab::CH_BEST, cab::RATE_1M, false, 0, 0, {0, 0}, {0, 0}, {nullptr, nullptr}}
static const cab::StepDef REPEAT[U_COUNT] = {
  {"Check the module and the board",
   "Nothing to do. The board checks the radio module, its wiring and its own supply.",
   cab::STEP_CHECK, cab::RUN_ALWAYS, cab::CH_HOP, cab::RATE_1M, false, 3, 0, {0, 0}, {0, 0}, {nullptr, nullptr}},
  ROUND_STEP("Replay on the open flap", "Open the flap with the switch when the screen says so."),
  ROUND_STEP("Replay on the open flap, again", "Open the flap with the switch when the screen says so."),
  ROUND_STEP("Replay on the closed flap", "Open the flap with the switch, then close it with the switch, each time when "
             "the screen says so."),
  ROUND_STEP("Replay on the open flap, last time", "Open the flap with the switch when the screen says so."),
  {"Summary", "The result is below. Everything stays recorded on the board.",
   cab::STEP_SUMMARY, cab::RUN_ALWAYS, cab::CH_HOP, cab::RATE_1M, false, 0, 0, {0, 0}, {0, 0}, {nullptr, nullptr}},
};

// Channel and pipe-0 address of each talk step that listens.
struct ExactPlan {
  uint8_t ch;
  uint32_t extraId;
  uint8_t extraLast;
};
static const ExactPlan EXACT_PLAN[T_COUNT] = {
  {0, 0, 0},
  {4, talk::SWITCH_ID, 0x01},   // the switch's own number, in case the drive answers it there
  {52, talk::NAMED_ID, 0x01},   // the number named in the switch's 14-byte frame
  {52, talk::NAMED_ID, 0x02},   // pipe 02 is where Port-Net's drives talk to each other
  {0, 0, 0},
  {0, talk::NAMED_ID, 0x01},    // the replay step listens on the recorded close's channel
  {0, 0, 0},
};

static void testResetResults() {
  checkModuleOk = slowSpi = rate2ok = false;
  spiErr = 0;
  envLowPct = envHighPct = 0;
  for (int c = 0; c < cab::NCH; c++) { quietRate[c] = 0; foundByCh[c] = 0; }
  quietCapsPerSec = 0;
  quietBlum = quietOther = 0;
  bestIdx = 0;
  best2M = false;
  memset(stepRan, 0, sizeof stepRan);
  memset(stepSkipped, 0, sizeof stepSkipped);
  memset(skippedByHand, 0, sizeof skippedByHand);
  memset(energyMask, 0, sizeof energyMask);
  memset(framesNear, 0, sizeof framesNear);
  memset(switchPrompts, 0, sizeof switchPrompts);
  memset(switchSignals, 0, sizeof switchSignals);
  foundBlum = foundBlumNear = foundAcks = foundNoAck = 0;
  foundByRate[0] = foundByRate[1] = 0;
  foundHaveAddr = false;
  foundNTypes = 0;
  movedYes = movedNo = 0;
  moduleFaults = 0;
  memset(txFaultKinds, 0, sizeof txFaultKinds);
  book.clear();
  summaryText = "";
  memset(emptyNear, 0, sizeof emptyNear);
  nHeard = 0;
  heardDropped = 0;
  memset(exCount, 0, sizeof exCount);
  memset(probe, 0, sizeof probe);
  memset(&plan, 0, sizeof plan);
  replayPlanned = replaySent = replayTimedOut = replaySkipped = replayHeardOpen = rConfirm = false;
  replayMoved = -1;
  memset(&rShort, 0, sizeof rShort);
  memset(&rLong, 0, sizeof rLong);
  presses.clear();
  qAsked = qAskedHeard = 0;
  qFresh = qAck = qHigh = false;
  nSent = nSamples = 0;
}

static void runCheck() {
  stamp();
  out.printf("Board started after: %s\n", bootReason);
  modA = &radioA;
  okA = fresh(radioA);
  if (!okA && fresh(radioAslow)) { modA = &radioAslow; okA = true; }   // answers only at 1 MHz
  checkModuleOk = okA;
  if (!okA) {
    out.println("Module A: NO ANSWER. Check the 7 wires (docs/stage1-wiring.html) and the 3.3 V. The test stops here.");
    endLine();
    return;
  }
  spiErr = spiErrors(*modA);
  if (spiErr && modA == &radioA && fresh(radioAslow)) {
    uint16_t slowErr = spiErrors(radioAslow);
    out.printf("Wiring check: %u errors in 252 register reads at 4 MHz, %u at 1 MHz.\n", spiErr, slowErr);
    if (slowErr < spiErr) { modA = &radioAslow; slowSpi = true; spiErr = slowErr; }
  }
  fresh(*modA);
  out.printf("Module A: answers%s, reports itself as %s. Wiring check: %u errors in 252 register reads.\n",
             modA == &radioAslow ? " at 1 MHz" : "", modA->isPVariant() ? "an nRF24L01+" : "a non-plus nRF24L01", spiErr);
  rate2ok = modA->setDataRate(RF24_2MBPS);
  bool rate250 = modA->setDataRate(RF24_250KBPS);
  modA->setDataRate(RF24_1MBPS);
  out.printf("Data rates: 2 Mbps %s, 250 kbps %s.\n", rate2ok ? "accepted" : "REFUSED", rate250 ? "accepted" : "refused");
  if (storageOk) {
    size_t room = rawMakeRoom();
    out.printf("Flash: %u KB free; recording r%03u; room for %u KB of raw captures%s\n",
               (unsigned)((LittleFS.totalBytes() - LittleFS.usedBytes()) / 1024), sessionNo, (unsigned)(room / 1024),
               room < 600 * 1024 ? ": NOT ENOUGH for the whole test. Delete recordings from the page first." : ".");
  } else {
    out.println("Flash: NOT AVAILABLE, nothing is recorded. Keep this page open and take screenshots.");
  }
  out.printf("Wi-Fi: channel %d, %d phone(s) connected. Free memory %u KB.\n", wifiChannel,
             wifiOn ? (int)WiFi.softAPgetStationNum() : 0, (unsigned)(ESP.getFreeHeap() / 1024));
  modA->powerDown();
  endLine();
}

static void printTimeline() {
  int slots = curDef->seconds * 4;
  if (slots > 200) slots = 200;
  out.println("  detector timeline, one character per 250 ms (events, 0-9 a-z), ^ = prompt:");
  out.print("    prompts  ");
  for (int s = 0; s < slots; s++) {
    char ch = '.';
    for (int p = 0; p < curDef->nPrompts; p++)
      if (s == curDef->promptSec[p] * 4) ch = '^';
    out.print(ch);
  }
  out.println();
  for (int c = 0; c < cab::NCH; c++) {
    if (!listenHop && c != bestIdx && curDef->kind == cab::STEP_LISTEN) continue;
    out.printf("    ch %3u   ", cab::CHANNELS[c]);
    for (int s = 0; s < slots; s++) out.print(cab::countChar(timeline[c][s]));
    out.println();
  }
}

// Called by scanStep() when the quiet step's surroundings scan is complete.
static void testScanDone() {
  int lowMax = 0, lowCh = 0, highMax = 0, highCh = 0;
  for (int ch = 0; ch <= 20; ch++)
    if (scanHits[ch] > lowMax) { lowMax = scanHits[ch]; lowCh = ch; }
  for (int ch = 42; ch <= 62; ch++)
    if (scanHits[ch] > highMax) { highMax = scanHits[ch]; highCh = ch; }
  envLowPct = lowMax * 100 / scanTarget;
  envHighPct = highMax * 100 / scanTarget;
  stamp();
  out.printf("Surroundings: signals near ch 4/10 in up to %d%% of sweeps (ch %d), near ch 52 in up to %d%% (ch %d).\n",
             envLowPct, lowCh, envHighPct, highCh);
  out.print("  scan, ch 0-125, hits out of 50 per channel: ");
  for (int ch = 0; ch < 126; ch++) out.print(cab::countChar(scanHits[ch]));
  out.println();
  endLine();
  beginListen(true, cab::CHANNELS[0], false);
  quietListenMs = millis();
}

static void quietReport() {
  uint32_t dwell = 0, caps = st.captures[0] + st.captures[1] + st.captures[2];
  for (int c = 0; c < cab::NCH; c++) {
    dwell += st.away[c].dwellUs;
    quietRate[c] = cab::rate(st.away[c]);
    quietBlum += st.away[c].blum;
    quietOther += st.away[c].other;
  }
  quietCapsPerSec = dwell ? caps * 1e6 / dwell : 0;
  stamp();
  out.printf("Quiet result: %.1f raw captures per second (pipes 0/1/2: %lu/%lu/%lu).\n", quietCapsPerSec,
             (unsigned long)st.captures[0], (unsigned long)st.captures[1], (unsigned long)st.captures[2]);
  out.printf("  detector background: ch 4 %.1f, ch 10 %.1f, ch 52 %.1f events per second\n", quietRate[0],
             quietRate[1], quietRate[2]);
  out.printf("  frames heard without any press: %lu with a Blum address, %lu other\n", (unsigned long)quietBlum,
             (unsigned long)quietOther);
  if (quietCapsPerSec < 0.5)
    out.println("  LISTENING MODE FAILS: the module never matched its 2-byte address, so no frame can be decoded."
                " The detector still works.");
  printTimeline();
  endLine();
}

static void listenReport() {
  stamp();
  if (listenHop) out.printf("Step %d result (channels 4, 10, 52, %s):\n", testStep + 1, listen2M ? "2 Mbps" : "1 Mbps");
  else out.printf("Step %d result (channel %u, %s):\n", testStep + 1, listenCh, listen2M ? "2 Mbps" : "1 Mbps");
  out.printf("  raw captures: pipes 0/1/2 %lu/%lu/%lu\n", (unsigned long)st.captures[0], (unsigned long)st.captures[1],
             (unsigned long)st.captures[2]);
  int slots = curDef->seconds * 4;
  if (slots > 200) slots = 200;
  int8_t slotPrompt[200];
  for (int t = 0; t < slots; t++)
    slotPrompt[t] = (int8_t)cab::nearPrompt(t * 250 + 125, curDef->promptSec, curDef->nPrompts);
  int detectorPresses[cab::NCH] = {0, 0, 0};
  for (int c = 0; c < cab::NCH; c++) {
    if (!listenHop && cab::CHANNELS[c] != listenCh) continue;
    out.printf("  ch %2u:", cab::CHANNELS[c]);
    for (int p = 0; p < curDef->nPrompts; p++) {
      const cab::Win &w = st.near[p][c];
      cab::WindowVerdict v = cab::windowSignal(timeline[c], slotPrompt, slots, p);
      if (v.signal) {
        energyMask[testStep][p] |= (uint8_t)(1 << c);
        detectorPresses[c]++;
      }
      if (cab::switchPrompt(curDef->promptKind[p])) {
        switchPrompts[c]++;
        switchSignals[c] += v.signal;
      }
      framesNear[testStep][p] += w.blum + w.other;
      out.printf(" press %d: %u Blum + %u other frames, detector %lu events, %d of %d windows above %u%s;", p + 1,
                 w.blum, w.other, (unsigned long)w.events, v.busy, v.windows, v.limit, v.signal ? " SIGNAL" : "");
    }
    out.printf(" elsewhere: %u Blum + %u other frames, detector %.1f/s\n", st.away[c].blum, st.away[c].other,
               cab::rate(st.away[c]));
  }
  printTimeline();
  if (testStep == S_HOP) {
    bestIdx = cab::bestChannel(st, detectorPresses, curDef->nPrompts, 0);
    out.printf("  The next step listens on channel %u only.\n", cab::CHANNELS[bestIdx]);
  }
  if (foundByRate[1] && !foundByRate[0]) best2M = true;
  endLine();
}

static void sizeText(char *buf, size_t size, size_t bytes) {
  if (bytes < 10240) snprintf(buf, size, "%u bytes", (unsigned)bytes);
  else snprintf(buf, size, "%u KB", (unsigned)(bytes / 1024));
}

static void sumLine(const char *fmt, ...) {
  char buf[420];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  out.println(buf);
  summaryText += buf;
  summaryText += '\n';
}

static void channelList(char *buf, size_t size, uint8_t mask) {
  buf[0] = 0;
  for (int c = 0; c < cab::NCH; c++) {
    if (!(mask & (1 << c))) continue;
    size_t n = strlen(buf);
    snprintf(buf + n, size - n, "%s%u", n ? ", " : "", cab::CHANNELS[c]);
  }
  if (!buf[0]) snprintf(buf, size, "none");
}

// Returns false if the module did not answer (nothing else was tested).
static bool sumModule() {
  if (!checkModuleOk) {
    sumLine("Module: NO ANSWER. Check the 7 wires against docs/stage1-wiring.html and that 3.3 V reaches the "
            "module. Nothing else could be tested.");
    endLine();
    return false;
  }
  if (!spiErr && !moduleFaults) sumLine("Module and wiring: OK (0 errors in 252 register reads, no fault during the test).");
  else {
    if (spiErr || slowSpi)
      sumLine("Wiring: %u register read errors%s. Resolder or shorten the four SPI wires.", spiErr,
              slowSpi ? " at 4 MHz; the test ran at 1 MHz" : "");
    if (moduleFaults)
      sumLine("Module faults during the test: %lu, each explained in the log where it happened.",
              (unsigned long)moduleFaults);
  }
  sumLine("Board start: %s.%s", bootReason, bootWarn ? " Use a stronger charger or another cable." : "");
  return true;
}

static void printSummary() {
  summaryText = "";
  char rawName[16], chans[24];
  snprintf(rawName, sizeof rawName, "c%03u.bin", sessionNo);
  out.println();
  sumLine("=== Cabinet test summary ===");
  if (!sumModule()) return;
  if (quietCapsPerSec < 0.5)
    sumLine("Listening mode: FAILS (%.1f captures/s). This module refuses the 2-byte address, so no frame can be "
            "captured; only the detector worked. A genuine nRF24L01+ fixes this.", quietCapsPerSec);
  else
    sumLine("Listening mode: works (%.0f raw captures/s).", quietCapsPerSec);
  sumLine("Surroundings: other signals near ch 4/10 in up to %d%% of sweeps, near ch 52 in up to %d%%.%s", envLowPct,
          envHighPct, envLowPct >= 20 || envHighPct >= 20 ? " Busy: a nearby Wi-Fi network may hide Blum." : "");

  // The detector counts for a channel only if it saw most switch presses
  // there, at least two: one busy moment proves nothing in this band.
  uint8_t switchEnergy = 0;
  for (int c = 0; c < cab::NCH; c++)
    if (switchSignals[c] >= 2 && 2 * switchSignals[c] >= switchPrompts[c]) switchEnergy |= (uint8_t)(1 << c);
  stamp();
  out.printf("Detector after switch presses: ch 4 %d of %d, ch 10 %d of %d, ch 52 %d of %d.\n", switchSignals[0],
             switchPrompts[0], switchSignals[1], switchPrompts[1], switchSignals[2], switchPrompts[2]);

  if (foundBlum) {
    uint8_t mask = 0;
    for (int c = 0; c < cab::NCH; c++) mask |= foundByCh[c] ? (1 << c) : 0;
    channelList(chans, sizeof chans, mask);
    sumLine("Blum frames: YES, %lu in total (%lu right after a press), on channel %s, at %s.",
            (unsigned long)foundBlum, (unsigned long)foundBlumNear, chans,
            foundByRate[0] && foundByRate[1] ? "1 and 2 Mbps" : (foundByRate[1] ? "2 Mbps" : "1 Mbps"));
    if (foundHaveAddr)
      sumLine("Address: %02X %02X %02X %02X %02X.", foundAddr[0], foundAddr[1], foundAddr[2], foundAddr[3], foundAddr[4]);
    if (foundNTypes) {
      char types[200] = "";
      for (int i = 0; i < foundNTypes; i++) {
        size_t n = strlen(types);
        const char *sep = n ? ", " : "";
        if (foundTypes[i] & 0x100) {
          snprintf(types + n, sizeof types - n, "%sswitch message 0x%02X", sep, foundTypes[i] & 0xFF);
        } else {
          const char *t = blumType((uint8_t)foundTypes[i]);
          if (t) snprintf(types + n, sizeof types - n, "%sdrive command %s", sep, t);
          else snprintf(types + n, sizeof types - n, "%sdrive command 0x%02X", sep, foundTypes[i]);
        }
      }
      sumLine("Frame types: %s.", types);
    }
    sumLine("Empty acknowledgements (the drive or switch answering): %lu. Frames with NO_ACK set: %lu.",
            (unsigned long)foundAcks, (unsigned long)foundNoAck);
    sumLine("Next: the pairing test, using this address.");
  } else if (book.repeated()) {
    int best = book.best();
    sumLine("Blum frames: none with an address starting with DD, but another address came after %d different "
            "presses (%u frames): %02X %02X %02X %02X %02X. Probably Blum with a different address scheme: send me "
            "the recording.", book.windows(best), book.count[best], book.addr[best][0], book.addr[best][1],
            book.addr[best][2], book.addr[best][3], book.addr[best][4]);
  } else if (switchEnergy) {
    channelList(chans, sizeof chans, switchEnergy);
    sumLine("Blum frames: none decoded, but the power detector saw something after most presses on channel %s. "
            "Something transmits there at each press in a form this decoder does not read. Send me %s: the raw "
            "captures let me look without you going back first.", chans, rawName);
  } else {
    sumLine("Blum frames: none, and the power detector saw nothing consistent after the presses on channel 4, 10 "
            "or 52. The detector only notices transmissions that last a while, so short Blum frames can still have "
            "gone by.");
    if (movedYes)
      sumLine("The flap moved, so the switch did transmit and the listening missed it. Send me %s and the "
              "recording: the raw captures around each press are kept for that.", rawName);
    else if (movedNo)
      sumLine("You reported the flap did not move: the switch may not be transmitting (battery?).");
    else
      sumLine("If the flap moved, send me %s and the recording. If it did not, check the switch battery.", rawName);
  }

  if (stepRan[S_NOWIFI]) {
    bool offHeard = false, onHeard = false;
    for (int p = 0; p < cab::MAX_PROMPTS; p++) {
      offHeard |= framesNear[S_NOWIFI][p] > 0 || energyMask[S_NOWIFI][p];
      for (int s = S_HOP; s <= S_2M; s++) onHeard |= framesNear[s][p] > 0 || energyMask[s][p];
    }
    if (offHeard && !onHeard)
      sumLine("With the board's Wi-Fi off: something was heard that was not heard with it on, so the board's own "
              "Wi-Fi disturbs reception. The final device will keep it off while listening.");
    else
      sumLine("With the board's Wi-Fi off: no difference, so the board's Wi-Fi was not the problem.");
  }
  if (stepRan[S_PUSH]) {
    uint16_t pushFrames = framesNear[S_PUSH][0];
    uint16_t pushEmpty = emptyNear[S_PUSH][0];
    uint8_t pushEnergy = energyMask[S_PUSH][0];
    channelList(chans, sizeof chans, pushEnergy);
    char energyText[64] = "";
    if (pushEnergy) snprintf(energyText, sizeof energyText, " (power detector: signal on channel %s)", chans);
    if (pushFrames > pushEmpty)
      sumLine("Front push: %u frame(s) with data after the push%s. Something transmits when the front is pushed; "
              "the final device may learn of front openings by radio.", pushFrames - pushEmpty, energyText);
    else if (pushFrames)
      sumLine("Front push: only %u empty frame(s) after the push%s. An empty frame is an acknowledgement; the frame "
              "it answered was not heard, so this does not show that the drive transmits when pushed.", pushFrames,
              energyText);
    else if (pushEnergy)
      sumLine("Front push: no frame, but the power detector saw a signal on channel %s after the push. Not enough to "
              "say the drive transmits.", chans);
    else
      sumLine("Front push: nothing heard on channel 4, 10 or 52 after the push%s. Either the drive stays silent "
              "when pushed (then the final device needs the reed sensor) or its frames were missed.",
              framesNear[S_PUSH][1] || energyMask[S_PUSH][1] ? ", while the switch press in the same step was heard" : "");
  }
  if (movedYes || movedNo) sumLine("You reported: the flap moved %d time(s), did not move %d time(s).", movedYes, movedNo);
  if (storageOk) {
    char size[24];
    sizeText(size, sizeof size, rawBytes + rawLen);
    sumLine("Files on the board: r%03u.log (everything above) and %s (%s of raw captures).", sessionNo, rawName, size);
  }
  endLine();
}

// ---------- talk test: sending ----------
// The module as a sender, set up the way Blum's devices use the radio: 5-byte
// address, dynamic payload length, CRC-16, automatic acknowledgement with up
// to 5 retransmissions 1.25 ms apart, acknowledgements that may carry data.

static bool setupTx(RF24 &r, const uint8_t air[5], uint8_t ch, bool high) {
  if (!fresh(r)) return false;
  r.setPALevel(high ? RF24_PA_MAX : RF24_PA_LOW);
  r.setAddressWidth(5);
  r.setCRCLength(RF24_CRC_16);
  r.setAutoAck(true);
  r.enableDynamicPayloads();
  r.enableAckPayload();
  r.setRetries(4, 5);
  r.setChannel(ch);
  uint8_t reg[5];
  talk::toRegister(air, reg);
  r.openWritingPipe(reg);
  r.stopListening();
  return true;
}

// One frame with the chip's own retransmissions (one PID, so a receiver
// keeps only the first copy). Not RF24's write(): in RF24 1.6.2 that waits
// forever if the module stops completing a send, for instance after a supply
// dip at full power (errHandler() tests the pointer, not the flag it points
// to). Returns 1 if acknowledged, 0 if not, -1 if the module did not finish:
// then txFaultRegs holds its registers as they were, and txFaultAllOnes says
// whether the status read FF rather than the deadline passing.
//
// The status is only read while waiting (update(), a NOP), and cleared once a
// flag shows. Until af13a2d this polled with whatHappened(), which clears the
// flags at every look: a flag raised between the chip handing out the status
// byte and the clear was lost. A lost MAX_RT left the frame in the FIFO with
// CE high, so the chip sent it all over again; on the board (26.12.2026,
// r010) 55 of 1920 frames ran into the deadline that way, every one showing
// 5 retransmissions done, no flag, 2 or 3 lost packets, settings intact.
// txPollClears brings the old way back, for txtest to compare.
static const uint32_t TX_DEADLINE_MS = 25;   // 6 tries of a 14-byte frame take under 10 ms
static const uint8_t ST_TX_DS = 0x20, ST_MAX_RT = 0x10, ST_FLAGS = 0x70;
bool txPollClears = false;
static int txFrame(RF24 &r, const uint8_t *payload, uint8_t len) {
  r.flush_tx();
  r.clearStatusFlags(ST_FLAGS);
  r.startFastWrite(payload, len, false);
  uint32_t t0 = millis();
  for (;;) {
    // Decided before the look, so the loop being held up between the two
    // cannot pass for a module that never finished.
    bool late = millis() - t0 > TX_DEADLINE_MS;
    uint8_t status;
    if (txPollClears) {
      bool sent = false, failed = false, rx = false;
      r.whatHappened(sent, failed, rx);
      status = (uint8_t)((sent ? ST_TX_DS : 0) | (failed ? ST_MAX_RT : 0) | (sent && failed ? 0x80 : 0));
    } else {
      status = r.update();
    }
    bool allOnes = status & 0x80;   // bit 7 of the status always reads 0 on a working chip
    if (!allOnes && (status & (ST_TX_DS | ST_MAX_RT))) {
      r.ce(LOW);
      r.clearStatusFlags(ST_FLAGS);
      if (status & ST_MAX_RT) r.flush_tx();
      return (status & ST_TX_DS) ? 1 : 0;
    }
    if (late || allOnes) {
      txFaultAllOnes = allOnes;
      r.encodeRadioDetails(txFaultRegs);   // before anything below changes them
      r.ce(LOW);
      r.flush_tx();
      return -1;
    }
  }
}

// The cause of the fault txFrame just reported, counted.
static int txFaultCount() {
  int k = talk::classifyTxFault(txFaultRegs);
  txFaultKinds[k]++;
  return k;
}

// One line on the fault txFrame just reported, and its count by cause.
static int txFaultExplain() {
  int k = txFaultCount();
  const uint8_t *g = txFaultRegs;
  out.printf("    why: %s. %s; CONFIG %02X STATUS %02X FIFO_STATUS %02X RF_CH %02X OBSERVE_TX %02X SETUP_AW %02X "
             "RF_SETUP %02X\n", talk::txFaultName(k), txFaultAllOnes ? "Status read FF" : "No end of send in 25 ms",
             g[talk::REG_CONFIG], g[talk::REG_STATUS], g[talk::REG_FIFO_STATUS], g[talk::REG_RF_CH],
             g[talk::REG_OBSERVE_TX], g[talk::REG_SETUP_AW], g[talk::REG_RF_SETUP]);
  return k;
}

// A check that the module sends at all before the real address is set: a
// frame to an address no Blum device listens to, up to 3 tries, each from a
// fresh start. A restart or a dead module then shows on this frame, never on
// the recorded close. Returns false if the module never got a frame out;
// *faults counts the failed tries.
static const uint8_t WARM_AIR[5] = {0xE7, 0xE7, 0xE7, 0xE7, 0xE7};
static bool setupTxWarm(RF24 &r, const uint8_t air[5], uint8_t ch, bool high, uint16_t *faults) {
  for (int a = 0; a < 3; a++) {
    if (!setupTx(r, WARM_AIR, ch, high)) return false;
    const uint8_t zero = 0x00;
    if (txFrame(r, &zero, 1) >= 0) {
      uint8_t reg[5];
      talk::toRegister(air, reg);
      r.openWritingPipe(reg);
      return true;
    }
    if (faults) (*faults)++;
    moduleFaults++;
    out.printf("\n  check frame %d of 3: the module did not finish it\n", a + 1);
    txFaultExplain();
    r.powerDown();
  }
  return false;
}

// Hands an acknowledgement's data, if any, to ack (32 bytes) and its length to ackLen.
static void readAckPayload(RF24 &r, uint8_t *ack, uint8_t *ackLen) {
  if (ackLen) *ackLen = 0;
  uint8_t pipe = 0;
  if (!r.available(&pipe)) return;
  uint8_t n = r.getDynamicPayloadSize();
  uint8_t buf[32];
  if (!n) return;
  r.read(buf, n);
  if (ack && ackLen) {
    memcpy(ack, buf, n);
    *ackLen = n;
  }
}

// Probe frames: one frame again and again, cycling over the channels in
// `order`, until it is acknowledged or budgetMs have passed.
static SendResult sendUntilAck(RF24 &r, const uint8_t *payload, uint8_t len, const uint8_t *order, int nOrder,
                               uint32_t budgetMs, uint8_t *ack, uint8_t *ackLen) {
  SendResult res = {false, false, order[0], 0, 0};
  if (ackLen) *ackLen = 0;
  uint32_t t0 = millis();
  for (int k = 0;; k++) {
    res.ch = order[k % nOrder];
    r.setChannel(res.ch);
    int got = txFrame(r, payload, len);
    res.tries++;
    if (got < 0) { res.fault = true; return res; }
    res.arc = r.getARC();
    if (got) {
      res.acked = true;
      readAckPayload(r, ack, ackLen);
      return res;
    }
    if (millis() - t0 >= budgetMs) return res;
    // The drive listens on 4 and 52 by turns, at a pace nobody has measured. A
    // pause that changes from round to round keeps the tries from falling into
    // step with it and missing it every time.
    if (k % nOrder == nOrder - 1) delay(1 + (k / nOrder) % 5);
  }
}

// The replayed frames: one frame per channel at most, in `order`, stopping
// at the first acknowledgement. A frame the drive does not acknowledge may
// still have reached it, and each frame handed over again is a new message
// to the drive, so the replay never repeats a frame on the same channel.
static SendResult sendOncePerChannel(RF24 &r, const uint8_t *payload, uint8_t len, const uint8_t *order, int nOrder) {
  SendResult res = {false, false, order[0], 0, 0};
  for (int k = 0; k < nOrder; k++) {
    res.ch = order[k];
    r.setChannel(res.ch);
    int got = txFrame(r, payload, len);
    res.tries++;
    if (got < 0) { res.fault = true; return res; }
    res.arc = r.getARC();
    if (got) {
      res.acked = true;
      readAckPayload(r, nullptr, nullptr);
      return res;
    }
  }
  return res;
}

// After sending: the channel register must read back what was written last.
static void txHealth(RF24 &r, uint8_t ch) {
  uint8_t got = r.getChannel();
  if (got == ch) return;
  moduleFaults++;
  stamp();
  out.printf("MODULE FAULT after sending: channel register reads %u (expected %u). A loose wire, or the supply dips "
             "when the module transmits (no capacitor across its supply pins).\n", got, ch);
  endLine();
}

static bool probeAckedAt(int high) {
  for (int a = 0; a < N_PROBE; a++)
    if (probe[a][high].acked) return true;
  return false;
}

// One address per call, so the page keeps answering. Round k starts at
// 1.5 s + 2.5 s * k; even rounds at low power, odd rounds at high power.
static void probeTick(uint32_t t) {
  if (probeRound >= PROBE_ROUNDS || t < 1500 + 2500UL * probeRound) return;
  RF24 *r = listener();
  bool high = probeRound % 2 == 1;
  const ProbeAddr &pa = PROBE_ADDRS[probeAddrNext];
  ProbeCell &c = probe[probeAddrNext][high];
  uint8_t air[5];
  talk::addrFromId(pa.id, pa.last, air);
  stamp();
  out.printf("probe round %d (%s power) to ", probeRound + 1, high ? "high" : "low");
  printHex(air, 5);
  const uint8_t zero = 0x00;
  uint8_t ack[32], ackLen = 0;
  SendResult s = {false, true, TX_ORDER[0], 0, 0};
  bool ready = false;
  uint16_t faults0 = c.faults;
  for (int attempt = 0; attempt < 2 && s.fault; attempt++) {   // a fault gets one more go
    ready = setupTxWarm(*r, air, TX_ORDER[0], high, &c.faults);
    if (!ready) break;
    s = sendUntilAck(*r, &zero, 1, TX_ORDER, cab::NCH, PROBE_BUDGET_MS, ack, &ackLen);
    if (s.fault) {
      c.faults++;
      moduleFaults++;
      out.printf("\n  the MODULE STOPPED ANSWERING during the send (try %u, channel %u)%s\n", s.tries, s.ch,
                 attempt ? "" : "; once more from a fresh start");
      txFaultExplain();
      r->powerDown();
    }
  }
  if (c.faults != faults0) out.print("  after the restart");   // the line was broken by a fault report
  if (!ready) {
    out.println(": the module did not get a frame out; this address is left out of this round");
    endLine();
  } else {
    if (s.fault) {   // not counted as a round: nothing can be said about the drive
      out.println(": failed again; this address is left out of this round");
    } else if (s.acked) {
      c.rounds++;
      c.tries += s.tries;
      c.acked++;
      c.arcSum += s.arc;
      int ci = cab::channelIndex(s.ch);
      if (ci >= 0) c.ackByCh[ci]++;
      out.printf(": ACKNOWLEDGED on channel %u (try %u, %u retransmission%s)", s.ch, s.tries, s.arc,
                 s.arc == 1 ? "" : "s");
      if (ackLen) {
        c.ackLen = ackLen;
        memcpy(c.ackPayload, ack, ackLen);
        out.print(", the acknowledgement carried ");
        printHex(ack, ackLen);
      }
      out.println();
    } else {
      c.rounds++;
      c.tries += s.tries;
      out.printf(": no acknowledgement in %u tries over channels 4, 52 and 10\n", s.tries);
    }
    endLine();
    if (!s.fault) txHealth(*r, s.ch);
    r->powerDown();
  }
  if (++probeAddrNext >= N_PROBE) {
    probeAddrNext = 0;
    probeRound++;
  }
}

static void probeReport() {
  stamp();
  out.printf("Step %d result (acknowledgements, %d rounds):\n", testStep + 1, PROBE_ROUNDS);
  for (int a = 0; a < N_PROBE; a++) {
    uint8_t air[5];
    talk::addrFromId(PROBE_ADDRS[a].id, PROBE_ADDRS[a].last, air);
    const ProbeCell &lo = probe[a][0], &hi = probe[a][1];
    out.print("  ");
    printHex(air, 5);
    out.printf("  %s: acknowledged at low power %u of %u, at high power %u of %u", PROBE_ADDRS[a].name, lo.acked,
               lo.rounds, hi.acked, hi.rounds);
    uint16_t acked = lo.acked + hi.acked;
    if (acked)
      out.printf(" (channel 4: %u, 10: %u, 52: %u; %.1f retransmissions on average)", lo.ackByCh[0] + hi.ackByCh[0],
                 lo.ackByCh[1] + hi.ackByCh[1], lo.ackByCh[2] + hi.ackByCh[2], (lo.arcSum + hi.arcSum) / (double)acked);
    out.println();
  }
  endLine();
}

// ---------- talk test: replay of "close" ----------

static void printPlan() {
  stamp();
  if (plan.fromStep < 0) out.print("Message to send: the close press recorded on 27.12.2026, address ");
  else out.printf("Recorded %s to replay (from step %d), channel %u, address ",
                  testId == TEST_REPEAT ? "press" : "close", plan.fromStep + 1, plan.ch);
  printHex(plan.addr, 5);
  out.println(":");
  if (plan.withShort) {
    out.print("  7-byte frame  ");
    printHex(plan.shortP, plan.shortLen);
    out.printf("\n  then after %lu ms the 14-byte frame  ", (unsigned long)plan.gapMs);
  } else {
    out.print("  14-byte frame alone (its 7-byte frame was not recorded whole)  ");
  }
  printHex(plan.longP, plan.longLen);
  out.println();
  endLine();
}

static void printSend(const char *what, const SendResult &s) {
  stamp();
  if (s.fault)
    out.printf("  %s: the MODULE STOPPED ANSWERING during the send (channel %u)\n", what, s.ch);
  else if (s.acked)
    out.printf("  %s: ACKNOWLEDGED on channel %u, try %u (%u retransmission%s)\n", what, s.ch, s.tries, s.arc,
               s.arc == 1 ? "" : "s");
  else if (s.tries > cab::NCH)
    out.printf("  %s: not acknowledged in %u tries over channels 4, 52 and 10\n", what, s.tries);
  else
    out.printf("  %s: not acknowledged (sent on %u channel%s)\n", what, s.tries, s.tries == 1 ? "" : "s");
  endLine();
}

// Sends the recorded frames: the 7-byte one, then the 14-byte one after the
// gap the switch left, each on the recorded channel first. If the probe
// showed that the drive acknowledges this module, a frame left without an
// acknowledgement there goes once on each other channel. If not, the
// recorded channel only: then the drive can never get the message twice.
// budgetMs 0: each frame at most once per channel. Else each frame goes again,
// cycling over the channels, until acknowledged or budgetMs have passed: only
// for a drive known to acknowledge this module. A frame that arrives while all
// its acknowledgements get lost is then handed over twice: rare, not impossible,
// so the repeat test's page has a button for a flap that moved and came back.
// Returns false if the module never got a frame out (nothing was sent).
static bool sendPlan(RF24 &r, bool high, uint8_t *order, int n, uint32_t budgetMs) {
  memset(&rShort, 0, sizeof rShort);
  memset(&rLong, 0, sizeof rLong);
  uint16_t warmFaults = 0;
  bool ready = setupTxWarm(r, plan.addr, order[0], high, &warmFaults);
  if (warmFaults) endLine();
  if (!ready) {
    out.println("  The module did not get a frame out: the recorded close was not sent.");
    endLine();
    return false;
  }
  if (plan.withShort) {
    rShort = budgetMs ? sendUntilAck(r, plan.shortP, plan.shortLen, order, n, budgetMs, nullptr, nullptr)
                      : sendOncePerChannel(r, plan.shortP, plan.shortLen, order, n);
    if (rShort.acked) {   // the 14-byte frame goes first where the 7-byte one got through
      for (int i = 0; i < n; i++)
        if (order[i] == rShort.ch) { order[i] = order[0]; order[0] = rShort.ch; }
    }
    delay(plan.gapMs);
  }
  if (!rShort.fault)
    rLong = budgetMs ? sendUntilAck(r, plan.longP, plan.longLen, order, n, budgetMs, nullptr, nullptr)
                     : sendOncePerChannel(r, plan.longP, plan.longLen, order, n);
  if (plan.withShort) printSend("7-byte frame", rShort);
  if (!rShort.fault) printSend("14-byte frame", rLong);
  if (rShort.fault || rLong.fault) {
    moduleFaults++;
    txFaultExplain();
    endLine();
  } else {
    txHealth(r, rLong.ch);
  }
  return true;
}

static void replaySend() {
  idleAll();
  RF24 *r = listener();
  bool anyAck = probeAckedAt(0) || probeAckedAt(1);
  bool high = !probeAckedAt(0);   // low power is enough if the drive answered it
  uint8_t order[cab::NCH];
  int n = 0;
  order[n++] = plan.ch;
  if (anyAck)
    for (int i = 0; i < cab::NCH; i++)
      if (TX_ORDER[i] != plan.ch) order[n++] = TX_ORDER[i];
  stamp();
  out.printf("REPLAY: sending the recorded close at %s power on channel %u%s.\n", high ? "high" : "low", plan.ch,
             anyAck ? ", then once on each other channel if it is not acknowledged" : " only");
  endLine();
  replaySent = sendPlan(*r, high, order, n, 0);
  if (!replaySent) return;
  uint8_t extra[5];
  talk::addrFromId(EXACT_PLAN[T_REPLAY].extraId, EXACT_PLAN[T_REPLAY].extraLast, extra);
  beginExact(plan.ch, extra);   // listen again: the drive may say something afterwards
}

static void setReplayState(ReplayState s) {
  rState = s;
  rStateMs = millis();
}

static void finishStep();

static void replayTick(uint32_t t) {
  uint32_t in = millis() - rStateMs;
  switch (rState) {
    case R_OPEN:
      if (t < R_OPEN_MS) return;
      setReplayState(R_GATE);
      rConfirm = false;
      stamp();
      out.printf("WAITING FOR YOU: if the flap is open and nothing is in its way, tap Send close (or press BOOT "
                 "briefly). %s\n", replayHeardOpen ? "The board heard the switch open the flap."
                                                   : "The board did not hear the switch this time: check that the flap is open.");
      endLine();
      return;
    case R_GATE:
      if (rConfirm) {
        replaySend();
        setReplayState(R_ASK);
        stamp();
        out.println("Did the flap close? Tap The flap moved or It did not move.");
        endLine();
      } else if (in >= R_GATE_MS) {
        replayTimedOut = true;
        setReplayState(R_END);
        stamp();
        out.println("No confirmation within 90 s: nothing was sent. Close the flap with the switch.");
        endLine();
      }
      return;
    case R_ASK:
      if (replayMoved < 0 && in < R_ASK_MS) return;
      setReplayState(R_END);
      if (replayMoved != 1) {
        stamp();
        out.println("If the flap is still open, close it with the switch now.");
        endLine();
      }
      return;
    case R_END:
      if (in >= R_END_MS) finishStep();
      return;
  }
}

static long replayLeftMs() {
  uint32_t in = millis() - rStateMs;
  switch (rState) {
    case R_OPEN: return (long)R_OPEN_MS - (long)(millis() - stepStartMs);
    case R_GATE: return (long)R_GATE_MS - (long)in;
    case R_ASK: return (long)R_ASK_MS - (long)in;
    default: return (long)R_END_MS - (long)in;
  }
}

static const char *replayInstruction() {
  switch (rState) {
    case R_OPEN: return curDef->instruction;
    case R_GATE:
      return replayHeardOpen
                 ? "The board heard the switch open the flap. Check that nothing is in the flap's way: it may close as "
                   "soon as you tap Send close. The board then sends the switch's recorded close message once."
                 : "The board did not hear the switch this time. If the flap is open and nothing is in its way, tap "
                   "Send close: it may close at once. If the flap is closed, open it with the switch first.";
    case R_ASK: return "Sent. Did the flap close?";
    default:
      if (replayMoved == 1) return "Done. The summary comes next.";
      if (replayTimedOut) return "Nothing was sent. If the flap is open, close it with the switch.";
      return "If the flap is still open, close it with the switch now.";
  }
}

static void addMark(const char *text);

// ---------- repeat test: rounds ----------
// Each round is a list of legs (repeat.h). In a press leg the user presses the
// switch and the board listens on channel 4; in a send leg the board asks, sends
// after the user's tap, and asks whether the flap moved. Before and after each
// send it asks the drive for the acknowledgement data of pipe 02, to see
// whether that data shows the flap's position.

static bool inRound() { return testOn && curDef && curDef->kind == cab::STEP_ROUND; }
static const rep::RoundDef &roundDef() { return rep::ROUNDS[testStep - U_ROUND1]; }
static uint8_t legKind() { return roundDef().legs[qLeg]; }
static const char *pressText() {
  return legKind() == rep::LEG_CLOSE ? "Press the switch (the flap closes)" : "Press the switch (the flap opens)";
}

static void setRoundState(RoundState s) {
  qState = s;
  qStateMs = millis();
}

static void roundListen() {
  uint8_t extra[5];
  talk::addrFromId(talk::SWITCH_ID, 1, extra);
  beginExact(4, extra);
}

static void startLeg(int leg) {
  qLeg = leg;
  if (rep::sendLeg(legKind())) {
    qConfirm = false;
    setRoundState(Q_GATE);
    stamp();
    out.printf("WAITING FOR YOU: check that the flap is %s and nothing is in its way, then tap the button (or press "
               "BOOT briefly).%s\n", legKind() == rep::LEG_SEND_CLOSED ? "CLOSED" : "OPEN",
               qLastHeard ? "" : " The board did not hear the last press of the switch.");
    endLine();
    return;
  }
  qPrompted = qLastHeard = false;
  setRoundState(Q_PRESS);
}

static void startRound() {
  qMoved = -1;
  qAskedNow = qHeardNow = 0;
  qTimedOut = qNotSent = qFlapOpen = false;
  roundListen();
  startLeg(0);
}

// A new press of the switch was heard. One that comes late, while the board
// already asks for the go, still answers the last press asked for.
static void roundPressHeard() {
  if (qLastHeard || (qState != Q_PRESS && qState != Q_GATE)) return;
  qLastHeard = true;
  qHeardMs = millis();
  if (qState == Q_GATE) qHeardNow++;
}

// One-byte frames (no Blum command) to pipe 02, whose acknowledgement carries
// data. Twice: a receiver loads that data in advance, so the first answer may
// be from before. The second one counts.
static void askState(bool open) {
  idleAll();
  RF24 *r = listener();
  uint8_t air[5];
  talk::addrFromId(talk::LINK_ID, 0x02, air);
  const uint8_t zero = 0x00;
  uint8_t ack[32], ackLen = 0;
  bool got = false;
  for (int high = 0; high < 2 && !got; high++) {
    if (!setupTxWarm(*r, air, TX_ORDER[0], high, nullptr)) break;
    for (int k = 0; k < 2; k++) {
      if (k) delay(60);
      SendResult s = sendUntilAck(*r, &zero, 1, TX_ORDER, cab::NCH, STATE_BUDGET_MS, ack, &ackLen);
      if (s.fault) {
        moduleFaults++;
        out.println("  the module stopped answering while asking the drive for its state");
        txFaultExplain();
      }
      got = s.acked;
      if (!got) break;
    }
    if (got) qHigh = high;
  }
  qAck = got;
  stamp();
  out.printf("Drive's answer on DD 51 A7 F3 02 with the flap %s: ", open ? "OPEN" : "CLOSED");
  if (!got) out.print("no acknowledgement");
  else if (!ackLen) out.print("acknowledged, without data");
  else printHex(ack, ackLen);
  out.println();
  endLine();
  if (got && ackLen && nSamples < rep::MAX_SAMPLES) {
    rep::Sample &s = samples[nSamples++];
    memset(&s, 0, sizeof s);
    s.open = open;
    s.len = ackLen;
    memcpy(s.p, ack, ackLen);
  }
}

// The message to send: the one of 27.12.2026, or, once the drive has refused
// that one, the newest press heard whole in this test.
static bool roundSend() {
  plan = rep::recordedClose();
  bool fresh = false;
  if (qFresh) {
    talk::Replay p = talk::planReplay(heard, nHeard, true);
    if (p.ok) { plan = p; fresh = true; }
  }
  printPlan();
  idleAll();
  RF24 *r = listener();
  uint8_t order[cab::NCH] = {TX_ORDER[0], TX_ORDER[1], TX_ORDER[2]};
  bool sent = sendPlan(*r, qHigh || !qAck, order, qAck ? cab::NCH : 1, qAck ? ROUND_BUDGET_MS : 0);
  roundListen();
  if (!sent) return false;
  if (nSent < (int)(sizeof sentLog / sizeof sentLog[0])) {
    rep::Sent &e = sentLog[nSent++];
    e.round = (uint8_t)(testStep - U_ROUND1 + 1);
    e.kind = legKind();
    e.count = plan.longP[11];
    e.fresh = fresh;
    e.acked7 = rShort.acked;
    e.acked14 = rLong.acked;
    e.fault = rShort.fault || rLong.fault;
    e.ch = rLong.ch;
    e.tries = rLong.tries;
    e.moved = -1;
  }
  return true;
}

static void endRound() {
  setRoundState(Q_END);
  if (!qFlapOpen) return;
  stamp();
  out.println("If the flap is open, close it with the switch now.");
  endLine();
}

static void roundTick() {
  uint32_t in = millis() - qStateMs;
  switch (qState) {
    case Q_PRESS:
      if (!qPrompted && in >= Q_PROMPT_MS) {
        qPrompted = true;
        stamp();
        out.printf("PRESS: %s\n", pressText());
        endLine();
      }
      if (qLastHeard ? millis() - qHeardMs < Q_MOVE_MS : in < Q_PROMPT_MS + Q_NO_PRESS_MS) return;
      qAskedNow++;
      if (qLastHeard) qHeardNow++;
      else {
        stamp();
        out.println("The board did not hear this press.");
        endLine();
      }
      startLeg(qLeg + 1);
      return;
    case Q_GATE:
      if (qConfirm) {
        // The user's tap says where the flap is, so the presses asked for were made.
        qAsked += qAskedNow;
        qAskedHeard += qHeardNow;
        qAskedNow = qHeardNow = 0;
        qFlapOpen = legKind() != rep::LEG_SEND_CLOSED;
        askState(qFlapOpen);
        roundListen();
        setRoundState(Q_SEND);
      } else if (in >= R_GATE_MS) {
        qTimedOut = true;
        qFlapOpen = legKind() != rep::LEG_SEND_CLOSED;
        stamp();
        out.println("No tap within 90 s: nothing was sent.");
        endLine();
        endRound();
      }
      return;
    case Q_SEND:
      if (in < Q_SEND_MS) return;
      qMoved = -1;
      if (!roundSend()) {
        qNotSent = true;
        roundListen();
        endRound();
        return;
      }
      setRoundState(Q_ASK);
      stamp();
      out.println("Did the flap move? Tap The flap moved, It did not move, or It moved and came back.");
      endLine();
      return;
    case Q_ASK:
      if (qMoved < 0 && in < Q_ASK_MS) return;
      if (nSent) sentLog[nSent - 1].moved = (int8_t)qMoved;
      if (qMoved == 1) qFlapOpen = !qFlapOpen;
      else if (qMoved < 0) qFlapOpen = true;   // unknown: have the user look
      setRoundState(Q_AFTER);
      return;
    case Q_AFTER: {
      if (in < Q_AFTER_MS) return;
      if (qMoved >= 0) {
        askState(qFlapOpen);
        roundListen();
      }
      if (legKind() == rep::LEG_SEND && nSent && sentLog[nSent - 1].refused() && !qFresh) {
        qFresh = true;
        stamp();
        out.println("The drive acknowledged the message of 27.12.2026 but did not act on it. From now on the board "
                    "sends the newest press it heard instead.");
        endLine();
      }
      bool again = legKind() == rep::LEG_SEND_CLOSED && qMoved == 1;
      if (again && qLeg + 1 < roundDef().n) startLeg(qLeg + 1);
      else endRound();
      return;
    }
    case Q_END:
      if (in >= (qFlapOpen ? Q_END_CLOSE_MS : Q_END_MS)) finishStep();
      return;
  }
}

static long roundLeftMs() {
  long in = (long)(millis() - qStateMs);
  switch (qState) {
    case Q_PRESS:
      return qLastHeard ? (long)Q_MOVE_MS - (long)(millis() - qHeardMs) : (long)(Q_PROMPT_MS + Q_NO_PRESS_MS) - in;
    case Q_GATE: return (long)R_GATE_MS - in;
    case Q_SEND: return (long)Q_SEND_MS - in;
    case Q_ASK: return (long)Q_ASK_MS - in;
    case Q_AFTER: return (long)Q_AFTER_MS - in;
    default: return (long)(qFlapOpen ? Q_END_CLOSE_MS : Q_END_MS) - in;
  }
}

static const char *roundInstruction() {
  switch (qState) {
    case Q_PRESS: return qLastHeard ? "The board heard the switch. Let the flap finish moving." : curDef->instruction;
    case Q_GATE:
      if (legKind() == rep::LEG_SEND_CLOSED)
        return "Check that the flap is CLOSED; if it is not, press the switch first and let it close. Then keep clear: it "
               "may OPEN as soon as you tap. The board sends the same close message to see what it does to a closed flap.";
      if (legKind() == rep::LEG_SEND_AGAIN)
        return "The flap opened. Keep clear: the board can now send exactly the same message a second time running. It "
               "may close at once.";
      return qLastHeard ? "Check that the flap is OPEN; if it is not, press the switch first and let it open. Then check that "
                          "nothing is in its way: it may close as soon as you tap."
                        : "The board did not hear the switch. If the flap is closed, open it with the switch first. If it "
                          "is OPEN and nothing is in its way, tap: it may close at once.";
    case Q_SEND: return "Sending. Keep clear of the flap.";
    case Q_ASK: return "Sent. Wait a few seconds, then say what the flap did. Watch it: if it moves and comes back "
                             "by itself, tap that button.";
    case Q_AFTER: return "Thank you. The board asks the drive for its state.";
    default:
      if (qFlapOpen) return "If the flap is open, close it with the switch now.";
      if (qTimedOut || qNotSent) return "Nothing was sent in this step.";
      return "Done. The next step follows.";
  }
}

static const char *roundCount() {
  switch (qState) {
    case Q_PRESS: return qLastHeard ? "Press heard" : "Press the switch now";
    case Q_GATE: return "Waiting for you";
    case Q_ASK: return "Tap what the flap did";
    case Q_END: return qFlapOpen ? "Close the flap with the switch" : "";
    default: return "";
  }
}

// The board waits for the user's go before it sends a message that can move the flap.
static bool gateOpen() {
  if (!testOn || !curDef) return false;
  return (curDef->kind == cab::STEP_REPLAY && rState == R_GATE) || (inRound() && qState == Q_GATE);
}
static uint32_t gateSince() { return inRound() ? qStateMs : rStateMs; }

static void cmdConfirm() {
  if (!gateOpen()) {
    out.println("Nothing to confirm now.");
    endLine();
    return;
  }
  if (inRound()) qConfirm = true;
  else rConfirm = true;
  addMark("confirmed: send close");
}

static void exactReport() {
  const ExactCount &e = exCount[testStep];
  stamp();
  out.printf("Step %d result (channel %u, Blum's own addresses): %u whole frames (switch 0x0A: %u, 0x0B: %u, "
             "empty: %u, other: %u), %u cut, %u damaged\n", testStep + 1, exactCh, e.whole, e.sw0A, e.sw0B, e.empty,
             e.other, e.cut, e.damaged);
  for (int p = 0; p < curDef->nPrompts; p++)
    out.printf("  press %d: %u whole frames, %u of them empty\n", p + 1, e.nearPrompt[p], e.emptyNearPrompt[p]);
  endLine();
}

// ---------- talk test: summary ----------

// What the faults while sending point to, by the cause read from the
// module's registers at each one.
static void sumTxFaults() {
  uint16_t total = 0;
  for (int k = 0; k < talk::TXF_COUNT; k++) total += txFaultKinds[k];
  if (!total) return;
  uint16_t restarts = txFaultKinds[talk::TXF_RESTARTED];
  uint16_t silent = txFaultKinds[talk::TXF_NO_ANSWER] + txFaultKinds[talk::TXF_ZEROS];
  uint16_t unsent = txFaultKinds[talk::TXF_NOT_SENT];
  uint16_t late = txFaultKinds[talk::TXF_LATE];
  uint16_t unfinished = txFaultKinds[talk::TXF_STUCK];
  uint16_t other = total - restarts - silent - unsent - late - unfinished;
  sumLine("Sending: the module failed %u time(s): %u restart(s), %u without any answer, %u frame(s) never sent, "
          "%u not reported finished, %u late, %u other (the cause of each is in the log).", total, restarts, silent,
          unsent, unfinished, late, other);
  if (restarts)
    sumLine("A restart means the module's supply dropped while it sent: solder a capacitor (10 uF or more) across "
            "its supply pins (GND and VCC), right at the module.");
  if (silent) sumLine("No answer at all means a wire or the 3.3 V supply: resolder the module's wires.");
  if (unsent) sumLine("A frame never sent although the module was ready points to the CE wire (GPIO 1): resolder it.");
  if (unfinished)
    sumLine("A send not reported finished, with the module's settings intact, is not a wiring or supply sign: send "
            "me the log.");
  if (late) sumLine("A late send is the board being busy, not the module: nothing to fix.");
  if (other) sumLine("For the other faults, send me the log.");
}

static void printTalkSummary() {
  summaryText = "";
  char rawName[16];
  snprintf(rawName, sizeof rawName, "c%03u.bin", sessionNo);
  out.println();
  sumLine("=== Talk test summary ===");
  if (!sumModule()) return;

  // What exact listening heard.
  uint16_t byPipe[6] = {0, 0, 0, 0, 0, 0};
  uint16_t switchWhole = 0;
  for (int s = T_L4; s <= T_PUSH; s++) {
    if (!stepRan[s]) continue;
    const ExactCount &e = exCount[s];
    for (int i = 0; i < 6; i++) byPipe[i] += e.byPipe[i];
    if (s == T_PUSH) continue;
    switchWhole += e.sw0A + e.sw0B;
    sumLine("Channel %u, switch presses: %u whole frames (switch 0x0A: %u, 0x0B: %u, empty: %u, other: %u), %u cut, "
            "%u damaged%s.", EXACT_PLAN[s].ch, e.whole, e.sw0A, e.sw0B, e.empty, e.other, e.cut, e.damaged,
            skippedByHand[s] ? " (step skipped by hand)" : "");
  }
  {
    uint16_t cut = 0;
    for (int s = T_L4; s <= T_PUSH; s++) cut += exCount[s].cut;
    if (cut)
      sumLine("Cut frames claim more than 14 bytes: either longer messages than the switch's, or a damaged length "
              "field. Their CRC could not be checked; the log shows their first bytes.");
  }
  {
    char heardList[200] = "", silent[64] = "";
    for (int i = 1; i < 6; i++) {
      size_t n = strlen(byPipe[i] ? heardList : silent);
      char *b = byPipe[i] ? heardList : silent;
      size_t size = byPipe[i] ? sizeof heardList : sizeof silent;
      if (byPipe[i]) snprintf(b + n, size - n, "%sDD 51 A7 F3 %02X (%u)", n ? ", " : "", talk::PIPE_LAST[i], byPipe[i]);
      else snprintf(b + n, size - n, "%s%02X", n ? ", " : "", talk::PIPE_LAST[i]);
    }
    if (heardList[0]) sumLine("Addresses heard: %s. Silent: %s.", heardList, silent[0] ? silent : "none");
    if (byPipe[0]) sumLine("The extra address of a step (pipe 0) was heard %u time(s): see the log.", byPipe[0]);
  }
  if (switchWhole) {
    char seq[220] = "";
    int shown = 0;
    int b12[2] = {-1, -1};   // byte 12 of the 14-byte frame on open and on close presses
    bool b12Mixed[2] = {false, false};
    for (int i = 0; i < nHeard && shown < 24; i++) {
      const talk::Heard &h = heard[i];
      int type = talk::switchType(h);
      if (!h.full || type < 0 || h.n < 6) continue;
      size_t n = strlen(seq);
      snprintf(seq + n, sizeof seq - n, "%s%02X:%02X", n ? " " : "", type, h.payload[5]);
      shown++;
      if (type == 0x0B && h.n >= 13 && h.prompt >= 0) {
        int k = h.closePress ? 1 : 0;
        if (b12[k] >= 0 && b12[k] != h.payload[12]) b12Mixed[k] = true;
        b12[k] = h.payload[12];
      }
    }
    sumLine("Switch frames in order (type:byte 5): %s.", seq);
    char b12Text[2][16];
    for (int k = 0; k < 2; k++) {
      if (b12[k] < 0) snprintf(b12Text[k], sizeof b12Text[k], "not recorded");
      else if (b12Mixed[k]) snprintf(b12Text[k], sizeof b12Text[k], "varies");
      else snprintf(b12Text[k], sizeof b12Text[k], "0x%02X", b12[k]);
    }
    sumLine("Byte 12 of the 14-byte frame: %s on open presses, %s on close presses.", b12Text[0], b12Text[1]);
  } else if (stepRan[T_L4] || stepRan[T_L52]) {
    sumLine("No switch frame was recorded whole. If the flap moved at the presses, send me %s and the log.", rawName);
  }
  if (heardDropped) sumLine("(%lu frames were printed but not kept for the summary: the list was full.)", (unsigned long)heardDropped);

  if (stepRan[T_PUSH] && skippedByHand[T_PUSH]) {
    sumLine("Front push: step skipped by hand, no conclusion.");
  } else if (stepRan[T_PUSH]) {
    const ExactCount &e = exCount[T_PUSH];
    uint16_t all = e.nearPrompt[0], empty = e.emptyNearPrompt[0];
    if (all > empty)
      sumLine("Front push: %u frame(s) with data on Blum's addresses after the push. Something transmits when the "
              "front is pushed, so the final device may learn of front openings by radio.", all - empty);
    else if (all)
      sumLine("Front push: only %u empty frame(s) after the push. An empty frame is an acknowledgement; the frame it "
              "answered was not heard, so this does not show that the drive transmits when pushed.", all);
    else
      sumLine("Front push: nothing on Blum's addresses on channel 52 after the push. For front openings the final "
              "device probably needs a sensor of its own (a reed contact).");
  }

  uint16_t roundsAt[2] = {0, 0}, txFaults = 0;
  for (int a = 0; a < N_PROBE; a++)
    for (int k = 0; k < 2; k++) {
      roundsAt[k] += probe[a][k].rounds;
      txFaults += probe[a][k].faults;
    }
  if (stepRan[T_PROBE] && !roundsAt[0] && !roundsAt[1]) {
    sumLine("Acknowledgements: not measured (%s).", txFaults ? "the module failed while sending" : "the step was skipped");
  } else if (stepRan[T_PROBE]) {
    const ProbeCell &lo = probe[0][0], &hi = probe[0][1];
    if (lo.acked + hi.acked) {
      char chans[24] = "";
      for (int c = 0; c < cab::NCH; c++) {
        if (!(lo.ackByCh[c] + hi.ackByCh[c])) continue;
        size_t n = strlen(chans);
        snprintf(chans + n, sizeof chans - n, "%s%u", n ? ", " : "", cab::CHANNELS[c]);
      }
      sumLine("Acknowledgements: YES. The drive acknowledged this module on DD 51 A7 F3 01 in %u of %u rounds (low "
              "power %u of %u, high power %u of %u), on channel %s. This clone module can talk to the drive.",
              lo.acked + hi.acked, lo.rounds + hi.rounds, lo.acked, lo.rounds, hi.acked, hi.rounds, chans);
    } else if (probeAckedAt(0) || probeAckedAt(1)) {
      sumLine("Acknowledgements: none on DD 51 A7 F3 01, but on another address (see below), so this module's "
              "acknowledgements work.");
    } else {
      const char *powers = roundsAt[0] && roundsAt[1] ? "at low and high power"
                           : (roundsAt[0] ? "at low power only (the step ended early)" : "at high power only");
      sumLine("Acknowledgements: NONE, on any of the %d addresses and channels 4, 52 and 10, %s. Either this clone "
              "sets the \"no acknowledgement\" bit the wrong way round (a known Si24R1 fault) or the drive does not "
              "answer there. A genuine nRF24L01+ module settles which.", N_PROBE, powers);
    }
    for (int a = 1; a < N_PROBE; a++) {
      uint16_t acked = probe[a][0].acked + probe[a][1].acked;
      if (!acked) continue;
      uint8_t air[5];
      talk::addrFromId(PROBE_ADDRS[a].id, PROBE_ADDRS[a].last, air);
      sumLine("Also acknowledged: %02X %02X %02X %02X %02X (%s), %u time(s).", air[0], air[1], air[2], air[3], air[4],
              PROBE_ADDRS[a].name, acked);
    }
    for (int a = 0; a < N_PROBE; a++)
      for (int k = 0; k < 2; k++)
        if (probe[a][k].ackLen) {
          char hex[100] = "";
          for (int i = 0; i < probe[a][k].ackLen; i++) {
            size_t n = strlen(hex);
            snprintf(hex + n, sizeof hex - n, "%s%02X", i ? " " : "", probe[a][k].ackPayload[i]);
          }
          sumLine("An acknowledgement carried data (%s): %s.", PROBE_ADDRS[a].name, hex);
          k = 2;
        }
  }
  sumTxFaults();

  if (replaySkipped) {
    sumLine("Replay: not tried. No close press of the switch was recorded whole, so there was nothing to replay.");
  } else if (!replayPlanned) {
    sumLine("Replay: not reached.");
  } else if (replayTimedOut) {
    sumLine("Replay: not sent, no confirmation within 90 s.");
  } else if (!replaySent) {
    sumLine("Replay: not sent (the step was skipped or the module did not answer).");
  } else {
    char s7[72] = "", s14[72];
    if (plan.withShort && rShort.acked)
      snprintf(s7, sizeof s7, "7-byte frame acknowledged on channel %u, ", rShort.ch);
    else if (plan.withShort)
      snprintf(s7, sizeof s7, "7-byte frame not acknowledged (sent on %u channel%s), ", rShort.tries,
               rShort.tries == 1 ? "" : "s");
    if (rShort.fault) snprintf(s14, sizeof s14, "then the module stopped answering");
    else if (rLong.acked) snprintf(s14, sizeof s14, "14-byte frame acknowledged on channel %u", rLong.ch);
    else snprintf(s14, sizeof s14, "14-byte frame not acknowledged (sent on %u channel%s)", rLong.tries,
                  rLong.tries == 1 ? "" : "s");
    sumLine("Replay: sent the close recorded in step %d (%s%s).", plan.fromStep + 1, s7, s14);
    if (rShort.fault || rLong.fault)
      sumLine("The module stopped answering during the replay, so it is not known what reached the drive.");
    if (replayMoved == 0 && !replayHeardOpen)
      sumLine("Careful: the board had not heard the switch open the flap before the replay, so the flap may already "
              "have been closed. Read the next line with that in mind.");
    if (replayMoved == 1) {
      sumLine("RESULT: the flap closed on the replayed message. The drive accepts a recorded close press, so the "
              "auto-close device can work by replaying it. Next: check that it keeps working after more real "
              "presses (byte 5 changes at every frame).");
      if (!rLong.acked)
        sumLine("The drive acted on frames it did not acknowledge: they reach it, but no acknowledgement comes back "
                "(probably the clone's flipped bit). The final device can repeat each frame instead of waiting for "
                "an acknowledgement.");
    }
    else if (replayMoved == 0 && rLong.acked)
      sumLine("RESULT: the drive acknowledged the replayed message but the flap did not move, so it rejects a "
              "repeated message (byte 5 probably works as a rolling code). Next: pair the board as a device of its "
              "own instead of replaying.");
    else if (replayMoved == 0)
      sumLine("RESULT: the flap did not move, and the replayed frames were not acknowledged, so it is open whether "
              "they reached the drive in a form it accepts. The acknowledgement line above tells which way to go.");
    else
      sumLine("Replay: you did not say whether the flap moved. Tell me what it did.");
  }
  if (movedYes || movedNo) sumLine("You reported: the flap moved %d time(s), did not move %d time(s).", movedYes, movedNo);
  if (storageOk) {
    char size[24];
    sizeText(size, sizeof size, rawBytes + rawLen);
    sumLine("Files on the board: r%03u.log (everything above) and %s (%s of raw captures).", sessionNo, rawName, size);
  }
  endLine();
}

// ---------- repeat test: summary ----------

static void sumSends() {
  static const char *const WHAT[] = {"", "", "open flap", "closed flap", "open flap, same message twice running"};
  for (int i = 0; i < nSent; i++) {
    const rep::Sent &e = sentLog[i];
    const char *did = e.moved < 0 ? "you did not say what it did"
                      : e.moved == rep::MOVED_BACK ? "it moved and CAME BACK"
                      : e.moved ? (e.kind == rep::LEG_SEND_CLOSED ? "it OPENED" : "it CLOSED") : "it did not move";
    char ack[48];
    if (e.fault) snprintf(ack, sizeof ack, "the module failed while sending");
    else if (e.acked7 && e.acked14) snprintf(ack, sizeof ack, "both frames acknowledged");
    else snprintf(ack, sizeof ack, "7-byte frame %s, 14-byte frame %s", e.acked7 ? "ok" : "no ack", e.acked14 ? "ok" : "no ack");
    sumLine("Round %u, %s: %s (%s; %s, counter %02X).", e.round, WHAT[e.kind], did, ack,
            e.fresh ? "a press heard today" : "message of 27.12.2026", e.count);
    if (e.moved == rep::MOVED_BACK)
      sumLine("  The 14-byte frame went out %u time(s) until acknowledged: it probably arrived twice, and the drive acted "
              "on both. Not counted below.", e.tries);
  }
  if (!nSent) sumLine("No message was sent.");
}

static void printRepeatSummary() {
  summaryText = "";
  out.println();
  sumLine("=== Repeat test summary ===");
  if (!sumModule()) return;
  sumSends();

  // [0] the message of 27.12.2026, [1] a press heard in this test
  int answered[2] = {0, 0}, closed[2] = {0, 0}, refused[2] = {0, 0};
  int onClosed = -1, again = -1;
  bool onClosedAck = false, againAck = false;
  for (int i = 0; i < nSent; i++) {
    const rep::Sent &e = sentLog[i];
    if (e.moved < 0 || e.moved == rep::MOVED_BACK) continue;
    if (e.kind == rep::LEG_SEND) {
      answered[e.fresh]++;
      if (e.moved) closed[e.fresh]++;
      else if (e.refused()) refused[e.fresh]++;
    } else if (e.kind == rep::LEG_SEND_CLOSED) { onClosed = e.moved; onClosedAck = e.acked14; }
    else { again = e.moved; againAck = e.acked14; }
  }
  if (answered[0]) {
    if (closed[0] == answered[0])
      sumLine("RESULT, old message: the message of 27.12.2026 closed the open flap %d of %d times, with real presses in "
              "between. The device can keep replaying one recorded message.", closed[0], answered[0]);
    else if (refused[0])
      sumLine("RESULT, old message: it closed the open flap %d of %d times; the drive acknowledged it %d time(s) without "
              "acting. One recorded message is not reliable.", closed[0], answered[0], refused[0]);
    else
      sumLine("RESULT, old message: it closed the open flap %d of %d times. The failures were not acknowledged, so the "
              "radio link failed, not the message: put the board closer and repeat.", closed[0], answered[0]);
  }
  if (answered[1])
    sumLine("RESULT, new message: a press heard in this test closed the open flap %d of %d times.", closed[1], answered[1]);
  if (onClosed == 1)
    sumLine("RESULT, closed flap: the message OPENED it. It is a toggle: the device must know that the flap is open "
            "before it sends.");
  else if (onClosed == 0 && onClosedAck && !closed[0] && !closed[1])
    sumLine("RESULT, closed flap: it stayed closed, but the messages did not move an open flap either, so this shows "
            "nothing.");
  else if (onClosed == 0 && onClosedAck)
    sumLine("RESULT, closed flap: it stayed closed, although the drive acknowledged the message. In this one try, "
            "sending to a closed flap did no harm.");
  else if (onClosed == 0)
    sumLine("RESULT, closed flap: it stayed closed, but the message was not acknowledged, so this shows nothing.");
  if (again == 1)
    sumLine("RESULT, twice running: the drive acted on exactly the same message twice in a row. The device must not send "
            "it a second time to be safe: that would move the flap back.");
  else if (again == 0 && againAck)
    sumLine("RESULT, twice running: the drive ignored exactly the same message the second time.");

  if (qAsked) {
    sumLine("Presses: the board heard %d of the %d presses it asked for, on channel 4 alone. By the switch's own counter "
            "it missed %u.", qAskedHeard, qAsked, presses.missed);
    if (qAskedHeard == qAsked && !presses.missed)
      sumLine("So far one module on channel 4 is enough. Count presses, left running for a day, gives a firmer number.");
    else if (!presses.heard || moduleFaults)
      sumLine("This says nothing about a second module: %s.", moduleFaults ? "this one failed during the test"
              : "this one heard no press at all, so look at its place and its wiring first");
    else
      sumLine("One module on channel 4 misses presses: a second one on channel 52 (CE 22, CSN 23) is worth adding.");
  }
  int b = rep::stateByte(samples, nSamples);
  int seen[2] = {0, 0};
  for (int i = 0; i < nSamples; i++) seen[samples[i].open]++;
  if (b >= 0) {
    uint8_t v[2] = {0, 0};
    for (int i = 0; i < nSamples; i++) v[samples[i].open] = samples[i].p[b];
    sumLine("Flap position by radio: YES, it seems. Byte %d of the drive's answer was %02X in all %d readings with the "
            "flap open and %02X in all %d with it closed.", b, v[1], seen[1], v[0], seen[0]);
  } else if (b == rep::SB_NONE) {
    sumLine("Flap position by radio: no. No byte of the drive's answer followed the flap (%d readings open, %d closed; "
            "all in the log).", seen[1], seen[0]);
  } else {
    sumLine("Flap position by radio: not enough answers with data to tell (%d open, %d closed).", seen[1], seen[0]);
  }
  sumTxFaults();
  if (storageOk) {
    char size[24];
    sizeText(size, sizeof size, rawBytes + rawLen);
    sumLine("Files on the board: r%03u.log (everything above) and c%03u.bin (%s of raw captures).", sessionNo, sessionNo, size);
  }
  endLine();
}

static void startStep();

// Moves on to the next step that should run.
static void testAdvance() {
  idleAll();
  for (;;) {
    testStep++;
    if (testStep >= stepCount) { testOn = false; curDef = nullptr; return; }
    const cab::StepDef &d = stepList[testStep];
    if (d.kind == cab::STEP_SUMMARY || d.runIf != cab::RUN_IF_NO_FRAMES || !framesFound()) break;
    stepSkipped[testStep] = true;
    stamp();
    out.printf("Step %d skipped (%s): frames already found.\n", testStep + 1, d.title);
    endLine();
  }
  startStep();
}

static void startStep() {
  curDef = &stepList[testStep];
  stepStartMs = millis();
  st.clear();
  memset(timeline, 0, sizeof timeline);
  for (int i = 0; i < cab::MAX_PROMPTS; i++) prompted[i] = false;
  stepRan[testStep] = true;
  if (curDef->kind != cab::STEP_SUMMARY) {
    stamp();
    out.printf("--- Step %d of %d: %s ---\n", testStep + 1, stepCount - 1, curDef->title);
    endLine();
  }
  switch (curDef->kind) {
    case cab::STEP_CHECK:
      runCheck();
      if (!checkModuleOk) { testStep = stepCount - 2; testAdvance(); }
      break;
    case cab::STEP_QUIET:
      startScan(ENV_SWEEPS);
      scanForTest = true;
      break;
    case cab::STEP_LISTEN: {
      bool twoM = curDef->rateMode == cab::RATE_2M || (curDef->rateMode == cab::RATE_BEST && best2M);
      bool hop = curDef->chanMode == cab::CH_HOP;
      beginListen(hop, cab::CHANNELS[bestIdx], twoM);
      break;
    }
    case cab::STEP_EXACT: {
      uint8_t extra[5];
      talk::addrFromId(EXACT_PLAN[testStep].extraId, EXACT_PLAN[testStep].extraLast, extra);
      beginExact(EXACT_PLAN[testStep].ch, extra);
      stamp();
      out.printf("Listening on channel %u to DD 51 A7 F3 01, 02, 00, 03, 04 and ", exactCh);
      printHex(extra, 5);
      out.println(". The board never answers.");
      endLine();
      break;
    }
    case cab::STEP_PROBE:
      probeRound = probeAddrNext = 0;
      break;
    case cab::STEP_REPLAY: {
      plan = talk::planReplay(heard, nHeard);
      if (!plan.ok) {
        replaySkipped = true;
        stepSkipped[testStep] = true;
        stamp();
        out.println("Step skipped: no close press of the switch was recorded whole, so there is nothing to replay.");
        endLine();
        testAdvance();
        break;
      }
      replayPlanned = true;
      setReplayState(R_OPEN);
      rConfirm = false;
      printPlan();
      uint8_t extra[5];
      talk::addrFromId(EXACT_PLAN[testStep].extraId, EXACT_PLAN[testStep].extraLast, extra);
      beginExact(plan.ch, extra);
      break;
    }
    case cab::STEP_ROUND:
      startRound();
      break;
    default:
      if (testId == TEST_REPEAT) printRepeatSummary();
      else if (testId == TEST_TALK) printTalkSummary();
      else printSummary();
      testOn = false;
      testDone = true;
      curDef = nullptr;
      stamp();
      out.printf("=== %s test finished ===\n", testId == TEST_REPEAT ? "Repeat" : (testId == TEST_TALK ? "Talk" : "Cabinet"));
      endLine();
      break;
  }
}

static void finishStep() {
  idleAll();
  scanForTest = false;
  if (curDef->kind == cab::STEP_QUIET) quietReport();
  else if (curDef->kind == cab::STEP_LISTEN) listenReport();
  else if (curDef->kind == cab::STEP_EXACT) exactReport();
  else if (curDef->kind == cab::STEP_PROBE) probeReport();
  if (curDef->wifiOff && !wifiOn) {
    wifiStart();
  }
  testAdvance();
}

static void testTick(uint32_t now) {
  if (!testOn || !curDef) return;
  uint32_t t = now - stepStartMs;
  for (int i = 0; i < curDef->nPrompts; i++) {
    if (prompted[i] || t < curDef->promptSec[i] * 1000UL) continue;
    prompted[i] = true;
    stamp();
    out.printf("PRESS %d: %s\n", i + 1, curDef->promptText[i]);
    endLine();
  }
  if (curDef->wifiOff && wifiOn && t >= WIFI_OFF_AT_S * 1000 && t < curDef->seconds * 1000UL) {
    stamp();
    out.println("Wi-Fi off until the end of this step.");
    endLine();
    wifiStop();
  }
  if (curDef->kind == cab::STEP_PROBE) probeTick(t);
  if (curDef->kind == cab::STEP_REPLAY) replayTick(t);   // ends by itself, not after a fixed time
  else if (curDef->kind == cab::STEP_ROUND) roundTick();   // likewise
  else if (t >= curDef->seconds * 1000UL) finishStep();
}

static void startTest(TestId id) {
  if (testOn) {
    out.println("A test is already running.");
    endLine();
    return;
  }
  idleAll();
  testResetResults();
  testId = id;
  stepList = id == TEST_REPEAT ? REPEAT : (id == TEST_TALK ? TALK : STEPS);
  stepCount = id == TEST_REPEAT ? (int)U_COUNT : (id == TEST_TALK ? (int)T_COUNT : (int)S_COUNT);
  testOn = true;
  testDone = false;
  testStep = -1;
  stamp();
  out.printf("=== %s test starts ===\n", id == TEST_REPEAT ? "Repeat" : (id == TEST_TALK ? "Talk" : "Cabinet"));
  endLine();
  testAdvance();
}

static void cmdTest() { startTest(TEST_CABINET); }
static void cmdTalk() { startTest(TEST_TALK); }
static void cmdRepeat() { startTest(TEST_REPEAT); }

static void testStop() {
  idleAll();
  scanForTest = false;
  testOn = false;
  stamp();
  out.printf("Test stopped during step %d.\n", testStep + 1);
  endLine();
  curDef = nullptr;
  if (!wifiOn) {
    wifiStart();
  }
}

static void cmdStop() {
  if (testOn) { testStop(); return; }
  if (mode == IDLE) return;
  Mode was = mode;
  idleAll();
  stamp();
  if (was == LISTEN) out.printf("Sniff stopped: %lu raw captures, %lu frames.\n", (unsigned long)listenRaw, (unsigned long)listenFrames);
  else if (was == EXACT) out.printf("Listening stopped: %lu frames, %lu damaged.\n", (unsigned long)exactFrames, (unsigned long)exactDamaged);
  else if (was == WATCH) out.printf("Watch stopped: %lu signal bursts.\n", (unsigned long)watchEvents);
  else if (was == SCAN) out.println("Scan stopped.");
  endLine();
}

// ---------- self: clone check ----------
// tx sends a few packets that request an acknowledgement and a few that ask for
// none. rx listens on the first 3 bytes of tx's address with its own CRC off, so
// it hands over the rest of the frame raw, including the 9-bit control field.
// A genuine nRF24L01+ sends NO_ACK = 0 when it wants an acknowledgement. Si24R1
// clones are reported to send it inverted when dynamic payloads are on, which
// Blum's protocol uses.

static SelfResult selfOneWay(RF24 &tx, RF24 &rx) {
  SelfResult res = {{0, 0}, {0, 0}, -1};
  // RF24 takes addresses lowest byte first, as the chip's register holds them.
  const uint8_t addr[5] = {0x01, 0xEE, 0xFF, 0xC0, 0xDD};
  // rx pipe 0 assumes the chip sends the address highest byte first (DD C0 FF ...),
  // rx pipe 1 assumes it sends lowest byte first (01 EE FF ...).
  const uint8_t rx0[3] = {0xFF, 0xC0, 0xDD};
  const uint8_t rx1[3] = {0x01, 0xEE, 0xFF};
  const uint8_t air0[3] = {0xDD, 0xC0, 0xFF};
  const uint8_t air1[3] = {0x01, 0xEE, 0xFF};

  fresh(rx);
  rx.setAutoAck(false);
  rx.disableDynamicPayloads();
  rx.disableCRC();
  rx.setPayloadSize(32);
  rx.setAddressWidth(3);
  rx.openReadingPipe(0, rx0);
  rx.openReadingPipe(1, rx1);
  rx.setChannel(SELF_CH);
  rx.startListening();

  fresh(tx);
  tx.setChannel(SELF_CH);
  tx.setAddressWidth(5);
  tx.enableDynamicPayloads();
  tx.enableAckPayload();
  tx.enableDynamicAck();
  tx.setRetries(5, 2);
  tx.openWritingPipe(addr);
  tx.stopListening();

  const uint8_t msg[8] = {'b', 'l', 'u', 'm', 't', 'e', 's', 't'};
  for (int kind = 0; kind < 2; kind++) {         // 0: ask for an ack, 1: ask for none
    for (int n = 0; n < 4; n++) {
      rx.flush_rx();
      tx.write(msg, sizeof msg, kind == 1);       // third argument true = "multicast" = NO_ACK requested
      delay(4);
      uint8_t pipe;
      while (rx.available(&pipe)) {
        uint8_t full[35];
        memcpy(full, pipe == 0 ? air0 : air1, 3);
        rx.read(full + 3, 32);
        esb::Frame f;
        if (!esb::decode(full, 35, f, 5, 0)) continue;
        if (f.len != sizeof msg || memcmp(f.payload, msg, sizeof msg)) continue;
        res.heard[kind]++;
        res.noAck[kind] += f.noAck;
        res.airReversed = pipe == 0;
      }
    }
  }
  tx.stopListening();
  return res;
}

static void reportSelf(const char *txName, const char *rxName, const SelfResult &r) {
  out.printf("\n%s sends, %s listens:\n", txName, rxName);
  if (!r.heard[0] && !r.heard[1]) {
    out.println("  Nothing heard. Check both modules (run i); keep the antennas 2-10 cm apart.");
    return;
  }
  out.printf("  Asking for an acknowledgement: heard %d, NO_ACK bit set in %d\n", r.heard[0], r.noAck[0]);
  out.printf("  Asking for none:               heard %d, NO_ACK bit set in %d\n", r.heard[1], r.noAck[1]);
  out.printf("  Address on air: %s byte first\n", r.airReversed ? "highest (DD ...)" : "lowest");
  bool normalOk = r.heard[0] && r.noAck[0] == 0;
  bool normalInv = r.heard[0] && r.noAck[0] == r.heard[0];
  bool silentOk = !r.heard[1] || r.noAck[1] == r.heard[1];
  if (normalOk && silentOk)
    out.printf("  => %s behaves like a genuine nRF24L01+. Use it for the drive as it is.\n", txName);
  else if (normalInv)
    out.printf("  => %s sends the NO_ACK bit inverted (Si24R1 behaviour). The drive would not answer it\n"
               "     unless the firmware swaps the flag. Note this result.\n", txName);
  else
    out.printf("  => Mixed result. Run self again; if it stays mixed, note the numbers.\n");
}

static void cmdSelf() {
  idleAll();
  okA = fresh(*modA);
  okB = fresh(radioB);
  if (!okA || !okB) {
    out.println("The self-test needs two modules (A and B). Run i to see which one is missing.");
    idleAll();
    endLine();
    return;
  }
  stamp();
  out.printf("Self-test on channel %u (%u MHz), lowest power ...\n", SELF_CH, 2400 + SELF_CH);
  SelfResult ab = selfOneWay(*modA, radioB);
  SelfResult ba = selfOneWay(radioB, *modA);
  reportSelf("Module A", "module B", ab);
  reportSelf("Module B", "module A", ba);
  idleAll();
  out.println("\nModule A is the one that will talk to the drive: its result is the one that counts.");
  endLine();
}

// ---------- marks ----------

static void addMark(const char *text) {
  stamp();
  out.printf("MARK %s\n", text && *text ? text : "button");
  endLine();
  flashMarkUntil = millis() + 300;
}

static void markMoved(bool moved) {
  char text[48];
  snprintf(text, sizeof text, "step %d: the flap %s", testStep + 1, moved ? "moved" : "did NOT move");
  if (moved) movedYes++;
  else movedNo++;
  if (testOn && curDef && curDef->kind == cab::STEP_REPLAY && rState == R_ASK && replayMoved < 0)
    replayMoved = moved ? 1 : 0;
  if (inRound() && qState == Q_ASK && qMoved < 0) qMoved = moved ? 1 : 0;
  addMark(text);
}

// ---------- files ----------

// One raw capture record as a text line: ms channel rate pipe rpd step hex.
// Exact listening shows its pipe as x0-x5 and only the bytes it captured.
static int rawLine(const uint8_t *r, char *line, size_t size) {
  uint32_t ms = r[0] | (r[1] << 8) | ((uint32_t)r[2] << 16) | ((uint32_t)r[3] << 24);
  bool exact = r[5] & 0x20;
  char pipe[4];
  if (exact) snprintf(pipe, sizeof pipe, "x%u", (unsigned)(r[5] & 7));
  else snprintf(pipe, sizeof pipe, "%u", (unsigned)(r[5] & 3));
  int n = snprintf(line, size, "%lu %u %s %s %u %u ", (unsigned long)ms, r[4], (r[5] & 0x80) ? "2M" : "1M", pipe,
                   (r[5] >> 6) & 1, r[6]);
  int bytes = exact && r[7] && r[7] <= 32 ? r[7] : 32;
  for (int i = 0; i < bytes && n + 3 < (int)size; i++) n += snprintf(line + n, size - n, "%02X", r[8 + i]);
  if (n + 2 < (int)size) { line[n++] = '\n'; line[n] = 0; }
  return n;
}
static const char RAW_HEADER[] =
    "# ms channel rate pipe rpd step raw (pipe 1: the bytes after AA DD; pipe x0-x5: exact listening, the bytes "
    "after the 5-byte address; step 11-16: talk test)\n";

// Parses "r004.log" or "c004.bin" into a flash path. Returns 'r', 'c' or 0.
static char parseName(const char *name, char *path, size_t size, unsigned *no) {
  char kind = 0, e1 = 0, e2 = 0, e3 = 0, extra = 0;
  if (sscanf(name, "%c%u.%c%c%c%c", &kind, no, &e1, &e2, &e3, &extra) != 5) return 0;
  if (kind == 'r' && e1 == 'l' && e2 == 'o' && e3 == 'g') { sessionPath(path, size, *no); return 'r'; }
  if (kind == 'c' && e1 == 'b' && e2 == 'i' && e3 == 'n') { rawPath(path, size, *no); return 'c'; }
  return 0;
}

static void syncFiles() {
  if (logFile) logFile.flush();
  rawFlush();
}

static void cmdFiles() {
  syncFiles();
  unsigned last = storageOk ? lastSession() : 0;
  out.println("Recordings:");
  for (unsigned no = last; no >= 1; no--) {
    char path[24];
    for (int k = 0; k < 2; k++) {
      if (k == 0) sessionPath(path, sizeof path, no);
      else rawPath(path, sizeof path, no);
      File f = LittleFS.open(path, FILE_READ);
      if (!f) continue;
      out.printf("  %s  %u bytes\n", path + 1, (unsigned)f.size());
      f.close();
    }
  }
  if (storageOk)
    out.printf("Free: %u KB\n", (unsigned)((LittleFS.totalBytes() - LittleFS.usedBytes()) / 1024));
  endLine();
}

// Prints a recording to the serial port only, so a computer can save it.
static void cmdDump(const char *name) {
  char path[24];
  unsigned no = 0;
  char kind = parseName(name, path, sizeof path, &no);
  if (!kind) { out.println("dump r004.log or dump c004.bin"); endLine(); return; }
  syncFiles();
  File f = storageOk ? LittleFS.open(path, FILE_READ) : File();
  if (!f) { out.printf("No %s on the board.\n", name); endLine(); return; }
  Serial.printf("----- begin %s, %u bytes -----\n", path + 1, (unsigned)f.size());
  if (kind == 'r') {
    uint8_t buf[256];
    int n;
    while ((n = f.read(buf, sizeof buf)) > 0) Serial.write(buf, n);
  } else {
    Serial.print(RAW_HEADER);
    uint8_t rec[40];
    char line[128];
    while (f.read(rec, 40) == 40) {
      rawLine(rec, line, sizeof line);
      Serial.print(line);
    }
  }
  Serial.printf("\n----- end %s -----\n", path + 1);
  f.close();
}

// ---------- txtest: does the module finish its sends? ----------
// Frames to E7 E7 E7 E7 E7, an address no Blum device listens to, on channels
// 4, 52 and 10 in turn, in groups of 12 like the probe, 20 groups each way:
// first the old way of waiting for the end of a send (status cleared at every
// look), for comparison, then the current way with a fresh start before each
// group at low power, at high power, and with no restart. Nothing acknowledges
// the frames, so each takes its 6 tries (about 9 ms). One group per pass of
// loop(), so the page keeps answering. "txtest nowifi" switches Wi-Fi off
// meanwhile.

static void txtestFinish(bool stopped) {
  txtOn = false;
  txPollClears = false;
  RF24 *r = listener();
  if (r) r->powerDown();
  uint16_t frames = 0, starts = 0, first = 0, later = 0;
  for (int w = 1; w < TXT_WAYS; w++) {   // the current way only
    frames += txtFrames[w];
    starts += txtStarts[w];
    first += txtFirst[w];
    later += txtLater[w];
  }
  stamp();
  out.printf("txtest %s (Wi-Fi %s). Old way: %u failed of %u frames. Current way: %u failed of %u frames (first frame "
             "after a start: %u of %u; later frames: %u of %u).\n", stopped ? "stopped" : "finished",
             txtNoWifi ? "off" : "on", txtFirst[0] + txtLater[0], txtFrames[0], first + later, frames, first, starts,
             later, frames - starts);
  out.printf("By cause, both ways: restarted %u, no answer %u, all zeros %u, powered down %u, never sent %u, stuck %u, late %u, "
             "other %u.\n", txFaultKinds[talk::TXF_RESTARTED], txFaultKinds[talk::TXF_NO_ANSWER],
             txFaultKinds[talk::TXF_ZEROS], txFaultKinds[talk::TXF_POWERED_DOWN], txFaultKinds[talk::TXF_NOT_SENT],
             txFaultKinds[talk::TXF_STUCK], txFaultKinds[talk::TXF_LATE], txFaultKinds[talk::TXF_OTHER]);
  out.println("=== txtest finished ===");
  endLine();
  if (txtWifiWas && !wifiOn) wifiStart();
  txtWifiWas = false;
}

static void txtestTick() {
  if (!txtOn) return;
  RF24 *r = listener();
  if (!r) { txtestFinish(true); return; }
  int w = txtWay;
  bool high = w == 2 || (w != 1 && txtGroup % 2 == 1);
  txPollClears = w == 0;
  bool ok = true, afterStart = false;
  if (w != 3 || txtGroup == 0) {
    ok = setupTx(*r, WARM_AIR, TX_ORDER[0], high);
    afterStart = true;
  } else {
    r->setPALevel(high ? RF24_PA_MAX : RF24_PA_LOW);
  }
  if (!ok) {
    stamp();
    out.println("txtest: the module does not answer.");
    endLine();
    txtestFinish(true);
    return;
  }
  const uint8_t zero = 0x00;
  for (int i = 0; i < TXT_FRAMES; i++) {
    uint8_t ch = TX_ORDER[i % cab::NCH];
    r->setChannel(ch);
    int got = txFrame(*r, &zero, 1);
    txtFrames[w]++;
    bool firstFrame = afterStart;
    if (firstFrame) txtStarts[w]++;
    afterStart = false;
    if (got >= 0) continue;
    (firstFrame ? txtFirst : txtLater)[w]++;
    moduleFaults++;
    int k;
    if (txtShown < TXT_SHOWN) {
      txtShown++;
      stamp();
      out.printf("txtest: %s, group %d, frame %d (channel %u, %s power) did not finish\n", TXT_WAY_NAME[w],
                 txtGroup + 1, i + 1, ch, high ? "high" : "low");
      k = txFaultExplain();
      endLine();
    } else {
      k = txFaultCount();
    }
    txtKinds[w][k]++;
    r->powerDown();   // start again after a fault, whatever the way
    if (!setupTx(*r, WARM_AIR, ch, high)) {
      stamp();
      out.println("txtest: the module does not answer any more.");
      endLine();
      txtestFinish(true);
      return;
    }
    afterStart = true;
  }
  if (w != 3) r->powerDown();
  if (++txtGroup < TXT_GROUPS) return;
  stamp();
  out.printf("txtest, %s: %u frames, %u failed (first frame after a start: %u of %u)", TXT_WAY_NAME[w],
             txtFrames[w], txtFirst[w] + txtLater[w], txtFirst[w], txtStarts[w]);
  for (int k = 0; k < talk::TXF_COUNT; k++)
    if (txtKinds[w][k]) out.printf("; %s: %u", talk::txFaultName(k), txtKinds[w][k]);
  out.println();
  endLine();
  txtGroup = 0;
  txtShown = 0;
  if (++txtWay >= TXT_WAYS) txtestFinish(false);
}

static void cmdTxTest(bool noWifi) {
  if (!needModule()) return;
  idleAll();
  memset(txtFrames, 0, sizeof txtFrames);
  memset(txtStarts, 0, sizeof txtStarts);
  memset(txtFirst, 0, sizeof txtFirst);
  memset(txtLater, 0, sizeof txtLater);
  memset(txtKinds, 0, sizeof txtKinds);
  memset(txFaultKinds, 0, sizeof txFaultKinds);
  txtWay = txtGroup = txtShown = 0;
  txtNoWifi = noWifi;
  txtWifiWas = false;
  stamp();
  out.printf("txtest: %d ways x %d groups x %d one-byte frames to E7 E7 E7 E7 E7 (no Blum device listens there) on "
             "channels 4, 52 and 10, Wi-Fi %s; the first way is the old one, for comparison. About 12 s.\n", TXT_WAYS,
             TXT_GROUPS, TXT_FRAMES, noWifi ? "off" : "on");
  endLine();
  if (noWifi && wifiOn) {
    txtWifiWas = true;
    wifiStop();
  }
  txtOn = true;
}

// ---------- commands ----------

static void printHelp() {
  out.println("Commands: repeat, count [ch], talk, test, skip, confirm, i, scan, watch, sniff [ch|all] [2m], exact [ch], txtest [nowifi], "
              "stop, any, self, m <note>, files, dump <file>, erase");
  endLine();
}

static void handleCommand(String cmd) {
  cmd.trim();
  String low = cmd;
  low.toLowerCase();
  if (!low.length() || low == "stop") { if (txtOn) txtestFinish(true); else cmdStop(); return; }
  if (txtOn) {
    out.println("txtest is running (about 12 s): wait, or stop it (stop).");
    endLine();
    return;
  }
  if (low == "m" || low.startsWith("m ")) { addMark(cmd.length() > 2 ? cmd.c_str() + 2 : ""); return; }
  if (low == "moved") { markMoved(true); return; }
  if (low == "notmoved") { markMoved(false); return; }
  if (low == "movedback") {
    if (inRound() && qState == Q_ASK && qMoved < 0) qMoved = rep::MOVED_BACK;
    addMark("the flap moved and came back");
    return;
  }
  if (low == "files") { cmdFiles(); return; }
  if (low == "confirm") { cmdConfirm(); return; }
  if (low.startsWith("dump ")) { cmdDump(low.c_str() + 5); return; }
  if (low == "skip") {
    if (testOn && curDef && curDef->kind != cab::STEP_SUMMARY) {
      skippedByHand[testStep] = true;
      stamp();
      out.println("Step skipped by hand.");
      endLine();
      finishStep();
    }
    return;
  }
  if (testOn) {
    out.printf("The %s test is running: stop it first (stop), or skip a step (skip).\n", testName());
    endLine();
    return;
  }
  if (low == "test") cmdTest();
  else if (low == "talk") cmdTalk();
  else if (low == "repeat") cmdRepeat();
  else if (low == "count" || low.startsWith("count ")) {
    String rest = low.substring(5);
    rest.trim();
    int ch = rest.length() ? rest.toInt() : 4;
    if (ch < 0 || ch > 125 || (ch == 0 && rest != "0")) { out.println("count or count <0-125>"); endLine(); }
    else cmdCount((uint8_t)ch);
  }
  else if (low == "txtest") cmdTxTest(false);
  else if (low == "txtest nowifi") cmdTxTest(true);
  else if (low == "exact" || low.startsWith("exact ")) {
    String rest = low.substring(5);
    rest.trim();
    int ch = rest.length() ? rest.toInt() : 4;
    if (ch < 0 || ch > 125 || (ch == 0 && rest != "0")) { out.println("exact or exact <0-125>"); endLine(); }
    else cmdExact((uint8_t)ch);
  }
  else if (low == "i") cmdInfo();
  else if (low == "scan") cmdScan();
  else if (low == "watch") cmdWatch();
  else if (low == "sniff" || low.startsWith("sniff ")) {
    String rest = low.substring(5);
    rest.trim();
    bool twoM = rest.endsWith("2m");
    if (twoM) { rest = rest.substring(0, rest.length() - 2); rest.trim(); }
    if (!rest.length()) cmdSniff(false, 4, twoM);
    else if (rest == "all") cmdSniff(true, 4, twoM);
    else {
      int ch = rest.toInt();
      if (ch < 0 || ch > 125 || (ch == 0 && rest != "0")) { out.println("sniff, sniff <0-125>, sniff all; add 2m for 2 Mbps."); endLine(); }
      else cmdSniff(false, (uint8_t)ch, twoM);
    }
  } else if (low == "any") {
    sniffAny = !sniffAny;
    out.printf("Manual sniff shows %s.\n", sniffAny ? "all addresses" : "only addresses starting with DD");
    endLine();
  } else if (low == "self") cmdSelf();
  else if (low == "erase") eraseRecordings();
  else printHelp();
}

// ---------- web page ----------

static const char PAGE_HTML[] PROGMEM = R"HTML(<!doctype html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Blum radio check</title>
<style>
:root{color-scheme:light dark;--bg:light-dark(#f6f3f4,#141012);--ink:light-dark(#1b1416,#eee6e8);--mut:light-dark(#6a5f63,#a99da1);--line:light-dark(#e2dadc,#3a3034);--acc:light-dark(#6e1428,#e8a0b0);--panel:light-dark(#fff,#1e181a);--go:#1d6b35;--front:#8a5a00}
*{box-sizing:border-box}
body{margin:0;padding:14px;font:16px/1.4 -apple-system,system-ui,sans-serif;background:var(--bg);color:var(--ink)}
h1{font:500 22px/1.2 Georgia,serif;margin:0 0 4px}
h2,summary{font:600 13px/1 -apple-system,sans-serif;color:var(--mut);margin:18px 0 8px;text-transform:uppercase;letter-spacing:.08em}
summary{cursor:pointer}
#status,.mut{color:var(--mut);font-size:14px}
p{margin:0 0 10px}
.grid{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:8px}
button{font:600 16px -apple-system,sans-serif;min-height:48px;border-radius:4px;border:1px solid var(--line);background:var(--panel);color:var(--ink);flex:1}
button.on,.big{background:var(--acc);color:var(--bg);border-color:var(--acc)}
.big{width:100%;min-height:60px;font-size:19px}
#c-gate p{font-weight:600}
.row{display:flex;gap:8px;margin-top:8px}
.card{background:var(--panel);border:1px solid var(--line);border-radius:4px;padding:14px;margin-top:8px}
.card h3{font:500 21px/1.25 Georgia,serif;margin:4px 0 6px}
.count{font:600 24px/1.25 -apple-system,sans-serif;margin:12px 0}
input{flex:1;min-width:0;font-size:16px;padding:10px;border-radius:4px;border:1px solid var(--line);background:var(--panel);color:var(--ink)}
pre{font:11px/1.35 ui-monospace,Menlo,monospace;background:var(--panel);border:1px solid var(--line);padding:8px;overflow:auto;border-radius:4px;margin:0;height:34vh;white-space:pre}
#sumtext{height:auto;white-space:pre-wrap;font-size:13px}
#press{position:fixed;inset:0;display:flex;align-items:center;justify-content:center;text-align:center;padding:24px;font:700 34px/1.2 -apple-system,sans-serif;color:#fff;background:var(--go);z-index:9}
#press.front{background:var(--front)}
#bars{display:flex;align-items:flex-end;height:90px;gap:1px;border-bottom:1px solid var(--line)}
#bars div{flex:1;background:var(--mut);min-height:1px}
#bars div.b{background:var(--acc)}
.axis{display:flex;justify-content:space-between;font-size:11px;color:var(--mut)}
a{color:var(--acc)}
.files div{padding:6px 0;border-bottom:1px solid var(--line);font-size:14px}
[hidden]{display:none!important}
</style></head><body>
<h1>Blum radio check</h1>
<div id="status">connecting ...</div>
<section id="intro">
<h2>Repeat test</h2>
<p>About 4 minutes. Before you start: close the flap, leave it alone for 10 minutes if it has just moved a lot, put the board within 1 m of the drive with its antenna in the open, and set your phone's auto-lock to 5 minutes or more.</p>
<p class="mut">The board sends the close message recorded on 27.12.2026 several times, with real presses in between, and once while the flap is closed. It asks you before each one. Press the switch only when the screen says so. At most 10 flap moves, Blum's limit for 10 minutes.</p>
<p class="mut">The board's LED: green means press the switch, white blinking means it waits for your tap. You should hear a beep when you tap Start; if not, check the silent switch.</p>
<button id="b-repeat" class="big">Start repeat test</button>
<h2>Count presses</h2>
<p class="mut">Leave the board near the cabinet, on a charger, and use the flap as usual, for hours if you like. The board only listens, and counts the presses it heard and missed. The line at the top shows the count; tap Stop at the end. If the board loses power, start again: the log is kept.</p>
<div class="row"><button data-c="count" data-m="count">Count presses</button><button data-c="stop">Stop</button></div>
<h2>Talk test</h2>
<p class="mut">Done on 27.12.2026. About 3 minutes. Before you start: close the flap, put the board within 1 m of the drive with its antenna in the open, keep the switch at hand, and set your phone's auto-lock to 5 minutes or more.</p>
<p class="mut">The board listens to the switch on Blum's own addresses, asks the drive for acknowledgements with one-byte frames that carry no Blum command, then offers to send the switch's recorded close message. It sends that message only after you tap Send close. 8 flap moves, within Blum's limit of 10 per 10 minutes.</p>
<p class="mut">The board tells you when to act: on this page with a beep, and on its LED (green: press the switch; yellow: push the front; white blinking: waiting for Send close). You should hear a beep when you tap Start; if not, check the silent switch.</p>
<div class="row"><button id="b-talk">Start talk test</button></div>
<h2>Cabinet test</h2>
<p class="mut">The first test, about 5 minutes: listening only, on all of Blum's channels.</p>
<div class="row"><button id="b-test">Start cabinet test</button></div>
</section>
<section id="card" class="card" hidden>
<div id="c-step" class="mut"></div>
<h3 id="c-title"></h3>
<div id="c-cfg" class="mut"></div>
<p id="c-instr"></p>
<div id="c-count" class="count"></div>
<p id="c-wifi" class="mut" hidden>The board's Wi-Fi is off on purpose. Keep following the countdown; the page reconnects by itself.</p>
<div id="c-gate" hidden><button id="b-send" class="big">Send close</button></div>
<div class="row" id="c-moved"><button id="b-moved">The flap moved</button><button id="b-still">It did not move</button></div>
<div class="row" id="c-back" hidden><button id="b-back">It moved and came back</button></div>
<div class="row"><button id="b-skip">Skip this step</button><button id="b-end">Stop the test</button></div>
</section>
<section id="sum" hidden><h2>Test result</h2><pre id="sumtext"></pre></section>
<div id="press" hidden></div>
<div class="row"><input id="note" placeholder="Note, e.g. switch held 1 m away"><button id="b-mark">Mark</button></div>
<h2>Log</h2>
<pre id="log"></pre>
<h2>Recordings</h2>
<p class="mut">rNNN.log is the text log; cNNN.bin downloads as hex text with every raw capture.</p>
<div class="files" id="files"></div>
<details><summary>Manual tools</summary>
<div class="grid">
<button data-c="watch" data-m="watch">Watch 4 / 10 / 52</button>
<button data-c="scan" data-m="scan">Scan all channels</button>
<button data-c="sniff" data-m="sniff4">Sniff ch 4</button>
<button data-c="sniff all" data-m="sniffall">Sniff 4 / 10 / 52</button>
<button data-c="sniff 52" data-m="sniff52">Sniff ch 52</button>
<button data-c="exact" data-m="exact4">Blum addresses ch 4</button>
<button data-c="exact 52" data-m="exact52">Blum addresses ch 52</button>
<button data-c="stop">Stop</button>
<button data-c="i">Module info</button>
<button data-c="any">All addresses on/off</button>
</div>
<h2>Last scan</h2>
<div id="bars"></div>
<div class="axis"><span>ch 0</span><span>4 · 10 · 52 Blum</span><span>this Wi-Fi 61-83</span><span>125</span></div>
<div class="row"><button data-c="self">Clone self-test</button><button id="b-erase">Delete all recordings</button></div>
</details>
<script>
{
const $=id=>document.getElementById(id);
const get=u=>fetch(u,{cache:'no-store'}).then(r=>{if(!r.ok)throw r;return r.text();});
const cmd=c=>get('/cmd?c='+encodeURIComponent(c)).then(poll).catch(()=>{});
let ac=null,T=null,recv=0,ok=false,wasOn=false,sumShown=false;const fired=new Set();
function beep(){if(!ac)return;try{const o=ac.createOscillator(),g=ac.createGain();o.frequency.value=880;g.gain.value=.3;o.connect(g);g.connect(ac.destination);o.start();o.stop(ac.currentTime+.3);}catch(e){}}
function poll(){
  get('/status').then(t=>{const s=JSON.parse(t);ok=true;$('status').textContent=s.text;T=s.test;recv=Date.now();
    document.querySelectorAll('button[data-m]').forEach(b=>b.classList.toggle('on',s.mode===b.dataset.m));
    if(T.on&&!wasOn){fired.clear();sumShown=false;$('sum').hidden=true;}
    wasOn=!!T.on;
    if(T.done&&!sumShown){sumShown=true;get('/summary').then(x=>{$('sumtext').textContent=x;$('sum').hidden=!x;}).catch(()=>{sumShown=false;});files();}
  }).catch(()=>{ok=false;$('status').textContent='no answer from the board';});
  get('/tail').then(t=>{const l=$('log');const stick=l.scrollTop+l.clientHeight>=l.scrollHeight-20;l.textContent=t;if(stick)l.scrollTop=l.scrollHeight;}).catch(()=>{});
}
function render(){
  const on=!!(T&&T.on);$('intro').hidden=on;$('card').hidden=!on;
  if(!on){$('press').hidden=true;return;}
  const el=Date.now()-recv;
  $('c-step').textContent='Step '+T.n+' of '+T.of+' · '+Math.max(0,Math.ceil((T.left-el)/1000))+' s left';
  $('c-title').textContent=T.title;$('c-cfg').textContent=T.cfg;$('c-instr').textContent=T.instr;
  $('c-wifi').hidden=!(T.wifiOff&&!ok);$('c-moved').hidden=!T.mv;$('c-back').hidden=!T.mb;$('c-gate').hidden=!T.gate;$('b-send').textContent=T.gl;
  const gk='g'+T.n+'-'+T.gate;
  if(T.gate&&!fired.has(gk)){fired.add(gk);beep();if(navigator.vibrate)navigator.vibrate(400);}
  let now=null,next=null;
  for(const p of T.pl){const x=p.d-el;if(x<=0&&x>-2500)now=p;else if(x>0&&(!next||x<next.d-el))next=p;}
  const pr=$('press');
  if(now){pr.textContent=now.t;pr.className=now.k==1?'front':'';pr.hidden=false;if(!fired.has(now.id)){fired.add(now.id);beep();if(navigator.vibrate)navigator.vibrate(400);}}
  else pr.hidden=true;
  $('c-count').textContent=next?'In '+Math.ceil((next.d-el)/1000)+' s: '+next.t:(T.cnt!==undefined?T.cnt:(T.pl.length?'No more presses in this step':'Nothing to press'));
}
function bars(){get('/scan').then(t=>{const v=t.trim().split(',').map(Number);if(v.length<126)return;const m=Math.max(1,...v);
  const b=$('bars');b.replaceChildren(...v.map((x,i)=>{const d=document.createElement('div');d.style.height=(x/m*100)+'%';if(i===4||i===10||i===52)d.className='b';d.title='ch '+i+': '+x;return d;}));}).catch(()=>{});}
function files(){get('/files').then(t=>{const f=$('files');f.replaceChildren();for(const line of t.trim().split('\n').filter(Boolean)){const [n,sz]=line.split(' ');const d=document.createElement('div');const a=document.createElement('a');a.href='/file?n='+encodeURIComponent(n);a.textContent=n;d.append(a,' '+Math.round(sz/1024*10)/10+' KB');f.append(d);}if(!f.children.length)f.textContent='none';}).catch(()=>{});}
document.querySelectorAll('button[data-c]').forEach(b=>b.addEventListener('click',()=>cmd(b.dataset.c)));
function start(c){try{ac=ac||new(window.AudioContext||window.webkitAudioContext)();ac.resume();beep();}catch(e){}cmd(c);}
$('b-test').addEventListener('click',()=>start('test'));
$('b-talk').addEventListener('click',()=>start('talk'));
$('b-repeat').addEventListener('click',()=>start('repeat'));
$('b-send').addEventListener('click',()=>cmd('confirm'));
$('b-moved').addEventListener('click',()=>cmd('moved'));
$('b-still').addEventListener('click',()=>cmd('notmoved'));
$('b-back').addEventListener('click',()=>cmd('movedback'));
$('b-skip').addEventListener('click',()=>cmd('skip'));
$('b-end').addEventListener('click',()=>{const b=$('b-end');if(b.dataset.armed){cmd('stop');delete b.dataset.armed;b.textContent='Stop the test';}else{b.dataset.armed=1;b.textContent='Tap again to stop';setTimeout(()=>{delete b.dataset.armed;b.textContent='Stop the test';},4000);}});
$('b-mark').addEventListener('click',()=>{cmd('m '+($('note').value||'page'));$('note').value='';});
$('note').addEventListener('keydown',e=>{if(e.key==='Enter')$('b-mark').click();});
$('b-erase').addEventListener('click',()=>{const b=$('b-erase');if(b.dataset.armed){fetch('/erase',{method:'POST'}).then(()=>{files();poll();});delete b.dataset.armed;b.textContent='Delete all recordings';}else{b.dataset.armed=1;b.textContent='Tap again to delete';}});
get('/time?t='+encodeURIComponent(new Date().toString())).catch(()=>{});
get('/summary').then(x=>{if(x){$('sumtext').textContent=x;$('sum').hidden=false;}}).catch(()=>{});
poll();bars();files();
setInterval(poll,1000);setInterval(render,200);setInterval(bars,4000);setInterval(files,15000);
}
</script></body></html>)HTML";

static void cleanArg(const char *name, char *buf, size_t size) {
  String value = server.arg(name);
  size_t n = 0;
  for (size_t i = 0; i < value.length() && n + 1 < size; i++) {
    char c = value[i];
    if (c >= 32 && c < 127) buf[n++] = c;
  }
  buf[n] = 0;
}

static const char *modeName() {
  if (testOn) return "test";
  switch (mode) {
    case SCAN: return "scan";
    case WATCH: return "watch";
    case LISTEN:
      if (listenHop) return "sniffall";
      return listenCh == 4 ? "sniff4" : (listenCh == 52 ? "sniff52" : "sniff");
    case EXACT:
      if (countOn) return "count";
      return exactCh == 4 ? "exact4" : (exactCh == 52 ? "exact52" : "exact");
    default: return "idle";
  }
}

static void jsonStr(String &s, const char *v) {
  s += '"';
  for (const char *p = v ? v : ""; *p; p++) {
    char c = *p;
    if (c == '"' || c == '\\') { s += '\\'; s += c; }
    else if ((uint8_t)c < 32) s += ' ';
    else s += c;
  }
  s += '"';
}

static void handleRoot() { server.send(200, "text/html", PAGE_HTML); }

static void handleStatus() {
  char what[96];
  if (testOn) snprintf(what, sizeof what, "%s test, step %d", testName(), testStep + 1);
  else switch (mode) {
    case SCAN: snprintf(what, sizeof what, "scanning, sweep %d of %d", scanSweep, scanTarget); break;
    case WATCH: snprintf(what, sizeof what, "watching ch 4/10/52, %lu bursts", (unsigned long)watchEvents); break;
    case LISTEN:
      if (listenHop) snprintf(what, sizeof what, "sniffing ch 4/10/52, %lu frames", (unsigned long)listenFrames);
      else snprintf(what, sizeof what, "sniffing ch %u, %lu frames", listenCh, (unsigned long)listenFrames);
      break;
    case EXACT:
      if (!countOn) snprintf(what, sizeof what, "Blum addresses on ch %u, %lu frames", exactCh, (unsigned long)exactFrames);
      else snprintf(what, sizeof what, "counting on ch %u: %u presses heard, %u missed", exactCh, presses.heard, presses.missed);
      break;
    default: snprintf(what, sizeof what, "idle"); break;
  }
  char rec[40];
  if (logFile && !logFull) snprintf(rec, sizeof rec, "recording r%03u (%u KB)", sessionNo, (unsigned)(logBytes / 1024));
  else if (logFull) snprintf(rec, sizeof rec, "recording r%03u FULL", sessionNo);
  else snprintf(rec, sizeof rec, "not recording");
  char text[200];
  snprintf(text, sizeof text, "module %s | %s | %s | up %lu s", okA ? "A ok" : "A missing", what, rec,
           (unsigned long)(millis() / 1000));

  String s;
  s.reserve(1400);
  s += "{\"mode\":\"";
  s += modeName();
  s += "\",\"text\":";
  jsonStr(s, text);
  s += ",\"test\":{";
  if (testOn && curDef) {
    long t = (long)(millis() - stepStartMs);
    char cfg[64] = "";
    bool replay = curDef->kind == cab::STEP_REPLAY;
    if (curDef->kind == cab::STEP_LISTEN || (curDef->kind == cab::STEP_QUIET && mode == LISTEN)) {
      if (listenHop) snprintf(cfg, sizeof cfg, "Listening on channels 4, 10 and 52 at %s", listen2M ? "2 Mbps" : "1 Mbps");
      else snprintf(cfg, sizeof cfg, "Listening on channel %u at %s", listenCh, listen2M ? "2 Mbps" : "1 Mbps");
    } else if (curDef->kind == cab::STEP_QUIET) {
      snprintf(cfg, sizeof cfg, "Scanning all channels");
    } else if (mode == EXACT) {
      snprintf(cfg, sizeof cfg, "Listening on channel %u to Blum's own addresses", exactCh);
    } else if (curDef->kind == cab::STEP_PROBE) {
      snprintf(cfg, sizeof cfg, "Sending one-byte frames on channels 4, 52 and 10");
    }
    bool round = inRound();
    bool mv = curDef->kind == cab::STEP_PROBE || (round ? qState == Q_ASK : (replay ? rState == R_ASK : curDef->nPrompts > 0));
    s += "\"on\":1,\"done\":0,\"n\":";
    s += String(testStep + 1);
    s += ",\"of\":";
    s += String(stepCount - 1);
    s += ",\"title\":";
    jsonStr(s, curDef->title);
    s += ",\"cfg\":";
    jsonStr(s, cfg);
    s += ",\"instr\":";
    jsonStr(s, round ? roundInstruction() : (replay ? replayInstruction() : curDef->instruction));
    s += ",\"left\":";
    s += String(round ? roundLeftMs() : replay ? replayLeftMs() : (long)curDef->seconds * 1000 - t);
    s += ",\"wifiOff\":";
    s += curDef->wifiOff ? "1" : "0";
    s += ",\"gate\":";
    s += gateOpen() ? String(1 + (round ? qLeg : 0)) : String(0);   // a new number at each question of a step
    s += ",\"gl\":";
    jsonStr(s, round && legKind() == rep::LEG_SEND_CLOSED ? "Send it to the closed flap" : "Send close");
    if (round) {
      s += ",\"cnt\":";
      jsonStr(s, roundCount());
    } else if (replay) {
      s += ",\"cnt\":";
      const char *cnt = "";
      if (rState == R_OPEN) cnt = "Next, the board asks you before it sends anything";
      else if (rState == R_GATE) cnt = "Waiting for you";
      else if (rState == R_ASK) cnt = "Tap one of the two buttons";
      jsonStr(s, cnt);
    }
    s += ",\"mv\":";
    s += mv ? "1" : "0";
    s += ",\"mb\":";
    s += round && mv ? "1" : "0";
    s += ",\"pl\":[";
    for (int i = 0; i < curDef->nPrompts; i++) {
      if (i) s += ',';
      s += "{\"d\":";
      s += String((long)curDef->promptSec[i] * 1000 - t);
      s += ",\"t\":";
      jsonStr(s, curDef->promptText[i]);
      s += ",\"k\":";
      s += String(curDef->promptKind[i]);
      s += ",\"id\":";
      s += String((testStep + 1) * 10 + i);
      s += '}';
    }
    if (round && qState == Q_PRESS && !qLastHeard) {
      s += "{\"d\":";
      s += String((long)Q_PROMPT_MS - (long)(millis() - qStateMs));
      s += ",\"t\":";
      jsonStr(s, pressText());
      s += ",\"k\":0,\"id\":";
      s += String((testStep + 1) * 10 + qLeg);
      s += '}';
    }
    s += ']';
  } else {
    s += "\"on\":0,\"done\":";
    s += testDone ? "1" : "0";
  }
  s += "}}";
  server.send(200, "application/json", s);
}

static void handleTail() { server.send(200, "text/plain", recent); }
static void handleSummary() { server.send(200, "text/plain", summaryText); }

static void handleScan() {
  String s;
  s.reserve(126 * 4);
  for (int ch = 0; ch < 126; ch++) {
    s += String(scanHits[ch]);
    if (ch < 125) s += ',';
  }
  server.send(200, "text/plain", scanDone || mode == SCAN ? s : String(""));
}

static void handleCmd() {
  char c[80];
  cleanArg("c", c, sizeof c);
  handleCommand(String(c));
  server.send(200, "text/plain", "ok");
}

static void handleFiles() {
  String s;
  if (storageOk) {
    syncFiles();
    unsigned last = lastSession();
    for (unsigned no = last; no >= 1; no--) {
      for (int k = 0; k < 2; k++) {
        char path[24];
        if (k == 0) sessionPath(path, sizeof path, no);
        else rawPath(path, sizeof path, no);
        File f = LittleFS.open(path, FILE_READ);
        if (!f) continue;
        s += String(path + 1) + " " + String((unsigned)f.size()) + "\n";
        f.close();
      }
    }
  }
  server.send(200, "text/plain", s);
}

// Only names of the form rNNN.log and cNNN.bin are served; the path is rebuilt
// from the parsed number, never taken from the request.
static void handleFile() {
  char name[24], path[24];
  cleanArg("n", name, sizeof name);
  unsigned no = 0;
  char kind = parseName(name, path, sizeof path, &no);
  if (!kind) {
    server.send(400, "text/plain", "bad file name");
    return;
  }
  if (kind == 'c' && testOn) {
    server.send(409, "text/plain", "The raw file downloads once the test has finished.");
    return;
  }
  syncFiles();
  bool currentLog = kind == 'r' && logFile && no == sessionNo;
  bool currentRaw = kind == 'c' && rawFile && no == sessionNo;
  if (currentLog) logFile.close();
  if (currentRaw) rawFile.close();
  File f = storageOk ? LittleFS.open(path, FILE_READ) : File();
  if (!f) {
    server.send(404, "text/plain", "no such recording");
  } else if (kind == 'r') {
    server.sendHeader("Content-Disposition", String("attachment; filename=\"blum-") + (path + 1) + ".txt\"");
    server.streamFile(f, "text/plain");
  } else {
    server.sendHeader("Content-Disposition", String("attachment; filename=\"blum-") + (path + 1) + ".txt\"");
    server.setContentLength(CONTENT_LENGTH_UNKNOWN);
    server.send(200, "text/plain", "");
    String chunk;
    chunk.reserve(2200);
    chunk += RAW_HEADER;
    uint8_t rec[40];
    char line[128];
    while (f.read(rec, 40) == 40) {
      rawLine(rec, line, sizeof line);
      chunk += line;
      if (chunk.length() > 2000) { server.sendContent(chunk); chunk = ""; }
    }
    if (chunk.length()) server.sendContent(chunk);
    server.sendContent("");
  }
  if (f) f.close();
  if (currentLog) logFile = LittleFS.open(path, FILE_APPEND);
  if (currentRaw) rawFile = LittleFS.open(path, FILE_APPEND);
}

static void handleErase() {
  if (testOn) {
    server.send(409, "text/plain", "not during the test");
    return;
  }
  eraseRecordings();
  server.send(200, "text/plain", "ok");
}

// The phone's clock, noted once per recording, turns the log's seconds into time of day.
static void handleTime() {
  if (!clockLogged && server.hasArg("t")) {
    char text[80];
    cleanArg("t", text, sizeof text);
    stamp();
    out.printf("phone clock: %s\n", text);
    endLine();
    clockLogged = true;
  }
  server.send(200, "text/plain", "ok");
}

static void setupRoutes() {
  server.on("/", HTTP_GET, handleRoot);
  server.on("/status", HTTP_GET, handleStatus);
  server.on("/tail", HTTP_GET, handleTail);
  server.on("/summary", HTTP_GET, handleSummary);
  server.on("/scan", HTTP_GET, handleScan);
  server.on("/cmd", HTTP_GET, handleCmd);
  server.on("/files", HTTP_GET, handleFiles);
  server.on("/file", HTTP_GET, handleFile);
  server.on("/time", HTTP_GET, handleTime);
  server.on("/erase", HTTP_POST, handleErase);
}

// Wi-Fi channel 13 is allowed in Switzerland and the EU; the country code
// also goes out in the beacons, so phones from elsewhere accept it.
static void wifiStart() {
  WiFi.mode(WIFI_AP);
  esp_err_t cc = esp_wifi_set_country_code("CH", true);
  int ch = WIFI_CHANNEL;
  bool ok = WiFi.softAP(WIFI_SSID, WIFI_PASSWORD, ch, 0, 2);
  if (!ok) {
    ch = WIFI_FALLBACK_CHANNEL;
    ok = WiFi.softAP(WIFI_SSID, WIFI_PASSWORD, ch, 0, 2);
  }
  if (!ok) {
    out.println("Wi-Fi did not start. Serial still works.");
    endLine();
    return;
  }
  WiFi.setTxPower(WIFI_POWER_8_5dBm);   // a phone a few metres away needs no more
  server.begin();
  wifiOn = true;
  wifiChannel = WiFi.channel();
  if (!wifiChannel) wifiChannel = ch;
  stamp();
  out.printf("Wi-Fi: join \"%s\" (password %s) and open http://%s (Wi-Fi channel %d%s)\n", WIFI_SSID, WIFI_PASSWORD,
             WiFi.softAPIP().toString().c_str(), wifiChannel, cc == ESP_OK ? "" : ", country code not set");
  endLine();
}

static void wifiStop() {
  server.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_OFF);
  wifiOn = false;
}

// ---------- LED and button ----------

// green: press the switch now (blinking: in a moment)   yellow: push the front
// white blinking: waiting for Send close (talk and repeat tests)
// red blink: no module    white flash: frame or signal    purple flash: mark
// blue blink: listening or watching    cyan: scanning    green blip: idle
static void setLed(uint8_t r, uint8_t g, uint8_t b) {
#ifdef RGB_BUILTIN
  static uint32_t shown = 0xFFFFFFFF;
  uint32_t wanted = ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
  if (wanted == shown) return;
  shown = wanted;
  rgbLedWrite(RGB_BUILTIN, r, g, b);
#else
  (void)r; (void)g; (void)b;
#endif
}

// 1: act now, 2: in the next 3 s, 0: neither. kind gets the prompt's kind.
static int promptState(uint32_t now, uint8_t *kind) {
  if (!testOn || !curDef) return 0;
  if (inRound()) {
    if (qState != Q_PRESS || qLastHeard) return 0;
    int32_t d = (int32_t)(now - qStateMs) - (int32_t)Q_PROMPT_MS;
    *kind = cab::PROMPT_SWITCH;
    return d >= 0 && d < 2000 ? 1 : (d < 0 && d >= -3000 ? 2 : 0);
  }
  int32_t t = (int32_t)(now - stepStartMs);
  for (int i = 0; i < curDef->nPrompts; i++) {
    int32_t d = t - (int32_t)curDef->promptSec[i] * 1000;
    *kind = curDef->promptKind[i];
    if (d >= 0 && d < 2000) return 1;
    if (d < 0 && d >= -3000) return 2;
  }
  return 0;
}

static void updateLed(uint32_t now) {
  uint8_t kind = 0;
  int ps = promptState(now, &kind);
  uint8_t pr = kind == cab::PROMPT_FRONT ? 90 : 0, pg = kind == cab::PROMPT_FRONT ? 60 : 90;
  if (ps == 1) setLed(pr, pg, 0);
  else if (ps == 2) setLed((now / 250) % 2 ? pr / 6 : 0, (now / 250) % 2 ? pg / 6 : 0, 0);
  else if (gateOpen()) setLed((now / 500) % 2 ? 50 : 0, (now / 500) % 2 ? 50 : 0, (now / 500) % 2 ? 50 : 0);
  else if (now < flashFrameUntil) setLed(60, 60, 60);
  else if (now < flashMarkUntil) setLed(50, 0, 50);
  else if (!okA) setLed((now / 500) % 2 ? 40 : 0, 0, 0);
  else if (mode == SCAN) setLed(0, 30, 30);
  else if (mode == WATCH || mode == LISTEN || mode == EXACT) setLed(0, 0, (now / 400) % 2 ? 40 : 4);
  else setLed(0, (now % 2000) < 80 ? 40 : 0, 0);
}

// Short press: a mark, or Send close while a test waits for it.
// Held for 2 s: start the repeat test, or stop the running test.
static void readButton(uint32_t now) {
  static bool lastRaw = false, pressed = false, longDone = false;
  static uint32_t changedMs = 0, pressedAt = 0;
  bool raw = digitalRead(BOOT_PIN) == LOW;
  if (raw != lastRaw) { lastRaw = raw; changedMs = now; }
  if (raw != pressed && now - changedMs >= 30) {
    pressed = raw;
    if (pressed) { pressedAt = now; longDone = false; }
    else if (!longDone) {
      // Send close only for a press that began while the board was asking.
      if (gateOpen() && (int32_t)(pressedAt - gateSince()) >= 0) cmdConfirm();
      else addMark("button");
    }
  }
  if (pressed && !longDone && now - pressedAt >= 2000) {
    longDone = true;
    if (testOn) cmdStop();
    else cmdRepeat();
  }
}

// ---------- main ----------

// With a computer on the native USB port, wait for it to take long output
// (the module details are about 900 characters); without one, drop the text
// at once instead of slowing the radio loop. The recording and the page get
// everything either way.
static void updateSerialTimeout(uint32_t now) {
#if defined(ARDUINO_USB_MODE) && ARDUINO_USB_MODE && ARDUINO_USB_CDC_ON_BOOT
  static uint32_t lastCheck = 0;
  static int lastHost = -1;
  if (now - lastCheck < 500 && lastHost >= 0) return;
  lastCheck = now;
  int host = HWCDC::isPlugged() ? 1 : 0;
  if (host != lastHost) {
    Serial.setTxTimeoutMs(host ? 100 : 0);
    lastHost = host;
  }
#else
  (void)now;
#endif
}

static String line;

void setup() {
  // Both chip selects high before the bus is used, so an idle module stays off the bus.
  pinMode(A_CSN, OUTPUT); digitalWrite(A_CSN, HIGH);
  pinMode(B_CSN, OUTPUT); digitalWrite(B_CSN, HIGH);
  pinMode(A_CE, OUTPUT); digitalWrite(A_CE, LOW);
  pinMode(B_CE, OUTPUT); digitalWrite(B_CE, LOW);
  pinMode(BOOT_PIN, INPUT_PULLUP);
  readBootReason();
  Serial.begin(115200);
  Serial.setTxTimeoutMs(0);   // until a computer is seen: never wait for one that is not there
  uint32_t t0 = millis();
  while (!Serial && millis() - t0 < 2000) delay(10);
  updateSerialTimeout(millis());
  SPI.begin(PIN_SCK, PIN_MISO, PIN_MOSI);

  storageOk = LittleFS.begin(true);   // formats the flash partition on first use
  out.println("\nnrf24_check: nRF24L01 test for the Blum auto-close project.");
  out.printf("Started after: %s\n", bootReason);
  endLine();
  startRecording();
  setupRoutes();
  wifiStart();
  cmdInfo();
  printHelp();
  out.println("Repeat test: tap Start on the page, type repeat, or hold BOOT for 2 s. The other tests: the page.");
  endLine();
}

void loop() {
  updateSerialTimeout(millis());
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\r') continue;
    if (c == '\n') { handleCommand(line); line = ""; }
    else if (line.length() < 80) line += c;
  }
  if (wifiOn) server.handleClient();
  switch (mode) {
    case SCAN: scanStep(); break;
    case WATCH: watchStep(); break;
    case LISTEN: listenStep(); break;
    case EXACT: exactStep(); break;
    default: delay(2); break;
  }
  txtestTick();
  uint32_t now = millis();
  testTick(now);
  healthCheck(now);
  heartbeat(now);
  readButton(now);
  updateLed(now);
}
