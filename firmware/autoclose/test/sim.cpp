// Runs autoclose.ino on a computer against simulated flaps, each with its Blum
// drive and switch as recorded in December 2026, a home network and a website.
// Each scenario runs in its own process, because the sketch keeps its state in
// globals. Build and run: test/run.sh
//
//   sim                      all scenarios
//   sim --site URL TOKEN     one flap's evening told to a real website (web/)
#include "../autoclose.ino"

#include <set>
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
double noisePerSec = 80, rpdBurstsPerSec = 4, clearRace = 0;
uint64_t corruptAtUs = 0, txHangAtUs = 0, txStuckAtUs = 0;
bool bootDown = false;
uint32_t led = 0;
std::map<std::string, std::string> inReach = {{"home", "home-word"}};
bool routerUp = true, apUp = false;
int routerChannel = 6;
std::map<std::string, std::string> nvs;
int nvsWrites = 0;
std::function<Reply(const std::string&, const std::string&, const std::string&)> site;
static uint32_t seed = 12345;
uint32_t rnd() {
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
MDNSResponder MDNS;
LittleFSClass LittleFS;

// ---------- the flaps ----------

struct Cabinet {
  uint8_t link[3], from[3];        // the drive's address, the switch's own id
  bool open = false;
  uint64_t movingUntil = 0;
  std::vector<uint64_t> moves = {};   // when
  uint8_t count = 0x5D, b5 = 1;
  int boardPresses = 0, boardPressesWhileClosed = 0;
  // What can go wrong
  uint64_t dwellUs = 7000;         // guess: how long it listens on a channel
  bool present = true, obstacle = false, farAway = false;
  int loseAcks = 0;                // of this many of the board's long frames
  bool oddWhileMoving = true;      // guess: nobody has asked a moving flap yet
  int says = -1;                   // it answers this position whatever the flap does
  uint8_t loaded = 0x01;           // the answer a receiver keeps ready is from the last question
  int asked = 0;                   // frames sent to its position address, heard or not
  std::function<void()> whenAsked = nullptr;   // happens right after each question that it answered
  std::function<void()> whenSent = nullptr;    // happens once, right after the short frame of a press
  bool moving() const { return sim::nowUs < movingUntil; }
  uint8_t positionByte() const { return says >= 0 ? (uint8_t)says : moving() && oddWhileMoving ? 0x02 : (open ? 0x03 : 0x01); }
  void toggle() {
    int recent = 0;
    for (uint64_t m : moves) recent += sim::nowUs - m < 600000000ull;
    if (recent >= 10) return;      // Blum's limit
    moves.push_back(sim::nowUs);
    movingUntil = sim::nowUs + 5000000;
    if (open && obstacle) return;  // meets something and opens again
    open = !open;
  }
};
static std::vector<Cabinet> cabinets;
static std::vector<std::string> problems;

namespace sim {
TxResult onTx(uint8_t ch, const uint8_t* to, const uint8_t* payload, uint8_t len, bool noAck, int pa, bool autoAck, bool dpl,
              bool crc16) {
  TxResult r{false, 0, {}};
  if (!dpl || !crc16 || !autoAck || noAck || to[0] != 0xDD) return r;
  for (Cabinet& c : cabinets) {
    if (memcmp(to + 1, c.link, 3)) continue;
    c.asked += to[4] == 0x02;
    if (!c.present) continue;
    if (c.farAway && pa < RF24_PA_HIGH) continue;
    // It listens on 4 and 52 by turns; the chip tries 6 or, for the long frame, 16 times, 1.5 ms apart.
    int tries = 0, most = len == 14 ? 16 : 6;
    while (tries < most && ch != ((nowUs + (uint64_t)tries * 1500) / c.dwellUs % 2 ? 4 : 52)) tries++;
    if (tries == most) continue;
    r.acked = true;
    r.arc = (uint8_t)tries;
    if (to[4] == 0x02) {
      if (len != 1) problems.push_back("something else than the question went to the position address");
      r.ackPayload = {c.link[2], c.link[1], c.link[0], 0xB0, 0x02, (uint8_t)rnd(), c.loaded};
      c.loaded = c.positionByte();
      if (c.whenAsked) c.whenAsked();
    } else if (to[4] == 0x01) {
      if (len == 14) {
        c.boardPresses++;
        if (!c.open) c.boardPressesWhileClosed++;
        c.toggle();
        if (c.loseAcks > 0) { c.loseAcks--; r.acked = false; }
      } else if (len == 7) {
        if (c.whenSent) { c.whenSent(); c.whenSent = nullptr; }
      } else {
        problems.push_back("a frame of an unknown length went to the drive");
      }
    }
  }
  return r;
}
}  // namespace sim

static void onAir(const Cabinet& c, uint64_t at, const uint8_t* payload, int len, int pid, uint8_t mailbox = 0x01) {
  uint8_t bits[48], addr[5] = {0xDD, c.link[0], c.link[1], c.link[2], mailbox};
  int n = esb::encode(bits, sizeof bits, 0, addr, 5, payload, len, pid, false);
  sim::Tx t;
  t.startUs = at;
  t.ch = 4;
  t.twoM = false;
  t.preamble = 0xAA;
  t.bytes.assign(bits, bits + (n + 7) / 8);
  t.goodspeed = false;
  sim::air.push_back(t);
}

// Someone presses a flap's switch. unheard: the board misses both frames.
static void press(Cabinet& c, bool unheard = false) {
  c.count++;
  c.b5 = (uint8_t)(c.b5 * 5 + 1);
  if (!unheard) {
    uint8_t down[7] = {c.from[0], c.from[1], c.from[2], 0x0A, 0x02, c.b5, 0x00};
    uint8_t up[14] = {c.from[0], c.from[1], c.from[2], 0x0B, 0x02, (uint8_t)(c.b5 + 9), 0x00, 0xA0, 0x00, 0xFC, 0x0B, c.count, 0x10, 0x00};
    onAir(c, sim::nowUs + 1000, down, 7, 1);
    onAir(c, sim::nowUs + 121000, up, 14, 2);
  }
  c.toggle();
}

// The flap's second switch: the same drive, its own ID and counter. With: a push
// on the front presses both, and the drive takes it as one.
static void pressOther(Cabinet& c, bool with = false, uint8_t mailbox = 0x01) {
  static uint8_t count = 0xC8, b5 = 90;
  count++, b5++;
  uint8_t down[7] = {0x77, 0x88, c.from[2], 0x0A, 0x02, b5, 0x00};
  uint8_t up[14] = {0x77, 0x88, c.from[2], 0x0B, 0x02, (uint8_t)(b5 + 9), 0x00, 0xA0, 0x00, 0xFC, 0x0B, count, 0x10, 0x00};
  onAir(c, sim::nowUs + 1000 + (with ? 9000 : 0), down, 7, 1, mailbox);
  onAir(c, sim::nowUs + 121000 + (with ? 9000 : 0), up, 14, 2, mailbox);
  if (!with) c.toggle();
}

// ---------- running it ----------

static uint32_t maxLoopMs = 0;
static std::vector<std::pair<uint64_t, std::function<void()>>> later;   // what happens at a given time
static void at(double inSeconds, std::function<void()> what) { later.push_back({sim::nowUs + (uint64_t)(inSeconds * 1e6), what}); }
static void runFor(double seconds) {
  uint64_t end = sim::nowUs + (uint64_t)(seconds * 1e6);
  while (sim::nowUs < end) {
    for (size_t i = 0; i < later.size(); i++)
      if (later[i].first <= sim::nowUs) { later[i].second(); later.erase(later.begin() + (long)i--); }
    uint32_t t0 = millis();
    loop();
    maxLoopMs = std::max(maxLoopMs, millis() - t0);
    sim::nowUs += 200;
    if (siteState.load() == SITE_READY) {   // siteTask's part
      siteRequest();
      siteState.store(SITE_DONE);
    }
    if (sim::air.size() > 50) sim::air.erase(sim::air.begin(), sim::air.begin() + 25);
  }
}
static void restart() {   // the globals as after a power cut
  for (Slot& s : slots) s = Slot();
  eventSeq = siteAcked = siteSeenSeq = 0;
  learn = L_OFF;
  siteState = SITE_IDLE;
  settingsRev = 0;
  settingsDirty = staUp = apOn = homesChanged = false;
  homeNow = 0;
  sim::apUp = false;
  setup();
}
static void button(double seconds = 0.2) {
  sim::pinLevel[PIN_BUTTON] = LOW;
  runFor(seconds);
  sim::pinLevel[PIN_BUTTON] = HIGH;
  runFor(0.1);
}

static int failures = 0;
static void expect(bool ok, const char* what) {
  if (ok) return;
  printf("    NOT: %s\n", what);
  failures++;
}
static bool logHas(const std::string& part) { return sim::serialOut.find(part) != std::string::npos; }
static int logCount(const std::string& part) {
  int n = 0;
  for (size_t at = 0; (at = sim::serialOut.find(part, at)) != std::string::npos; at += part.size()) n++;
  return n;
}
static bool balanced(const std::string& j) {
  int depth = 0;
  bool text = false;
  for (size_t i = 0; i < j.size(); i++) {
    char c = j[i];
    if (text) {
      if (c == '\\') i++;
      else if (c == '"') text = false;
    } else if (c == '"') text = true;
    else if (c == '{' || c == '[') depth++;
    else if (c == '}' || c == ']') { depth--; if (i && j[i - 1] == ',') return false; }
    if (depth < 0) return false;
  }
  return depth == 0 && !text && j.front() == '{' && j.back() == '}';
}
static std::string get(const char* path) { return server.request(HTTP_GET, path); }
static int post(const char* path, const std::map<std::string, std::string>& a) {
  server.request(HTTP_POST, path, a);
  return server.code();
}

static Cabinet flapOne() { return Cabinet{{0x51, 0xA7, 0xF3}, {0xF4, 0xDC, 0x92}}; }
static Cabinet flapNew(uint8_t n) { return Cabinet{{(uint8_t)(0x20 + n), 0x34, 0x56}, {0xAB, 0xCD, n}}; }

static void start() {
  sim::pinLevel[PIN_BUTTON] = HIGH;
  setup();
  runFor(5);
}

// A website that keeps settings the way web/ does, in a few lines.
struct FakeSite {
  int rev = 1, requests = 0;
  std::string settings = "set warn 5\nflap 51A7F3 auto 1\nflap 51A7F3 delay 300\nflap 51A7F3 name Flap 1\n";
  std::string countdowns, last;
  bool down = false;
  std::set<long> seqs;
  int doubles = 0;
  static long num(const std::string& j, const std::string& key) {
    size_t at = j.find("\"" + key + "\":");
    return at == std::string::npos ? -999 : atol(j.c_str() + at + key.size() + 3);
  }
  sim::Reply answer(const std::string& url, const std::string& auth, const std::string& body) {
    requests++;
    if (down) return {502, "bad gateway"};
    if (url != "https://flaps.example/api/device/sync" || auth != "Bearer key") return {401, "no"};
    if (!balanced(body)) problems.push_back("the request is not JSON: " + body);
    last = body;
    if (num(body, "dirty") == 1) rev++;
    long top = 0;
    for (size_t at = 0; (at = body.find("\"seq\":", at)) != std::string::npos; at += 6) {
      long n = atol(body.c_str() + at + 6);
      if (!seqs.insert(n).second) doubles++;
      top = std::max(top, n);
    }
    return {200, "flaps 1\nrev " + std::to_string(rev) + "\nack " + std::to_string(top) + "\n" + settings + countdowns + "end\n"};
  }
};
static FakeSite fake;
static void withSite() {
  sim::site = [](const std::string& u, const std::string& a, const std::string& b) { return fake.answer(u, a, b); };
  expect(post("/net", {{"ssid", "home"}, {"pass", "home-word"}}) == 200, "the home network is taken");
  expect(post("/net", {{"site", "https://flaps.example/"}, {"token", "key"}}) == 200, "the website is taken");
  runFor(10);
}

// The board knows cabinets[i] as its flap i, without the learning.
static void known(int i) {
  slots[i].used = true;
  snprintf(slots[i].name, NAME_LEN, "Flap %d", i + 1);
  memcpy(slots[i].rec.link, cabinets[(size_t)i].link, 3);
  uint8_t down[7] = {0xAB, 0xCD, (uint8_t)i, 0x0A, 0x02, 1, 0}, up[14] = {0xAB, 0xCD, (uint8_t)i, 0x0B, 0x02, 2, 0, 0xA0, 0, 0xFC, 0x0B, 7, 0x10, 0};
  memcpy(slots[i].rec.down, down, 7);
  memcpy(slots[i].rec.up, up, 14);
  slots[i].rec.gapMs = 120;
  slots[i].f.start(millis());
  listenStart();
}

static void scenario(const std::string& name) {
  if (name.rfind("evening", 0) != 0) cabinets.push_back(flapOne());
  auto one = []() -> Cabinet& { return cabinets[0]; };
  int late = 0, waiting = 0;

  if (name == "forgotten open") {
    start();
    expect(sim::apUp, "without a home network the board opens its own");
    press(one());
    runFor(298);
    expect(one().boardPresses == 0 && one().open, "nothing is sent before 5 minutes");
    runFor(5);
    expect(slots[0].f.state == flap::WARNING && one().boardPresses == 0, "the warning comes first");
    bool amber = false;
    for (int i = 0; i < 10; i++) { runFor(0.1); amber |= sim::led == 0x783200; }
    expect(amber, "the light blinks amber");
    runFor(30);
    expect(!one().open && one().boardPresses == 1, "one press sent, the flap closed");
    expect(logHas("51A7F3 autoclosed"), "the log says so");
    expect(slots[0].presses.heard == 1, "the press was heard");
    runFor(7200);
    expect(one().boardPresses == 1 && !one().open, "nothing more in the next 2 hours");
  } else if (name == "closed by hand") {
    start();
    press(one());
    runFor(120);
    press(one());
    runFor(1200);
    expect(one().boardPresses == 0 && !one().open, "nothing is sent");
    expect(slots[0].presses.heard == 2, "both presses were heard");
  } else if (name == "presses not heard") {
    start();
    press(one(), true);
    runFor(400);
    expect(one().boardPresses == 1 && !one().open, "found open by asking, then closed");
    press(one(), true);
    runFor(200);
    press(one(), true);
    runFor(600);
    expect(one().boardPresses == 1 && !one().open, "closed by hand unheard: nothing is sent");
  } else if (name == "cancel button") {
    start();
    press(one());
    runFor(303);
    expect(slots[0].f.state == flap::WARNING, "in the middle of a warning");
    button();
    runFor(280);
    expect(one().boardPresses == 0 && one().open, "the button gives the whole time again");
    runFor(60);
    expect(one().boardPresses == 1 && !one().open, "and then the flap closes");
  } else if (name == "BOOT button") {
    start();
    press(one());
    runFor(303);
    sim::bootDown = true;
    runFor(0.2);
    sim::bootDown = false;
    runFor(200);
    expect(one().boardPresses == 0 && one().open, "BOOT keeps the flap open too");
  } else if (name == "something in the way") {
    one().obstacle = true;
    start();
    press(one());
    runFor(3600);
    expect(one().boardPresses == 1 && one().open, "one try, then the board waits");
    expect(slots[0].f.state == flap::BLOCKED && sim::led == 0x281000, "steady amber");
    one().obstacle = false;
    press(one());
    runFor(60);
    expect(!one().open && slots[0].f.state == flap::CLOSED, "a person closes it, all is normal again");
  } else if (name == "acknowledgement lost") {
    one().loseAcks = 1;
    start();
    press(one());
    runFor(900);
    expect(!one().open && one().boardPressesWhileClosed == 0, "closed, and not opened again");
    expect(one().boardPresses == 1, "one press only");
  } else if (name == "acknowledgements all lost") {
    one().loseAcks = 1000;
    start();
    for (int i = 0; i < 4; i++) {
      press(one());
      runFor(1500);
      expect(!one().open, "closed in the end");
    }
    printf("    %d presses for 4 closings\n", one().boardPresses);
  } else if (name == "drive out of reach") {
    start();
    press(one());
    runFor(60);
    one().present = false;
    runFor(3600);
    expect(one().boardPresses == 0 && logCount("51A7F3 silent") == 1, "nothing sent, reported once");
    one().present = true;
    runFor(500);
    expect(!one().open && logHas("51A7F3 answers"), "back in reach: closed after a new warning");
  } else if (name == "drive far away") {
    one().farAway = true;
    start();
    press(one());
    runFor(400);
    expect(one().boardPresses == 1 && !one().open, "full power gets through");
  } else if (name == "drive hard to catch") {
    start();
    for (int i = 0; i < 20; i++) {
      one().dwellUs = 20000 + i * 3000;   // long turns: the one try per channel often falls between
      press(one());
      runFor(330);
      if (one().open) { late++; runFor(300); }
      expect(!one().open || slots[0].f.state == flap::BLOCKED, "closed, or three tries and a steady light");
      if (one().open) { waiting++; press(one()); runFor(30); }
    }
    printf("    of 20: %d needed another try, %d were left to a person\n", late, waiting);
  } else if (name == "module missing") {
    sim::moduleA = false;
    start();
    runFor(60);
    expect(!moduleOk && (sim::led == 0x280000 || sim::led == 0), "red light");
    sim::moduleA = true;
    runFor(30);
    expect(moduleOk, "found once it is back");
    press(one());
    runFor(400);
    expect(!one().open && one().boardPresses == 1, "and the flap is closed");
  } else if (name == "module resets") {
    start();
    sim::corruptAtUs = sim::nowUs + 1000000;
    runFor(30);
    expect(moduleOk && moduleFaults == 1, "seen and set up again");
    press(one());
    runFor(302);
    sim::txHangAtUs = sim::nowUs;
    runFor(400);
    expect(!one().open && one().boardPressesWhileClosed == 0, "a reset in the middle of a question does no harm");
  } else if (name == "power cut") {
    start();
    press(one());
    runFor(200);
    post("/set", {{"flap", "51A7F3"}, {"key", "delay"}, {"value", "120"}});
    post("/set", {{"flap", "51A7F3"}, {"key", "name"}, {"value", "Gl\xC3\xA4ser \"oben\""}});
    restart();
    runFor(60);
    expect(slots[0].cfg.delayS == 120 && !strcmp(slots[0].name, "Gl\xC3\xA4ser \"oben\""), "the settings are kept");
    expect(one().open && one().boardPresses == 0, "the time starts again");
    runFor(90);
    expect(!one().open && one().boardPresses == 1, "and the flap is closed");
    expect(balanced(get("/state")), "the state is JSON");
  } else if (name == "the page") {
    start();
    std::string s = get("/state");
    expect(balanced(s) && s.find("\"state\":\"closed\"") != std::string::npos, "the state is JSON and says closed");
    expect(get("/").find("<title>Flaps</title>") != std::string::npos, "the page is served");
    expect(get("/log").find("autoclose") != std::string::npos, "so is the log");
    server.request(HTTP_POST, "/act", {{"do", "close"}, {"flap", "51A7F3"}}, {});
    expect(server.code() == 403, "a request from another website is refused");
    expect(post("/act", {{"do", "close"}, {"flap", "51A7F3"}}) == 400, "a closed flap cannot be closed");
    expect(post("/set", {{"flap", "51A7F3"}, {"key", "delay"}, {"value", "5"}}) == 400, "5 seconds is refused");
    expect(post("/set", {{"flap", "000000"}, {"key", "auto"}, {"value", "1"}}) == 400, "so is an unknown flap");
    post("/set", {{"flap", "51A7F3"}, {"key", "auto"}, {"value", "0"}});
    press(one());
    runFor(1800);
    expect(one().open && one().boardPresses == 0, "auto-close off: the flap stays open");
    expect(post("/act", {{"do", "close"}, {"flap", "51A7F3"}}) == 200, "close now");
    runFor(4);
    expect(one().open, "with the warning");
    runFor(20);
    expect(!one().open, "then it closes");
    sim::inReach["home"] = "hidden-word";
    post("/net", {{"ssid", "home"}, {"pass", "hidden-word"}});
    runFor(10);
    expect(staUp, "the home network is joined");
    expect(get("/state").find("hidden-word") == std::string::npos && !logHas("hidden-word"), "the password is never shown");
  } else if (name == "add a flap" || name == "add a flap on a noisy air") {
    if (name != "add a flap") sim::noisePerSec = 600;
    cabinets.push_back(flapNew(7));
    start();
    expect(post("/act", {{"do", "learn"}}) == 200, "learning starts");
    runFor(3);
    press(one());
    runFor(2);
    expect(learn == L_FIND && strstr(learnText, "already knows"), "the switch of a known flap is recognised");
    for (int i = 0; i < 4 && learn == L_FIND; i++) { press(cabinets[1]); runFor(8); }
    expect(learn == L_RECORD, "the new switch is found");
    press(cabinets[1]);
    runFor(2);
    expect(learn == L_CHECK, "its press is recorded");
    runFor(10);
    expect(learn == L_DONE && slots[1].used, "the drive answered, the flap is added");
    expect(slots[1].rec.gapMs >= 100 && slots[1].rec.gapMs <= 140, "with the switch's own gap");
    if (cabinets[1].open) { press(cabinets[1]); runFor(10); }
    if (one().open) { press(one()); runFor(10); }
    int own = one().boardPresses;
    press(cabinets[1]);
    runFor(330);
    expect(cabinets[1].boardPresses == 1 && !cabinets[1].open, "it closes by itself like the first");
    expect(one().boardPresses == own, "and the first is left alone");
    restart();
    runFor(5);
    expect(slots[1].used && slots[1].rec.link[0] == 0x27, "it is still there after a restart");
    expect(post("/act", {{"do", "remove"}, {"flap", "273456"}}) == 200 && !slots[1].used, "it can be removed");
  } else if (name == "add a flap, nobody presses") {
    start();
    press(one());
    runFor(100);
    post("/act", {{"do", "learn"}});
    runFor(95);
    expect(learn == L_FAILED, "it gives up after 90 seconds");
    runFor(140);
    expect(!one().open && one().boardPresses == 1, "the other flap still closes");
  } else if (name == "six flaps") {
    for (uint8_t i = 1; i < 6; i++) {
      Cabinet c = flapNew(i);
      cabinets.push_back(c);
    }
    start();
    for (int i = 1; i < 6; i++) known(i);
    runFor(10);
    expect(get("/state").size() < 8000 && balanced(get("/state")), "the state is JSON");
    for (Cabinet& c : cabinets) press(c);
    runFor(420);
    for (Cabinet& c : cabinets) expect(!c.open && c.boardPresses == 1, "every flap is closed with one press");
    expect(post("/act", {{"do", "learn"}}) == 200 && learn == L_FAILED, "a seventh is refused");
  } else if (name == "used all evening") {
    start();
    for (int i = 0; i < 60; i++) {
      press(one(), sim::rnd() % 5 == 0);
      runFor(6 + sim::rnd() % 500);
    }
    runFor(1200);
    expect(!one().open, "closed at the end");
    expect(one().boardPressesWhileClosed == 0, "never a press at a closed flap");
    printf("    %d moves, %d by the board\n", (int)one().moves.size(), one().boardPresses);
  } else if (name == "website") {
    start();
    withSite();
    expect(fake.requests >= 1 && fake.last.find("\"dirty\":1") != std::string::npos, "the board's settings go first");
    expect(!settingsDirty && settingsRev == 2, "and are then in step");
    int writes = sim::nvsWrites;
    runFor(300);
    expect(fake.requests >= 10 && fake.requests <= 14, "one exchange every 30 s");
    expect(sim::nvsWrites == writes, "no wear on the flash without a change");
    press(one());
    int before = fake.requests;
    runFor(5);
    expect(fake.requests > before && fake.last.find("\"kind\":\"press\"") != std::string::npos, "an event is told within seconds");
    fake.settings = "set buzzer 1\nset quiet 60\nset warn 10\nflap 51A7F3 auto 1\nflap 51A7F3 delay 600\nflap 51A7F3 name Gl\xC3\xA4ser\nflap 999999 auto 1\nset launch 1\nnonsense\n";
    fake.rev = 9;
    runFor(35);
    expect(warnS == 10 && slots[0].cfg.delayS == 600 && !strcmp(slots[0].name, "Gl\xC3\xA4ser"), "its settings are taken, and what the board does not know is passed over");
    runFor(560);
    expect(one().open, "10 minutes from the change");
    runFor(80);
    expect(!one().open, "then the flap closes");
    post("/set", {{"flap", "51A7F3"}, {"key", "delay"}, {"value", "240"}});
    fake.settings = "flap 51A7F3 delay 240\n";
    runFor(35);
    expect(fake.last.find("\"delay\":240") != std::string::npos && slots[0].cfg.delayS == 240 && !settingsDirty && settingsRev == 10,
           "a change on the board goes to the website");
    expect(fake.doubles == 0, "no event twice");
    expect(!logHas("Bearer") && get("/state").find("\"key\"") == std::string::npos, "the key is never shown");
    std::string other = "https://elsewhere.example";
    post("/net", {{"site", other}});
    expect(siteToken.length() == 0, "the key does not go to another address");
  } else if (name == "website down") {
    start();
    withSite();
    fake.down = true;
    int before = fake.requests;
    press(one());
    runFor(3600);
    expect(!one().open && one().boardPresses == 1, "the flap closes all the same");
    expect(fake.requests - before < 25, "the website is not pestered");
    fake.down = false;
    runFor(400);
    expect(fake.last.find("autoclosed") != std::string::npos || fake.seqs.size() == eventSeq, "what happened is told afterwards");
    expect(fake.seqs.size() == eventSeq && fake.doubles == 0, "every event, once");
    sim::site = [](auto&, auto&, auto&) { return sim::Reply{200, "<html>flaps 1\nrev 99\nflap 51A7F3 auto 0\nend\n"}; };
    runFor(60);
    expect(slots[0].cfg.autoClose && settingsRev != 99, "something that is not the website's answer is ignored");
  } else if (name == "home network lost") {
    start();
    withSite();
    runFor(70);
    expect(!sim::apUp && staUp, "on the home network the board's own is off");
    sim::routerUp = false;
    press(one());
    runFor(400);
    expect(sim::apUp && !one().open, "lost: the flap closes, and the board's own network is back");
    sim::routerUp = true;
    runFor(100);
    expect(!sim::apUp && staUp, "found again: off again");
    button(3.5);
    expect(sim::apUp, "held for 3 s the button opens it");
    runFor(700);
    expect(!sim::apUp, "for 10 minutes");
  } else if (name == "weeks") {
    // Past the 49.7 days where millis() starts over, one opening a day.
    start();
    sim::nowUs = 0xFFFFFFFFull * 1000 - 200000000ull;
    for (Slot& s : slots) if (s.used) s.f.start(millis());
    runFor(20);
    press(one());
    runFor(400);
    expect(!one().open && one().boardPresses == 1, "closed across the turn");
    runFor(3600);
    expect(one().boardPresses == 1 && balanced(get("/state")), "and quiet after it");
  } else if (name == "a silent drive beside another") {
    cabinets.push_back(flapNew(1));
    start();
    known(1);
    runFor(5);
    press(one());
    runFor(1);
    press(cabinets[1]);
    runFor(200);
    one().present = false;
    runFor(300);
    expect(!cabinets[1].open && cabinets[1].boardPresses == 1, "the other flap is closed in time");
    int before = one().asked;
    runFor(600);
    printf("    %d frames in 10 minutes\n", one().asked - before);
    expect(one().asked - before < 1000, "asked once a minute, not without a pause");
    expect(sim::led == 0x281000 && get("/state").find("\"trouble\":1") != std::string::npos, "steady amber, and the page says why");
    press(cabinets[1]);
    runFor(2);
    expect(logCount("213456 press") == 2, "the other switch is heard");
    button();
    expect(logHas("51A7F3 kept_open"), "and so is the button");
    one().present = true;
    runFor(420);
    expect(!one().open && one().boardPresses == 1, "back in reach: closed after a warning");
    expect(get("/state").find("\"trouble\":1") == std::string::npos, "and all is normal again");
  } else if (name == "neither open nor closed") {
    start();
    press(one());
    runFor(60);
    one().says = 0x02;
    runFor(600);
    int before = one().asked;
    runFor(600);
    expect(one().asked - before < 200, "asked once a minute");
    expect(one().boardPresses == 0 && logCount("51A7F3 odd") == 1, "nothing sent, reported once");
    expect(sim::led == 0x281000 && get("/state").find("\"trouble\":2") != std::string::npos, "steady amber, and the page says why");
    one().says = -1;
    runFor(120);
    expect(!one().open && one().boardPresses == 1, "closed once it says open");
  } else if (name == "the last moment") {
    start();
    press(one());
    one().whenSent = [] { sim::tapFromUs = sim::nowUs + 40000; sim::tapToUs = sim::nowUs + 160000; };
    runFor(330);
    expect(one().whenSent == nullptr && one().boardPresses == 0 && one().open, "a tap between the two frames still counts");
    expect(logCount("51A7F3 kept_open") == 1 && !logHas("not_sent"), "as a tap, not as a fault");
    int questions = 0;
    one().whenAsked = [&] {   // in the next warning, during the first of its three questions
      if (slots[0].f.state != flap::WARNING || ++questions != 1) return;
      sim::tapFromUs = sim::nowUs + 5000;
      sim::tapToUs = sim::nowUs + 60000;
    };
    runFor(300);
    expect(questions > 0 && one().boardPresses == 0 && logCount("51A7F3 kept_open") == 2, "and one during the last question");
    one().whenAsked = nullptr;
    runFor(330);
    expect(!one().open && one().boardPresses == 1, "without a tap it closes");
  } else if (name == "a button that sticks") {
    start();
    press(one());
    runFor(200);
    sim::bootDown = true;
    int before = one().asked;
    runFor(3600);
    expect(one().boardPresses == 0 && one().open, "held down means keep it open");
    expect(one().asked - before < 1000 && maxLoopMs < 1500, "without asking all the time");
    sim::bootDown = false;
    runFor(330);
    expect(!one().open && one().boardPresses == 1, "let go: it closes");
  } else if (name == "pressed during the question") {
    start();
    press(one());
    int questions = 0;
    one().whenAsked = [&] {   // the answer is on its way when a hand closes the flap
      if (slots[0].f.state == flap::WARNING && ++questions == 3) press(one());
    };
    runFor(400);
    expect(questions == 3 && one().boardPresses == 0 && !one().open, "the switch is heard before anything is sent");
  } else if (name == "silent after the press") {
    one().obstacle = true;
    start();
    press(one());
    one().whenSent = [&] { at(0.4, [&] { one().present = false; }); };
    runFor(1800);
    expect(one().boardPresses == 1 && slots[0].f.state == flap::SENT, "one press, taken by the drive");
    one().present = true;
    runFor(600);
    expect(one().boardPresses == 1 && slots[0].f.state == flap::BLOCKED, "it is not sent again: a person is waited for");
  } else if (name == "closed by the third switch") {
    cabinets.push_back(flapNew(1));
    cabinets.push_back(flapNew(2));
    start();
    known(1);
    known(2);
    runFor(5);
    Cabinet& third = cabinets[2];
    press(third);
    while (slots[2].f.state != flap::WARNING && millis() < 600000) runFor(0.1);
    runFor(1);
    press(third);
    runFor(1);
    expect(slots[2].f.state == flap::OPEN && logCount("223456 press") == 1, "during its warning its switch is heard");
    runFor(300);
    expect(!third.open && third.boardPresses == 0, "closed by hand, and left alone");
    press(one());
    runFor(5);
    expect(logCount("51A7F3 press") == 1, "then the first two are heard again");
  } else if (name == "two switches at once") {
    cabinets.push_back(flapNew(1));
    cabinets.push_back(flapNew(2));   // its address ends like the second one's
    start();
    known(1);
    known(2);
    runFor(5);
    expect(ears[0] == 0 && ears[1] == 1, "the first two are listened to");
    for (int k = 0; k < 3; k++)
      for (int i = 0; i < 2; i++) {
        press(cabinets[(size_t)i]);
        runFor(1);
        expect(slots[i].presses.heard == (uint32_t)k + 1, "each press of either switch is heard");
        runFor(29);
      }
    expect(slots[0].presses.missed + slots[1].presses.missed == 0, "none is missed by the switch's own count");
    expect(one().open && cabinets[1].open, "both are open");
    while (slots[0].f.state != flap::WARNING && millis() < 900000) runFor(0.1);
    runFor(1);
    press(one());
    runFor(1);
    expect(slots[0].f.state == flap::OPEN && one().boardPresses == 0, "in its warning, the first one's switch is heard too");
    // The first is taken out: the two that are left end in the same byte.
    runFor(600);
    post("/act", {{"do", "remove"}, {"flap", "51A7F3"}});
    runFor(5);
    expect(ears[0] == 1 && ears[1] < 0, "of two that the chip cannot tell apart, it listens to one");
    uint32_t before = slots[1].presses.heard;
    press(cabinets[1]);
    press(cabinets[2]);
    runFor(2);
    expect(slots[1].presses.heard == before + 1 && !slots[2].presses.heard, "that one is still heard");
    runFor(420);
    expect(!cabinets[1].open && !cabinets[2].open && cabinets[2].boardPresses == 1, "the other is found open and closed");
  } else if (name == "a switch on either side") {
    start();
    press(one());
    runFor(100);
    pressOther(one());
    runFor(20);
    expect(!one().open && slots[0].f.state == flap::CLOSED, "opened with one, closed with the other");
    for (int k = 0; k < 6; k++) {
      if (k % 2) press(one()); else pressOther(one());
      runFor(100);
    }
    expect(slots[0].presses.heard == 8 && slots[0].presses.missed == 0, "each press of either is heard, none counted as missed");
    expect(logCount("51A7F3 press") == 8, "and noted once");
    pressOther(one());
    while (slots[0].f.state != flap::WARNING && millis() < 1500000) runFor(0.1);
    runFor(1);
    pressOther(one());
    runFor(400);
    expect(one().boardPresses == 0 && !one().open, "closed with the other one during the warning: nothing is sent");
    pressOther(one(), false, 0x03);
    runFor(2);
    expect(slots[0].presses.heard == 11, "heard too if it sends to another number of the same drive");
    runFor(320);
    expect(one().boardPresses == 1 && !one().open, "left open: closed after the time");
    // Adding a flap whose front presses both at once.
    cabinets.push_back(flapNew(7));
    post("/act", {{"do", "learn"}});
    runFor(3);
    pressOther(one());
    runFor(8);
    expect(learn == L_FIND && strstr(learnText, "already knows"), "the other switch of a known flap is recognised");
    pressOther(one());
    for (int i = 0; i < 4 && learn == L_FIND; i++) { press(cabinets[1]); pressOther(cabinets[1], true); runFor(8); }
    press(cabinets[1]);
    pressOther(cabinets[1], true);
    runFor(12);
    expect(learn == L_DONE && slots[1].used, "the new flap is added");
    expect(blum::sameSwitch(slots[1].rec.down, slots[1].rec.up), "with both halves of the press from the same switch");
  } else if (name == "close now, then nothing") {
    start();
    post("/set", {{"flap", "51A7F3"}, {"key", "auto"}, {"value", "0"}});
    press(one());
    runFor(60);
    one().present = false;
    expect(post("/act", {{"do", "close"}, {"flap", "51A7F3"}}) == 200, "close now");
    runFor(1800);
    one().present = true;
    runFor(1800);
    expect(one().open && one().boardPresses == 0, "half an hour later it does not close out of the blue");
  } else if (name == "while adding a flap") {
    start();
    post("/act", {{"do", "learn"}});
    runFor(5);
    press(one());
    runFor(5);
    expect(slots[0].presses.heard == 1 && learn == L_FIND, "the press of a known flap counts for that flap");
    post("/act", {{"do", "stop"}});
    runFor(280);
    expect(one().open && one().boardPresses == 0, "5 minutes from the press");
    runFor(40);
    expect(!one().open && one().boardPresses == 1, "then it closes");
    cabinets.push_back(flapNew(1));
    known(1);
    cabinets.push_back(flapNew(2));
    runFor(5);
    post("/act", {{"do", "learn"}});
    post("/act", {{"do", "remove"}, {"flap", "213456"}});
    runFor(3);
    for (int i = 0; i < 4 && learn == L_FIND; i++) { press(cabinets[2]); runFor(8); }
    expect(learn == L_RECORD, "taking another flap out meanwhile does not disturb it");
  } else if (name == "values that make no sense") {
    start();
    for (const char* v : {"", "abc", "2", "1x", "-1"})
      expect(post("/set", {{"flap", "51A7F3"}, {"key", "auto"}, {"value", v}}) == 400 && slots[0].cfg.autoClose, "auto: 0 or 1");
    for (const char* v : {"", "60abc", "59", "3601", "99999999999999999999"})
      expect(post("/set", {{"flap", "51A7F3"}, {"key", "delay"}, {"value", v}}) == 400 && slots[0].cfg.delayS == 300, "delay: 60 to 3600");
    for (const char* v : {"", "2", "61", "5s"})
      expect(post("/set", {{"flap", ""}, {"key", "warn"}, {"value", v}}) == 400 && warnS == 5, "warn: 3 to 60");
    expect(post("/set", {{"flap", "51A7F3"}, {"key", "name"}, {"value", "   "}}) == 400, "a name needs a letter");
    expect(post("/set", {{"flap", "51A7F3"}, {"key", "name"}, {"value", "  Tassen "}}) == 200 && !strcmp(slots[0].name, "Tassen"), "and no spaces around it");
    expect(post("/net", {{"ssid", ""}, {"pass", "home-word"}}) == 400, "a password without a network");
    expect(post("/net", {{"ssid", "home"}, {"pass", "seven77"}}) == 400 && !homeCount(), "a password that is too short");
    expect(post("/net", {{"forget", "home"}}) == 400, "a network it does not know");
    expect(post("/net", {{"site", ""}, {"token", "key"}}) == 400, "a key without a website");
  } else if (name == "the page under another name") {
    start();
    expect(sim::apChannel == 13, "the board's network is on channel 13, away from Blum's");
    for (const char* own : {"flaps.local", "FLAPS.local", "flaps", "flaps.home", "192.168.1.50", "192.168.4.1:80"}) {
      server.host = own;
      get("/state");
      expect(server.code() == 200, own);
    }
    for (const char* other : {"flaps.example", "bad.example", "192.168.1.50.bad.example", "flaps.local.bad.example"}) {
      server.host = other;
      get("/state");
      expect(server.code() == 403, other);
      expect(post("/act", {{"do", "learn"}}) == 403, other);
    }
  } else if (name == "the website is changed") {
    start();
    withSite();
    expect(siteEver && siteCode == 200, "the first one answers");
    std::string first;
    bool whole = false;
    sim::site = [&](const std::string& u, const std::string& a, const std::string& b) {
      first += u + " " + a + "\n";
      whole |= u.find("new.example") != std::string::npos && b.find("\"seq\":1,") != std::string::npos;
      if (u.find("flaps.example") != std::string::npos) {   // it is replaced while its answer is on the way
        post("/net", {{"site", "https://new.example"}, {"token", "other"}});
        return sim::Reply{200, "flaps 1\nrev 50\nack 1\nflap 51A7F3 auto 0\nend\n"};
      }
      return sim::Reply{200, "flaps 1\nrev 1\nack 0\nflap 51A7F3 auto 1\nend\n"};
    };
    runFor(60);
    expect(slots[0].cfg.autoClose && settingsRev == 1, "the old website's late answer is dropped");
    expect(whole, "and the new one gets every event");
    expect(first.find("new.example/api/device/sync Bearer other") != std::string::npos &&
           first.find("new.example/api/device/sync Bearer key") == std::string::npos, "each gets its own key only");
  } else if (name == "after 50 days") {
    sim::nowUs = 50ull * 86400 * 1000000;
    start();
    press(one());
    runFor(100);
    std::string s = get("/state");
    expect(FakeSite::num(s, "up") >= 4320100 && FakeSite::num(s, "up") < 4320110, "the time since the start is right");
    size_t at = s.find("\"kind\":\"boot\"");
    expect(at != std::string::npos && FakeSite::num(s.substr(s.rfind("\"seq\"", at)), "ago") <= 106, "and so are the events'");
  } else if (name == "kept open for an hour") {
    start();
    withSite();
    press(one());
    runFor(303);
    expect(slots[0].f.state == flap::WARNING, "in the middle of a warning");
    uint64_t end = sim::nowUs + 3600000000ull;
    auto count = [&] {   // as the website does: what is left, with every answer
      long s = sim::nowUs < end ? (long)((end - sim::nowUs) / 1000000) : 0;
      fake.countdowns = "flap 51A7F3 hold " + std::to_string(s) + "\nflap 999999 hold 5\n";
    };
    sim::site = [&](const std::string& u, const std::string& a, const std::string& b) { count(); return fake.answer(u, a, b); };
    siteNextMs = millis();
    runFor(1);
    expect(slots[0].f.state == flap::OPEN && one().open, "the hour calls the warning off");
    int writes = sim::nvsWrites;
    runFor(1200);
    std::string s = get("/state");
    expect(FakeSite::num(s, "hold") > 2300 && FakeSite::num(s, "hold") < 2410 && FakeSite::num(s, "left") == -1, "the page says how long");
    expect(FakeSite::num(fake.last, "hold") > 2300, "and so does the message to the website");
    expect(sim::nvsWrites == writes, "without a write to the flash");
    press(one());
    runFor(60);
    press(one());
    post("/set", {{"flap", "51A7F3"}, {"key", "delay"}, {"value", "120"}});
    fake.settings = "flap 51A7F3 delay 120\n";
    runFor(600);
    expect(one().open && one().boardPresses == 0, "closed, opened again, and a setting changed: it still counts");
    expect(post("/act", {{"do", "close"}, {"flap", "51A7F3"}}) == 200, "close now");
    runFor(40);
    expect(!one().open && one().boardPresses == 1 && slots[0].f.pausedS(millis()) > 0, "closes it all the same");
    press(one());
    runFor((double)(end - sim::nowUs) / 1e6);
    expect(one().open, "open to the end of the hour");
    runFor(110);
    expect(one().open, "then the usual time counts");
    runFor(60);
    expect(!one().open && one().boardPresses == 2, "and it closes");
  } else if (name == "the hour without the website") {
    start();
    withSite();
    press(one());
    fake.countdowns = "flap 51A7F3 hold 3600\n";
    runFor(5);
    fake.down = true;
    for (const char* bad : {"flap 51A7F3 hold 14401", "flap 51A7F3 hold -1", "flap 51A7F3 hold 1x", "flap 51A7F3 hold"})
      siteApply(String("flaps 1\nrev 2\n") + bad + "\nend\n");
    expect(slots[0].f.pausedS(millis()) > 3500, "values that make no sense change nothing");
    runFor(3500);
    expect(one().open && slots[0].f.pausedS(millis()) < 100, "it runs down by itself");
    runFor(100 + 330);
    expect(!one().open && one().boardPresses == 1, "and the flap closes though the website is gone");
    fake.down = false;
    runFor(400);
    press(one());
    runFor(5);
    restart();
    expect(!slots[0].f.pausedS(millis()), "a restart forgets it");
    runFor(20);
    expect(slots[0].f.pausedS(millis()), "until the website's next answer");
    post("/net", {{"site", "https://new.example"}, {"token", "other"}});
    expect(!slots[0].f.pausedS(millis()), "and it goes with the website");
  } else if (name == "watched") {
    start();
    press(one());
    runFor(303);
    expect(slots[0].f.state == flap::WARNING, "in the middle of a warning");
    expect(post("/act", {{"do", "watch"}, {"flap", "51A7F3"}}) == 200, "watching starts");
    runFor(3);
    press(one());
    runFor(10);
    press(one());
    runFor(10);
    std::string s = get("/state");
    printf("    %s\n", watchText.c_str());
    expect(watchText.startsWith("0.") && watchText.endsWith("03") && s.find(watchText.c_str()) != std::string::npos && balanced(s), "the answers are on the page");
    expect(logHas("s 02") && logHas("s 01") && logHas("s 03"), "and in the log");
    expect(one().boardPresses == 0, "nothing is sent meanwhile");
    runFor(10);
    expect(watched < 0 && one().boardPresses == 0, "it ends by itself");
    runFor(320);
    expect(!one().open && one().boardPresses == 1 && moduleFaults == 0, "and the flap is closed as always");
  } else if (name == "two home networks") {
    sim::inReach = {{"home", "home-word"}, {"attic", "attic-word"}};
    start();
    post("/net", {{"ssid", "home"}, {"pass", "home-word"}});
    runFor(5);
    expect(staUp && logHas("on home network 1 of 1"), "the first is joined");
    post("/net", {{"ssid", "attic"}, {"pass", "attic-word"}});
    runFor(5);
    expect(staUp && logHas("on home network 2 of 2"), "a new one is tried at once");
    runFor(100);
    expect(!sim::apUp, "the board's own network is off");
    sim::inReach.erase("attic");
    press(one());
    runFor(70);
    expect(staUp && homeNow == 0 && logCount("home network 2 of 2: not found") == 1, "out of reach: the other one takes over");
    int joins = sim::joins;
    runFor(600);
    expect(sim::joins == joins && !one().open, "it stays there, and the flap is closed as always");
    sim::routerUp = false;
    runFor(300);
    expect(sim::apUp && logCount("home network 1 of 2: not found") == 1, "neither in reach: the board's own network, and no line for every try");
    sim::routerUp = true;
    sim::inReach = {{"attic", "attic-word"}};
    runFor(200);
    expect(staUp && homeNow == 1 && !sim::apUp, "whichever comes back is joined");
    std::string s = get("/state");
    expect(balanced(s) && s.find("\"homes\":[{\"ssid\":\"home\",\"result\":\"not found\"},{\"ssid\":\"attic\",\"result\":\"connected\"}]") != std::string::npos,
           "the page shows both");
    restart();
    runFor(70);
    expect(staUp && homeCount() == 2 && homeNow == 1, "both are kept through a restart");
    joins = sim::joins;
    expect(post("/net", {{"forget", "home"}}) == 200 && homeCount() == 1 && homeNow == 0, "one is removed");
    runFor(60);
    expect(staUp && sim::joins == joins, "the other one stays joined");
    for (const char* more : {"b", "c", "d"}) post("/net", {{"ssid", more}, {"pass", "some-word"}});
    expect(homeCount() == 4 && post("/net", {{"ssid", "e"}, {"pass", "some-word"}}) == 400, "there is room for four");
    for (const char* gone : {"attic", "d", "b", "c"}) expect(post("/net", {{"forget", gone}}) == 200, "all are removed");
    runFor(5);
    expect(!homeCount() && !staUp && !staOn && sim::apUp && balanced(get("/state")), "then the board opens its own again");
  } else if (name == "a wrong password") {
    sim::inReach = {{"home", "home-word"}, {"attic", "attic-word"}};
    start();
    post("/net", {{"ssid", "home"}, {"pass", "not-the-word"}});
    runFor(130);
    expect(!staUp && logCount("home network 1 of 1: the password was not accepted") == 1, "it is said once");
    expect(sim::apUp && get("/state").find("the password was not accepted") != std::string::npos, "also on the page, which stays in reach");
    post("/net", {{"ssid", "attic"}, {"pass", "attic-word"}});
    runFor(5);
    expect(staUp && homeNow == 1, "the other network does not wait for it");
    post("/net", {{"ssid", "home"}, {"pass", "home-word"}});
    runFor(5);
    expect(staUp && homeNow == 0 && homeCount() == 2, "the right one replaces it");
    post("/net", {{"ssid", "home"}, {"pass", ""}});
    runFor(5);
    expect(staUp && homes[0].pass == "home-word", "left empty it stays as it was");
  } else if (name == "set up over USB") {
    sim::inReach = {{"My home 5", "word with spaces"}, {"attic", "attic-word"}};
    sim::site = [](const std::string& u, const std::string& a, const std::string& b) { return fake.answer(u, a, b); };
    start();
    auto type = [](const std::string& line) {   // what the board answers
      size_t from = sim::serialOut.size();
      for (char c : line + "\n") sim::serialIn.push_back(c);
      runFor(0.1);
      return sim::serialOut.substr(from);
    };
    auto good = [&](const std::string& line) { return type(line).find("ok") == 0; };
    expect(good("net My home 5\tword with spaces"), "a network");
    runFor(3);
    expect(staUp && homeNow == 0, "is joined");
    expect(good("net attic\tattic-word\r"), "another one");
    runFor(3);
    expect(staUp && homeNow == 1 && homeCount() == 2, "is joined too");
    expect(good("web https://flaps.example\tkey"), "the website");
    runFor(5);
    expect(siteEver && logCount("website: it answers") == 1, "answers");
    expect(type("net attic\tshort").find("8 to 63") != std::string::npos && homes[1].pass == "attic-word", "a bad password is refused");
    expect(type("nonsense").find("What?") == 0 && type("net").find("missing") != std::string::npos, "so is what makes no sense");
    expect(type("net " + std::string(400, 'x')).find("too long") != std::string::npos && homeCount() == 2, "and a line without an end");
    std::string s = type("s");
    expect(s[0] == '{' && s.find(VERSION) != std::string::npos, "'s' still gives the state");
    for (char c : std::string("net half")) sim::serialIn.push_back(c);
    runFor(11);
    expect(type("s")[0] == '{', "also after half a line");
    expect(good("forget My home 5") && homeCount() == 1 && homes[0].ssid == "attic", "a network is removed");
    for (const char* secret : {"My home 5", "word with", "attic", "Bearer", "flaps.example"})
      expect(!logHas(secret), "nothing of it is repeated or logged");
  } else if (name == "one network from an earlier version") {
    sim::nvs["seeded"] = "1";
    sim::nvs["ssid"] = "home";
    sim::nvs["pass"] = "home-word";
    start();
    expect(staUp && homeCount() == 1 && !sim::apUp, "it is kept and joined");
    post("/net", {{"ssid", "attic"}, {"pass", "attic-word"}});
    runFor(35);
    expect(staUp && homeNow == 0 && homeCount() == 2, "and comes back when a new one is not there");
  }

  for (const std::string& p : problems) expect(false, p.c_str());
  expect(maxLoopMs < 1500, "the loop never stops for long");
  for (const Cabinet& c : cabinets) expect(c.boardPressesWhileClosed == 0, "never a press at a closed flap");
}

// An evening told to a real website, with real requests: the contract between
// firmware/autoclose and web/, tested from both ends (web/test/board.test.ts).
static sim::Reply curl(const std::string& url, const std::string& auth, const std::string& body) {
  char name[] = "/tmp/boardXXXXXX";
  int fd = mkstemp(name);
  if (fd < 0 || write(fd, body.data(), body.size()) != (ssize_t)body.size()) return {-1, ""};
  close(fd);
  std::string cmd = "curl -s -m 10 --noproxy localhost,127.0.0.1 -w '\\n%{http_code}' -H 'Content-Type: application/json' -H 'Authorization: " +
                    auth + "' --data-binary @" + name + " '" + url + "'";
  FILE* p = popen(cmd.c_str(), "r");
  std::string out;
  char buf[4096];
  while (size_t n = fread(buf, 1, sizeof buf, p)) out.append(buf, n);
  pclose(p);
  unlink(name);
  size_t at = out.rfind('\n');
  if (at == std::string::npos) return {-1, ""};
  return {atoi(out.c_str() + at + 1), out.substr(0, at)};
}
static int realSite(const char* url, const char* token) {
  cabinets.push_back(flapOne());
  bool countdowns = false;
  sim::site = [&](const std::string& u, const std::string& a, const std::string& b) {
    sim::Reply r = curl(u, a, b);
    countdowns |= r.body.find(" hold ") != std::string::npos;
    return r;
  };
  start();
  post("/net", {{"ssid", "home"}, {"pass", "home-word"}});
  post("/net", {{"site", url}, {"token", token}});
  runFor(10);
  expect(siteCode == 200 && siteEver && !settingsDirty && settingsRev > 0, "the website answers the board");
  press(cabinets[0]);
  runFor(330);
  expect(!cabinets[0].open, "the flap closed");
  expect(siteAcked == eventSeq, "the website has every event");
  post("/set", {{"flap", "51A7F3"}, {"key", "delay"}, {"value", "420"}});
  post("/set", {{"flap", "51A7F3"}, {"key", "name"}, {"value", "Gl\xC3\xA4ser \"oben\" <1>"}});
  runFor(40);
  expect(!settingsDirty && slots[0].cfg.delayS == 420, "a change on the board is taken by the website");
  printf("delay %d warn %d name %s rev %lu\n", slots[0].cfg.delayS, warnS, slots[0].name, (unsigned long)settingsRev);
  fflush(stdout);
  if (getchar() == EOF) return failures != 0;   // the caller changes settings on the website, then sends a line
  runFor(40);
  printf("delay %d warn %d name %s rev %lu\n", slots[0].cfg.delayS, warnS, slots[0].name, (unsigned long)settingsRev);
  fflush(stdout);
  if (!countdowns || getchar() == EOF) return failures != 0;   // the same for a website that knows "hold"
  runFor(40);
  printf("hold %lu\n", (unsigned long)slots[0].f.pausedS(millis()));
  return failures != 0;
}

int main(int argc, char** argv) {
  if (argc == 4 && !strcmp(argv[1], "--site")) return realSite(argv[2], argv[3]);
  const char* all[] = {"forgotten open", "closed by hand", "presses not heard", "cancel button", "BOOT button",
                       "something in the way", "acknowledgement lost", "acknowledgements all lost", "drive out of reach",
                       "drive far away", "drive hard to catch", "module missing", "module resets", "power cut", "the page", "add a flap",
                       "add a flap on a noisy air", "add a flap, nobody presses", "six flaps", "used all evening", "website",
                       "website down", "home network lost", "weeks",
                       "a silent drive beside another", "neither open nor closed", "the last moment", "a button that sticks", "pressed during the question",
                       "silent after the press", "closed by the third switch", "two switches at once", "a switch on either side", "close now, then nothing", "while adding a flap",
                       "values that make no sense", "the page under another name", "the website is changed", "after 50 days",
                       "kept open for an hour", "the hour without the website", "watched", "two home networks",
                       "a wrong password", "set up over USB", "one network from an earlier version"};
  int bad = 0, ran = 0, running = 0;
  long cores = std::max(1L, sysconf(_SC_NPROCESSORS_ONLN));
  auto wait1 = [&]() {
    int st = 0;
    wait(&st);
    running--;
    if (!WIFEXITED(st) || WEXITSTATUS(st)) bad++;
  };
  for (const char* name : all) {
    if (argc > 1 && strcmp(argv[1], name)) continue;
    if (running >= cores) wait1();
    ran++;
    running++;
    fflush(stdout);
    if (fork() == 0) {
      std::string text;
      FILE* out = tmpfile();   // one scenario's lines stay together
      dup2(fileno(out), 1);
      scenario(name);
      if (failures && getenv("SIM_LOG")) fputs(sim::serialOut.c_str(), stdout);
      printf("  %s: %s\n", failures ? "FAIL" : "ok", name);
      fflush(stdout);
      char buf[4096];
      rewind(out);
      while (size_t n = fread(buf, 1, sizeof buf, out)) text.append(buf, n);
      if (write(2, text.data(), text.size()) < 0) _exit(1);
      _exit(failures != 0);
    }
  }
  while (running) wait1();
  printf("simulated cabinet: %d of %d scenarios as expected\n", ran - bad, ran);
  return bad != 0;
}
