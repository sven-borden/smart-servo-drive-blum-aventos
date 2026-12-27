// Runs nrf24_check.ino on a computer against a simulated radio and checks what
// the cabinet test concludes in each situation it was built for: no Blum at
// all, Blum on channel 4 at 1 Mbps, Blum on channel 52 at 2 Mbps, a signal the
// decoder cannot read, a missing module, a clone that refuses the 2-byte
// address, a module that drops out, a drive that transmits on a push, and
// bursty background that must not be taken for Blum. Then the talk test:
// Blum's switch and drive as recorded on 2026-12-26 (address DD 51 A7 F3 01,
// a 7-byte and a 14-byte frame per press, each acknowledged), a drive that
// acknowledges the board or not, and obeys a replayed close or not. Then the
// repeat test, against a drive that toggles, that only closes, that refuses old
// messages or a repeated one, and with a press the board cannot hear.
//
// Each scenario runs in its own process, because the sketch keeps its state
// in globals. Build and run: test/run.sh
#include "Arduino.h"
#include "../nrf24_check.ino"

#include <sys/wait.h>
#include <unistd.h>

namespace sim {
uint64_t nowUs = 0;
std::string serialOut;
std::deque<char> serialIn;
uint8_t pinLevel[64];
std::map<std::string, std::vector<uint8_t>> flash;
std::vector<Tx> air;
std::vector<Burst> bursts;
bool moduleA = true, twoByteOk = true;
double noisePerSec = 80;   // 240 captures/s in all, as on the board (2026-12-26)
double rpdBurstsPerSec = 4;
uint64_t corruptAtUs = 0;
uint64_t txHangAtUs = 0;
uint64_t txStuckAtUs = 0;
double clearRace = 0;
bool bootDown = false;
int wifiStarts = 0, wifiStops = 0;
bool wifiUp = false;
static uint32_t seed = 12345;
uint32_t rnd() {   // xorshift32: no short cycles in the low bits
  seed ^= seed << 13;
  seed ^= seed >> 17;
  seed ^= seed << 5;
  return seed;
}
void onPinWrite(uint8_t pin, uint8_t level) { RF24::pinChanged(pin, level); }
}  // namespace sim

SerialPort Serial;
EspClass ESP;
SPIClass SPI;
WiFiClass WiFi;
LittleFSClass LittleFS;

// ---------- what the Blum side does ----------

struct Behaviour {
  uint8_t ch = 4;
  bool twoM = false;
  bool frames = false;       // the switch sends decodable ESB frames
  bool burstsOnly = false;   // the switch only shows up on the power detector
  bool pushTransmits = false;
  double goodspeedShare = 0.3;
  // Talk test
  bool blumSwitch = false;   // the switch as recorded: DD 51 A7 F3 01, 7 + 14 bytes, on channels 4 and 52
  bool confirm = true;       // the user taps Send close when asked
  bool earlyConfirm = false; // ... and also types confirm before the board asks
  bool skipProbe = false;    // skips the acknowledgement step as soon as it starts
  bool skipAtGate = false;   // skips the replay step instead of confirming
  bool bootTrick = false;    // holds BOOT from just before the question to just after, then presses it briefly
  bool repeatTest = false;   // the switch and drive of the repeat test (pressOnce)
  bool deafAll = false;      // every press goes out on channel 52 only
  int deafPress = 0;         // this press (from 1) goes out on channel 52 only
  bool dipAtConfirm = false; // the module's supply dips on the first frame after Send close
};

// The drive, as the board's transmissions meet it.
struct Drive {
  bool present = false;
  bool acks = true;            // its acknowledgements reach the board's module
  bool obeysReplay = true;     // acts on a recorded close sent again
  std::vector<uint8_t> chans = {4, 52};
  int closes = 0;              // close commands it acted on
  // Repeat test: a drive with a flap.
  bool flap = false;           // the flap is simulated
  bool open = false;
  bool toggles = true;         // any press message moves the flap; else the board's only close it
  bool refusesOld = false;     // ignores counters it is past
  bool refusesTwin = false;    // ignores the same message twice running
  bool tellsState = true;      // byte 6 of the pipe 02 answer follows the flap
  int moves = 0;
  int loseLongAck = 0;         // the acknowledgement of this 14-byte frame from the board (from 1) is lost
  int longs = 0;
  uint8_t lastCount = 0x5D, last5 = 0;
  // A press message arrives, from the switch or from the board.
  void message(uint8_t b5, uint8_t count, bool fromSwitch) {
    bool twin = b5 == last5 && count == lastCount;
    if (refusesTwin && twin) return;
    if (refusesOld && (int8_t)(count - lastCount) <= 0) return;
    last5 = b5;
    lastCount = count;
    if (!toggles && !fromSwitch && !open) return;
    open = !open;
    moves++;
  }
  int probesHeard = 0;
};
static Drive drive;

namespace sim {
struct Sent {
  uint64_t atUs;
  uint8_t ch;
  uint8_t addr[5];
  std::vector<uint8_t> payload;
  bool acked;
};
std::vector<Sent> sent;
uint64_t confirmUs = 0;   // when the user confirmed Send close (0: never)

TxResult onTx(uint8_t ch, const uint8_t* to, const uint8_t* payload, uint8_t len, bool noAckCmd, int pa, bool autoAck,
              bool dpl, bool crc16) {
  TxResult r{false, 0, {}};
  Sent s;
  s.atUs = nowUs;
  s.ch = ch;
  memcpy(s.addr, to, 5);
  s.payload.assign(payload, payload + len);
  static const uint8_t LINK01[5] = {0xDD, 0x51, 0xA7, 0xF3, 0x01};
  bool reaches = drive.present && dpl && crc16 && memcmp(to, LINK01, 5) == 0 &&
                 std::find(drive.chans.begin(), drive.chans.end(), ch) != drive.chans.end();
  static const uint8_t LINK02[5] = {0xDD, 0x51, 0xA7, 0xF3, 0x02};
  if (drive.flap) {
    bool on01 = memcmp(to, LINK01, 5) == 0, on02 = memcmp(to, LINK02, 5) == 0;
    // It listens on 4 or on 52, by turns.
    if ((on01 || on02) && dpl && crc16 && ch == (nowUs / 7000 % 2 ? 4 : 52)) {
      r.acked = drive.acks;
      if (on02 && drive.acks)
        r.ackPayload = {0xF3, 0xA7, 0x51, 0xB0, 0x02, 0x87, (uint8_t)(drive.open && drive.tellsState ? 0x10 : 0x01)};
      if (on01 && len == 14) {
        drive.message(payload[5], payload[11], false);
        if (++drive.longs == drive.loseLongAck) r.acked = false;
      }
    }
  } else if (reaches) {
    if (len == 1) drive.probesHeard++;
    bool close = len == 14 && payload[3] == 0x0B && payload[4] == 0x02 && payload[12] == 0x01;
    if (close && drive.obeysReplay) drive.closes++;
    if (drive.acks && autoAck && !noAckCmd) {
      r.acked = true;
      r.arc = (uint8_t)(rnd() % 2);
    }
  }
  s.acked = r.acked;
  sent.push_back(s);
  (void)pa;
  return r;
}
}  // namespace sim

static const uint8_t ADDR[5] = {0xDD, 0x42, 0x72, 0xFC, 0x02};

static void addFrame(const Behaviour& b, uint64_t at, const uint8_t* payload, int len, int pid) {
  uint8_t buf[48];
  int bits = esb::encode(buf, sizeof buf, 0, ADDR, 5, payload, len, pid, false);
  sim::Tx t;
  t.startUs = at;
  t.ch = b.ch;
  t.twoM = b.twoM;
  t.preamble = 0xAA;
  t.bytes.assign(buf, buf + (bits + 7) / 8);
  t.goodspeed = (sim::rnd() % 1000) < b.goodspeedShare * 1000;
  sim::air.push_back(t);
}

static void addAirFrame(uint8_t ch, uint64_t at, const uint8_t* addr, const uint8_t* payload, int len, int pid) {
  uint8_t buf[48];
  int bits = esb::encode(buf, sizeof buf, 0, addr, 5, payload, len, pid, false);
  sim::Tx t;
  t.startUs = at;
  t.ch = ch;
  t.twoM = false;
  t.preamble = 0xAA;
  t.bytes.assign(buf, buf + (bits + 7) / 8);
  t.goodspeed = false;
  sim::air.push_back(t);
}

// A press of the switch as recorded on 2026-12-26: the 7-byte frame, the
// drive's empty acknowledgement 130 us after it, 90 ms later the 14-byte
// frame (0x10 at byte 12 to open; 0x01 to close here, Port-Net's value) and
// its acknowledgement. Byte 5 changes at every frame. The same on channel 52
// 200 ms later.
static void blumPress(uint64_t at, bool close) {
  static const uint8_t LINK01[5] = {0xDD, 0x51, 0xA7, 0xF3, 0x01};
  static uint8_t seq = 0x7E;
  for (uint8_t ch : {4, 52}) {
    uint64_t t0 = at + (ch == 52 ? 200000 : 0);
    uint8_t s7[7] = {0xF4, 0xDC, 0x92, 0x0A, 0x02, seq, 0x00};
    seq = (uint8_t)(seq * 5 + 0x3B);
    uint8_t s14[14] = {0xF4, 0xDC, 0x92, 0x0B, 0x02, seq, 0x00, 0x8C, 0x00, 0xFC, 0x0B, 0x48,
                       (uint8_t)(close ? 0x01 : 0x10), 0x00};
    seq = (uint8_t)(seq * 5 + 0x3B);
    addAirFrame(ch, t0, LINK01, s7, 7, 1);
    addAirFrame(ch, t0 + 129 + 130, LINK01, nullptr, 0, 1);
    addAirFrame(ch, t0 + 90000, LINK01, s14, 14, 2);
    addAirFrame(ch, t0 + 90000 + 185 + 130, LINK01, nullptr, 0, 2);
  }
}

// A press as on 27.12.2026: each frame first on channel 4; if the drive does
// not acknowledge it there (half the time), again on channel 52. Byte 11 goes
// up by one per press, byte 12 is always 0x10. deaf: channel 52 only.
static int pressNo = 0;
static void pressOnce(uint64_t at, bool deaf) {
  static const uint8_t LINK01[5] = {0xDD, 0x51, 0xA7, 0xF3, 0x01};
  static uint8_t count = 0x5D;
  count++;
  pressNo++;
  uint8_t b5 = (uint8_t)sim::rnd();
  uint8_t s7[7] = {0xF4, 0xDC, 0x92, 0x0A, 0x02, (uint8_t)sim::rnd(), 0x00};
  uint8_t s14[14] = {0xF4, 0xDC, 0x92, 0x0B, 0x02, b5, 0x00, 0x78, 0x00, 0xFC, 0x0B, count, 0x10, 0x00};
  for (int k = 0; k < 2; k++) {
    uint64_t t = at + k * 71000;
    const uint8_t* p = k ? s14 : s7;
    int len = k ? 14 : 7;
    uint64_t air = k ? 185 : 129;
    bool on4 = !deaf && sim::rnd() % 2;
    if (!deaf) addAirFrame(4, t, LINK01, p, len, k + 1);
    if (!on4) t += 2000, addAirFrame(52, t, LINK01, p, len, k + 1);
    addAirFrame(on4 ? 4 : 52, t + air + 130, LINK01, nullptr, 0, k + 1);
  }
  drive.message(b5, count, true);
}

// A press: wake and move frames from the switch, each acknowledged.
static void press(const Behaviour& b, uint64_t at) {
  if (b.burstsOnly) {   // a transmitter the decoder cannot read, busy for 3 s: 1 ms on, 4 ms off
    sim::Burst burst;
    burst.startUs = at;
    burst.endUs = at + 3000000;
    burst.ch = b.ch;
    burst.periodUs = 5000;
    burst.onUs = 1000;
    sim::bursts.push_back(burst);
    return;
  }
  if (!b.frames) return;
  const uint8_t wake[13] = {0xFC, 0x72, 0x42, 0x00, 0x01, 0x25, 0x00, 0x91, 0xDD, 0xCE, 0xAB, 0xBA, 0x01};
  const uint8_t move[13] = {0xFC, 0x72, 0x42, 0x00, 0x01, 0x26, 0x00, 0x91, 0xDD, 0xCE, 0xAB, 0xBA, 0x10};
  for (int k = 0; k < 4; k++) {
    uint64_t t0 = at + k * 3000ULL;
    addFrame(b, t0, k < 2 ? wake : move, 13, k & 3);
    addFrame(b, t0 + 400, nullptr, 0, k & 3);   // empty acknowledgement
  }
}

// ---------- the scenario driver ----------

static void type(const char* s) {
  while (*s) sim::serialIn.push_back(*s++);
}

static int failures = 0;
static void expect(bool ok, const char* what) {
  if (!ok) {
    std::fprintf(stderr, "  FAILED: %s\n", what);
    failures++;
  }
}

static int gateSeen = 0, askSeen = 0;
static std::string gateStatus;

static void runFor(double seconds, const Behaviour& b) {
  uint64_t end = sim::nowUs + (uint64_t)(seconds * 1e6);
  static int seenStep = -1;   // kept across calls: a prompt is answered once
  static bool seen[cab::MAX_PROMPTS] = {false, false};
  static bool gateDone = false, askDone = false, earlyDone = false, probeSkipped = false;
  static int closesBefore = 0;
  static int bootPhase = 0;
  static uint64_t bootAt = 0;
  while (sim::nowUs < end) {
    loop();
    if (!testOn || !curDef) continue;
    if (testStep != seenStep) {
      seenStep = testStep;
      seen[0] = seen[1] = false;
      gateDone = askDone = earlyDone = false;
    }
    if (b.skipProbe && curDef->kind == cab::STEP_PROBE && !probeSkipped) {
      probeSkipped = true;
      type("skip\n");
    }
    if (b.earlyConfirm && curDef->kind == cab::STEP_REPLAY && rState == R_OPEN && !earlyDone) {
      earlyDone = true;
      type("confirm\n");
    }
    if (b.bootTrick && curDef->kind == cab::STEP_REPLAY) {
      uint32_t t = millis() - stepStartMs;
      if (bootPhase == 0 && rState == R_OPEN && t >= R_OPEN_MS - 500) { sim::bootDown = true; bootPhase = 1; }
      else if (bootPhase == 1 && rState == R_GATE && millis() - rStateMs >= 500) {
        sim::bootDown = false;   // held 1 s, released while the board asks: must not count
        bootPhase = 2;
        bootAt = sim::nowUs + 3000000;
      } else if (bootPhase == 2 && sim::nowUs >= bootAt) { sim::bootDown = true; bootPhase = 3; bootAt = sim::nowUs + 150000; }
      else if (bootPhase == 3 && sim::nowUs >= bootAt) {
        sim::confirmUs = sim::nowUs;
        sim::bootDown = false;   // a short press that began while the board asks: Send close
        bootPhase = 4;
      }
    }
    if (b.repeatTest && inRound()) {
      static int promptedLeg = -1, askedSend = -1, closedEnd = -1, movesBefore = 0, gateLeg = -1;
      int id = testStep * 10 + qLeg;
      if (qState == Q_PRESS && qPrompted && promptedLeg != id) {
        promptedLeg = id;
        pressOnce(sim::nowUs + 600000, b.deafAll || b.deafPress == pressNo + 1);
      }
      if (qState == Q_GATE && gateLeg != id) {
        gateLeg = id;
        gateSeen++;
        gateStatus = server.request("/status");
        // The user looks first, as the screen asks.
        expect(drive.open == (legKind() != rep::LEG_SEND_CLOSED), "the flap is where the question says");
        movesBefore = drive.moves;
        if (b.confirm) {
          if (!sim::confirmUs) sim::confirmUs = sim::nowUs;
          type("confirm\n");
        }
      }
      if (qState == Q_ASK && askedSend != id) {
        askedSend = id;
        askSeen++;
        type(drive.moves == movesBefore ? "notmoved\n" : (drive.moves == movesBefore + 1 ? "moved\n" : "movedback\n"));
      }
      if (qState == Q_END && closedEnd != testStep) {
        closedEnd = testStep;
        if (drive.open) pressOnce(sim::nowUs + 1000000, b.deafAll);
      }
      continue;
    }
    for (int i = 0; i < curDef->nPrompts; i++) {
      if (!prompted[i] || seen[i]) continue;
      seen[i] = true;
      uint64_t at = sim::nowUs + 600000;   // the user reacts within 0.6 s
      if (b.blumSwitch) {
        if (cab::switchPrompt(curDef->promptKind[i])) blumPress(at, curDef->promptKind[i] == cab::PROMPT_CLOSE);
      } else if (cab::switchPrompt(curDef->promptKind[i]) || b.pushTransmits) {
        press(b, at);
      }
    }
    if (gateOpen() && !gateDone) {
      gateDone = true;
      gateSeen++;
      gateStatus = server.request("/status");
      closesBefore = drive.closes;
      if (b.skipAtGate) {
        type("skip\n");
      } else if (b.confirm && !b.bootTrick) {
        sim::confirmUs = sim::nowUs;
        if (b.dipAtConfirm) sim::txHangAtUs = sim::nowUs;
        type("confirm\n");
      }
    }
    if (curDef->kind == cab::STEP_REPLAY && rState == R_ASK && !askDone) {
      askDone = true;
      askSeen++;
      type(drive.closes > closesBefore ? "moved\n" : "notmoved\n");
    }
  }
}

static bool has(const String& s, const char* part) { return strstr(s.c_str(), part) != nullptr; }
static bool logHas(const char* part) { return sim::serialOut.find(part) != std::string::npos; }

static bool jsonLooksValid(const std::string& j) {
  int depth = 0;
  bool inStr = false;
  for (size_t i = 0; i < j.size(); i++) {
    char c = j[i];
    if (inStr) {
      if (c == '\\') i++;
      else if (c == '"') inStr = false;
      else if ((unsigned char)c < 32) return false;
    } else if (c == '"') inStr = true;
    else if (c == '{' || c == '[') depth++;
    else if (c == '}' || c == ']') depth--;
    if (depth < 0) return false;
  }
  return depth == 0 && !inStr && !j.empty() && j.front() == '{';
}

// Bursty background like the board's first run at home: now and then a
// fraction of a second of dense traffic on one of Blum's channels.
static void addInterference(double seconds) {
  for (int c = 0; c < cab::NCH; c++) {
    uint64_t t = 0;
    while (t < seconds * 1e6) {
      t += 2000000 + sim::rnd() % 12000000;   // every 2-14 s
      sim::Burst burst;
      burst.startUs = t;
      burst.endUs = t + 200000 + sim::rnd() % 600000;
      burst.ch = cab::CHANNELS[c];
      burst.periodUs = 2000;
      burst.onUs = 1000;
      sim::bursts.push_back(burst);
    }
  }
}

static size_t rawRecords(int step) {
  const auto& v = sim::flash["/c001.bin"];
  size_t n = 0;
  for (size_t i = 0; i + 40 <= v.size(); i += 40) n += v[i + 6] == step;
  return n;
}

static void runTest(const Behaviour& b) {
  setup();
  runFor(1, b);
  type("test\n");
  runFor(320, b);
}

static void runRepeat(Behaviour& b) {
  b.repeatTest = true;
  drive.flap = true;
  setup();
  runFor(1, b);
  type("repeat\n");
  runFor(500, b);
  expect(testDone && testId == TEST_REPEAT, "repeat test finished");
  expect(drive.moves <= 10, "within Blum's limit of moves");
  expect(!drive.open, "the flap ends closed");
}

static void runTalk(const Behaviour& b) {
  setup();
  runFor(1, b);
  type("talk\n");
  runFor(300, b);
}

// Frames the board sent that could move the flap (more than the one-byte probe).
static size_t commandsSent() {
  size_t n = 0;
  for (auto& s : sim::sent) n += s.payload.size() > 1;
  return n;
}
static bool commandsAfterConfirm() {
  for (auto& s : sim::sent)
    if (s.payload.size() > 1 && (!sim::confirmUs || s.atUs < sim::confirmUs)) return false;
  return true;
}
// The 14-byte frame sent is one the switch sent at a close prompt.
static bool replayedRecordedClose() {
  for (auto& s : sim::sent) {
    if (s.payload.size() != 14) continue;
    for (int i = 0; i < nHeard; i++)
      if (heard[i].closePress && heard[i].full && heard[i].len == 14 && memcmp(heard[i].payload, s.payload.data(), 14) == 0)
        return true;
  }
  return false;
}
static size_t rawExactRecords(int step) {
  const auto& v = sim::flash["/c001.bin"];
  size_t n = 0;
  for (size_t i = 0; i + 40 <= v.size(); i += 40) n += v[i + 6] == step && (v[i + 5] & 0x20) && v[i + 7] == talk::WIDTH;
  return n;
}

static void scenario(const char* name) {
  Behaviour b;
  std::string n(name);
  if (n == "quiet") {
    runTest(b);
    expect(testDone, "test finished");
    expect(has(summaryText, "Listening mode: works"), "listening mode works");
    expect(has(summaryText, "Module and wiring: OK"), "module OK");
    expect(has(summaryText, "Blum frames: none, and the power detector saw nothing consistent"), "no Blum verdict");
    expect(stepRan[S_2M] && stepRan[S_NOWIFI], "fallback steps ran");
    expect(sim::wifiStops == 1 && sim::wifiUp, "Wi-Fi went off once and came back");
    expect(!logHas("Raw capture file is full"), "raw captures fit");
    expect(rawRecords(5) > 0 && rawRecords(6) > 0 && rawRecords(7) > 0, "raw captures kept up to the last step");
    expect(sim::flash["/c001.bin"].size() < 1024 * 1024, "raw file within 1 MB");
  } else if (n == "blum1m") {
    b.frames = true;
    setup();
    runFor(1, b);
    type("test\n");
    runFor(60, b);
    std::string st1 = server.request("/status");
    expect(jsonLooksValid(st1), "status JSON during the test");
    runFor(260, b);
    expect(testDone, "test finished");
    expect(has(summaryText, "Blum frames: YES"), "frames found");
    expect(has(summaryText, "on channel 4, at 1 Mbps"), "channel 4 at 1 Mbps");
    expect(has(summaryText, "Address: DD 42 72 FC 02"), "address");
    expect(has(summaryText, "wake") && has(summaryText, "move"), "frame types");
    expect(stepSkipped[S_2M] && stepSkipped[S_NOWIFI], "fallback steps skipped");
    expect(logHas("listens on channel 4 only"), "busiest channel is 4");
    expect(sim::wifiStops == 0, "Wi-Fi stayed on");
    expect(has(summaryText, "Front push: nothing heard"), "push silent");
    std::string files = server.request("/files");
    expect(files.find("c001.bin") != std::string::npos, "raw file listed");
    std::string hex = server.request("/file", {{"n", "c001.bin"}});
    size_t records = sim::flash["/c001.bin"].size() / 40;
    expect(records > 100, "raw captures stored");
    expect((size_t)std::count(hex.begin(), hex.end(), '\n') == records + 1, "hex download has one line per record");
    std::string st2 = server.request("/status");
    expect(jsonLooksValid(st2) && st2.find("\"done\":1") != std::string::npos, "status JSON after the test");
    expect(server.request("/summary").find("Blum frames: YES") != std::string::npos, "summary served");
  } else if (n == "blum2m52") {
    b.frames = true;
    b.twoM = true;
    b.ch = 52;
    runTest(b);
    expect(has(summaryText, "Blum frames: YES"), "frames found");
    expect(has(summaryText, "on channel 52, at 2 Mbps"), "channel 52 at 2 Mbps");
    expect(stepRan[S_2M] && stepSkipped[S_NOWIFI], "2 Mbps step ran, Wi-Fi step skipped");
    expect(best2M, "push step listens at 2 Mbps");
  } else if (n == "energy") {
    b.burstsOnly = true;
    b.ch = 10;
    runTest(b);
    expect(has(summaryText, "none decoded, but the power detector saw something after most presses on channel 10."),
           "signal without frames on ch 10");
    expect(has(summaryText, "Wi-Fi off: no difference"), "Wi-Fi not blamed when the signal shows with it on too");
  } else if (n == "bursty") {
    addInterference(400);
    runTest(b);
    expect(has(summaryText, "saw nothing consistent"), "bursts are not taken for Blum");
  } else if (n == "nomodule") {
    sim::moduleA = false;
    runTest(b);
    expect(has(summaryText, "Module: NO ANSWER"), "no module verdict");
    expect(testDone, "test finished");
  } else if (n == "refuse2byte") {
    sim::twoByteOk = false;
    b.frames = true;
    runTest(b);
    expect(has(summaryText, "Listening mode: FAILS"), "listening mode fails");
  } else if (n == "fault") {
    sim::corruptAtUs = 60ULL * 1000000;
    b.frames = true;
    runTest(b);
    expect(logHas("MODULE FAULT"), "fault logged");
    expect(has(summaryText, "Module faults during the test: 1,"), "fault in summary");
    expect(has(summaryText, "Blum frames: YES"), "frames still found after the restart");
  } else if (n == "push") {
    b.frames = true;
    b.pushTransmits = true;
    runTest(b);
    expect(has(summaryText, "frame(s) with data after the push"), "push heard");
  } else if (n == "talk_ok") {
    b.blumSwitch = true;
    drive.present = true;
    runTalk(b);
    expect(testDone && testId == TEST_TALK, "talk test finished");
    for (const char* ch : {"Channel 4", "Channel 52"}) {
      std::string want = std::string(ch) + ", switch presses: 8 whole frames (switch 0x0A: 2, 0x0B: 2, empty: 4, other: 0), 0 cut, 0 damaged.";
      expect(has(summaryText, want.c_str()), "every frame and acknowledgement of two presses recorded whole");
    }
    expect(has(summaryText, "Addresses heard: DD 51 A7 F3 01 (") && has(summaryText, "Silent: 02, 00, 03, 04."), "addresses");
    expect(has(summaryText, "Byte 12 of the 14-byte frame: 0x10 on open presses, 0x01 on close presses."), "byte 12");
    expect(has(summaryText, "Front push: nothing on Blum's addresses"), "push silent");
    expect(has(summaryText, "Acknowledgements: YES") && has(summaryText, "low power 2 of 2, high power 2 of 2"),
           "drive acknowledges at both powers");
    expect(!has(summaryText, "Also acknowledged"), "other addresses silent");
    expect(gateSeen == 1 && askSeen == 1, "gate and question shown once");
    expect(jsonLooksValid(gateStatus) && gateStatus.find("\"gate\":1") != std::string::npos &&
           gateStatus.find("Send close") != std::string::npos, "status JSON at the gate");
    expect(commandsSent() >= 2 && commandsAfterConfirm(), "close sent, and only after the confirmation");
    expect(replayedRecordedClose(), "the replayed frame is a recorded close");
    expect(drive.closes == 1, "the drive acted once");
    expect(has(summaryText, "RESULT: the flap closed on the replayed message"), "replay verdict");
    expect(!has(summaryText, "Careful"), "no doubt about the flap being open");
    expect(has(summaryText, "7-byte frame acknowledged on channel") && has(summaryText, "14-byte frame acknowledged"),
           "replay acknowledged");
    expect(rawExactRecords(12) >= 8 && rawExactRecords(13) >= 8, "exact captures stored with their width");
    std::string hex = server.request("/file", {{"n", "c001.bin"}});
    expect(hex.find(" 1M x1 0 12 ") != std::string::npos, "hex download shows exact captures");
    expect(movedYes == 1 && movedNo == 0, "one answer recorded");
  } else if (n == "talk_rolling") {
    b.blumSwitch = true;
    drive.present = true;
    drive.obeysReplay = false;
    runTalk(b);
    expect(has(summaryText, "Acknowledgements: YES"), "acknowledged");
    expect(has(summaryText, "RESULT: the drive acknowledged the replayed message but the flap did not move"),
           "rolling code verdict");
    expect(commandsAfterConfirm(), "close sent only after the confirmation");
  } else if (n == "talk_noack") {
    b.blumSwitch = true;
    drive.present = true;
    drive.acks = false;
    runTalk(b);
    expect(has(summaryText, "Acknowledgements: NONE"), "no acknowledgement verdict");
    expect(drive.probesHeard > 0, "the probe frames reached the drive");
    expect(has(summaryText, "14-byte frame not acknowledged (sent on 1 channel)"), "replay frames not acknowledged");
    expect(drive.closes == 1 && commandsSent() == 2, "each recorded frame sent once, on the recorded channel only");
    expect(has(summaryText, "RESULT: the flap closed") && has(summaryText, "did not acknowledge"),
           "replay works without acknowledgements");
    expect(commandsAfterConfirm(), "close sent only after the confirmation");
  } else if (n == "talk_nothing") {
    drive.present = true;
    runTalk(b);
    expect(testDone, "talk test finished");
    expect(has(summaryText, "No switch frame was recorded whole"), "nothing heard");
    expect(has(summaryText, "Replay: not tried"), "replay skipped");
    expect(gateSeen == 0 && commandsSent() == 0, "nothing but probes sent");
    expect(has(summaryText, "Acknowledgements: YES"), "the drive still answers the probe");
  } else if (n == "talk_noconfirm") {
    b.blumSwitch = true;
    b.confirm = false;
    drive.present = true;
    runTalk(b);
    expect(testDone, "talk test finished after the gate timed out");
    expect(gateSeen == 1 && commandsSent() == 0, "nothing sent without the confirmation");
    expect(has(summaryText, "Replay: not sent, no confirmation within 90 s."), "timeout verdict");
  } else if (n == "talk_skips") {
    b.blumSwitch = true;
    b.skipProbe = true;
    b.skipAtGate = true;
    drive.present = true;
    runTalk(b);
    expect(testDone, "talk test finished");
    expect(has(summaryText, "Acknowledgements: not measured (the step was skipped)."), "skipped probe gives no verdict");
    expect(!has(summaryText, "NONE"), "no clone verdict without measuring");
    expect(gateSeen == 1 && commandsSent() == 0, "skipping at the question sends nothing");
    expect(has(summaryText, "Replay: not sent (the step was skipped"), "replay skipped");
  } else if (n == "talk_early") {
    b.blumSwitch = true;
    b.earlyConfirm = true;
    drive.present = true;
    runTalk(b);
    expect(logHas("Nothing to confirm now."), "a confirmation before the question is refused");
    expect(commandsAfterConfirm() && commandsSent() == 2, "close sent once, after the real confirmation");
    expect(drive.closes == 1, "the drive acted once");
  } else if (n == "talk_boot") {
    b.blumSwitch = true;
    b.bootTrick = true;
    drive.present = true;
    runTalk(b);
    expect(logHas("MARK button"), "the press that began before the question only made a mark");
    expect(commandsSent() == 2 && commandsAfterConfirm(), "the short press during the question sent the close");
    expect(drive.closes == 1 && has(summaryText, "RESULT: the flap closed"), "replay done by BOOT");
  } else if (n == "talk_brownout") {
    b.blumSwitch = true;
    drive.present = true;
    sim::txHangAtUs = 108ULL * 1000000;   // during the acknowledgement step
    runTalk(b);
    expect(testDone, "the test does not hang when a send never completes");
    expect(logHas("MODULE STOPPED ANSWERING during the send") || logHas("check frame 1 of 3"), "fault logged");
    expect(logHas("why: the module had RESTARTED"), "its cause read from the registers");
    expect(has(summaryText, "Sending: the module failed 1 time(s): 1 restart(s)"), "fault and cause in the summary");
    expect(has(summaryText, "capacitor"), "the remedy for a restart");
    expect(has(summaryText, "Acknowledgements: YES"), "the other rounds still count");
    expect(has(summaryText, "in 4 of 4 rounds"), "the faulty address got its round on the second go");
  } else if (n == "talk_dip_replay") {
    b.blumSwitch = true;
    b.dipAtConfirm = true;
    drive.present = true;
    runTalk(b);
    expect(logHas("check frame 1 of 3: the module did not finish it"), "the warm-up frame took the dip");
    expect(logHas("why: the module had RESTARTED"), "cause logged");
    expect(commandsSent() == 2 && commandsAfterConfirm(), "the recorded close still went, once");
    expect(drive.closes == 1 && has(summaryText, "RESULT: the flap closed"), "replay done");
    expect(has(summaryText, "1 restart(s)"), "the dip in the summary");
  } else if (n == "txtest") {
    setup();
    runFor(1, b);
    sim::txStuckAtUs = sim::nowUs + 2000000;
    sim::txHangAtUs = sim::nowUs + 6000000;
    type("txtest nowifi\n");
    runFor(30, b);
    expect(logHas("=== txtest finished ==="), "txtest finishes");
    expect(logHas("finished (Wi-Fi off). Old way: 1 failed of 240 frames. Current way: 1 failed of 720 frames"),
           "960 frames, the two faults counted");
    expect(logHas("why: the frame was never sent although the module was ready"), "CE fault named");
    expect(logHas("why: the module had RESTARTED"), "restart named");
    expect(logHas("restarted 1, no answer 0, all zeros 0, powered down 0, never sent 1"), "causes counted");
    bool onlyWarm = !sim::sent.empty();
    for (auto& t : sim::sent) onlyWarm &= t.payload.size() == 1 && t.addr[0] == 0xE7 && t.addr[4] == 0xE7;
    expect(onlyWarm, "only one-byte frames to E7 E7 E7 E7 E7");
    expect(sim::wifiStops == 1 && sim::wifiUp, "Wi-Fi off during txtest, back after");
    expect(mode == IDLE && !txtOn, "idle afterwards");
  } else if (n == "txtest_race") {
    // The fault seen on the board (r010): whatHappened() clears a MAX_RT
    // that rose mid-command, so the chip sends the frame all over again.
    sim::clearRace = 0.4;
    setup();
    runFor(1, b);
    type("txtest\n");
    runFor(30, b);
    expect(logHas("=== txtest finished ==="), "txtest finishes");
    expect(!logHas("Old way: 0 failed"), "the old way loses send ends");
    expect(logHas("Current way: 0 failed of 720 frames"), "the current way loses none");
    expect(logHas("OBSERVE_TX 25") || logHas("OBSERVE_TX 35"), "registers as on the board: 2 or 3 lost, 5 retries");
    expect(logHas("had not reported the end of the send"), "named as on the board");
  } else if (n == "talk_nomodule") {
    sim::moduleA = false;
    runTalk(b);
    expect(testDone && has(summaryText, "Module: NO ANSWER"), "no module verdict");
    expect(sim::sent.empty(), "nothing sent");
  } else if (n == "rep_toggle") {
    runRepeat(b);
    expect(has(summaryText, "closed the open flap 3 of 3 times"), "old message works each time");
    expect(has(summaryText, "the message OPENED it"), "toggle found");
    expect(has(summaryText, "acted on exactly the same message twice"), "twice running");
    expect(has(summaryText, "heard 5 of the 5 presses") && has(summaryText, "it missed 0."), "every press heard");
    expect(has(summaryText, "one module on channel 4 is enough"), "no second module needed");
    expect(has(summaryText, "YES, it seems. Byte 6") && has(summaryText, "was 10 in all") && has(summaryText, "and 01 in all"),
           "flap position in the answer");
    expect(gateSeen == 5 && askSeen == 5 && drive.moves == 10, "five sends, ten moves");
    expect(commandsAfterConfirm(), "nothing sent before the first confirmation");
    expect(jsonLooksValid(gateStatus) && gateStatus.find("\"gate\":2") != std::string::npos, "status JSON at the gate");
    expect(rawExactRecords(22) >= 2 && rawExactRecords(25) >= 2, "raw captures tagged with their step");
  } else if (n == "rep_closes") {
    drive.toggles = false;
    runRepeat(b);
    expect(has(summaryText, "it stayed closed, although the drive acknowledged"), "closed flap left alone");
    expect(!has(summaryText, "twice running"), "no second send");
    expect(gateSeen == 4 && drive.moves == 8, "four sends, eight moves");
  } else if (n == "rep_twin") {
    drive.refusesTwin = true;
    runRepeat(b);
    expect(has(summaryText, "closed the open flap 3 of 3 times"), "old message works between real presses");
    expect(has(summaryText, "ignored exactly the same message the second time"), "twin ignored");
  } else if (n == "rep_old") {
    drive.refusesOld = true;
    drive.tellsState = false;
    runRepeat(b);
    expect(has(summaryText, "acknowledged it 1 time(s) without acting"), "old message refused");
    expect(logHas("sends the newest press it heard instead"), "falls back to a new press");
    expect(has(summaryText, "did not move an open flap either"), "no claim about the closed flap");
    expect(has(summaryText, "Flap position by radio: no."), "no position in the answer");
  } else if (n == "rep_deaf") {
    b.deafPress = 2;
    runRepeat(b);
    expect(logHas("The board did not hear this press."), "press not heard");
    expect(has(summaryText, "heard 4 of the 5 presses") && has(summaryText, "it missed 1."), "the miss counted both ways");
    expect(has(summaryText, "a second one on channel 52"), "second module advised");
    expect(gateSeen == 5, "the test goes on");
  } else if (n == "rep_lostack") {
    // Closes on the first copy, opens again on the second.
    drive.loseLongAck = 1;
    b.repeatTest = true;
    drive.flap = true;
    setup();
    runFor(1, b);
    type("repeat\n");
    runFor(500, b);
    expect(testDone, "test finished");
    expect(has(summaryText, "it moved and CAME BACK"), "the double delivery is named");
    expect(!logHas("sends the newest press it heard instead"), "the old message is not given up");
    expect(has(summaryText, "closed the open flap 2 of 2 times"), "that round is not counted");
  } else if (n == "rep_deafall") {
    b.deafAll = true;
    runRepeat(b);
    expect(has(summaryText, "heard no press at all") && !has(summaryText, "a second one on channel 52"),
           "no purchase advice when nothing was heard");
  } else if (n == "rep_noack") {
    drive.acks = false;
    runRepeat(b);
    expect(has(summaryText, "7-byte frame no ack, 14-byte frame no ack"), "no acknowledgement");
    expect(commandsSent() <= 10, "each frame sent once at most");
    expect(has(summaryText, "not enough answers with data"), "no state readings");
  } else if (n == "rep_noconfirm") {
    b.confirm = false;
    b.repeatTest = true;
    drive.flap = true;
    setup();
    runFor(1, b);
    type("repeat\n");
    runFor(700, b);
    expect(testDone && commandsSent() == 0 && sim::sent.empty(), "nothing sent without a tap");
    expect(has(summaryText, "No message was sent."), "said so");
  } else if (n == "rep_brownout") {
    sim::txHangAtUs = 25ULL * 1000000;
    runRepeat(b);
    expect(logHas("why: the module had RESTARTED"), "restart named");
    expect(has(summaryText, "closed the open flap 3 of 3 times"), "the check frame took it");
  } else if (n == "count") {
    setup();
    runFor(1, b);
    type("count\n");
    runFor(0.5, b);
    std::string page = server.request("/status");
    expect(jsonLooksValid(page) && page.find("\"mode\":\"count\"") != std::string::npos, "count mode on the page");
    for (int i = 1; i <= 6; i++) {
      pressOnce(sim::nowUs + 100000, i == 3);
      runFor(20, b);
    }
    expect(server.request("/status").find("counting on ch 4: 5 presses heard, 1 missed") != std::string::npos, "live count");
    expect(!logHas("still listening"), "no idle lines to fill the log");
    type("stop\n");
    runFor(0.1, b);
    expect(mode == IDLE && !countOn && sim::sent.empty(), "stopped, nothing sent");
    expect(logHas("5 heard (5 whole") && logHas("1 missed by the switch's own counter"), "count reported");
  } else if (n == "manual") {
    setup();
    runFor(1, b);
    type("sniff all 2m\n");
    runFor(2, b);
    expect(listenHop && listen2M && mode == LISTEN, "sniff all 2m");
    type("\n");
    runFor(0.1, b);
    expect(mode == IDLE, "Enter stops");
    type("watch\n");
    runFor(7, b);
    expect(logHas("Watching. Background"), "watch learns, then watches");
    type("stop\nfiles\ndump r001.log\n");
    runFor(0.5, b);
    expect(logHas("----- begin r001.log"), "dump prints the log");
    b.blumSwitch = true;
    type("exact 52\n");
    runFor(0.5, b);
    expect(mode == EXACT && exactCh == 52, "exact 52");
    blumPress(sim::nowUs + 100000, false);
    runFor(1, b);
    expect(exactFrames == 4 && logHas("ch 52 x1  DD 51 A7 F3 01  pid 2  ack-req  len 14"), "exact listening prints frames");
    expect(logHas("<- switch message 0x0B, byte 12 = 0x10"), "frame kind named");
    type("confirm\n");
    runFor(0.1, b);
    expect(logHas("Nothing to confirm now.") && sim::sent.empty(), "confirm outside the test sends nothing");
    type("stop\n");
    runFor(0.1, b);
    std::string bad = server.request("/file", {{"n", "../x"}});
    expect(server.code() == 400, "bad file name refused");
  } else {
    std::fprintf(stderr, "unknown scenario %s\n", name);
    failures++;
  }
  if (const char* dir = getenv("SIM_LOG_DIR")) {
    std::string path = std::string(dir) + "/sim-" + name + ".log";
    if (FILE* f = std::fopen(path.c_str(), "w")) {
      std::fputs(sim::serialOut.c_str(), f);
      std::fclose(f);
    }
  }
  if (failures) {
    std::fprintf(stderr, "---- %s: summary ----\n%s", name, summaryText.c_str());
    size_t from = sim::serialOut.size() > 6000 ? sim::serialOut.size() - 6000 : 0;
    std::fprintf(stderr, "---- %s: end of serial output ----\n%s\n", name, sim::serialOut.c_str() + from);
  }
}

int main(int argc, char** argv) {
  const char* all[] = {"quiet", "bursty", "blum1m", "blum2m52", "energy", "nomodule", "refuse2byte", "fault", "push",
                       "manual", "talk_ok", "talk_rolling", "talk_noack", "talk_nothing", "talk_noconfirm",
                       "talk_skips", "talk_early", "talk_boot", "talk_brownout", "talk_dip_replay", "talk_nomodule",
                       "rep_toggle", "rep_closes", "rep_twin", "rep_old", "rep_deaf", "rep_lostack", "rep_deafall", "rep_noack", "rep_noconfirm",
                       "rep_brownout", "count",
                       "txtest", "txtest_race"};
  std::vector<const char*> names;
  for (int i = 1; i < argc; i++) names.push_back(argv[i]);
  if (names.empty()) names.assign(std::begin(all), std::end(all));
  int failed = 0;
  for (const char* name : names) {
    std::fflush(nullptr);
    pid_t pid = fork();
    if (pid == 0) {
      scenario(name);
      std::fflush(nullptr);
      _exit(failures ? 1 : 0);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    std::printf("sim %-15s %s\n", name, ok ? "passed" : "FAILED");
    failed += !ok;
  }
  return failed ? 1 : 0;
}
