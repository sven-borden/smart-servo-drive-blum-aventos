/*
 * nrf24_check: first test of the nRF24L01 modules on the ESP32-C6 perfboard.
 *
 * Board:   MuseLab nanoESP32-C6. Plug USB into the port marked ESP32C6 (native USB),
 *          not the one marked CH343. 115200 baud.
 * Library: RF24 by TMRh20 (1.4.8 or newer; written against 1.6.2).
 * Wiring:  docs/stage1-wiring.html
 *
 *   Module A (soldered next to the right header): CE GPIO1, CSN GPIO7,
 *     SCK GPIO10, MOSI GPIO0, MISO GPIO11, 3V3, GND. IRQ not connected.
 *   Module B (optional, only for "self"): CE GPIO22, CSN GPIO23, same SPI wires.
 *   All on the right header, away from GPIO12/13 (native USB) and the strapping
 *   pins 4, 5, 8, 9, 15.
 *
 * Type a command in the serial monitor and press Enter:
 *
 *   i          Is each module there, and what does it report?
 *   scan       Which 2.4 GHz channels are busy (carrier detect)
 *   sniff      Listen for Blum frames on channel 4 and print them (Enter stops)
 *   sniff 10   The same on channel 10, the pairing channel
 *   any        Sniff: also print frames whose address does not start with 0xDD
 *   self       Clone check: one module sends, the other reads the NO_ACK bit on air
 *
 * The radio only sends during "self", on channel 80 (2480 MHz) at the lowest power.
 */
#include <SPI.h>
#include <RF24.h>
#include "esb.h"
#include "self_result.h"

static const uint8_t A_CE = 1, A_CSN = 7;
static const uint8_t B_CE = 22, B_CSN = 23;
static const uint8_t PIN_SCK = 10, PIN_MISO = 11, PIN_MOSI = 0;
static const uint32_t SPI_HZ = 4000000;   // 4 MHz: safe with hand-wired perfboard leads

static const uint8_t SELF_CH = 80;        // 2480 MHz: inside the 2.4 GHz band, away from Blum (4, 10) and Wi-Fi 1-11

RF24 radioA(A_CE, A_CSN, SPI_HZ);
RF24 radioB(B_CE, B_CSN, SPI_HZ);
bool okA = false, okB = false;

enum Mode { IDLE, SNIFF };
Mode mode = IDLE;
uint8_t sniffCh = 4;
bool sniffAny = false;
uint32_t sniffRaw = 0, sniffFrames = 0, sniffSince = 0, lastReport = 0;

// ---------- helpers ----------

static void printHex(const uint8_t* b, int n) {
  for (int i = 0; i < n; i++) Serial.printf("%02X%s", b[i], i + 1 < n ? " " : "");
}

static const char* blumType(uint8_t t) {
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

// Puts a module back into a known state. Returns false if it does not answer.
static bool fresh(RF24& r) {
  if (!r.begin(&SPI)) return false;   // SPI is started once in setup() on our own pins
  r.setPALevel(RF24_PA_MIN);
  r.setDataRate(RF24_1MBPS);
  return r.isChipConnected();
}

static void idleAll() {
  if (okA) { radioA.stopListening(); radioA.powerDown(); }
  if (okB) { radioB.stopListening(); radioB.powerDown(); }
  mode = IDLE;
}

// ---------- i: info ----------

static void infoOne(RF24& r, const char* name, bool ok) {
  Serial.printf("\nModule %s: ", name);
  if (!ok) {
    Serial.println("no answer. No module there, a wiring fault, or no 3.3 V.");
    return;
  }
  Serial.println(r.isPVariant()
                     ? "answers, and reports itself as an nRF24L01+ (clones usually report the same)."
                     : "answers, and reports itself as the old nRF24L01 (non-plus), or a clone that acts like one.");
  static char buf[900];
  buf[0] = 0;
  r.sprintfPrettyDetails(buf);
  Serial.println(buf);
}

static void cmdInfo() {
  okA = fresh(radioA);
  okB = fresh(radioB);
  infoOne(radioA, "A (CE 1, CSN 7)", okA);
  infoOne(radioB, "B (CE 22, CSN 23), optional", okB);
  idleAll();
  Serial.println("\nThe chip type cannot be read from a register: \"self\" checks how a clone behaves.");
}

// ---------- scan: carrier detect over all channels ----------

static void cmdScan() {
  RF24* r = okA ? &radioA : (okB ? &radioB : nullptr);
  if (!r) { Serial.println("No module answers. Type i to check."); return; }
  fresh(*r);
  r->setAutoAck(false);
  r->stopListening();
  static uint16_t hits[126];
  memset(hits, 0, sizeof hits);
  const int sweeps = 100;
  Serial.printf("Scanning channels 0-125 (2400-2525 MHz), %d sweeps, about 11 s ...\n", sweeps);
  for (int s = 0; s < sweeps; s++) {
    for (int ch = 0; ch < 126; ch++) {
      r->setChannel(ch);
      r->startListening();
      delayMicroseconds(130);
      r->stopListening();
      if (r->testRPD()) hits[ch]++;
    }
  }
  Serial.println("Channels with a signal stronger than about -64 dBm (count out of 100 sweeps):");
  int shown = 0;
  for (int ch = 0; ch < 126; ch++) {
    if (!hits[ch]) continue;
    Serial.printf("  ch %3d  %4d MHz  %3u  ", ch, 2400 + ch, hits[ch]);
    for (int k = 0; k < hits[ch] && k < 50; k += 2) Serial.print('#');
    if (ch == 4 || ch == 10) Serial.print("   <- Blum channel");
    Serial.println();
    shown++;
  }
  if (!shown) Serial.println("  none");
  Serial.println("Wi-Fi shows as a wide block (Wi-Fi channel 1 = about ch 2-22). Press the Blum switch during a scan to see ch 4.");
  idleAll();
}

// ---------- sniff: promiscuous ESB capture ----------
// The chip is set to a 2-byte address that matches the noise and preamble in
// front of a real frame (Travis Goodspeed's method, 2011), with its own CRC off.
// It then hands over every capture, and esb::decode() keeps the ones that carry
// a valid ESB frame. Both byte orders of the 2-byte address are opened, on pipe 0
// and pipe 1, because the order on air is not certain for every chip.

static void cmdSniff(uint8_t ch) {
  RF24* r = okA ? &radioA : (okB ? &radioB : nullptr);
  if (!r) { Serial.println("No module answers. Type i to check."); return; }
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
  Serial.printf("Sniffing channel %u (%u MHz)%s. Press the Blum switch. Enter stops.\n", ch, 2400 + ch,
                sniffAny ? ", all addresses" : ", addresses starting with DD");
}

static void sniffLoop() {
  RF24* r = okA ? &radioA : &radioB;
  uint8_t raw[32];
  while (r->available()) {
    r->read(raw, 32);
    sniffRaw++;
    esb::Frame f;
    if (!esb::decode(raw, 32, f, 5, 16, sniffAny ? -1 : 0xDD)) continue;
    sniffFrames++;
    Serial.printf("[%8.3f s] ch %u  addr ", millis() / 1000.0, sniffCh);
    printHex(f.addr, 5);
    Serial.printf("  pid %u  %s  len %2u", f.pid, f.noAck ? "no-ack" : "ack-req", f.len);
    if (f.len) { Serial.print("  "); printHex(f.payload, f.len); }
    if (f.len >= 6) {
      const char* t = blumType(f.payload[5]);
      if (t) Serial.printf("  <- %s", t);
      if (f.payload[5] == 0x26 && f.len >= 13)
        Serial.printf(" %s", f.payload[12] == 0x10 ? "(0x10)" : f.payload[12] == 0x01 ? "(0x01)" : "");
    } else if (f.len == 0) {
      Serial.print("  <- empty acknowledge");
    }
    Serial.println();
  }
  if (millis() - lastReport > 15000) {
    lastReport = millis();
    Serial.printf("  ... %lu s, %lu raw captures, %lu frames\n", (unsigned long)((millis() - sniffSince) / 1000),
                  (unsigned long)sniffRaw, (unsigned long)sniffFrames);
  }
}

// ---------- self: clone check ----------
// tx sends a few packets that request an acknowledgement and a few that ask for
// none. rx listens on the first 3 bytes of tx's address with its own CRC off, so
// it hands over the rest of the frame raw, including the 9-bit control field.
// A genuine nRF24L01+ sends NO_ACK = 0 when it wants an acknowledgement. Si24R1
// clones are reported to send it inverted when dynamic payloads are on, which
// Blum's protocol uses.

static SelfResult selfOneWay(RF24& tx, RF24& rx) {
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

static void reportSelf(const char* txName, const char* rxName, const SelfResult& r) {
  Serial.printf("\n%s sends, %s listens:\n", txName, rxName);
  if (!r.heard[0] && !r.heard[1]) {
    Serial.println("  Nothing heard. Check both modules (type i); keep the antennas 2-10 cm apart.");
    return;
  }
  Serial.printf("  Asking for an acknowledgement: heard %d, NO_ACK bit set in %d\n", r.heard[0], r.noAck[0]);
  Serial.printf("  Asking for none:               heard %d, NO_ACK bit set in %d\n", r.heard[1], r.noAck[1]);
  Serial.printf("  Address on air: %s byte first\n", r.airReversed ? "highest (DD ...)" : "lowest");
  bool normalOk = r.heard[0] && r.noAck[0] == 0;
  bool normalInv = r.heard[0] && r.noAck[0] == r.heard[0];
  bool silentOk = !r.heard[1] || r.noAck[1] == r.heard[1];
  if (normalOk && silentOk)
    Serial.printf("  => %s behaves like a genuine nRF24L01+. Use it for the drive as it is.\n", txName);
  else if (normalInv)
    Serial.printf("  => %s sends the NO_ACK bit inverted (Si24R1 behaviour). The drive would not answer it\n"
                  "     unless the firmware swaps the flag. Note this result.\n", txName);
  else
    Serial.printf("  => Mixed result. Run self again; if it stays mixed, note the numbers.\n");
}

static void cmdSelf() {
  okA = fresh(radioA);
  okB = fresh(radioB);
  if (!okA || !okB) {
    Serial.println("The self-test needs two modules (A and B). Type i to see which one is missing.");
    idleAll();
    return;
  }
  Serial.printf("Self-test on channel %u (%u MHz), lowest power ...\n", SELF_CH, 2400 + SELF_CH);
  SelfResult ab = selfOneWay(radioA, radioB);
  SelfResult ba = selfOneWay(radioB, radioA);
  reportSelf("Module A", "module B", ab);
  reportSelf("Module B", "module A", ba);
  idleAll();
  Serial.println("\nModule A is the one that will talk to the drive: its result is the one that counts.");
}

// ---------- main ----------

static String line;

static void handle(String cmd) {
  cmd.trim();
  cmd.toLowerCase();
  if (mode == SNIFF) {
    idleAll();
    Serial.printf("Sniff stopped: %lu raw captures, %lu frames.\n", (unsigned long)sniffRaw, (unsigned long)sniffFrames);
    if (!cmd.length()) return;
  }
  if (cmd == "i") cmdInfo();
  else if (cmd == "scan") cmdScan();
  else if (cmd == "sniff") cmdSniff(4);
  else if (cmd.startsWith("sniff ")) {
    int ch = cmd.substring(6).toInt();
    if (ch < 0 || ch > 125) Serial.println("Channel 0-125.");
    else cmdSniff((uint8_t)ch);
  } else if (cmd == "any") {
    sniffAny = !sniffAny;
    Serial.printf("Sniff shows %s.\n", sniffAny ? "all addresses" : "only addresses starting with DD");
  } else if (cmd == "self") cmdSelf();
  else if (cmd.length()) Serial.println("Commands: i, scan, sniff, sniff <channel>, any, self");
}

void setup() {
  // Both chip selects high before the bus is used, so an idle module stays off the bus.
  pinMode(A_CSN, OUTPUT); digitalWrite(A_CSN, HIGH);
  pinMode(B_CSN, OUTPUT); digitalWrite(B_CSN, HIGH);
  pinMode(A_CE, OUTPUT); digitalWrite(A_CE, LOW);
  pinMode(B_CE, OUTPUT); digitalWrite(B_CE, LOW);
  Serial.begin(115200);
  uint32_t t0 = millis();
  while (!Serial && millis() - t0 < 3000) delay(10);
  SPI.begin(PIN_SCK, PIN_MISO, PIN_MOSI);
  Serial.println("\nnrf24_check: nRF24L01 test for the Blum auto-close project.");
  cmdInfo();
  Serial.println("\nCommands: i, scan, sniff, sniff <channel>, any, self");
}

void loop() {
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\r') continue;
    if (c == '\n') { handle(line); line = ""; }
    else if (line.length() < 40) line += c;
  }
  if (mode == SNIFF) sniffLoop();
}
