// Computer-side test of ble_scan.ino. It compiles the sketch against the
// stand-in headers in stubs/ and drives it with made-up advertisements, a
// fake clock, button, file system and web requests. Run it with ./run.sh.
//
// Two scenarios, each its own program because setup() runs once:
//   default      a computer is attached: scan logic, recording, Wi-Fi page
//   -DHEADLESS   power from a charger: everything recorded with no input
//
// It checks the sketch's own logic. It cannot check the real Bluetooth, Wi-Fi,
// flash or USB behaviour of the board.
#include <Arduino.h>
#include <LittleFS.h>
#include <WiFi.h>
FakeWiFi WiFi;
uint32_t fake_ms = 0, fake_led = 0;
bool fake_button_down = false, fake_usb_host = false, fake_terminal_open = false;
FakeSerial Serial;
FakeFSData fake_fs;
FakeLittleFS LittleFS;
#include "../ble_scan.ino"

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { failures++; fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #cond); } } while (0)

static int countIn(const std::string &hay, const std::string &needle) {
  int n = 0; size_t pos = 0;
  while ((pos = hay.find(needle, pos)) != std::string::npos) { n++; pos += needle.size(); }
  return n;
}
static int countOf(const std::string &needle) { return countIn(Serial.out, needle); }
static std::string &file(const char *path) { static std::string none; return fake_fs.files.count(path) ? fake_fs.files[path] : none; }
static void adv(const char *addr, uint8_t addrType, uint8_t advType, int rssi, std::vector<uint8_t> payload) {
  BLEAdvertisedDevice d; d.addr = addr; d.addrType = addrType; d.advType = advType; d.rssi = rssi; d.payload = payload;
  BLEDevice::getScan()->cb->onResult(d);
}
static void run(uint32_t ms) { uint32_t end = fake_ms + ms; while (fake_ms < end) loop(); }
static void type(const char *s) { for (; *s; s++) Serial.in.push_back(*s); }

static const std::vector<uint8_t> TV = {0x02, 0x01, 0x06, 0x03, 0x09, 'T', 'V'};
static const std::vector<uint8_t> PHONE = {0x02, 0x01, 0x1A, 0x07, 0xFF, 0x4C, 0x00, 0x10, 0x02, 0x0B, 0x00};
static const std::vector<uint8_t> NORDIC = {0x02, 0x01, 0x06, 0x05, 0xFF, 0x59, 0x00, 0x01, 0x02, 0x05, 0x09, 'B', 'l', 'u', 'm'};
#define A "a4:c1:38:00:00:01"
#define B "5a:11:22:33:44:55"
#define C "e1:aa:bb:cc:dd:ee"
#define D "c0:00:00:00:00:09"
#define P "c5:00:00:00:00:21"
#define H "d7:00:00:00:00:42"

#ifdef HEADLESS
// Power from a charger: no USB host, no terminal. Everything must be recorded without any input.
int main() {
  fake_usb_host = false; fake_terminal_open = false;
  setup();
  CHECK(fake_ms >= 1500 && fake_ms < 1700);                       // short wait, then go
  CHECK(recording && sessionNo == 1 && !hostAtBoot);
  CHECK(countIn(file("/s001.log"), "# ble_scan recording 1") == 1 && countIn(file("/s001.log"), "# power: no USB host") == 1);
  CHECK(countIn(file("/s001.log"), "INFO  baseline: learning") == 1);
  CHECK(fake_led == 0x000028);                                    // blue: baseline
  for (int i = 0; i < 30; i++) { adv(A, 0, 0, -60, TV); run(1000); }
  run(500);
  CHECK(countIn(file("/s001.log"), "baseline done: 1 devices") == 1);
  CHECK(countIn(file("/s001.tab"), "# device table of recording 1") == 1 && countIn(file("/s001.tab"), A "  public") == 1);
  CHECK(countIn(file("/s001.tab"), "data=02010603095456") == 1 && !fake_fs.files.count("/s001.tmp"));
  adv(C, 1, 0, -40, NORDIC); run(20);
  CHECK(countIn(file("/s001.log"), "] NEW   " C) == 1 && fake_led == 0x3C3C3C);   // recorded, white flash
  run(600);
  // BOOT button: a clean press gives one MARK on release; a 10 ms bounce gives none.
  fake_button_down = true; run(120); CHECK(countIn(file("/s001.log"), "MARK") == 0);
  fake_button_down = false; run(60); CHECK(countIn(file("/s001.log"), "] MARK  1 button\n") == 1 && fake_led == 0x320032);
  fake_button_down = true; run(10); fake_button_down = false; run(100);
  CHECK(countIn(file("/s001.log"), "MARK") == 1);
  // Heartbeat: green blip while recording, dark in between.
  run(1000);
  while (fake_ms % 2000 >= 100) run(5);
  run(5); CHECK(fake_led == 0x002800);
  run(300); CHECK(fake_led == 0);
  // Status lines and the periodic table keep being stored.
  run(60000);
  CHECK(countIn(file("/s001.log"), "INFO  listening:") >= 3);
  CHECK(countIn(file("/s001.tab"), C "  rand-static") == 1);
  // Second power-up: a new recording, the first one untouched.
  std::string first = file("/s001.log");
  recording = false; logFile = File();
  startRecording("test");
  CHECK(sessionNo == 2 && file("/s001.log") == first && countIn(file("/s002.log"), "# ble_scan recording 2") == 1);
  fprintf(stderr, failures ? "\n%d CHECK(S) FAILED (headless)\n" : "\nall headless checks passed\n", failures);
  return failures ? 1 : 0;
}
#else
int main() {
  fake_usb_host = true; fake_terminal_open = true;
  setup();
  BLEScan *s = BLEDevice::getScan();
  CHECK(s->cb != nullptr && s->dup && !s->parse && !s->active && s->itvl == 100 && s->win == 100);
  CHECK(hostAtBoot && !recording && fake_fs.files.empty() && countOf("not recording") == 1 && countOf("storage: 0 recordings") == 1);

  // Baseline: two background devices, once a second for 30 s.
  for (int i = 0; i < 30; i++) { adv(A, 0, 0, -60, TV); adv(B, 1, 3, -85, PHONE); run(1000); }
  CHECK(s->starts == 1 && s->scanning);
  run(500);
  CHECK(countOf("baseline done: 2 devices") == 1);
  CHECK(countOf("] NEW ") == 0 && countOf("] NEAR ") == 0 && countOf("] AGAIN ") == 0);

  // A new, strong device appears: NEW once, then quiet while it keeps sending.
  run(9500);
  adv(C, 1, 0, -40, NORDIC); run(100); adv(C, 1, 0, -41, NORDIC); run(100); adv(C, 1, 0, -39, NORDIC); run(100);
  CHECK(countOf("] NEW ") == 1);
  CHECK(Serial.out.find(C "  rand-static   -40 dBm  connectable     n=1  name=\"Blum\"  company=0x0059 (Nordic Semiconductor)  data=02010605FF590001020509426C756D") != std::string::npos);
  CHECK(countOf("] NEAR ") == 0 && countOf("] AGAIN ") == 0);

  // It comes back after a silence: AGAIN.
  run(9700);
  adv(C, 1, 0, -42, NORDIC); run(100);
  CHECK(countOf("] AGAIN ") == 1 && countOf("after 9.") == 1);

  // A baseline device is brought close: NEAR once, again only after it moved away.
  adv(A, 0, 0, -45, TV); run(50); adv(A, 0, 0, -44, TV); run(50);
  CHECK(countOf("] NEAR ") == 1 && countOf("] NEAR  " A "  public") == 1);
  adv(A, 0, 0, -55, TV); run(50); adv(A, 0, 0, -45, TV); run(50);   // -55 is inside the hysteresis band
  CHECK(countOf("] NEAR ") == 1);
  adv(A, 0, 0, -65, TV); run(50); adv(A, 0, 0, -45, TV); run(50);
  CHECK(countOf("] NEAR ") == 2);
  CHECK(countOf("] NEW ") == 1 && countOf("] AGAIN ") == 1);          // baseline devices never print NEW/AGAIN

  // A weak new device is tabulated silently and announced once it is loud enough.
  adv(D, 1, 2, -90, {}); run(2000);
  CHECK(countOf("] NEW ") == 1);
  adv(D, 1, 2, -60, {}); run(50);
  CHECK(countOf("] NEW ") == 2 && countOf(D "  rand-static   -60 dBm  scannable       n=2  data=\n") == 1);

  // A 2 s beacon that loses adverts is not reported again and again; a long break is.
  int againBefore = countOf("] AGAIN ");
  uint32_t jitter[] = {0, 7, 3, 9, 1, 5, 8, 2, 6, 4};
  uint32_t t0 = fake_ms; int sent = 0;
  for (int i = 0; i < 40; i++) {
    bool lost = (i == 6) || (i == 13) || (i == 14) || (i == 22) || (i == 23) || (i == 24);   // 1, 2 and 3 adverts lost in a row
    while (fake_ms < t0 + (uint32_t)i * 2000 + jitter[i % 10]) loop();
    if (!lost) { adv(P, 1, 3, -60, PHONE); sent++; }
  }
  run(100);
  CHECK(countOf("] NEW   " P) == 1 && countOf("] AGAIN " P) == 0 && countOf("] AGAIN ") == againBefore);
  Device *pd = findDevice(P); CHECK(pd && pd->minGapMs >= 1985 && pd->minGapMs <= 2000 && (int)pd->count == sent);
  run(15000); adv(P, 1, 3, -60, PHONE); run(50);
  CHECK(countOf("] AGAIN " P) == 0);                                   // 15 s is still within ten times its usual pace
  run(60000); adv(P, 1, 3, -60, PHONE); run(50);
  CHECK(countOf("] AGAIN " P) == 1);

  // A phone-like device that chatters about once a second from two interleaved streams, with dropouts
  // of 3 to 4 s, is not reported again; a real 40 s absence is.
  #define X "6d:00:00:00:00:ba"
  { uint32_t t = fake_ms; int k = 0;
    auto at = [&](uint32_t when) { while (fake_ms < when) loop(); adv(X, 1, 3, -62, PHONE); };
    for (int i = 0; i < 60; i++) {
      bool dropout = (i % 9 == 4) || (i % 9 == 5) || (i % 13 == 7);
      if (!dropout) { at(t + (uint32_t)i * 1023); if (i % 3 == 0) at(t + (uint32_t)i * 1023 + 20 + (uint32_t)(k++ % 7)); }
    }
    run(100);
    CHECK(countOf("] NEW   " X) == 1 && countOf("] AGAIN " X) == 0);
    Device *xd = findDevice(X); CHECK(xd && xd->minGapMs < 40 && xd->usualGapMs > 300 && xd->usualGapMs < 2500);
    run(40000); adv(X, 1, 3, -62, PHONE); run(50);
    CHECK(countOf("] AGAIN " X) == 1);
  }

  // Single adverts at a person's pace are all reported: no two gaps match to a few hundredths of a second.
  adv(H, 1, 3, -55, NORDIC); run(10300); adv(H, 1, 3, -55, NORDIC); run(12700); adv(H, 1, 3, -55, NORDIC);
  run(9100); adv(H, 1, 3, -55, NORDIC); run(18500); adv(H, 1, 3, -55, NORDIC); run(50);
  CHECK(countOf("] NEW   " H) == 1 && countOf("] AGAIN " H) == 4);
  CHECK(explainedByInterval(4000, 2000) && explainedByInterval(6010, 1995) && !explainedByInterval(12000, 2000) && !explainedByInterval(3000, 100) && !explainedByInterval(5000, 0));

  // The list: phone-style private address and Apple ID are labelled, strongest last.
  type("l\r\n"); run(50);
  CHECK(countOf("7 devices, ") >= 1 && countOf(" dropped. Strongest signal is at the bottom") == 1);
  CHECK(countOf(B "  rand-private  -85  -85      30") == 1 && countOf("company=0x004C (Apple)") >= 1);
  CHECK(countOf("] MARK ") == 0);                                      // CR LF must not add an empty MARK
  size_t posB = Serial.out.find(B "  rand-private"), posC = Serial.out.rfind(C "  rand-static");
  CHECK(posB != std::string::npos && posC != std::string::npos && posB < posC);

  // Marks: the first one starts a recording; with Enter, empty Enter, and without any line ending.
  CHECK(!recording);
  type("press 1\n"); run(50);  CHECK(countOf("] MARK  1 press 1\n") == 1 && recording && sessionNo == 1 && countOf("storage: recording 1 started") == 1);
  CHECK(countIn(file("/s001.log"), "# power: a computer or phone") == 1 && countIn(file("/s001.log"), "] MARK  1 press 1\n") == 1);
  type("\n"); run(50);         CHECK(countOf("] MARK  2 (no text)\n") == 1);
  type("x"); run(100);         CHECK(countOf("] MARK  3 x\n") == 0);
  run(400);                    CHECK(countOf("] MARK  3 x\n") == 1 && countIn(file("/s001.log"), "] MARK") == 3);
  type("h\n"); run(50);        CHECK(countOf("Blum BLE check") == 2 && countOf("storage: 1 recordings") == 1);

  // The table is stored a minute into the recording, and events are stored as they happen.
  CHECK(!fake_fs.files.count("/s001.tab"));
  run(61000);
  CHECK(countIn(file("/s001.tab"), "# device table of recording 1") == 1 && countIn(file("/s001.tab"), "7 devices, ") == 1 && !fake_fs.files.count("/s001.tmp"));
  CHECK(countIn(file("/s001.tab"), H "  rand-static") == 1 && countIn(file("/s001.tab"), "data=02010605FF590001020509426C756D") == 2);
  adv("f0:00:00:00:00:77", 1, 0, -45, TV); run(50);
  CHECK(countIn(file("/s001.log"), "] NEW   f0:00:00:00:00:77") == 1);


  // ---- Wi-Fi page -------------------------------------------------------
  // "w" starts the network on channel 11, halves the listening window and restarts the scan.
  int startsBefore = s->starts;
  CHECK(!wifiOn && !server.running && !WiFi.apOn);
  type("w\n"); run(50);
  CHECK(wifiOn && server.running && WiFi.apOn && WiFi.channel == 11 && WiFi.ssid == "blum-scan" && WiFi.pass.size() >= 8);
  CHECK(s->win == 50 && s->itvl == 100 && s->starts == startsBefore + 1 && s->scanning);
  CHECK(countOf("] WIFI  on: join \"blum-scan\" and open http://192.168.4.1") == 1 && server.handled > 0);
  CHECK(server.request(HTTP_GET, "/") && server.code == 200 && server.type == "text/html" && countIn(server.body, "<title>Blum BLE check</title>") == 1);
  CHECK(server.request(HTTP_GET, "/status") && countIn(server.body, "baseline done | recording 1 (") == 1 && countIn(server.body, " devices, ") == 1);
  CHECK(server.request(HTTP_GET, "/tail") && countIn(server.body, "] WIFI  on: join") == 1 && countIn(server.body, "] MARK  1 press 1") == 1);
  CHECK(server.request(HTTP_GET, "/table") && countIn(server.body, "Strongest signal is at the bottom") == 1 && countIn(server.body, H "  rand-static") == 1);
  // Marks from the page: text is cut to printable ASCII, an empty one gets a default.
  int marksBefore = (int)markCount;
  CHECK(server.request(HTTP_GET, "/mark", {{"t", "press <b>2</b>\x01\n"}}) && server.body == "ok");
  CHECK(countIn(file("/s001.log"), "press <b>2</b>??\n") == 1 && (int)markCount == marksBefore + 1);
  CHECK(server.request(HTTP_GET, "/mark") && countIn(file("/s001.log"), " page\n") == 1);
  CHECK(server.request(HTTP_GET, "/mark", {{"t", std::string(500, 'A')}}) && countIn(file("/s001.log"), std::string(63, 'A') + "\n") == 1 && countIn(file("/s001.log"), std::string(64, 'A')) == 0);
  // The phone clock is noted once per recording.
  CHECK(server.request(HTTP_GET, "/time", {{"t", "Tue Nov 24 2026 12:03:10 GMT+0100"}}) && server.request(HTTP_GET, "/time", {{"t", "later"}}));
  CHECK(countIn(file("/s001.log"), "INFO  phone clock: Tue Nov 24 2026 12:03:10 GMT+0100\n") == 1 && countIn(file("/s001.log"), "phone clock") == 1);
  // File list and downloads; anything that is not s<number>.log or .tab is refused.
  CHECK(server.request(HTTP_GET, "/files") && countIn(server.body, "s001.log ") == 1 && countIn(server.body, "s001.tab ") == 1);
  CHECK(server.request(HTTP_GET, "/file", {{"n", "s001.log"}}) && server.code == 200 && server.body == file("/s001.log") && recording);
  CHECK(server.request(HTTP_GET, "/file", {{"n", "s001.tab"}}) && server.code == 200 && countIn(server.body, "# device table of recording 1") == 1);
  const char *badNames[] = {"../s001.log", "/s001.log", "s001.tmp", "s001.logx", "s001.lo", "s1.log/../x", "", "s.log", "x001.log"};
  for (const char *bad : badNames) { CHECK(server.request(HTTP_GET, "/file", {{"n", bad}}) && server.code == 400); }
  CHECK(server.request(HTTP_GET, "/file", {{"n", "s999.log"}}) && server.code == 404);
  CHECK(server.request(HTTP_GET, "/file") && server.code == 400);
  type("after download\n"); run(50); CHECK(countIn(file("/s001.log"), "after download\n") == 1);   // still recording to the same file
  // Recording control from the page.
  CHECK(server.request(HTTP_GET, "/rec", {{"on", "0"}}) && server.body == "stopped" && !recording);
  CHECK(server.request(HTTP_GET, "/rec", {{"on", "1"}}) && server.body == "recording" && recording && sessionNo == 2 && countIn(file("/s002.log"), "started from the page") == 1);
  CHECK(server.request(HTTP_GET, "/time", {{"t", "second recording"}}) && countIn(file("/s002.log"), "phone clock: second recording") == 1);
  CHECK(!server.request(HTTP_GET, "/erase") && fake_fs.files.count("/s001.log"));                  // erase is POST only
  // The recent-events buffer keeps whole lines and stays within its size.
  for (int i = 0; i < 400; i++) addMark("ring ring ring ring ring ring ring");
  CHECK(recentLen <= sizeof(recent) - 1 && recent[recentLen] == '\0' && recent[0] == '[' && recent[recentLen - 1] == '\n');
  CHECK(server.request(HTTP_GET, "/tail") && server.body.size() == recentLen);
  // Holding BOOT switches Wi-Fi off again and does not add a mark; a short press still marks.
  marksBefore = (int)markCount;
  fake_button_down = true; run(1700); CHECK(!wifiOn && !WiFi.apOn && !server.running && s->win == 100);
  fake_button_down = false; run(100); CHECK((int)markCount == marksBefore && countOf("] WIFI  off") == 1);
  fake_button_down = true; run(200); fake_button_down = false; run(100); CHECK((int)markCount == marksBefore + 1);
  // A network that fails to start leaves everything as it was.
  WiFi.failAP = true; type("w\n"); run(50); CHECK(!wifiOn && s->win == 100 && countOf("could not start the Wi-Fi network") == 1); WiFi.failAP = false;
  type("r\n"); run(50); CHECK(!recording);
  CHECK(server.request(HTTP_POST, "/erase") && fake_fs.files.empty());
  type("r\n"); run(50); CHECK(recording && sessionNo == 1);
  type("after page\n"); run(50); type("x2\n"); run(50); type("x3\n"); run(50);

  // Dump: both files of the recording, and the recording goes on afterwards.
  type("d\n"); run(50);
  CHECK(countOf("=== DUMP 1 recordings ===") == 1 && countOf("=== BEGIN /s001.log ") == 1 && countOf("=== END /s001.log ===") == 1);
  CHECK(countOf("=== BEGIN /s001.tab ") == 1 && countOf("=== END /s001.tab ===") == 1 && countOf("=== DUMP END ===") == 1);
  CHECK(countOf("# ble_scan recording 1") == 1 && recording);
  type("after dump\n"); run(50); CHECK(countIn(file("/s001.log"), " after dump\n") == 1);

  // r stops and starts; a new recording gets the next number.
  type("r\n"); run(50); CHECK(!recording && Serial.out.rfind("recording 1 stopped") != std::string::npos);
  size_t len1 = file("/s001.log").size();
  adv("f0:00:00:00:00:78", 1, 0, -45, TV); run(50); CHECK(file("/s001.log").size() == len1);
  type("r\n"); run(50); CHECK(recording && sessionNo == 2 && countIn(file("/s002.log"), "started by the r command") == 1);
  int startsNow = s->starts;

  // Scan chunk ended: the loop starts the next one.
  s->scanning = false; run(50); CHECK(s->starts == startsNow + 1 && s->scanning);
  CHECK(countOf("] INFO  listening: ") >= 1);

  // Queue overflow is counted, not fatal.
  uint32_t before = droppedReports;
  for (size_t i = 0; i < QUEUE_LEN + 36; i++) adv(A, 0, 0, -60, TV);
  CHECK(droppedReports - before == 36);
  run(50);

  // Malformed payloads, null payload, oversized payload, extreme RSSI.
  adv("11:11:11:11:11:11", 0, 0, -60, {0x05, 0x09, 'a'});
  adv("11:11:11:11:11:12", 0, 0, -60, {0x00, 0x09, 'a'});
  adv("11:11:11:11:11:13", 0, 0, -60, {0x01});
  adv("11:11:11:11:11:14", 0, 0, -60, {0x02, 0xFF, 0x59});
  adv("11:11:11:11:11:15", 0, 0, -300, std::vector<uint8_t>(200, 0xAA));
  adv("11:11:11:11:11:16", 0, 0, 99, {0x04, 0x09, 0x01, 0xC3, 'z'});
  { BLEAdvertisedDevice d; d.addr = "11:11:11:11:11:17"; d.rssi = -60; d.nullPayload = true; d.payload = {1, 2, 3}; s->cb->onResult(d); }
  run(50);
  Device *bad = findDevice("11:11:11:11:11:15"); CHECK(bad && bad->len == MAX_ADV_LEN && bad->lastRssi == -127);
  Device *nm = findDevice("11:11:11:11:11:16"); CHECK(nm && strcmp(nm->name, "??z") == 0 && nm->lastRssi == 20);
  Device *np = findDevice("11:11:11:11:11:17"); CHECK(np && np->len == 0);
  Device *sc = findDevice("11:11:11:11:11:14"); CHECK(sc && !sc->hasCompany);

  // Table full: the longest-silent entry is reused, count stays at the limit.
  for (int i = 0; i < 400; i++) { char a[18]; snprintf(a, sizeof(a), "22:00:00:00:%02x:%02x", i >> 8, i & 0xFF); adv(a, 1, 3, -95, {}); run(10); }
  CHECK(deviceCount == MAX_DEVICES && findDevice("22:00:00:00:01:8f") != nullptr);

  // A recording stops growing at its size limit and says so once.
  for (int i = 0; i < 12000 && !logFull; i++) addMark("fill fill fill fill fill");
  CHECK(logFull && file("/s002.log").size() >= LOG_MAX_BYTES && file("/s002.log").size() < LOG_MAX_BYTES + 512);
  CHECK(countIn(file("/s002.log"), "# recording is full") == 1);
  size_t fullLen = file("/s002.log").size();
  addMark("after full"); CHECK(file("/s002.log").size() == fullLen);
  fake_ms += 4000 - fake_ms % 2000 + 20; updateLed(fake_ms); CHECK(fake_led == 0x320000);   // red blip

  // Too little flash left: a new recording is refused and nothing old is deleted.
  type("r\n"); run(50); CHECK(!recording);
  fake_fs.total = LittleFS.usedBytes() + MIN_FREE_BYTES - 1;
  type("r\n"); run(50);
  CHECK(!recording && storageLow && countOf("not enough free flash") == 1 && fake_fs.files.count("/s001.log") && fake_fs.files.count("/s002.log"));

  // erase deletes every recording; afterwards recording works again.
  type("erase\n"); run(50);
  CHECK(fake_fs.files.empty() && !storageLow && Serial.out.rfind("storage: 2 recordings deleted") != std::string::npos);
  type("r\n"); run(50); CHECK(recording && sessionNo == 1);

  // b restarts the baseline with an empty table.
  type("b\n"); run(50);
  CHECK(deviceCount == 0 && !baselineDone);
  adv(C, 1, 0, -40, NORDIC); run(31000);
  CHECK(baselineDone);
  int newBefore = countOf("] NEW ");
  adv(C, 1, 0, -40, NORDIC); run(50);
  CHECK(countOf("] NEW ") == newBefore);
  CHECK(countOf("] NEAR  " C) == 1);

  fprintf(stderr, failures ? "\n%d CHECK(S) FAILED\n" : "\nall checks passed\n", failures);
  return failures ? 1 : 0;
}
#endif
