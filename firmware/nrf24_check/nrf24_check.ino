/*
 * nrf24_check: first test of the nRF24L01 radio on the ESP32-C6 perfboard.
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
 * on the board's flash, one file per power-up, which the page can download.
 *
 * Commands, from the page or typed in the serial monitor (Enter to send):
 *
 *   i          Is each module there, and what does it report?
 *   scan       Which 2.4 GHz channels are busy, about 11 s (carrier detect)
 *   watch      Report every moment a signal appears on Blum's channels 4 or 10
 *   sniff      Listen for Blum frames on channel 4 and print them
 *   sniff 10   The same on channel 10, the pairing channel
 *   stop       End watch or sniff (Enter alone does too)
 *   any        Sniff: also print frames whose address does not start with 0xDD
 *   self       Clone check, needs module B: one module sends, the other reads
 *              the NO_ACK bit on air
 *   m <text>   Put a mark in the recording ("m press 1"). A short press on the
 *              BOOT button does the same.
 *
 * The nRF24L01 only sends during "self", on channel 80 (2480 MHz) at the lowest
 * power. The board's own Wi-Fi uses Wi-Fi channel 11 (2451-2473 MHz), clear of
 * Blum's 2404 and 2410 MHz; it shows in "scan" as a block around channels 51-73.
 */
#include <SPI.h>
#include <RF24.h>
#include <WiFi.h>
#include <WebServer.h>
#include <LittleFS.h>
#include "esb.h"
#include "self_result.h"

static const uint8_t A_CE = 1, A_CSN = 7;
static const uint8_t B_CE = 22, B_CSN = 23;
static const uint8_t PIN_SCK = 10, PIN_MISO = 11, PIN_MOSI = 0;
static const uint32_t SPI_HZ = 4000000;   // 4 MHz: safe with hand-wired perfboard leads
// BOOT_PIN (GPIO9, the BOOT button) comes from the esp32 core.

static const uint8_t SELF_CH = 80;        // 2480 MHz: inside the 2.4 GHz band, away from Blum (4, 10) and Wi-Fi 1-11

static const char *const WIFI_SSID = "blum-radio";
static const char *const WIFI_PASSWORD = "blumradio";  // 8 characters or more; change it if you like
static const int WIFI_CHANNEL = 11;                    // 2462 MHz, far from Blum's 2404/2410 MHz

static const size_t LOG_MAX_BYTES = 256 * 1024;   // one recording stops growing at this size
static const size_t MIN_FREE_BYTES = 128 * 1024;  // a new recording needs this much free flash
static const int SCAN_SWEEPS = 100;

RF24 radioA(A_CE, A_CSN, SPI_HZ);
RF24 radioB(B_CE, B_CSN, SPI_HZ);
bool okA = false, okB = false;

enum Mode { IDLE, SCAN, WATCH, SNIFF };
Mode mode = IDLE;
uint8_t sniffCh = 4;
bool sniffAny = false;
uint32_t sniffRaw = 0, sniffFrames = 0, sniffSince = 0, lastReport = 0;

uint16_t scanHits[126];
int scanSweep = 0;          // sweeps done in the running scan
bool scanDone = false;      // scanHits holds a complete scan

uint32_t watchSince = 0, watchEvents = 0;
uint16_t watchThreshold[2] = {1, 1};     // samples per 250 ms window that count as a burst
static const uint32_t WATCH_LEARN_MS = 5000;
uint32_t watchLastHit[2] = {0, 0};
uint16_t watchCount[2] = {0, 0};
uint32_t watchWindowStart = 0;

WebServer server(80);
bool wifiOn = false;
bool clockLogged = false;

bool storageOk = false;
File logFile;
unsigned sessionNo = 0;
size_t logBytes = 0;
bool logFull = false;

uint32_t flashFrameUntil = 0, flashMarkUntil = 0;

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

// ---------- recordings on flash ----------

static void sessionPath(char *buf, size_t size, unsigned no) { snprintf(buf, size, "/r%03u.log", no); }

// Highest recording number on flash, 0 if none.
static unsigned lastSession() {
  unsigned best = 0;
  File root = LittleFS.open("/");
  if (!root) return 0;
  for (File f = root.openNextFile(); f; f = root.openNextFile()) {
    unsigned no = 0;
    char extra = 0;
    const char *name = f.name();
    if (name[0] == '/') name++;
    if (sscanf(name, "r%u.lo%c", &no, &extra) == 2 && extra == 'g' && no > best) best = no;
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

static void eraseRecordings() {
  if (logFile) logFile.close();
  unsigned last = lastSession();
  for (unsigned no = 1; no <= last; no++) {
    char path[24];
    sessionPath(path, sizeof(path), no);
    if (LittleFS.exists(path)) LittleFS.remove(path);
  }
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

static RF24 *listener() { return okA ? &radioA : (okB ? &radioB : nullptr); }

static void idleAll() {
  if (okA) { radioA.stopListening(); radioA.powerDown(); }
  if (okB) { radioB.stopListening(); radioB.powerDown(); }
  mode = IDLE;
}

static bool needModule() {
  if (listener()) return true;
  out.println("No module answers. Run i to check the wiring.");
  endLine();
  return false;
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
  okA = fresh(radioA);
  okB = fresh(radioB);
  infoOne(radioA, "A (CE 1, CSN 7)", okA);
  infoOne(radioB, "B (CE 22, CSN 23), optional", okB);
  idleAll();
  out.println("\nThe chip type cannot be read from a register: \"self\" checks how a clone behaves.");
  endLine();
}

// ---------- scan: carrier detect over all channels, one sweep per loop() ----------

static void cmdScan() {
  idleAll();
  if (!needModule()) return;
  RF24 *r = listener();
  fresh(*r);
  r->setAutoAck(false);
  r->stopListening();
  memset(scanHits, 0, sizeof scanHits);
  scanSweep = 0;
  scanDone = false;
  mode = SCAN;
  stamp();
  out.printf("Scanning channels 0-125 (2400-2525 MHz), %d sweeps, about 11 s. Press the Blum switch now.\n", SCAN_SWEEPS);
  endLine();
}

static void scanReport() {
  stamp();
  out.println("Scan done. Channels with a signal stronger than about -64 dBm (count out of 100 sweeps):");
  int shown = 0;
  for (int ch = 0; ch < 126; ch++) {
    if (!scanHits[ch]) continue;
    out.printf("  ch %3d  %4d MHz  %3u  ", ch, 2400 + ch, scanHits[ch]);
    for (int k = 0; k < scanHits[ch] && k < 50; k += 2) out.print('#');
    if (ch == 4 || ch == 10) out.print("   <- Blum channel");
    out.println();
    shown++;
  }
  if (!shown) out.println("  none");
  out.println("This board's own Wi-Fi shows around ch 51-73. Your home Wi-Fi shows as another wide block.");
  endLine();
}

static void scanStep() {
  RF24 *r = listener();
  for (int ch = 0; ch < 126; ch++) {
    r->setChannel(ch);
    r->startListening();
    delayMicroseconds(130);
    r->stopListening();
    if (r->testRPD()) scanHits[ch]++;
  }
  if (++scanSweep >= SCAN_SWEEPS) {
    scanDone = true;
    idleAll();
    scanReport();
  }
}

// ---------- watch: hop between channels 4 and 10, report any signal ----------
// Uses only the chip's received-power detector (stronger than about -64 dBm),
// so it works whatever the frame format and whatever the clone does with it.

static void cmdWatch() {
  idleAll();
  if (!needModule()) return;
  RF24 *r = listener();
  fresh(*r);
  r->setAutoAck(false);
  r->stopListening();
  watchSince = watchWindowStart = millis();
  watchEvents = 0;
  watchCount[0] = watchCount[1] = 0;
  watchLastHit[0] = watchLastHit[1] = 0;
  watchThreshold[0] = watchThreshold[1] = 1;
  mode = WATCH;
  stamp();
  out.println("Watch: learning the background on channels 4 and 10 for 5 s. Do not press the switch yet.");
  endLine();
}

static void watchStep() {
  static const uint8_t chans[2] = {4, 10};
  RF24 *r = listener();
  for (int k = 0; k < 40; k++) {          // about 12 ms per call
    for (int i = 0; i < 2; i++) {
      r->setChannel(chans[i]);
      r->startListening();
      delayMicroseconds(130);
      r->stopListening();
      if (r->testRPD()) watchCount[i]++;
    }
  }
  uint32_t now = millis();
  if (now - watchWindowStart < 250) return;
  bool learning = now - watchSince < WATCH_LEARN_MS;
  for (int i = 0; i < 2; i++) {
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
      out.printf("signal on ch %u (%u MHz), %u samples (background up to %u)\n", chans[i], 2400 + chans[i], n,
                 watchThreshold[i] - 1);
      endLine();
      watchEvents++;
      flashFrameUntil = now + 150;
    }
    watchLastHit[i] = now;
  }
  if (learning && now - watchSince + 250 >= WATCH_LEARN_MS) {
    stamp();
    out.printf("Watching. Background: up to %u samples on ch 4, %u on ch 10 per 250 ms. Press the Blum switch now.\n",
               watchThreshold[0] - 1, watchThreshold[1] - 1);
    endLine();
  }
  watchWindowStart = now;
}

// ---------- sniff: promiscuous ESB capture ----------
// The chip is set to a 2-byte address that matches the noise and preamble in
// front of a real frame (Travis Goodspeed's method, 2011), with its own CRC off.
// It then hands over every capture, and esb::decode() keeps the ones that carry
// a valid ESB frame. Both byte orders of the 2-byte address are opened, on pipe 0
// and pipe 1, because the order on air is not certain for every chip.

static void cmdSniff(uint8_t ch) {
  idleAll();
  if (!needModule()) return;
  RF24 *r = listener();
  fresh(*r);
  r->setAutoAck(false);
  r->disableDynamicPayloads();
  r->disableCRC();
  r->setPayloadSize(32);
  r->setAddressWidth(2);
  const uint8_t p0[2] = {0xAA, 0x00};
  const uint8_t p1[2] = {0x00, 0xAA};
  r->openReadingPipe(0, p0);
  r->openReadingPipe(1, p1);
  r->setChannel(ch);
  r->startListening();
  sniffCh = ch;
  sniffRaw = sniffFrames = 0;
  sniffSince = lastReport = millis();
  mode = SNIFF;
  stamp();
  out.printf("Sniffing channel %u (%u MHz)%s. Press the Blum switch.\n", ch, 2400 + ch,
             sniffAny ? ", all addresses" : ", addresses starting with DD");
  endLine();
}

static void sniffStep() {
  RF24 *r = listener();
  uint8_t raw[32];
  while (r->available()) {
    r->read(raw, 32);
    sniffRaw++;
    esb::Frame f;
    if (!esb::decode(raw, 32, f, 5, 16, sniffAny ? -1 : 0xDD)) continue;
    sniffFrames++;
    flashFrameUntil = millis() + 150;
    stamp();
    out.printf("ch %u  addr ", sniffCh);
    printHex(f.addr, 5);
    out.printf("  pid %u  %s  len %2u", f.pid, f.noAck ? "no-ack" : "ack-req", f.len);
    if (f.len) { out.print("  "); printHex(f.payload, f.len); }
    if (f.len >= 6) {
      const char *t = blumType(f.payload[5]);
      if (t) out.printf("  <- %s", t);
      if (f.payload[5] == 0x26 && f.len >= 13)
        out.printf(" %s", f.payload[12] == 0x10 ? "(0x10)" : f.payload[12] == 0x01 ? "(0x01)" : "");
    } else if (f.len == 0) {
      out.print("  <- empty acknowledge");
    }
    out.println();
    endLine();
  }
  if (millis() - lastReport > 30000) {
    lastReport = millis();
    stamp();
    out.printf("still sniffing ch %u: %lu raw captures, %lu frames\n", sniffCh, (unsigned long)sniffRaw, (unsigned long)sniffFrames);
    endLine();
  }
}

static void cmdStop() {
  if (mode == IDLE) return;
  Mode was = mode;
  idleAll();
  stamp();
  if (was == SNIFF) out.printf("Sniff stopped: %lu raw captures, %lu frames.\n", (unsigned long)sniffRaw, (unsigned long)sniffFrames);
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
  okA = fresh(radioA);
  okB = fresh(radioB);
  if (!okA || !okB) {
    out.println("The self-test needs two modules (A and B). Run i to see which one is missing.");
    idleAll();
    endLine();
    return;
  }
  stamp();
  out.printf("Self-test on channel %u (%u MHz), lowest power ...\n", SELF_CH, 2400 + SELF_CH);
  SelfResult ab = selfOneWay(radioA, radioB);
  SelfResult ba = selfOneWay(radioB, radioA);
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

// ---------- commands ----------

static void printHelp() {
  out.println("Commands: i, scan, watch, sniff, sniff <channel>, stop, any, self, m <note>, erase");
  endLine();
}

static void handleCommand(String cmd) {
  cmd.trim();
  String low = cmd;
  low.toLowerCase();
  if (!low.length() || low == "stop") { cmdStop(); return; }
  if (low == "i") cmdInfo();
  else if (low == "scan") cmdScan();
  else if (low == "watch") cmdWatch();
  else if (low == "sniff") cmdSniff(4);
  else if (low.startsWith("sniff ")) {
    int ch = low.substring(6).toInt();
    if (ch < 0 || ch > 125) out.println("Channel 0-125.");
    else cmdSniff((uint8_t)ch);
  } else if (low == "any") {
    sniffAny = !sniffAny;
    out.printf("Sniff shows %s.\n", sniffAny ? "all addresses" : "only addresses starting with DD");
    endLine();
  } else if (low == "self") cmdSelf();
  else if (low == "m" || low.startsWith("m ")) addMark(cmd.length() > 2 ? cmd.c_str() + 2 : "");
  else if (low == "erase") eraseRecordings();
  else printHelp();
}

// ---------- web page ----------

static const char PAGE_HTML[] PROGMEM = R"HTML(<!doctype html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Blum radio check</title>
<style>
:root{color-scheme:light dark;--bg:light-dark(#f6f3f4,#141012);--ink:light-dark(#1b1416,#eee6e8);--mut:light-dark(#6a5f63,#a99da1);--line:light-dark(#e2dadc,#3a3034);--acc:light-dark(#6e1428,#e8a0b0);--panel:light-dark(#fff,#1e181a)}
*{box-sizing:border-box}
body{margin:0;padding:14px;font:16px/1.4 -apple-system,system-ui,sans-serif;background:var(--bg);color:var(--ink)}
h1{font:500 22px/1.2 Georgia,serif;margin:0 0 4px}
h2{font:600 13px/1 -apple-system,sans-serif;color:var(--mut);margin:18px 0 8px;text-transform:uppercase;letter-spacing:.08em}
#status{color:var(--mut);font-size:14px}
.grid{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:8px}
button{font:600 16px -apple-system,sans-serif;min-height:48px;border-radius:4px;border:1px solid var(--line);background:var(--panel);color:var(--ink)}
button.on{background:var(--acc);color:var(--bg);border-color:var(--acc)}
.row{display:flex;gap:8px;margin-top:8px}
input{flex:1;min-width:0;font-size:16px;padding:10px;border-radius:4px;border:1px solid var(--line);background:var(--panel);color:var(--ink)}
pre{font:11px/1.35 ui-monospace,Menlo,monospace;background:var(--panel);border:1px solid var(--line);padding:8px;overflow:auto;border-radius:4px;margin:0;height:38vh;white-space:pre}
#bars{display:flex;align-items:flex-end;height:90px;gap:1px;border-bottom:1px solid var(--line)}
#bars div{flex:1;background:var(--mut);min-height:1px}
#bars div.b{background:var(--acc)}
.axis{display:flex;justify-content:space-between;font-size:11px;color:var(--mut)}
a{color:var(--acc)}
.files div{padding:6px 0;border-bottom:1px solid var(--line);font-size:14px}
</style></head><body>
<h1>Blum radio check</h1>
<div id="status">connecting ...</div>
<h2>Test</h2>
<div class="grid">
<button id="b-watch" data-c="watch">Watch ch 4 / 10</button>
<button id="b-scan" data-c="scan">Scan all channels</button>
<button id="b-s4" data-c="sniff">Sniff ch 4</button>
<button id="b-s10" data-c="sniff 10">Sniff ch 10</button>
<button id="b-stop" data-c="stop">Stop</button>
<button id="b-i" data-c="i">Module info</button>
</div>
<div class="row"><input id="note" placeholder="Note, e.g. press 1 (open)"><button id="b-mark">Mark</button></div>
<h2>Log</h2>
<pre id="log"></pre>
<h2>Last scan</h2>
<div id="bars"></div>
<div class="axis"><span>ch 0</span><span>4 · 10 Blum</span><span>this Wi-Fi 51-73</span><span>125</span></div>
<h2>Recordings</h2>
<div class="files" id="files"></div>
<div class="row"><button id="b-any" data-c="any">Sniff: all addresses on/off</button><button id="b-self" data-c="self">Clone self-test</button></div>
<div class="row"><button id="b-erase">Delete all recordings</button></div>
<script>
{
const $=id=>document.getElementById(id);
const get=u=>fetch(u).then(r=>{if(!r.ok)throw r;return r.text();});
const cmd=c=>get('/cmd?c='+encodeURIComponent(c)).then(poll).catch(()=>{});
function poll(){
  get('/status').then(t=>{const s=JSON.parse(t);$('status').textContent=s.text;
    for(const [id,m] of [['b-watch','watch'],['b-scan','scan'],['b-s4','sniff4'],['b-s10','sniff10']])$(id).classList.toggle('on',s.mode===m);
  }).catch(()=>$('status').textContent='no answer from the board');
  get('/tail').then(t=>{const l=$('log');const stick=l.scrollTop+l.clientHeight>=l.scrollHeight-20;l.textContent=t;if(stick)l.scrollTop=l.scrollHeight;}).catch(()=>{});
}
function bars(){get('/scan').then(t=>{const v=t.trim().split(',').map(Number);if(v.length<126)return;const m=Math.max(1,...v);
  const b=$('bars');b.replaceChildren(...v.map((x,i)=>{const d=document.createElement('div');d.style.height=(x/m*100)+'%';if(i===4||i===10)d.className='b';d.title='ch '+i+': '+x;return d;}));}).catch(()=>{});}
function files(){get('/files').then(t=>{const f=$('files');f.replaceChildren();for(const line of t.trim().split('\n').filter(Boolean)){const [n,sz]=line.split(' ');const d=document.createElement('div');const a=document.createElement('a');a.href='/file?n='+encodeURIComponent(n);a.textContent=n;d.append(a,' '+Math.round(sz/1024*10)/10+' KB');f.append(d);}if(!f.children.length)f.textContent='none';}).catch(()=>{});}
document.querySelectorAll('button[data-c]').forEach(b=>b.addEventListener('click',()=>cmd(b.dataset.c)));
$('b-mark').addEventListener('click',()=>{cmd('m '+($('note').value||'page'));$('note').value='';});
$('note').addEventListener('keydown',e=>{if(e.key==='Enter')$('b-mark').click();});
$('b-erase').addEventListener('click',()=>{if($('b-erase').dataset.armed){fetch('/erase',{method:'POST'}).then(()=>{files();poll();});delete $('b-erase').dataset.armed;$('b-erase').textContent='Delete all recordings';}else{$('b-erase').dataset.armed=1;$('b-erase').textContent='Tap again to delete';}});
get('/time?t='+encodeURIComponent(new Date().toString())).catch(()=>{});
poll();bars();files();
setInterval(poll,1500);setInterval(bars,4000);setInterval(files,15000);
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
  switch (mode) {
    case SCAN: return "scan";
    case WATCH: return "watch";
    case SNIFF: return sniffCh == 4 ? "sniff4" : (sniffCh == 10 ? "sniff10" : "sniff");
    default: return "idle";
  }
}

static void handleRoot() { server.send(200, "text/html", PAGE_HTML); }

static void handleStatus() {
  char what[96];
  switch (mode) {
    case SCAN: snprintf(what, sizeof what, "scanning, sweep %d of %d", scanSweep, SCAN_SWEEPS); break;
    case WATCH: snprintf(what, sizeof what, "watching ch 4/10, %lu bursts", (unsigned long)watchEvents); break;
    case SNIFF: snprintf(what, sizeof what, "sniffing ch %u, %lu frames", sniffCh, (unsigned long)sniffFrames); break;
    default: snprintf(what, sizeof what, "idle"); break;
  }
  char rec[40];
  if (logFile && !logFull) snprintf(rec, sizeof rec, "recording r%03u (%u KB)", sessionNo, (unsigned)(logBytes / 1024));
  else if (logFull) snprintf(rec, sizeof rec, "recording r%03u FULL", sessionNo);
  else snprintf(rec, sizeof rec, "not recording");
  char buf[240];
  snprintf(buf, sizeof buf, "{\"mode\":\"%s\",\"text\":\"module %s | %s | %s | up %lu s\"}", modeName(),
           okA ? "A ok" : "A missing", what, rec, (unsigned long)(millis() / 1000));
  server.send(200, "application/json", buf);
}

static void handleTail() { server.send(200, "text/plain", recent); }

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
    if (logFile) logFile.flush();
    unsigned last = lastSession();
    for (unsigned no = last; no >= 1; no--) {
      char path[24];
      sessionPath(path, sizeof path, no);
      File f = LittleFS.open(path, FILE_READ);
      if (!f) continue;
      s += String(path + 1) + " " + String((unsigned)f.size()) + "\n";
      f.close();
    }
  }
  server.send(200, "text/plain", s);
}

// Only names of the form r<number>.log are served; the path is rebuilt from
// the parsed number, never taken from the request.
static void handleFile() {
  char name[24];
  cleanArg("n", name, sizeof name);
  unsigned no = 0;
  char g = 0, extra = 0;
  if (sscanf(name, "r%u.lo%c%c", &no, &g, &extra) != 2 || g != 'g') {
    server.send(400, "text/plain", "bad file name");
    return;
  }
  char path[24];
  sessionPath(path, sizeof path, no);
  bool current = logFile && no == sessionNo;
  if (current) logFile.close();
  File f = storageOk ? LittleFS.open(path, FILE_READ) : File();
  if (f) {
    server.sendHeader("Content-Disposition", String("attachment; filename=\"blum-") + (path + 1) + ".txt\"");
    server.streamFile(f, "text/plain");
    f.close();
  } else {
    server.send(404, "text/plain", "no such recording");
  }
  if (current) logFile = LittleFS.open(path, FILE_APPEND);
}

static void handleErase() {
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

static void startWifi() {
  WiFi.mode(WIFI_AP);
  if (!WiFi.softAP(WIFI_SSID, WIFI_PASSWORD, WIFI_CHANNEL, 0, 2)) {
    out.println("Wi-Fi did not start. Serial still works.");
    endLine();
    return;
  }
  server.on("/", HTTP_GET, handleRoot);
  server.on("/status", HTTP_GET, handleStatus);
  server.on("/tail", HTTP_GET, handleTail);
  server.on("/scan", HTTP_GET, handleScan);
  server.on("/cmd", HTTP_GET, handleCmd);
  server.on("/files", HTTP_GET, handleFiles);
  server.on("/file", HTTP_GET, handleFile);
  server.on("/time", HTTP_GET, handleTime);
  server.on("/erase", HTTP_POST, handleErase);
  server.begin();
  wifiOn = true;
  out.printf("Wi-Fi: join \"%s\" (password %s) and open http://%s\n", WIFI_SSID, WIFI_PASSWORD, WiFi.softAPIP().toString().c_str());
  endLine();
}

// ---------- LED and button ----------

// red: no module    white flash: frame or signal    purple flash: mark
// blue blink: watching or sniffing    cyan: scanning    green blip: idle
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

static void updateLed(uint32_t now) {
  if (now < flashFrameUntil) setLed(60, 60, 60);
  else if (now < flashMarkUntil) setLed(50, 0, 50);
  else if (!okA) setLed((now / 500) % 2 ? 40 : 0, 0, 0);
  else if (mode == SCAN) setLed(0, 30, 30);
  else if (mode == WATCH || mode == SNIFF) setLed(0, 0, (now / 400) % 2 ? 40 : 4);
  else setLed(0, (now % 2000) < 80 ? 40 : 0, 0);
}

static void readButton(uint32_t now) {
  static bool lastRaw = false, pressed = false;
  static uint32_t changedMs = 0;
  bool raw = digitalRead(BOOT_PIN) == LOW;
  if (raw != lastRaw) { lastRaw = raw; changedMs = now; }
  if (raw != pressed && now - changedMs >= 30) {
    pressed = raw;
    if (pressed) addMark("button");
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
  Serial.begin(115200);
  Serial.setTxTimeoutMs(0);   // until a computer is seen: never wait for one that is not there
  uint32_t t0 = millis();
  while (!Serial && millis() - t0 < 2000) delay(10);
  updateSerialTimeout(millis());
  SPI.begin(PIN_SCK, PIN_MISO, PIN_MOSI);

  storageOk = LittleFS.begin(true);   // formats the flash partition on first use
  out.println("\nnrf24_check: nRF24L01 test for the Blum auto-close project.");
  endLine();
  startRecording();
  startWifi();
  cmdInfo();
  printHelp();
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
    case SNIFF: sniffStep(); break;
    default: delay(2); break;
  }
  uint32_t now = millis();
  readButton(now);
  updateLed(now);
}
