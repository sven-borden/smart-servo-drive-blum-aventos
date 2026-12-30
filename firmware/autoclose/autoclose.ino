// autoclose: closes a Blum AVENTOS flap (SERVO-DRIVE) that was left open.
//
// It listens for the switch, asks the drive by radio whether the flap is open,
// warns, and plays back one recorded press of that flap's own switch. The rules
// are in flap.h, what is known of Blum's radio in blum.h. Works on its own;
// home Wi-Fi and the website (web/) are optional and only add settings from
// anywhere and a history.
//
// Board: MuseLab nanoESP32-C6, nRF24L01 wired as in docs/stage1-wiring.html.
// Optional: a button (see README.md).
#include <SPI.h>
#include <RF24.h>
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <Preferences.h>
#include <LittleFS.h>
#include <esp_random.h>
#include <esp_system.h>
#include <esp_task_wdt.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <atomic>
#include <stdarg.h>
#include "types.h"
#include "page.h"
#include "roots.h"

static const char *const VERSION = "1.3.1";

static const uint8_t PIN_CE = 1, PIN_CSN = 7, PIN_SCK = 10, PIN_MISO = 11, PIN_MOSI = 0;
static const uint8_t PIN_BUTTON = 19;   // push button between GPIO 19 and GND; BOOT does the same
static const uint32_t SPI_HZ = 4000000;
static const uint8_t LISTEN_CH = 4;     // the switch tries this channel first: 9 of 9 presses heard here

static const char *const AP_SSID = "blum-autoclose";
static const char *const AP_PASSWORD = "blumradio";
static const int AP_CHANNEL = 13;       // 2472 MHz, 20 MHz above Blum's 2452 MHz
static const char *const HOSTNAME = "flaps";

RF24 radio(PIN_CE, PIN_CSN, SPI_HZ);
bool moduleOk = false;
uint32_t moduleFaults = 0;

Preferences prefs;
Slot slots[MAX_FLAPS];
uint8_t warnS = flap::WARN_DEFAULT_S;

static const int MAX_EVENTS = 96;
Event events[MAX_EVENTS];                 // a ring: event n is at n % MAX_EVENTS
uint32_t eventSeq = 0;                    // the last one's number; the first is 1
uint32_t bootId = 0;

WebServer server(80);
bool apOn = false, staOn = false, staUp = false;
uint32_t apUntilMs = 0;                   // the setup network started with the button; 0: no limit
String siteUrl, siteToken;

struct Home {
  String ssid, pass;
  const char *result = "";                // of the last try
};
static const int MAX_HOMES = 4;
Home homes[MAX_HOMES];                    // the home networks, without gaps, in the order they are tried
int homeNow = 0;                          // the one in use, or being tried
bool homesChanged = false;                // wifiTick() joins anew

bool tapped = false;                      // the button went down since readButton() looked last
bool buttonDown = false;
uint32_t buttonMs = 0;                    // when it did

int ears[2] = {-1, -1};                   // the flaps whose switches are heard, pipes 0 and 1
int watched = -1;                         // the flap being watched, see watchStart()
LearnState learn = L_OFF;
uint32_t learnMs = 0, learnPressMs = 0, learnDownMs = 0;
bool learnHaveDown = false;
blum::Recording learnRec;
const char *learnText = "";

// ---------- log ----------
// One line per event, in flash, so that a day can be read afterwards even
// without the website. Two files of at most 200 KB: the older one goes.

static const size_t LOG_MAX = 200 * 1024;
bool storageOk = false;

// Seconds since the start. millis() starts over after 49.7 days, this does not.
static uint32_t uptime() { return (uint32_t)(esp_timer_get_time() / 1000000); }

static void logLine(const char *fmt, ...) {
  char line[200];
  int n = snprintf(line, sizeof line, "%8lu.%03lu  ", (unsigned long)uptime(), (unsigned long)(esp_timer_get_time() / 1000 % 1000));
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(line + n, sizeof line - n, fmt, ap);
  va_end(ap);
  Serial.println(line);
  if (!storageOk) return;
  File f = LittleFS.open("/log.txt", "a");
  if (!f) return;
  f.println(line);
  size_t size = f.size();
  f.close();
  if (size > LOG_MAX) {
    LittleFS.remove("/old.txt");
    LittleFS.rename("/log.txt", "/old.txt");
  }
}

static void addEvent(const char *id, flap::Kind kind, int value) {
  Event &e = events[++eventSeq % MAX_EVENTS];
  e.seq = eventSeq;
  e.s = uptime();
  snprintf(e.id, sizeof e.id, "%s", id);
  e.kind = kind;
  e.value = (int16_t)value;
  logLine("%s %s %d", id[0] ? id : "board", flap::kindName(kind), value);
}

struct SlotSink : flap::Sink {
  char id[7];
  explicit SlotSink(const Slot &s) { blum::idText(s.rec.link, id); }
  void event(flap::Kind k, int value) override { addEvent(id, k, value); }
};

// ---------- settings in flash ----------

uint32_t settingsRev = 0;      // the website's number for the settings in use; 0: never had any
bool settingsDirty = false;    // changed here since: the website takes ours
uint32_t editCount = 0;

static void slotKey(int i, char key[8]) { snprintf(key, 8, "flap%d", i); }

static void saveSlot(int i) {
  char key[8];
  slotKey(i, key);
  if (!slots[i].used) {
    prefs.remove(key);
    return;
  }
  StoredFlap st;
  memset(&st, 0, sizeof st);
  st.version = 1;
  st.autoClose = slots[i].cfg.autoClose;
  st.delayS = slots[i].cfg.delayS;
  memcpy(st.name, slots[i].name, NAME_LEN);
  st.rec = slots[i].rec;
  prefs.putBytes(key, &st, sizeof st);
}

static void saveGlobals() {
  prefs.putUChar("warn", warnS);
  prefs.putUInt("rev", settingsRev);
  prefs.putBool("dirty", settingsDirty);
}

static void homeKeys(int i, char ssid[8], char pass[8]) {   // the first has the names from when there was only one
  snprintf(ssid, 8, i ? "ssid%d" : "ssid", i);
  snprintf(pass, 8, i ? "pass%d" : "pass", i);
}

static void saveHomes() {
  for (int i = 0; i < MAX_HOMES; i++) {
    char ssid[8], pass[8];
    homeKeys(i, ssid, pass);
    prefs.putString(ssid, homes[i].ssid);
    prefs.putString(pass, homes[i].pass);
  }
}

static void loadSettings() {
  prefs.begin("autoclose", false);
  warnS = prefs.getUChar("warn", flap::WARN_DEFAULT_S);
  settingsRev = prefs.getUInt("rev", 0);
  settingsDirty = prefs.getBool("dirty", false);
  for (int i = 0; i < MAX_HOMES; i++) {
    char ssid[8], pass[8];
    homeKeys(i, ssid, pass);
    homes[i].ssid = prefs.getString(ssid, "");
    homes[i].pass = prefs.getString(pass, "");
  }
  siteUrl = prefs.getString("site", "");
  siteToken = prefs.getString("token", "");
  for (int i = 0; i < MAX_FLAPS; i++) {
    char key[8];
    slotKey(i, key);
    StoredFlap st;
    if (prefs.getBytesLength(key) != sizeof st || prefs.getBytes(key, &st, sizeof st) != sizeof st || st.version != 1) continue;
    slots[i].used = true;
    slots[i].cfg.autoClose = st.autoClose;
    slots[i].cfg.delayS = st.delayS;
    st.name[NAME_LEN - 1] = 0;
    memcpy(slots[i].name, st.name, NAME_LEN);
    slots[i].rec = st.rec;
  }
  if (!prefs.getBool("seeded", false)) {   // first start: the flap recorded in December 2026
    slots[0].used = true;
    snprintf(slots[0].name, NAME_LEN, "Flap 1");
    slots[0].rec = blum::firstFlap();
    saveSlot(0);
    prefs.putBool("seeded", true);
    saveGlobals();
  }
}

static int homeCount() {
  int n = 0;
  while (n < MAX_HOMES && homes[n].ssid.length()) n++;
  return n;
}

static int findHome(const String &ssid) {
  for (int i = 0; i < homeCount(); i++)
    if (homes[i].ssid == ssid.c_str()) return i;
  return -1;
}

static int findSlot(const char *id) {
  for (int i = 0; i < MAX_FLAPS; i++) {
    if (!slots[i].used) continue;
    char own[7];
    blum::idText(slots[i].rec.link, own);
    if (!strcmp(own, id)) return i;
  }
  return -1;
}

// -1 if the text is not a number, or one with something behind it.
static long wholeNumber(const String &value) {
  char *end;
  long n = strtol(value.c_str(), &end, 10);
  return !value.length() || *end ? -1 : n;
}

// One setting, from the board's page or from the website. id empty: for the
// whole board. False if there is no such setting or the value makes no sense.
static bool applySetting(const char *id, const char *key, const String &value) {
  long n = wholeNumber(value);
  if (!id[0]) {
    if (strcmp(key, "warn") || n < flap::WARN_MIN_S || n > flap::WARN_MAX_S) return false;
    warnS = (uint8_t)n;
    return true;
  }
  int i = findSlot(id);
  if (i < 0) return false;
  Slot &s = slots[i];
  if (!strcmp(key, "auto") && (n == 0 || n == 1)) {
    if (s.cfg.autoClose == n) return true;
    s.cfg.autoClose = n;
    s.f.recount(millis());
  } else if (!strcmp(key, "delay") && n >= flap::DELAY_MIN_S && n <= flap::DELAY_MAX_S) {
    if (s.cfg.delayS == n) return true;
    s.cfg.delayS = (uint16_t)n;
    s.f.recount(millis());
  } else if (!strcmp(key, "name")) {
    String text = value;
    text.trim();
    size_t len = text.length();
    if (!len) return false;
    if (len > NAME_LEN - 1) {   // cut between two characters, not inside one
      len = NAME_LEN - 1;
      while (len && ((uint8_t)text[len] & 0xC0) == 0x80) len--;
    }
    char name[NAME_LEN] = "";
    memcpy(name, text.c_str(), len);
    if (!strcmp(name, s.name)) return true;
    memcpy(s.name, name, NAME_LEN);
  } else return false;
  saveSlot(i);
  return true;
}

static void editedHere() {
  settingsDirty = true;
  editCount++;
  saveGlobals();
}

// ---------- the button ----------
// Short press, on BOOT or on the added button: keep the flap open, the whole
// time again. Also read during the radio's waits, which can take half a second:
// the last moment before a flap closes is when the button matters most.

static bool buttonTouched() { return digitalRead(BOOT_PIN) == LOW || digitalRead(PIN_BUTTON) == LOW; }

static void pollButton() {
  static bool lastRaw = false;
  static uint32_t changedMs = 0;
  uint32_t now = millis();
  bool raw = buttonTouched();
  if (raw != lastRaw) { lastRaw = raw; changedMs = now; }
  if (raw == buttonDown || now - changedMs < 30) return;
  buttonDown = raw;
  if (raw) { tapped = true; buttonMs = now; }
}

static void waitFor(uint32_t ms) {
  for (uint32_t t0 = millis(); millis() - t0 < ms; delay(1)) pollButton();
}

// ---------- radio ----------

static bool freshModule() {
  if (!radio.begin(&SPI)) return false;
  radio.setPALevel(RF24_PA_MIN);
  radio.setDataRate(RF24_1MBPS);
  return radio.isChipConnected();
}

static void moduleLost(const char *where) {
  moduleFaults++;
  if (moduleOk) addEvent("", flap::K_MODULE, 0);
  moduleOk = false;
  logLine("radio module fault: %s", where);
}

// Exact listening on channel 4, on the addresses of two flaps: the chip
// compares only two whole addresses at a time. The first two, unless another
// one is about to close or closing: then a press of its switch is what must not
// be missed. The others are found open by the regular question instead; so is a
// flap whose address the chip cannot tell from the first one's (blum.h, EAR).
// The board never answers anything.
static void listenStart() {
  ears[0] = ears[1] = -1;
  int n = 0;
  for (int first = 1; first >= 0; first--)
    for (int i = 0; i < MAX_FLAPS && n < 2; i++) {
      bool closing = slots[i].f.state == flap::WARNING || slots[i].f.state == flap::SENT;
      if (!slots[i].used || closing != (first == 1)) continue;
      if (n && blum::earsClash(slots[ears[0]].rec.link, slots[i].rec.link)) continue;
      ears[n++] = i;
    }
  if (!moduleOk || !n) return;
  if (!freshModule()) return moduleLost("listening");
  radio.setAutoAck(false);
  radio.disableDynamicPayloads();
  radio.disableCRC();
  radio.setAddressWidth(blum::EAR);
  radio.setPayloadSize(blum::EAR_WIDTH);
  for (int p = 0; p < n; p++) {
    uint8_t reg[blum::EAR];
    blum::earRegister(slots[ears[p]].rec.link, reg);
    radio.openReadingPipe((uint8_t)p, reg);
  }
  if (n == 1) radio.closeReadingPipe(1);   // it is open after a start; two pipes must not share an address
  radio.setChannel(LISTEN_CH);
  radio.startListening();
}

static void notePress(Slot &s, int type, const uint8_t *payload) {
  if (!s.presses.note(type, payload, millis())) return;
  SlotSink sink(s);
  s.f.onPress(millis(), sink);
}

static void hearFrame(const uint8_t *raw, uint8_t pipe) {
  if (pipe > 1 || ears[pipe] < 0) return;
  Slot &s = slots[ears[pipe]];
  blum::Frame f;
  if (!blum::decodeEar(s.rec.link, raw, f)) return;
  int type = blum::pressType(f.p, f.len);
  if (type >= 0) notePress(s, type, f.p);
}

// The chip keeps 3 frames, and the switch's come 1.25 ms apart at the least.
static void listenStep() {
  for (int k = 0; k < 5; k++) {
    uint8_t pipe = 0, raw[32];
    for (int guard = 0; guard < 6 && radio.available(&pipe); guard++) {
      radio.read(raw, blum::EAR_WIDTH);
      hearFrame(raw, pipe);
    }
    delay(1);
  }
}

// The module as a sender, the way Blum's devices send: dynamic length,
// CRC-16, acknowledgements with up to 5 retransmissions 1.25 ms apart.
static bool sendStart(const uint8_t air[5], bool high) {
  if (!freshModule()) return false;
  radio.setPALevel(high ? RF24_PA_MAX : RF24_PA_LOW);
  radio.setAddressWidth(5);
  radio.setCRCLength(RF24_CRC_16);
  radio.setAutoAck(true);
  radio.enableDynamicPayloads();
  radio.enableAckPayload();
  radio.setRetries(4, 5);
  uint8_t reg[5];
  blum::toRegister(air, reg);
  radio.openWritingPipe(reg);
  radio.stopListening();
  return true;
}

// One frame with the chip's own retransmissions, which a receiver takes as one.
// 1: acknowledged, 0: not, -1: the module did not finish. Not RF24's write(),
// which can wait forever, and not whatHappened(), which can lose the end of a
// send: both explained in firmware/nrf24_check.
static int txFrame(const uint8_t *payload, uint8_t len) {
  static const uint8_t TX_DS = 0x20, MAX_RT = 0x10;
  radio.flush_tx();
  radio.clearStatusFlags(0x70);
  radio.startFastWrite(payload, len, false);
  uint32_t t0 = millis();
  for (;;) {
    bool late = millis() - t0 > 40;   // the longest send, 16 tries, takes 25 ms
    uint8_t status = radio.update();
    bool nobody = status & 0x80;   // always 0 on a working chip
    if (!nobody && (status & (TX_DS | MAX_RT))) {
      radio.ce(LOW);
      radio.clearStatusFlags(0x70);
      if (status & MAX_RT) radio.flush_tx();
      return status & TX_DS ? 1 : 0;
    }
    if (late || nobody) {
      radio.ce(LOW);
      radio.flush_tx();
      return -1;
    }
    pollButton();
  }
}

static int readAck(uint8_t *ack) {
  uint8_t pipe = 0;
  if (!radio.available(&pipe)) return 0;
  uint8_t n = radio.getDynamicPayloadSize();
  if (!n || n > 32) return 0;
  radio.read(ack, n);
  return n;
}

// The same frame again and again over Blum's channels until acknowledged or
// budgetMs have passed. Each time is a new message to the drive: only for
// frames that move nothing.
static SendResult sendUntilAck(const uint8_t *payload, uint8_t len, uint32_t budgetMs) {
  SendResult r = {false, false, blum::CHANNELS[0]};
  uint32_t t0 = millis();
  for (int k = 0;; k++) {
    r.ch = blum::CHANNELS[k % 3];
    radio.setChannel(r.ch);
    int got = txFrame(payload, len);
    if (got < 0) r.fault = true;
    if (got > 0) r.acked = true;
    if (got || millis() - t0 >= budgetMs) return r;
    // The drive listens on its channels by turns; a pause that changes keeps
    // the tries from falling into step with it.
    if (k % 3 == 2) waitFor(1 + (k / 3) % 5);
  }
}

// The flap's position: a one-byte frame, which is no Blum command, to the
// drive's second address. Asked three times: a receiver loads the data of its
// answer in advance, so the first answer is from before, and so may the second
// be if an acknowledgement got lost.
static blum::Position askPosition(const Slot &s, uint8_t *raw) {
  uint8_t air[5], ack[32];
  const uint8_t zero = 0x00;
  int len = 0;
  blum::address(s.rec.link, blum::PIPE_STATE, air);
  for (int high = 0; high < 2; high++) {
    if (!sendStart(air, high)) { moduleLost("asking"); break; }
    bool got = false;
    for (int k = 0; k < 3; k++) {
      if (k) waitFor(60);
      SendResult r = sendUntilAck(&zero, 1, 200);
      if (r.fault) { moduleLost("asking"); return blum::SILENT; }
      got = r.acked;
      if (!got) break;
      len = readAck(ack);
    }
    if (got) return blum::position(s.rec.link, ack, len, raw);
  }
  return blum::SILENT;
}

// The recorded press: the short frame until it is acknowledged, then, after the
// gap the switch left, the long one, on the channel that worked. The message is
// a toggle, so the long one is sent once: the chip's own 15 retransmissions
// carry the same packet number and count as one for the receiver, but a second
// send, on another channel say, would open the flap again if only the
// acknowledgement of the first was lost. Without an acknowledgement for the
// short one, nothing more is sent; nor if the button is pressed in between.
static flap::Outcome sendPress(const Slot &s) {
  if (tapped || buttonTouched()) return flap::CALLED_OFF;
  uint8_t air[5];
  blum::address(s.rec.link, blum::PIPE_PRESS, air);
  for (int high = 0; high < 2; high++) {
    if (!sendStart(air, high)) { moduleLost("sending"); return flap::NOT_SENT; }
    SendResult r = sendUntilAck(s.rec.down, blum::SHORT_LEN, 250);
    if (r.fault) { moduleLost("sending"); return flap::NOT_SENT; }
    if (!r.acked) continue;
    waitFor(s.rec.gapMs);
    if (tapped || buttonTouched()) return flap::CALLED_OFF;
    radio.setRetries(4, 15);
    int got = txFrame(s.rec.up, blum::LONG_LEN);
    if (got < 0) moduleLost("sending");
    return got > 0 ? flap::ACKED : flap::UNSURE;
  }
  return flap::NOT_SENT;
}

// Once a second: the module still holds the channel it was given. If not, it
// lost its supply for a moment, or a wire is loose.
static void moduleCheck(uint32_t now) {
  static uint32_t last = 0;
  if (now - last < (moduleOk ? 1000UL : 10000UL)) return;
  last = now;
  if (learn == L_FIND || learn == L_RECORD || watched >= 0) return;
  if (moduleOk && ears[0] >= 0 && radio.getChannel() != LISTEN_CH) moduleLost("channel register");
  if (moduleOk) return;
  if (!freshModule()) return;
  moduleOk = true;
  addEvent("", flap::K_MODULE, 1);
  listenStart();
}

// ---------- adding a flap ----------
// Find the drive's address from any press nearby, then record one whole press
// on that address, then check that the drive answers with its position.

static const uint32_t LEARN_STAGE_MS = 90000;

static void learnEnd(LearnState s, const char *text) {
  learn = s;
  learnText = text;
  learnMs = millis();
  logLine("adding a flap: %s", text);
  listenStart();
}

// The flaps wait while the radio is busy with something else: one about to
// close gets its whole time again.
static void flapsWait() {
  for (Slot &s : slots) {
    if (!s.used || s.f.state != flap::WARNING) continue;
    SlotSink sink(s);
    s.f.keepOpen(millis(), sink);
  }
}

static void learnStart() {
  watched = -1;
  if (!moduleOk) return learnEnd(L_FAILED, "The radio module does not answer.");
  int room = 0;
  for (int i = 0; i < MAX_FLAPS; i++) room += !slots[i].used;
  if (!room) return learnEnd(L_FAILED, "There is no room for another flap.");
  flapsWait();
  // The chip takes a 2-byte address with its CRC off and then hands over
  // whatever follows AA DD, Blum's preamble and first address byte. Frames are
  // picked out by their CRC (nrf24_check, "How the sniffer works").
  if (!freshModule()) return learnEnd(L_FAILED, "The radio module does not answer.");
  radio.setAutoAck(false);
  radio.disableDynamicPayloads();
  radio.disableCRC();
  radio.setPayloadSize(32);
  radio.setAddressWidth(2);
  const uint8_t p0[2] = {0xAA, 0x00}, p1[2] = {0xDD, 0xAA};
  radio.openReadingPipe(0, p0);
  radio.openReadingPipe(1, p1);
  radio.setChannel(LISTEN_CH);
  radio.startListening();
  learn = L_FIND;
  learnMs = millis();
  learnText = "Press the switch of the new flap. Wait until the flap has stopped, then press again, until the board has heard it.";
  logLine("adding a flap: listening for its switch");
}

static void learnRecord(const uint8_t link[blum::LINK]) {
  memset(&learnRec, 0, sizeof learnRec);
  memcpy(learnRec.link, link, blum::LINK);
  if (!freshModule()) return learnEnd(L_FAILED, "The radio module does not answer.");
  radio.setAutoAck(false);
  radio.disableDynamicPayloads();
  radio.disableCRC();
  radio.setAddressWidth(5);
  radio.setPayloadSize(blum::WIDTH);
  uint8_t air[5], reg[5];
  blum::address(link, blum::PIPE_PRESS, air);
  blum::toRegister(air, reg);
  radio.openReadingPipe(0, reg);
  radio.closeReadingPipe(1);
  radio.setChannel(LISTEN_CH);
  radio.startListening();
  learn = L_RECORD;
  learnMs = millis();
  learnHaveDown = false;
  learnText = "Heard it. Once the flap has stopped, press the same switch once more, a short press.";
  char id[7];
  blum::idText(link, id);
  logLine("adding a flap: found %s", id);
}

static void learnSave() {
  for (int i = 0; i < MAX_FLAPS; i++) {
    if (slots[i].used) continue;
    slots[i] = Slot();
    slots[i].used = true;
    snprintf(slots[i].name, NAME_LEN, "Flap %d", i + 1);
    slots[i].rec = learnRec;
    slots[i].f.start(millis(), true);
    saveSlot(i);
    char id[7];
    blum::idText(learnRec.link, id);
    addEvent(id, flap::K_LEARNED, 0);
    editedHere();
    return;
  }
}

static void learnStep() {
  uint32_t now = millis();
  if (learn == L_CHECK) {
    if (now - learnPressMs < flap::SETTLE_MS) { delay(2); return; }
    Slot probe;
    probe.rec = learnRec;
    uint8_t raw = 0;
    blum::Position p = askPosition(probe, &raw);
    if (p == blum::OPEN || p == blum::CLOSED) {
      learnSave();
      learnEnd(L_DONE, "The flap is added. Auto-close is on for it.");
    } else {
      learnEnd(L_FAILED, "The press was recorded, but the drive did not tell its position. Put the board closer and try again.");
    }
    return;
  }
  if (now - learnMs > LEARN_STAGE_MS)
    return learnEnd(L_FAILED, learn == L_FIND ? "No new switch heard in 90 seconds. Put the board closer and try again."
                                              : "The second press was not heard whole. Try again.");
  for (int k = 0; k < 5; k++, delay(1)) {
    uint8_t pipe = 0, raw[33];
    for (int guard = 0; guard < 6 && radio.available(&pipe); guard++) {
      if (learn == L_FIND) {
        esb::Frame f;
        radio.read(raw + 1, 32);
        raw[0] = 0xDD;   // the byte the address match took
        bool ok = pipe == 1 ? esb::decode(raw, 33, f, 5, 0, 0xDD) : esb::decode(raw + 1, 32, f, 5, 16, 0xDD);
        int type = ok ? blum::pressType(f.payload, f.len) : -1;
        if (type < 0 || f.addr[4] != blum::PIPE_PRESS) continue;
        char id[7];
        blum::idText(f.addr + 1, id);
        int known = findSlot(id);
        if (known >= 0) {
          notePress(slots[known], type, f.payload);
          learnText = "That is the switch of a flap the board already knows. Press the switch of the new one.";
          continue;
        }
        return learnRecord(f.addr + 1);
      }
      radio.read(raw, blum::WIDTH);
      uint8_t air[5];
      blum::address(learnRec.link, blum::PIPE_PRESS, air);
      blum::Frame f;
      if (!blum::decodeExact(air, raw, blum::WIDTH, f)) continue;
      int type = blum::pressType(f.p, f.len);
      if (type == blum::TYPE_DOWN && now - learnMs > 300) {   // not the end of the press that was found
        memcpy(learnRec.down, f.p, blum::SHORT_LEN);
        learnDownMs = millis();
        learnHaveDown = true;
      } else if (type == blum::TYPE_UP && learnHaveDown && blum::sameSwitch(f.p, learnRec.down) &&
                 millis() - learnDownMs < 1500) {   // a push on the front can press both switches of a flap
        memcpy(learnRec.up, f.p, blum::LONG_LEN);
        uint32_t gap = millis() - learnDownMs;
        learnRec.gapMs = (uint16_t)(gap < 20 ? 20 : (gap > 200 ? 200 : gap));
        learnPressMs = millis();
        learn = L_CHECK;
        learnText = "Recorded. The board now asks the drive for the flap's position.";
        return;
      }
    }
  }
}

static bool learning() { return learn == L_FIND || learn == L_RECORD || learn == L_CHECK; }

// ---------- watching a flap ----------
// For what only the cabinet can tell: which position does a drive answer while
// its flap moves, or has stopped halfway? Asked about three times a second for
// 30 s; each new answer is kept with its time, for the page and the log. Nothing
// is sent that moves the flap, and the rules wait meanwhile.

static const uint32_t WATCH_MS = 30000;
uint32_t watchMs = 0;       // when it began
char watchId[7] = "";       // the flap watched last
String watchText;           // and its answers

static void watchStart(int i) {
  flapsWait();
  watched = i;
  watchMs = millis();
  watchText = "";
  blum::idText(slots[i].rec.link, watchId);
  logLine("%s watched for %lu s", watchId, (unsigned long)(WATCH_MS / 1000));
}

static void watchStep() {
  static uint32_t lastMs = 0;
  static int shown = 0;
  uint32_t now = millis();
  if (now - watchMs >= WATCH_MS || !moduleOk || !slots[watched].used) {
    watched = -1;
    listenStart();
    return;
  }
  if (watchText.length() && now - lastMs < 300) return waitFor(5);
  lastMs = now;
  uint8_t raw = 0;
  int answer = askPosition(slots[watched], &raw) == blum::SILENT ? -1 : raw;
  if (watchText.length() && (answer == shown || watchText.length() > 600)) return;
  shown = answer;
  uint32_t at = (millis() - watchMs) / 100;
  char part[32];
  int n = snprintf(part, sizeof part, "%s%lu.%lu s ", watchText.length() ? ", " : "", (unsigned long)(at / 10), (unsigned long)(at % 10));
  if (answer < 0) snprintf(part + n, sizeof part - n, "nothing");
  else snprintf(part + n, sizeof part - n, "%02X", answer);
  watchText += part;
  logLine("%s answers %s", watchId, part + (part[0] == ',' ? 2 : 0));
}

// ---------- the flaps ----------

static bool keepOpen(int only) {
  bool any = false;
  for (int i = 0; i < MAX_FLAPS; i++) {
    if (!slots[i].used || (only >= 0 && i != only)) continue;
    SlotSink sink(slots[i]);
    any |= slots[i].f.keepOpen(millis(), sink);
  }
  return any;
}

// One question or one press at a time, so that the page and the switch get
// their turn. A flap that is about to close comes first, so that its answer is
// still fresh when the press goes out; the others by turns, so that one whose
// drive is slow to answer does not keep the rest waiting.
static void flapsTick() {
  static int next = 0;
  for (int first = 1; first >= 0; first--)
    for (int k = 0; k < MAX_FLAPS; k++) {
      int i = (next + k) % MAX_FLAPS;
      Slot &s = slots[i];
      if (!s.used || (s.f.state == flap::WARNING) != (first == 1)) continue;
      flap::Act act = s.f.tick(millis(), s.cfg);
      if (act == flap::NOTHING) continue;
      SlotSink sink(s);
      if (!moduleOk) {   // no radio: nobody can answer
        if (act == flap::SEND) s.f.onSent(millis(), flap::NOT_SENT, sink);
        else s.f.onPosition(millis(), blum::SILENT, 0, s.cfg, warnS, sink);
        continue;
      }
      if (act == flap::ASK) {
        uint8_t raw = 0;
        blum::Position p = askPosition(s, &raw);
        s.f.onPosition(millis(), p, raw, s.cfg, warnS, sink);
      } else {
        flap::Outcome o = sendPress(s);
        s.f.onSent(millis(), o, sink);
        if (o == flap::CALLED_OFF && !tapped) keepOpen(-1);   // held down, or too short yet for readButton()
      }
      listenStart();
      next = i + 1;
      return;
    }
}

static bool anyIn(flap::State st) {
  for (const Slot &s : slots)
    if (s.used && s.f.state == st) return true;
  return false;
}

// A drive that does not answer, or not with a position: its flap cannot be closed.
static bool anyTrouble() {
  for (const Slot &s : slots)
    if (s.used && s.f.trouble() != flap::FINE) return true;
  return false;
}

// ---------- light, long press ----------

// amber, fast    the flap closes in a moment: press the button to keep it open
// amber, steady  a flap did not close, or a drive does not answer: look yourself
// white, slow    adding a flap: press its switch
// red, slow      the radio module does not answer
// blue blip      a flap is open and the time runs
// green blip     all closed
// dark           just started: the drives have not been asked yet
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

static void showLight(uint32_t now) {
  bool slow = (now / 500) % 2, fast = (now / 150) % 2, blip = now % 5000 < 60;
  if (anyIn(flap::WARNING)) setLed(fast ? 120 : 0, fast ? 50 : 0, 0);
  else if (learning()) setLed(slow ? 40 : 0, slow ? 40 : 0, slow ? 40 : 0);
  else if (!moduleOk) setLed(slow ? 40 : 0, 0, 0);
  else if (anyIn(flap::BLOCKED) || anyTrouble()) setLed(40, 16, 0);
  else if (anyIn(flap::OPEN) || anyIn(flap::SENT)) setLed(0, 0, blip ? 40 : 0);
  else setLed(0, blip && !anyIn(flap::UNKNOWN) ? 20 : 0, 0);
}

static void apStart(uint32_t forMs);

// A press keeps the flaps open; held for 3 s, it also opens the setup network
// for 10 minutes.
static void readButton() {
  static bool longDone = false;
  pollButton();
  if (tapped) {
    tapped = longDone = false;
    keepOpen(-1);
  }
  if (buttonDown && !longDone && millis() - buttonMs >= 3000) {
    longDone = true;
    apStart(600000);
  }
}

// ---------- what the page and the website are told ----------

static void jsonText(String &s, const char *v) {
  s += '"';
  for (; *v; v++) {
    if (*v == '"' || *v == '\\') { s += '\\'; s += *v; }
    else if ((uint8_t)*v < 32) s += ' ';
    else s += *v;
  }
  s += '"';
}
static void jsonNum(String &s, const char *key, long v) {
  s += '"'; s += key; s += "\":"; s += String(v); s += ',';
}
static void jsonClose(String &s, char c) {   // a comma left by the last field becomes the bracket
  if (s.length() && s[s.length() - 1] == ',') s.setCharAt(s.length() - 1, c);
  else s += c;
}

// Everything about the board and its flaps, and the events after `since`,
// oldest first, at most maxEvents. Times are ages in seconds: the board needs no
// clock. The object is left open, for the caller to add to or close.
static String stateJson(uint32_t since, int maxEvents) {
  uint32_t now = millis();
  String s;
  s.reserve(3000);
  s = "{\"fw\":";
  jsonText(s, VERSION);
  s += ',';
  jsonNum(s, "boot", (long)bootId);
  jsonNum(s, "up", (long)uptime());
  jsonNum(s, "rev", (long)settingsRev);
  jsonNum(s, "dirty", settingsDirty);
  jsonNum(s, "edit", (long)editCount);   // with "dirty": which change, so that a repeated message is known as one
  jsonNum(s, "module", moduleOk);
  jsonNum(s, "faults", (long)moduleFaults);
  jsonNum(s, "warn", warnS);
  if (staUp) {
    jsonNum(s, "rssi", WiFi.RSSI());
    jsonNum(s, "channel", WiFi.channel());
    jsonNum(s, "clash", blum::wifiClash(WiFi.channel()));
  }
  s += "\"flaps\":[";
  for (int i = 0; i < MAX_FLAPS; i++) {
    const Slot &sl = slots[i];
    if (!sl.used) continue;
    char id[7];
    blum::idText(sl.rec.link, id);
    s += "{\"id\":";
    jsonText(s, id);
    s += ",\"name\":";
    jsonText(s, sl.name);
    s += ",\"state\":";
    jsonText(s, flap::stateName(sl.f.state));
    s += ',';
    jsonNum(s, "trouble", sl.f.trouble());
    jsonNum(s, "auto", sl.cfg.autoClose);
    jsonNum(s, "delay", sl.cfg.delayS);
    jsonNum(s, "for", (long)((now - sl.f.sinceMs) / 1000));
    jsonNum(s, "left", sl.f.left(now, sl.cfg));
    jsonNum(s, "hold", (long)sl.f.pausedS(now));
    jsonNum(s, "raw", sl.f.answered ? sl.f.raw : -1);
    jsonNum(s, "asked", sl.f.answered ? (long)((now - sl.f.answerMs) / 1000) : -1);
    jsonNum(s, "ears", ears[0] == i || ears[1] == i);
    jsonNum(s, "heard", (long)sl.presses.heard);
    jsonNum(s, "missed", (long)sl.presses.missed);
    jsonClose(s, '}');
    s += ',';
  }
  jsonClose(s, ']');
  s += ",\"events\":[";
  uint32_t first = eventSeq > MAX_EVENTS - 1 ? eventSeq - (MAX_EVENTS - 2) : 1;
  if (since + 1 > first) first = since + 1;
  for (uint32_t n = first; n <= eventSeq && maxEvents-- > 0; n++) {
    const Event &e = events[n % MAX_EVENTS];
    s += '{';
    jsonNum(s, "seq", (long)e.seq);
    jsonNum(s, "ago", (long)(uptime() - e.s));
    s += "\"flap\":";
    jsonText(s, e.id);
    s += ",\"kind\":";
    jsonText(s, flap::kindName(e.kind));
    s += ',';
    jsonNum(s, "value", e.value);
    jsonClose(s, '}');
    s += ',';
  }
  jsonClose(s, ']');
  return s;
}

// ---------- the website ----------
// Every 30 s, or a moment after something happened: the state and the new
// events go out, the settings come back. The website cannot move a flap, only
// change settings. Without it everything else works the same.

static const uint32_t SITE_EVERY_MS = 30000, SITE_SOON_MS = 2000, SITE_BACKOFF_MS = 300000;
std::atomic<uint8_t> siteState{SITE_IDLE};
String siteBody, siteReply, siteUseUrl, siteUseToken;
int siteCode = 0;                  // the last HTTP status, or HTTPClient's negative error
uint32_t siteNextMs = 0, siteOkS = 0, siteAcked = 0, siteSentEdit = 0, siteSeenSeq = 0;
bool siteEver = false;
int siteFails = 0;

// In the website's task: one request.
static void siteRequest() {
  NetworkClientSecure secure;   // before http, which uses them until it goes
  NetworkClient plain;
  HTTPClient http;
  secure.setCACert(SITE_ROOTS);
  secure.setHandshakeTimeout(15);
  http.setConnectTimeout(8000);
  http.setTimeout(8000);
  String url = siteUseUrl + "/api/device/sync";
  bool ok = url.startsWith("https://") ? http.begin(secure, url) : http.begin(plain, url);
  siteReply = "";
  if (!ok) { siteCode = -1; return; }
  http.addHeader("Content-Type", "application/json");
  http.addHeader("Authorization", String("Bearer ") + siteUseToken);
  siteCode = http.POST(siteBody);
  if (siteCode == 200 && http.getSize() < 8000) siteReply = http.getString();
  http.end();
}

static void siteTask(void *) {
  for (;;) {
    if (siteState.load() == SITE_READY) {
      siteRequest();
      siteState.store(SITE_DONE);
    }
    delay(50);
  }
}

// Not a setting but a countdown, in seconds, which the website repeats with every
// answer. The board runs it down by itself, so it ends without it too:
//   flap 51A7F3 hold 3540   this flap is not closed by itself
static const long HOLD_MAX_S = 14400;

static bool applyCountdown(const char *id, const char *key, const String &value) {
  long n = wholeNumber(value);
  int i = findSlot(id);
  if (i < 0 || strcmp(key, "hold") || n < 0 || n > HOLD_MAX_S) return false;
  if ((n > 0) != (slots[i].f.pausedS(millis()) > 0)) logLine("%s not closed by itself for %ld s", id, n);
  SlotSink sink(slots[i]);
  slots[i].f.pause(millis(), (uint32_t)n, sink);
  return true;
}

// The answer is lines of text: "flaps 1", then settings, then "end".
//   rev 12 | ack 345 | set warn 5 | flap 51A7F3 delay 300
// Settings are taken only if the board has none of its own waiting to go out.
static bool siteApply(const String &reply) {
  if (!reply.startsWith("flaps 1\n") || !reply.endsWith("\nend\n")) return false;
  bool mine = settingsDirty && siteSentEdit != editCount;   // changed here while the request was out
  uint32_t rev = settingsRev;
  bool haveRev = false;
  for (int pass = 0; pass < 2; pass++) {   // rev, ack and the countdowns first, then the settings
    int at = 0;
    while (at < (int)reply.length()) {
      int nl = reply.indexOf('\n', at);
      if (nl < 0) break;
      String line = reply.substring(at, nl);
      at = nl + 1;
      if (pass == 0) {
        if (line.startsWith("rev ")) { rev = (uint32_t)line.substring(4).toInt(); haveRev = true; }
        else if (line.startsWith("ack ")) {
          uint32_t a = (uint32_t)line.substring(4).toInt();
          if (a <= eventSeq && a > siteAcked) siteAcked = a;
        }
      }
      auto apply = pass == 0 ? applyCountdown : applySetting;
      if (line.startsWith("set ")) {
        int sp = line.indexOf(' ', 4);
        if (sp > 0) apply("", line.substring(4, sp).c_str(), line.substring(sp + 1));
      } else if (line.startsWith("flap ")) {
        int a = line.indexOf(' ', 5), b = a > 0 ? line.indexOf(' ', a + 1) : -1;
        if (b > 0) apply(line.substring(5, a).c_str(), line.substring(a + 1, b).c_str(), line.substring(b + 1));
      }
    }
    if (pass == 0 && (!haveRev || mine)) return true;
    if (pass == 0 && !settingsDirty && rev == settingsRev) return true;   // nothing new
  }
  settingsDirty = false;
  settingsRev = rev;
  saveGlobals();
  logLine("settings from the website, revision %lu", (unsigned long)rev);
  return true;
}

static void siteTick(uint32_t now) {
  if (siteState.load() == SITE_DONE) {
    if (siteUseUrl != siteUrl || siteUseToken != siteToken) {   // the website was changed meanwhile: not its answer
      siteCode = 0;
      siteNextMs = now;
    } else if (siteCode == 200 && siteApply(siteReply)) {
      if (!siteEver) logLine("website: it answers");
      siteEver = true;
      siteOkS = uptime();
      siteFails = 0;
      siteNextMs = now + (siteAcked < siteSeenSeq ? SITE_SOON_MS : SITE_EVERY_MS);
    } else {
      if (siteFails++ == 0) logLine("website: no good answer (%d)", siteCode);
      siteNextMs = now + (siteFails < 5 ? SITE_EVERY_MS : SITE_BACKOFF_MS);
    }
    siteBody = siteReply = "";
    siteState.store(SITE_IDLE);
  }
  if (siteState.load() != SITE_IDLE || !staUp || !siteUrl.length() || !siteToken.length()) return;
  // Something happened: tell it in 2 s, unless the website is in trouble.
  if (eventSeq != siteSeenSeq && !siteFails && (int32_t)(siteNextMs - now) > (int32_t)SITE_SOON_MS) siteNextMs = now + SITE_SOON_MS;
  siteSeenSeq = eventSeq;
  if (!flap::reached(now, siteNextMs)) return;
  siteBody = stateJson(siteAcked, 40) + "}";
  siteSentEdit = editCount;
  siteUseUrl = siteUrl;
  siteUseToken = siteToken;
  siteState.store(SITE_READY);
}

// ---------- the board's own page ----------

// Another website can lead a browser to this board under a name of its own
// choosing and would then pass for this page (DNS rebinding). So the board
// answers only to its address and to the names a home network gives it.
static bool ownName() {
  static const char *const HOME[] = {".local", ".lan", ".home", ".home.arpa", ".internal", ".localdomain", ".fritz.box"};
  String host = server.hostHeader();
  if (host.indexOf(':') >= 0) host = host.substring(0, host.indexOf(':'));
  host.toLowerCase();
  bool address = true;
  for (size_t i = 0; i < host.length(); i++) address &= host[i] == '.' || (host[i] >= '0' && host[i] <= '9');
  if (address || host == HOSTNAME) return true;
  if (host.startsWith((String(HOSTNAME) + ".").c_str()))
    for (const char *end : HOME)
      if (host.endsWith(end)) return true;
  server.send(403, "text/plain", "Open http://flaps.local or the board's address.");
  return false;
}

static bool fromPage() {   // another website cannot set this header, so it cannot change anything here
  if (server.header("X-Flaps") == "1") return true;
  server.send(403, "text/plain", "no");
  return false;
}
static void done(bool ok, const char *why = "That value is not possible.") {
  server.send(ok ? 200 : 400, "text/plain", ok ? "ok" : why);
}

static void handleState() {
  String s = stateJson(eventSeq > 40 ? eventSeq - 40 : 0, 40);
  s += ",\"learn\":";
  s += String((int)learn);
  s += ",\"learnText\":";
  jsonText(s, learnText);
  s += ",\"ssid\":";
  jsonText(s, homes[homeNow].ssid.c_str());
  s += ",\"homes\":[";
  for (int i = 0; i < homeCount(); i++) {
    s += i ? ",{\"ssid\":" : "{\"ssid\":";
    jsonText(s, homes[i].ssid.c_str());
    s += ",\"result\":";
    jsonText(s, homes[i].result);
    s += '}';
  }
  s += ']';
  s += ",\"ip\":";
  jsonText(s, staUp ? WiFi.localIP().toString().c_str() : "");
  s += ",\"ap\":";
  s += apOn ? "1" : "0";
  s += ",\"site\":";
  jsonText(s, siteUrl.c_str());
  s += ",\"token\":";
  s += siteToken.length() ? "1" : "0";
  s += ",\"siteCode\":";
  s += String(siteCode);
  s += ",\"siteAgo\":";
  s += siteEver ? String((unsigned long)(uptime() - siteOkS)) : String(-1);
  s += ",\"watching\":";
  s += watched >= 0 ? "1" : "0";
  s += ",\"watch\":";
  jsonText(s, watchId);
  s += ",\"answers\":";
  jsonText(s, watchText.c_str());
  s += '}';
  server.send(200, "application/json", s);
}

static void handleSet() {
  if (!fromPage()) return;
  bool ok = applySetting(server.arg("flap").c_str(), server.arg("key").c_str(), server.arg("value"));
  if (ok) editedHere();
  done(ok);
}

static void handleAct() {
  if (!fromPage()) return;
  String what = server.arg("do");
  int i = findSlot(server.arg("flap").c_str());
  if (what == "learn") { learnStart(); return done(true); }
  if (what == "watch") {
    bool can = i >= 0 && moduleOk && !learning();
    if (can) watchStart(i);
    return done(can, "Not possible right now.");
  }
  if (what == "stop") { if (learning()) learnEnd(L_OFF, "Stopped."); else learn = L_OFF; return done(true); }
  if (i < 0) return done(false, "No such flap.");
  if (what == "keep") return done(keepOpen(i), "The flap is not open.");
  if (what == "close") return done(slots[i].f.closeNow(millis()), "The flap is not open.");
  if (what == "remove") {
    char id[7];
    blum::idText(slots[i].rec.link, id);
    slots[i] = Slot();
    saveSlot(i);
    addEvent(id, flap::K_REMOVED, 0);
    editedHere();
    if (!learning()) listenStart();
    return done(true);
  }
  done(false, "What?");
}

// The networks and the website, from the page or over USB. Each says what is
// wrong, or returns null. Names, passwords and keys go into neither the log nor
// the answer to 's'.

// A new network, or a new password for a known one. It is tried at once.
static const char *homeAdd(const String &ssid, const String &pass) {
  if (!ssid.length()) return "The network's name is missing.";
  if (ssid.length() > 32) return "That name is too long.";
  if (pass.length() && (pass.length() < 8 || pass.length() > 63)) return "A Wi-Fi password has 8 to 63 characters.";
  int n = homeCount(), i = findHome(ssid);
  if (i < 0 && n == MAX_HOMES) return "There is no room for another network: remove one first.";
  if (i < 0) homes[i = n].pass = pass;
  else if (pass.length()) homes[i].pass = pass;   // left empty: as before
  homes[i].ssid = ssid;
  homes[i].result = "";
  homeNow = i;
  homesChanged = true;
  saveHomes();
  return nullptr;
}

static const char *homeForget(const String &ssid) {
  int i = findHome(ssid);
  if (i < 0) return "The board does not know that network.";
  for (int k = i; k < MAX_HOMES; k++) homes[k] = k + 1 < MAX_HOMES ? homes[k + 1] : Home();
  if (i == homeNow) { homeNow = 0; homesChanged = true; }
  else if (i < homeNow) homeNow--;
  saveHomes();
  return nullptr;
}

static const char *siteSet(String url, String token) {
  url.trim();
  while (url.endsWith("/")) url = url.substring(0, url.length() - 1);
  if (url.length() && !url.startsWith("https://") && !url.startsWith("http://")) return "Start with https://";
  token.trim();
  if (token.length() && !url.length()) return "The website's address is missing.";
  if (token.length() || url != siteUrl) siteToken = token;   // a key is never sent to another address than its own
  if (url != siteUrl)   // the countdowns of the one before go with it
    for (Slot &s : slots) {
      SlotSink sink(s);
      s.f.pause(millis(), 0, sink);
    }
  siteUrl = url;
  prefs.putString("site", siteUrl);
  prefs.putString("token", siteToken);
  siteFails = siteCode = 0;
  siteEver = false;
  siteNextMs = millis();
  siteAcked = 0;
  settingsRev = 0;   // the settings of a new website come from here
  editedHere();
  return nullptr;
}

static void handleNet() {
  if (!fromPage()) return;
  const char *why;
  if (server.hasArg("ssid")) why = homeAdd(server.arg("ssid"), server.arg("pass"));
  else if (server.hasArg("forget")) why = homeForget(server.arg("forget"));
  else why = siteSet(server.arg("site"), server.arg("token"));
  done(!why, why);
}

// In pieces, and for 10 s at most: a phone that walks out of reach must not
// hold up the flaps until the watchdog restarts the board.
static void sendLog(const char *path) {
  File f = LittleFS.open(path, "r");
  if (!f) { server.send(404, "text/plain", "empty"); return; }
  server.setContentLength(f.size());
  server.send(200, "text/plain", "");
  uint8_t part[1024];
  int n;
  for (uint32_t t0 = millis(); millis() - t0 < 10000 && (n = f.read(part, sizeof part)) > 0;)
    if (server.client().write(part, n) != (size_t)n) break;
  f.close();
}

static void route(const char *path, HTTPMethod method, void (*answer)()) {
  server.on(path, method, [answer]() { if (ownName()) answer(); });
}

static void setupRoutes() {
  static const char *HEADERS[] = {"X-Flaps"};
  server.collectHeaders(HEADERS, 1);
  route("/", HTTP_GET, []() { server.send(200, "text/html", PAGE_HTML); });
  route("/state", HTTP_GET, handleState);
  route("/set", HTTP_POST, handleSet);
  route("/act", HTTP_POST, handleAct);
  route("/net", HTTP_POST, handleNet);
  route("/log", HTTP_GET, []() { sendLog("/log.txt"); });
  route("/old", HTTP_GET, []() { sendLog("/old.txt"); });
}

// ---------- Wi-Fi ----------
// The board's own network until it knows a home network, when none has been in
// reach for 3 minutes, and for 10 minutes after a long button press.

static void apStart(uint32_t forMs) {
  apUntilMs = forMs ? millis() + forMs : 0;
  if (apUntilMs == 0 && forMs) apUntilMs = 1;
  if (apOn) return;
  WiFi.mode(staOn ? WIFI_AP_STA : WIFI_AP);
  esp_wifi_set_country_code("CH", true);   // allows channel 13; needs the driver, which mode() starts
  apOn = WiFi.softAP(AP_SSID, AP_PASSWORD, AP_CHANNEL, 0, 3) || WiFi.softAP(AP_SSID, AP_PASSWORD, 6, 0, 3);
  WiFi.setTxPower(WIFI_POWER_15dBm);
  if (apOn) logLine("network %s open on channel %d, page at http://%s", AP_SSID, (int)WiFi.channel(), WiFi.softAPIP().toString().c_str());
  else logLine("network %s did not start", AP_SSID);
}

static void apStop() {
  if (!apOn) return;
  WiFi.softAPdisconnect(true);
  WiFi.mode(staOn ? WIFI_STA : WIFI_OFF);
  apOn = false;
  logLine("network %s off", AP_SSID);
}

// WiFi's own reconnecting gives up after some errors, and searches without a
// pause after others, which leaves the board's own network unusable. So it is
// off, and wifiTick() tries again: the one that was lost first, then all by turns.
uint32_t wifiTriedMs = 0;
bool homeJoined = false;   // since the last try
static void wifiTry() {
  wifiTriedMs = millis();
  homeJoined = false;
  WiFi.begin(homes[homeNow].ssid.c_str(), homes[homeNow].pass.c_str());
}

static void wifiFailed() {
  int st = WiFi.status();
  const char *result = st == WL_NO_SSID_AVAIL ? "not found" : (st == WL_CONNECT_FAILED ? "the password was not accepted" : "no connection: a wrong password or a weak signal");
  Home &h = homes[homeNow];
  if (h.result != result) logLine("home network %d of %d: %s", homeNow + 1, homeCount(), result);   // once, not every 30 s
  h.result = result;
}

static void wifiJoin() {
  if (staOn) WiFi.disconnect();
  staUp = homesChanged = false;
  staOn = homeCount() > 0;
  if (!staOn) return apStart(0);
  WiFi.setHostname(HOSTNAME);   // counts only if set before the mode
  WiFi.mode(apOn ? WIFI_AP_STA : WIFI_STA);
  esp_wifi_set_country_code("CH", true);
  WiFi.setAutoReconnect(false);
  wifiTry();
  // Our own antenna is centimetres from the radio module: no more power than needed.
  WiFi.setTxPower(WIFI_POWER_15dBm);
}

static void wifiTick(uint32_t now) {
  static uint32_t last = 0, downMs = 0;
  if (now - last < 1000) return;
  last = now;
  if (homesChanged) return wifiJoin();
  bool up = staOn && WiFi.status() == WL_CONNECTED;
  if (up && !staUp) {
    int ch = WiFi.channel();
    homeJoined = true;
    homes[homeNow].result = "connected";
    logLine("on home network %d of %d, http://%s.local or http://%s, %d dBm, Wi-Fi channel %d%s", homeNow + 1, homeCount(), HOSTNAME,
            WiFi.localIP().toString().c_str(), (int)WiFi.RSSI(), ch, blum::wifiClash(ch) ? ", which overlaps Blum's radio: 6 or 13 are clear" : "");
    MDNS.end();
    MDNS.begin(HOSTNAME);
    MDNS.addService("http", "tcp", 80);
    siteNextMs = now + 1000;
    if (apOn && !apUntilMs) apUntilMs = now + 60000;   // the phone gets a minute to see the new address
  }
  if (!up && staUp) logLine("home network lost");
  if (up || !staOn) downMs = wifiTriedMs = now;
  else if (millis() - wifiTriedMs >= (apOn ? 60000UL : 30000UL)) {
    if (!homeJoined) {
      wifiFailed();
      homeNow = (homeNow + 1) % homeCount();
    }
    wifiTry();
  }
  staUp = up;
  if (staOn && !up && now - downMs > 180000 && !apOn) apStart(0);
  if (apOn && staOn && apUntilMs && flap::reached(now, apUntilMs)) apStop();
}

// ---------- over USB ----------
// 's' at the start of a line: the state, as JSON. Whole lines, with a tab
// between the two parts, answered with "ok" or with what is wrong:
//   net NAME<tab>PASSWORD    add a home network, or change its password
//   forget NAME              remove it
//   web ADDRESS<tab>KEY      the website

static const size_t LINE_MAX_LEN = 300;

static void serialLine(const String &line) {
  int sp = line.indexOf(' '), tab = line.indexOf('\t');
  String word = line.substring(0, sp < 0 ? line.length() : sp);
  String first = sp < 0 ? String("") : line.substring(sp + 1, tab < 0 ? line.length() : tab);
  String second = tab < 0 ? String("") : line.substring(tab + 1);
  const char *why = "What?";
  if (line.length() >= LINE_MAX_LEN) why = "That line is too long.";
  else if (word == "net") why = homeAdd(first, second);
  else if (word == "forget") why = homeForget(first);
  else if (word == "web") why = siteSet(first, second);
  Serial.println(why ? why : "ok");
}

static void readSerial() {
  static String line;
  static uint32_t lastMs = 0;
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (millis() - lastMs > 10000) line = "";   // the rest of something else
    lastMs = millis();
    if (c == '\n' || c == '\r') {
      if (line.length()) serialLine(line);
      line = "";
    } else if (c == 's' && !line.length()) {
      Serial.println(stateJson(0, 20) + "}");
    } else if (line.length() < LINE_MAX_LEN) {
      line += c;
    }
  }
}

// ---------- main ----------

static const char *resetText() {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return "power-on";
    case ESP_RST_BROWNOUT: return "supply dip";
    case ESP_RST_PANIC: return "crash";
    case ESP_RST_TASK_WDT: case ESP_RST_INT_WDT: case ESP_RST_WDT: return "hung, restarted by the watchdog";
    case ESP_RST_SW: return "restart";
    case ESP_RST_USB: return "reset over USB";
    default: return "other";
  }
}

void setup() {
  pinMode(PIN_CSN, OUTPUT); digitalWrite(PIN_CSN, HIGH);
  pinMode(PIN_CE, OUTPUT); digitalWrite(PIN_CE, LOW);
  pinMode(BOOT_PIN, INPUT_PULLUP);
  pinMode(PIN_BUTTON, INPUT_PULLUP);
  Serial.setTxBufferSize(4096);   // the whole answer to 's'
  Serial.begin(115200);
  Serial.setTxTimeoutMs(0);   // never wait for a computer that is not there
  SPI.begin(PIN_SCK, PIN_MISO, PIN_MOSI);
  storageOk = LittleFS.begin(true);
  bootId = esp_random() & 0x7FFFFFFF;
  logLine("autoclose %s, started after: %s", VERSION, resetText());
  loadSettings();
  addEvent("", flap::K_BOOT, (int)esp_reset_reason());
  moduleOk = freshModule();
  if (!moduleOk) logLine("the radio module does not answer");
  for (Slot &s : slots)
    if (s.used) s.f.start(millis());
  listenStart();
  setupRoutes();
  WiFi.persistent(false);
  wifiJoin();
  server.begin();
  xTaskCreate(siteTask, "site", 12288, nullptr, 1, nullptr);
  // A loop that hangs for 30 s restarts the board; the drive is asked again after.
  esp_task_wdt_config_t wdt = {30000, 0, true};
  esp_task_wdt_reconfigure(&wdt);
  enableLoopWDT();
}

void loop() {
  server.handleClient();
  uint32_t now = millis();
  if (learning() || watched >= 0) {
    if (learning()) learnStep();
    else watchStep();
    for (Slot &s : slots)
      if (s.used) s.f.postpone(millis(), 2000);
  } else {
    if (moduleOk && ears[0] >= 0) listenStep();
    else delay(5);
    flapsTick();
  }
  moduleCheck(now);
  readButton();
  showLight(now);
  wifiTick(now);
  siteTick(now);
  readSerial();
}
