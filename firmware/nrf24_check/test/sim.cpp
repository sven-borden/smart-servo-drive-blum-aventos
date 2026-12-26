// Runs nrf24_check.ino on a computer against a simulated radio and checks what
// the cabinet test concludes in each situation it was built for: no Blum at
// all, Blum on channel 4 at 1 Mbps, Blum on channel 52 at 2 Mbps, a signal the
// decoder cannot read, a missing module, a clone that refuses the 2-byte
// address, a module that drops out, a drive that transmits on a push, and
// bursty background that must not be taken for Blum.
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
};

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

static void runFor(double seconds, const Behaviour& b) {
  uint64_t end = sim::nowUs + (uint64_t)(seconds * 1e6);
  static int seenStep = -1;   // kept across calls: a prompt is answered once
  static bool seen[cab::MAX_PROMPTS] = {false, false};
  while (sim::nowUs < end) {
    loop();
    if (!testOn || !curDef) continue;
    if (testStep != seenStep) {
      seenStep = testStep;
      seen[0] = seen[1] = false;
    }
    for (int i = 0; i < curDef->nPrompts; i++) {
      if (!prompted[i] || seen[i]) continue;
      seen[i] = true;
      uint64_t at = sim::nowUs + 600000;   // the user reacts within 0.6 s
      if (curDef->promptKind[i] == cab::PROMPT_SWITCH || b.pushTransmits) press(b, at);
    }
  }
}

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
    expect(has(summaryText, "Module dropped out 1 time"), "fault in summary");
    expect(has(summaryText, "Blum frames: YES"), "frames still found after the restart");
  } else if (n == "push") {
    b.frames = true;
    b.pushTransmits = true;
    runTest(b);
    expect(has(summaryText, "Front push: the drive transmitted"), "push heard");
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
                       "manual"};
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
    std::printf("sim %-12s %s\n", name, ok ? "passed" : "FAILED");
    failed += !ok;
  }
  return failed ? 1 : 0;
}
