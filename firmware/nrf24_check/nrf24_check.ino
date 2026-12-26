/*
 * nrf24_check: tests the nRF24L01 radio on the ESP32-C6 perfboard, and runs the
 * guided cabinet test that finds out whether it can hear the Blum drive.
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
 *   test       The guided cabinet test, about 5 minutes (also: hold BOOT 2 s)
 *   skip       Go to the next step of the test
 *   i          Is each module there, and what does it report?
 *   scan       Which 2.4 GHz channels are busy, about 11 s (carrier detect)
 *   watch      Report every moment a signal appears on channel 4, 10 or 52
 *   sniff      Listen for Blum frames on channel 4 and print them
 *   sniff 52   The same on another channel; "sniff all" hops over 4, 10 and 52;
 *              add "2m" for 2 Mbps ("sniff all 2m")
 *   stop       End the test, watch or sniff (Enter alone does too)
 *   any        Manual sniff: also print frames whose address does not start with 0xDD
 *   self       Clone check, needs module B: one module sends, the other reads
 *              the NO_ACK bit on air
 *   m <text>   Put a mark in the recording ("m press 1"). A short press on the
 *              BOOT button does the same.
 *   files      List the recordings
 *   dump <f>   Print a recording to the serial port only ("dump r004.log",
 *              "dump c004.bin" as hex lines)
 *   erase      Delete all recordings
 *
 * The nRF24L01 only sends during "self", on channel 80 (2480 MHz) at the lowest
 * power. The board's own Wi-Fi uses Wi-Fi channel 13 (2461-2483 MHz, nRF
 * channels 61-83), clear of Blum's 2404, 2410 and 2452 MHz.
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

enum Mode { IDLE, SCAN, WATCH, LISTEN };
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
//   6    test step (0 = not in the test)
//   7    0
//   8-39 the 32 bytes the module handed over (pipe 1: they follow AA DD)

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

static void rawAppend(const uint8_t *raw, uint8_t ch, uint8_t pipe, bool rpd, uint8_t step) {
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
  r[5] = (listen2M ? 0x80 : 0) | (rpd ? 0x40 : 0) | (pipe & 3);
  r[6] = step;
  r[7] = 0;
  memcpy(r + 8, raw, 32);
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

static void idleAll() {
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

bool testOn = false, testDone = false;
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
bool stepRan[S_COUNT], stepSkipped[S_COUNT];
uint8_t energyMask[S_COUNT][cab::MAX_PROMPTS];    // channels with a clear signal after each prompt
uint16_t framesNear[S_COUNT][cab::MAX_PROMPTS];   // frames of any address after each prompt
// Switch presses per channel: how many were listened to, how many the detector saw.
int switchPrompts[cab::NCH], switchSignals[cab::NCH];
uint32_t quietListenMs = 0;   // when the quiet step started listening (raw captures kept for 10 s)
uint32_t foundBlum = 0, foundBlumNear = 0, foundAcks = 0, foundNoAck = 0;
uint32_t foundByRate[2], foundByCh[cab::NCH];
uint8_t foundAddr[5];
bool foundHaveAddr = false;
uint8_t foundTypes[8];
int foundNTypes = 0;
int movedYes = 0, movedNo = 0;
String summaryText;

static bool framesFound() { return foundBlum > 0 || book.repeated() > 0; }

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
  if (f.len >= 6) {
    uint8_t t = f.payload[5];
    bool known = false;
    for (int i = 0; i < foundNTypes; i++) known |= foundTypes[i] == t;
    if (!known && foundNTypes < 8) foundTypes[foundNTypes++] = t;
  }
}

static void handleCapture(const uint8_t *raw, uint8_t pipe, bool rpd) {
  listenRaw++;
  if (testOn && pipe < 3) st.captures[pipe]++;
  // In the test, raw captures are kept around the prompts and for the first
  // 10 s of quiet listening: the rest is noise and would fill the flash.
  bool keep = !testOn || testPrompt() >= 0 ||
              (curDef && curDef->kind == cab::STEP_QUIET && millis() - quietListenMs < 10000);
  if (keep) rawAppend(raw, listenCh, pipe, rpd, testOn ? (uint8_t)(testStep + 1) : 0);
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
  if (!blum && !sniffAny && !testOn) return;
  listenFrames++;
  flashFrameUntil = millis() + 150;
  stamp();
  out.printf("ch %u %s p%u  ", listenCh, listen2M ? "2M" : "1M", pipe);
  printHex(f.addr, 5);
  out.printf("  pid %u  %s  len %2u", f.pid, f.noAck ? "no-ack" : "ack-req", f.len);
  if (f.len) { out.print("  "); printHex(f.payload, f.len); }
  if (blum && f.len >= 6) {
    const char *t = blumType(f.payload[5]);
    if (t) out.printf("  <- %s", t);
    if (f.payload[5] == 0x26 && f.len >= 13)
      out.printf(" %s", f.payload[12] == 0x10 ? "(0x10)" : f.payload[12] == 0x01 ? "(0x01)" : "");
  } else if (blum && f.len == 0) {
    out.print("  <- empty acknowledge");
  }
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

// ---------- module health ----------
// While listening: the channel and data-rate registers must read back what was
// written. While idle: a written channel must read back. A mismatch means a
// loose wire or a supply dip; the module is restarted and the event recorded.

static void healthCheck(uint32_t now) {
  static uint32_t lastIdle = 0;
  if (mode == LISTEN) {
    if (now - lastHealthMs < 1000) return;
    lastHealthMs = now;
    RF24 *r = listener();
    uint8_t ch = r->getChannel();
    rf24_datarate_e dr = r->getDataRate();
    if (ch == listenCh && dr == (listen2M ? RF24_2MBPS : RF24_1MBPS)) return;
    moduleFaults++;
    stamp();
    out.printf("MODULE FAULT: channel register reads %u (expected %u). A loose wire or a supply dip. "
               "Restarting the module.\n", ch, listenCh);
    endLine();
    if (!setupListen(*r, listenCh, listen2M)) {
      stamp();
      out.println("The module does not answer any more.");
      endLine();
    }
    settleUntilUs = micros() + RX_SETTLE_US;
    hopAtUs = micros() + HOP_DWELL_US;
  } else if (mode == IDLE) {
    if (now - lastIdle < 5000) return;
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
  if (!testOn && mode != LISTEN) { last = now; return; }
  if (now - last < 60000) return;
  last = now;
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
   {cab::PROMPT_SWITCH, cab::PROMPT_SWITCH}, {"Press the switch (the flap opens)", "Press the switch (the flap closes)"}},
  {"Switch on the busiest channel",
   "Same again. The board now stays on the channel where the switch showed up, to catch every frame.",
   cab::STEP_LISTEN, cab::RUN_ALWAYS, cab::CH_BEST, cab::RATE_1M, false, 40, 2, {6, 24},
   {cab::PROMPT_SWITCH, cab::PROMPT_SWITCH}, {"Press the switch (the flap opens)", "Press the switch (the flap closes)"}},
  {"Switch at 2 Mbps",
   "No frame was found at 1 Mbps, so the board now listens at the faster data rate.",
   cab::STEP_LISTEN, cab::RUN_IF_NO_FRAMES, cab::CH_HOP, cab::RATE_2M, false, 40, 2, {6, 24},
   {cab::PROMPT_SWITCH, cab::PROMPT_SWITCH}, {"Press the switch (the flap opens)", "Press the switch (the flap closes)"}},
  {"Switch with the board's Wi-Fi off",
   "Still no frame. In 6 s the board turns its Wi-Fi off until the end of this step. This page then "
   "keeps counting down and beeping on its own, and the board's LED turns green when to press. "
   "The page reconnects by itself.",
   cab::STEP_LISTEN, cab::RUN_IF_NO_FRAMES, cab::CH_HOP, cab::RATE_1M, true, 46, 2, {12, 30},
   {cab::PROMPT_SWITCH, cab::PROMPT_SWITCH}, {"Press the switch (the flap opens)", "Press the switch (the flap closes)"}},
  {"Push on the front",
   "Does the drive transmit when the flap is pushed open? Push the front when told, then close the flap with the switch.",
   cab::STEP_LISTEN, cab::RUN_ALWAYS, cab::CH_HOP, cab::RATE_BEST, false, 40, 2, {6, 24},
   {cab::PROMPT_FRONT, cab::PROMPT_SWITCH}, {"Push the front (the flap opens)", "Press the switch (the flap closes)"}},
  {"Summary", "The result is below. Everything stays recorded on the board.",
   cab::STEP_SUMMARY, cab::RUN_ALWAYS, cab::CH_HOP, cab::RATE_1M, false, 0, 0, {0, 0}, {0, 0}, {nullptr, nullptr}},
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
  book.clear();
  summaryText = "";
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
      if (curDef->promptKind[p] == cab::PROMPT_SWITCH) {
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

static void printSummary() {
  summaryText = "";
  char rawName[16], chans[24];
  snprintf(rawName, sizeof rawName, "c%03u.bin", sessionNo);
  out.println();
  sumLine("=== Cabinet test summary ===");
  if (!checkModuleOk) {
    sumLine("Module: NO ANSWER. Check the 7 wires against docs/stage1-wiring.html and that 3.3 V reaches the "
            "module. Nothing else could be tested.");
    endLine();
    return;
  }
  if (!spiErr && !moduleFaults) sumLine("Module and wiring: OK (0 errors in 252 register reads, no fault during the test).");
  else {
    if (spiErr || slowSpi)
      sumLine("Wiring: %u register read errors%s. Resolder or shorten the four SPI wires.", spiErr,
              slowSpi ? " at 4 MHz; the test ran at 1 MHz" : "");
    if (moduleFaults)
      sumLine("Module dropped out %lu time(s) during the test and was restarted (loose wire or supply dip).",
              (unsigned long)moduleFaults);
  }
  sumLine("Board start: %s.%s", bootReason, bootWarn ? " Use a stronger charger or another cable." : "");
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
      char types[160] = "";
      for (int i = 0; i < foundNTypes; i++) {
        const char *t = blumType(foundTypes[i]);
        size_t n = strlen(types);
        if (t) snprintf(types + n, sizeof types - n, "%s%s", n ? ", " : "", t);
        else snprintf(types + n, sizeof types - n, "%s0x%02X", n ? ", " : "", foundTypes[i]);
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
    uint8_t pushEnergy = energyMask[S_PUSH][0];
    channelList(chans, sizeof chans, pushEnergy);
    if (pushFrames || pushEnergy)
      sumLine("Front push: the drive transmitted (%u frames, signal on channel %s). The final device may learn of "
              "front openings by radio.", pushFrames, chans);
    else
      sumLine("Front push: nothing heard on channel 4, 10 or 52 after the push%s. Either the drive stays silent "
              "when pushed (then the final device needs the reed sensor) or its frames were missed.",
              framesNear[S_PUSH][1] || energyMask[S_PUSH][1] ? ", while the switch press in the same step was heard" : "");
  }
  if (movedYes || movedNo) sumLine("You reported: the flap moved %d time(s), did not move %d time(s).", movedYes, movedNo);
  if (storageOk)
    sumLine("Files on the board: r%03u.log (everything above) and %s (%u KB of raw captures).", sessionNo, rawName,
            (unsigned)((rawBytes + rawLen) / 1024));
  endLine();
}

static void startStep();

// Moves on to the next step that should run.
static void testAdvance() {
  idleAll();
  for (;;) {
    testStep++;
    if (testStep >= S_COUNT) { testOn = false; curDef = nullptr; return; }
    if (testStep == S_SUMMARY || STEPS[testStep].runIf != cab::RUN_IF_NO_FRAMES || !framesFound()) break;
    stepSkipped[testStep] = true;
    stamp();
    out.printf("Step %d skipped (%s): frames already found.\n", testStep + 1, STEPS[testStep].title);
    endLine();
  }
  startStep();
}

static void startStep() {
  curDef = &STEPS[testStep];
  stepStartMs = millis();
  st.clear();
  memset(timeline, 0, sizeof timeline);
  for (int i = 0; i < cab::MAX_PROMPTS; i++) prompted[i] = false;
  stepRan[testStep] = true;
  if (curDef->kind != cab::STEP_SUMMARY) {
    stamp();
    out.printf("--- Step %d of %d: %s ---\n", testStep + 1, S_COUNT - 1, curDef->title);
    endLine();
  }
  switch (curDef->kind) {
    case cab::STEP_CHECK:
      runCheck();
      if (!checkModuleOk) { testStep = S_SUMMARY - 1; testAdvance(); }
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
    default:
      printSummary();
      testOn = false;
      testDone = true;
      curDef = nullptr;
      stamp();
      out.println("=== Cabinet test finished ===");
      endLine();
      break;
  }
}

static void finishStep() {
  idleAll();
  scanForTest = false;
  if (curDef->kind == cab::STEP_QUIET) quietReport();
  else if (curDef->kind == cab::STEP_LISTEN) listenReport();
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
  if (t >= curDef->seconds * 1000UL) finishStep();
}

static void cmdTest() {
  if (testOn) {
    out.println("The test is already running.");
    endLine();
    return;
  }
  idleAll();
  testResetResults();
  testOn = true;
  testDone = false;
  testStep = -1;
  stamp();
  out.println("=== Cabinet test starts ===");
  endLine();
  testAdvance();
}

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
  addMark(text);
}

// ---------- files ----------

// One raw capture record as a text line: ms channel rate pipe rpd step hex.
static int rawLine(const uint8_t *r, char *line, size_t size) {
  uint32_t ms = r[0] | (r[1] << 8) | ((uint32_t)r[2] << 16) | ((uint32_t)r[3] << 24);
  int n = snprintf(line, size, "%lu %u %s %u %u %u ", (unsigned long)ms, r[4], (r[5] & 0x80) ? "2M" : "1M", r[5] & 3,
                   (r[5] >> 6) & 1, r[6]);
  for (int i = 0; i < 32 && n + 3 < (int)size; i++) n += snprintf(line + n, size - n, "%02X", r[8 + i]);
  if (n + 2 < (int)size) { line[n++] = '\n'; line[n] = 0; }
  return n;
}
static const char RAW_HEADER[] = "# ms channel rate pipe rpd step raw32 (pipe 1: the bytes after AA DD)\n";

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

// ---------- commands ----------

static void printHelp() {
  out.println("Commands: test, skip, i, scan, watch, sniff [ch|all] [2m], stop, any, self, m <note>, files, "
              "dump <file>, erase");
  endLine();
}

static void handleCommand(String cmd) {
  cmd.trim();
  String low = cmd;
  low.toLowerCase();
  if (!low.length() || low == "stop") { cmdStop(); return; }
  if (low == "m" || low.startsWith("m ")) { addMark(cmd.length() > 2 ? cmd.c_str() + 2 : ""); return; }
  if (low == "moved") { markMoved(true); return; }
  if (low == "notmoved") { markMoved(false); return; }
  if (low == "files") { cmdFiles(); return; }
  if (low.startsWith("dump ")) { cmdDump(low.c_str() + 5); return; }
  if (low == "skip") {
    if (testOn && curDef && curDef->kind != cab::STEP_SUMMARY) {
      stamp();
      out.println("Step skipped by hand.");
      endLine();
      finishStep();
    }
    return;
  }
  if (testOn) {
    out.println("The cabinet test is running: stop it first (stop), or skip a step (skip).");
    endLine();
    return;
  }
  if (low == "test") cmdTest();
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
<h2>Cabinet test</h2>
<p>About 5 minutes. Before you start: close the flap, put the board near the drive with its antenna in the open, hold the switch within 1 m of the board, and set your phone's auto-lock to 5 minutes or more.</p>
<p class="mut">The board tells you when to act: on this page with a beep, and on its LED (green: press the switch; yellow: push the front). You should hear a beep when you tap Start; if not, check the silent switch. At most 10 flap moves, within Blum's limit of 10 per 10 minutes.</p>
<button id="b-test" class="big">Start cabinet test</button>
</section>
<section id="card" class="card" hidden>
<div id="c-step" class="mut"></div>
<h3 id="c-title"></h3>
<div id="c-cfg" class="mut"></div>
<p id="c-instr"></p>
<div id="c-count" class="count"></div>
<p id="c-wifi" class="mut" hidden>The board's Wi-Fi is off on purpose. Keep following the countdown; the page reconnects by itself.</p>
<div class="row" id="c-moved"><button id="b-moved">The flap moved</button><button id="b-still">It did not move</button></div>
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
  $('c-wifi').hidden=!(T.wifiOff&&!ok);$('c-moved').hidden=!T.pl.length;
  let now=null,next=null;
  for(const p of T.pl){const x=p.d-el;if(x<=0&&x>-2500)now=p;else if(x>0&&(!next||x<next.d-el))next=p;}
  const pr=$('press');
  if(now){pr.textContent=now.t;pr.className=now.k?'front':'';pr.hidden=false;if(!fired.has(now.id)){fired.add(now.id);beep();if(navigator.vibrate)navigator.vibrate(400);}}
  else pr.hidden=true;
  $('c-count').textContent=next?'In '+Math.ceil((next.d-el)/1000)+' s: '+next.t:(T.pl.length?'No more presses in this step':'Nothing to press');
}
function bars(){get('/scan').then(t=>{const v=t.trim().split(',').map(Number);if(v.length<126)return;const m=Math.max(1,...v);
  const b=$('bars');b.replaceChildren(...v.map((x,i)=>{const d=document.createElement('div');d.style.height=(x/m*100)+'%';if(i===4||i===10||i===52)d.className='b';d.title='ch '+i+': '+x;return d;}));}).catch(()=>{});}
function files(){get('/files').then(t=>{const f=$('files');f.replaceChildren();for(const line of t.trim().split('\n').filter(Boolean)){const [n,sz]=line.split(' ');const d=document.createElement('div');const a=document.createElement('a');a.href='/file?n='+encodeURIComponent(n);a.textContent=n;d.append(a,' '+Math.round(sz/1024*10)/10+' KB');f.append(d);}if(!f.children.length)f.textContent='none';}).catch(()=>{});}
document.querySelectorAll('button[data-c]').forEach(b=>b.addEventListener('click',()=>cmd(b.dataset.c)));
$('b-test').addEventListener('click',()=>{try{ac=ac||new(window.AudioContext||window.webkitAudioContext)();ac.resume();beep();}catch(e){}cmd('test');});
$('b-moved').addEventListener('click',()=>cmd('moved'));
$('b-still').addEventListener('click',()=>cmd('notmoved'));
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
  if (testOn) snprintf(what, sizeof what, "cabinet test, step %d", testStep + 1);
  else switch (mode) {
    case SCAN: snprintf(what, sizeof what, "scanning, sweep %d of %d", scanSweep, scanTarget); break;
    case WATCH: snprintf(what, sizeof what, "watching ch 4/10/52, %lu bursts", (unsigned long)watchEvents); break;
    case LISTEN:
      if (listenHop) snprintf(what, sizeof what, "sniffing ch 4/10/52, %lu frames", (unsigned long)listenFrames);
      else snprintf(what, sizeof what, "sniffing ch %u, %lu frames", listenCh, (unsigned long)listenFrames);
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
    if (curDef->kind == cab::STEP_LISTEN || (curDef->kind == cab::STEP_QUIET && mode == LISTEN)) {
      if (listenHop) snprintf(cfg, sizeof cfg, "Listening on channels 4, 10 and 52 at %s", listen2M ? "2 Mbps" : "1 Mbps");
      else snprintf(cfg, sizeof cfg, "Listening on channel %u at %s", listenCh, listen2M ? "2 Mbps" : "1 Mbps");
    } else if (curDef->kind == cab::STEP_QUIET) {
      snprintf(cfg, sizeof cfg, "Scanning all channels");
    }
    s += "\"on\":1,\"done\":0,\"n\":";
    s += String(testStep + 1);
    s += ",\"of\":";
    s += String(S_COUNT - 1);
    s += ",\"title\":";
    jsonStr(s, curDef->title);
    s += ",\"cfg\":";
    jsonStr(s, cfg);
    s += ",\"instr\":";
    jsonStr(s, curDef->instruction);
    s += ",\"left\":";
    s += String((long)curDef->seconds * 1000 - t);
    s += ",\"wifiOff\":";
    s += curDef->wifiOff ? "1" : "0";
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
  else if (now < flashFrameUntil) setLed(60, 60, 60);
  else if (now < flashMarkUntil) setLed(50, 0, 50);
  else if (!okA) setLed((now / 500) % 2 ? 40 : 0, 0, 0);
  else if (mode == SCAN) setLed(0, 30, 30);
  else if (mode == WATCH || mode == LISTEN) setLed(0, 0, (now / 400) % 2 ? 40 : 4);
  else setLed(0, (now % 2000) < 80 ? 40 : 0, 0);
}

// Short press: a mark. Held for 2 s: start the cabinet test, or stop it.
static void readButton(uint32_t now) {
  static bool lastRaw = false, pressed = false, longDone = false;
  static uint32_t changedMs = 0, pressedAt = 0;
  bool raw = digitalRead(BOOT_PIN) == LOW;
  if (raw != lastRaw) { lastRaw = raw; changedMs = now; }
  if (raw != pressed && now - changedMs >= 30) {
    pressed = raw;
    if (pressed) { pressedAt = now; longDone = false; }
    else if (!longDone) addMark("button");
  }
  if (pressed && !longDone && now - pressedAt >= 2000) {
    longDone = true;
    if (testOn) cmdStop();
    else cmdTest();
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
  out.println("Cabinet test: tap Start on the page, type test, or hold BOOT for 2 s.");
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
    default: delay(2); break;
  }
  uint32_t now = millis();
  testTick(now);
  healthCheck(now);
  heartbeat(now);
  readButton(now);
  updateLed(now);
}
