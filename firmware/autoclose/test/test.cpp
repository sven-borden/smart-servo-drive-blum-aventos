// The rules (flap.h) and the radio facts (blum.h) on their own.
#include <cstdio>
#include <vector>
#include "../flap.h"

static int failures = 0, checks = 0;
#define CHECK(c) do { checks++; if (!(c)) { std::printf("%s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

struct Log : flap::Sink {
  std::vector<flap::Kind> all;
  int last = 0;   // the value of the latest
  void event(flap::Kind k, int v) override { all.push_back(k); last = v; }
  int count(flap::Kind k) const { int n = 0; for (auto x : all) n += x == k; return n; }
};

// A flap with a drive that answers and obeys as told, second by second.
struct Bench {
  flap::Flap f;
  flap::Settings cfg;
  Log log;
  uint32_t t = 0;
  blum::Position real = blum::CLOSED;     // what the drive answers
  flap::Outcome sendEnds = flap::ACKED;
  bool closes = true;                     // a send closes the flap
  int sends = 0, unsafeSends = 0;         // unsafe: not right after an answer "open"
  int questions = 0;
  uint32_t lastSend = 0, asked = 0;
  blum::Position told = blum::SILENT;
  explicit Bench(uint32_t t0 = 0) : t(t0) { f.start(t); }
  void run(uint32_t ms) {
    for (uint32_t end = t + ms; (int32_t)(end - t) > 0; t += 100) {
      flap::Act a = f.tick(t, cfg);
      if (a == flap::ASK) { told = real; asked = t; questions++; }
      if (a == flap::ASK) f.onPosition(t, real, real == blum::OPEN ? 3 : (real == blum::CLOSED ? 1 : 7), cfg, 5, log);
      if (a == flap::SEND) {
        sends++;
        lastSend = t;
        if (told != blum::OPEN || t - asked > 1500) unsafeSends++;
        if (sendEnds != flap::NOT_SENT && sendEnds != flap::CALLED_OFF && closes) real = blum::CLOSED;
        f.onSent(t, sendEnds, log);
      }
    }
  }
  void press() { real = real == blum::OPEN ? blum::CLOSED : blum::OPEN; f.onPress(t, log); }
};

int main() {
  using namespace flap;
  {  // opened, forgotten, closed after 5 minutes and the warning
    Bench b;
    b.run(5000);
    CHECK(b.f.state == CLOSED);
    b.press();
    uint32_t opened = b.t;
    b.run(290000);
    CHECK(b.f.state == OPEN && b.sends == 0);
    b.run(30000);
    CHECK(b.sends == 1 && b.f.state == CLOSED && b.log.count(K_AUTOCLOSED) == 1);
    CHECK(b.lastSend - opened >= 305000 && b.lastSend - opened < 307000);
  }
  for (bool added : {false, true}) {   // open at the first answer: found so after a start, opened by the recorded press if just added
    Bench b;
    b.f.start(b.t, added);
    b.real = blum::OPEN;
    b.run(5000);
    CHECK(b.f.state == OPEN && b.log.count(K_OPENED) == 1 && b.log.last == (added ? 0 : 1));
  }
  {  // listening to two flaps: the lowest byte tells them apart, and the CRC covers the whole address
    const uint8_t left[3] = {0x20, 0x34, 0x57};
    blum::Recording r = blum::firstFlap();
    uint8_t a[blum::EAR], c[blum::EAR];
    blum::earRegister(r.link, a);
    blum::earRegister(left, c);
    CHECK(a[0] == 0xF3 && a[3] == 0xDD && a[0] != c[0]);
    CHECK(!blum::earsClash(r.link, left) && blum::earsClash(left, left));
    for (uint8_t pipe : {0x01, 0x03}) {
      uint8_t air[5], bits[48] = {0};
      blum::address(r.link, pipe, air);
      esb::encode(bits, sizeof bits, 0, air, 5, r.up, blum::LONG_LEN, 1, false);
      blum::Frame f;
      CHECK(blum::decodeEar(r.link, bits + blum::EAR, f) && f.len == blum::LONG_LEN && !memcmp(f.p, r.up, blum::LONG_LEN));
      CHECK(!blum::decodeEar(left, bits + blum::EAR, f));
      bits[blum::EAR] ^= 0x04;
      CHECK(!blum::decodeEar(r.link, bits + blum::EAR, f));
    }
  }
  {  // the same across the 49.7 day turn of millis()
    Bench b(0xFFFFFFFFu - 100000);
    b.run(5000);
    b.press();
    b.run(320000);
    CHECK(b.sends == 1 && b.f.state == CLOSED);
  }
  {  // closed by hand in time: nothing is sent
    Bench b;
    b.run(5000);
    b.press();
    b.run(200000);
    b.press();
    b.run(1200000);
    CHECK(b.sends == 0 && b.f.state == CLOSED);
  }
  {  // a press nobody heard: found open by the question, closed all the same
    Bench b;
    b.run(5000);
    b.real = blum::OPEN;
    b.run(60000 + 300000 + 25000);
    CHECK(b.sends == 1 && b.f.state == CLOSED);
  }
  {  // closed in silence just before the end: the last question sees it
    Bench b;
    b.run(5000);
    b.press();
    b.run(303000);
    CHECK(b.f.state == WARNING);
    b.real = blum::CLOSED;
    b.run(60000);
    CHECK(b.sends == 0 && b.f.state == CLOSED);
  }
  {  // the button gives the whole time again, also during the warning
    Bench b;
    b.run(5000);
    b.press();
    b.run(302000);
    CHECK(b.f.state == WARNING && b.f.keepOpen(b.t, b.log));
    b.run(295000);
    CHECK(b.sends == 0);
    b.run(20000);
    CHECK(b.sends == 1);
    CHECK(!b.f.keepOpen(b.t, b.log));   // closed: nothing to keep
  }
  {  // a press during the warning takes it back
    Bench b;
    b.run(5000);
    b.press();
    b.run(302000);
    CHECK(b.f.state == WARNING);
    b.press();
    b.run(600000);
    CHECK(b.sends == 0 && b.f.state == CLOSED);
  }
  {  // something in the way: one send, then the board waits for a person
    Bench b;
    b.closes = false;
    b.run(5000);
    b.press();
    b.run(3600000);
    CHECK(b.sends == 1 && b.f.state == BLOCKED && b.log.count(K_BLOCKED) == 1);
    b.press();                            // closed by the person
    b.closes = true;
    b.run(60000);
    CHECK(b.f.state == CLOSED);
    b.press();                            // and the next time it works again
    b.run(320000);
    CHECK(b.sends == 2 && b.f.state == CLOSED);
  }
  {  // never acknowledged: three tries a minute apart, then it stops
    Bench b;
    b.sendEnds = NOT_SENT;
    b.run(5000);
    b.press();
    b.run(3600000);
    CHECK(b.sends == 3 && b.f.state == BLOCKED);
  }
  {  // the acknowledgement was lost, the flap closed: not sent again
    Bench b;
    b.sendEnds = UNSURE;
    b.run(5000);
    b.press();
    b.run(3600000);
    CHECK(b.sends == 1 && b.f.state == CLOSED);
  }
  {  // no answer from the drive: never a send, reported once
    Bench b;
    b.run(5000);
    b.press();
    b.real = blum::SILENT;
    b.run(3600000);
    CHECK(b.sends == 0 && b.log.count(K_SILENT) == 1);
    CHECK(b.questions < 80 && b.f.trouble() == NO_ANSWER);   // one a minute
    b.real = blum::OPEN;
    b.run(400000);
    CHECK(b.log.count(K_ANSWERS) == 1 && b.sends == 1);
  }
  {  // a position that is neither open nor closed: never a send, reported once
    Bench b;
    b.run(5000);
    b.press();
    b.real = blum::ODD;
    b.run(3600000);
    CHECK(b.sends == 0 && b.log.count(K_ODD) == 1 && b.f.state == OPEN);
    CHECK(b.questions < 80 && b.f.trouble() == NO_SENSE);
    b.real = blum::CLOSED;
    b.run(70000);
    CHECK(b.f.trouble() == FINE);
  }
  {  // auto-close off, then on: the whole time from then on
    Bench b;
    b.cfg.autoClose = false;
    b.run(5000);
    b.press();
    b.run(7200000);
    CHECK(b.sends == 0 && b.f.state == OPEN && b.f.left(b.t, b.cfg) == -1);
    b.cfg.autoClose = true;
    b.f.recount(b.t);
    CHECK(b.f.left(b.t, b.cfg) == 300);
    b.run(299000);
    CHECK(b.sends == 0);
    b.run(12000);
    CHECK(b.sends == 1);
  }
  {  // "close now", auto-close off: with the warning, and only an open flap
    Bench b;
    b.cfg.autoClose = false;
    b.run(5000);
    CHECK(!b.f.closeNow(b.t));
    b.press();
    b.run(20000);
    CHECK(b.f.closeNow(b.t));
    b.run(4000);
    CHECK(b.f.state == WARNING && b.sends == 0);
    b.run(3000);
    CHECK(b.sends == 1);
  }
  {  // "close now" on a flap that is in fact closed
    Bench b;
    b.run(5000);
    b.press();
    b.run(20000);
    b.real = blum::CLOSED;
    CHECK(b.f.closeNow(b.t));
    b.run(20000);
    CHECK(b.sends == 0 && b.f.state == CLOSED);
  }
  {  // the press arrived, then the drive fell silent for an hour: not sent again
    Bench b;
    b.closes = false;
    b.run(5000);
    b.press();
    while (!b.sends) b.run(100);
    b.real = blum::SILENT;
    b.run(3600000);
    CHECK(b.sends == 1 && b.f.state == SENT);
    b.real = blum::OPEN;
    b.run(600000);
    CHECK(b.sends == 1 && b.f.state == BLOCKED);
  }
  {  // the same without an acknowledgement: three tries, then a person
    Bench b;
    b.closes = false;
    b.sendEnds = UNSURE;
    b.run(5000);
    b.press();
    for (int i = 0; i < 6; i++) {
      for (int k = 0; k < 9000 && b.f.state != SENT; k++) b.run(100);
      b.real = blum::SILENT;
      b.run(90000);
      b.real = blum::OPEN;
    }
    CHECK(b.sends == 3 && b.f.state == BLOCKED);
  }
  {  // the button while the flap closes, or just after a press: the whole time from then on
    Bench b;
    b.closes = false;
    b.sendEnds = UNSURE;
    b.run(5000);
    b.press();
    while (!b.sends) b.run(100);
    b.run(5000);
    CHECK(!b.f.keepOpen(b.t, b.log));
    b.run(295000);
    CHECK(b.sends == 1);
    Bench c;
    c.run(5000);
    c.press();
    c.run(6000);
    c.f.keepOpen(c.t, c.log);
    c.run(303000);
    CHECK(c.sends == 0 && c.f.state == WARNING);
  }
  {  // called off by the button at the last moment
    Bench b;
    b.sendEnds = CALLED_OFF;
    b.closes = false;
    b.run(5000);
    b.press();
    while (!b.sends) b.run(100);
    CHECK(b.f.state == WARNING && b.f.keepOpen(b.t, b.log) && b.log.count(K_NOT_SENT) == 0);
    b.run(299000);
    CHECK(b.sends == 1 && b.f.state == OPEN);
  }
  {  // "close now" to a silent drive is forgotten, and so when the settings change
    Bench b;
    b.cfg.autoClose = false;
    b.run(5000);
    b.press();
    b.run(20000);
    b.real = blum::SILENT;
    CHECK(b.f.closeNow(b.t));
    b.run(600000);
    b.real = blum::OPEN;
    b.run(600000);
    CHECK(b.sends == 0);
    CHECK(b.f.closeNow(b.t));
    b.f.recount(b.t);
    b.run(600000);
    CHECK(b.sends == 0);
  }
  {  // kept open for an hour, repeated every 30 s: then the whole time again
    Bench b;
    b.run(5000);
    b.press();
    b.run(303000);
    CHECK(b.f.state == WARNING);
    for (uint32_t left = 3600; left; left -= 30) {
      b.f.pause(b.t, left, b.log);
      CHECK(b.f.state == OPEN && b.f.left(b.t, b.cfg) == -1 && b.f.pausedS(b.t) == left);
      b.run(30000);
    }
    CHECK(b.sends == 0 && b.log.count(K_KEPT_OPEN) == 1 && b.f.pausedS(b.t) == 0);
    b.run(299000);
    CHECK(b.sends == 0 && b.f.state == OPEN);
    b.run(10000);
    CHECK(b.sends == 1);
  }
  {  // the hour runs down by itself, also over a flap that is closed and opened again
    Bench b(0xFFFFFFFFu - 1000000);   // and across the turn of millis()
    b.run(5000);
    b.f.pause(b.t, 3600, b.log);
    b.press();
    b.run(900000);
    b.press();
    b.run(60000);
    b.press();
    b.run(2640000 + 299000);
    CHECK(b.sends == 0 && b.f.state == OPEN && b.log.count(K_WARNING) == 0);
    b.run(10000);
    CHECK(b.sends == 1);
  }
  {  // ended early: the whole time from then on, and 0 again and again changes nothing
    Bench b;
    b.run(5000);
    b.press();
    b.f.pause(b.t, 3600, b.log);
    b.run(1200000);
    for (int i = 0; i < 9; i++) { b.f.pause(b.t, 0, b.log); b.run(33000); }
    CHECK(b.sends == 0 && b.f.state == OPEN);
    b.f.pause(b.t, 0, b.log);
    b.run(10000);
    CHECK(b.sends == 1);
  }
  {  // "close now" during the hour closes it; the hour set after "close now" calls it off
    Bench b;
    b.run(5000);
    b.press();
    b.run(20000);
    b.f.pause(b.t, 3600, b.log);
    CHECK(b.f.closeNow(b.t));
    b.run(1000);
    b.f.pause(b.t, 3599, b.log);
    CHECK(b.f.state == WARNING);
    b.run(20000);
    CHECK(b.sends == 1 && b.f.state == CLOSED && b.f.pausedS(b.t) > 3000);
    Bench c;
    c.run(5000);
    c.press();
    c.run(20000);
    CHECK(c.f.closeNow(c.t));
    c.run(1000);
    c.f.pause(c.t, 3600, c.log);
    c.run(3000000);
    CHECK(c.sends == 0 && c.f.state == OPEN);
  }
  {  // open for 60 days with auto-close off, past the turn of millis(): ages stay old, and it still closes
    Bench b;
    b.cfg.autoClose = false;
    b.run(5000);
    b.press();
    for (int day = 0; day < 60; day++) {
      b.run(60000);
      for (int m = 1; m < 1440; m++) {   // a minute at a time
        b.t += 60000;
        if (b.f.tick(b.t, b.cfg) == ASK) b.f.onPosition(b.t, blum::OPEN, 3, b.cfg, 5, b.log);
      }
      CHECK(b.f.state == OPEN && b.sends == 0);
      CHECK(day < 39 || b.t - b.f.sinceMs >= 39 * DAY_MS);
    }
    CHECK(b.f.closeNow(b.t));
    b.run(10000);
    CHECK(b.sends == 1 && b.f.state == SENT);
    b.run(20000);
    CHECK(b.f.state == CLOSED);
  }
  {  // Blum's limit: 9 moves in 10 minutes and the board rests
    Bench b;
    b.cfg.delayS = 60;
    b.run(5000);
    for (int i = 0; i < 9; i++) { b.press(); b.run(15000); }
    CHECK(b.f.state == OPEN);
    b.run(60000);
    CHECK(b.sends == 0 && b.log.count(K_RESTING) >= 1);
    b.run(600000);
    CHECK(b.sends == 1 && b.f.state == CLOSED);
  }
  {  // years of random events: never a send without a fresh "open"
    uint32_t seed = 7;
    auto rnd = [&]() { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; };
    Bench b;
    b.cfg.delayS = 60;
    int total = 0;
    for (int i = 0; i < 20000; i++) {
      switch (rnd() % 11) {
        case 0: b.press(); break;
        case 1: b.real = (blum::Position)(rnd() % 4); break;   // moved by hand, or trouble
        case 2: b.f.keepOpen(b.t, b.log); break;
        case 3: b.f.closeNow(b.t); break;
        case 4: b.sendEnds = (Outcome)(rnd() % 4); b.closes = rnd() % 4; break;
        case 5: b.f.recount(b.t); break;
        case 6: b.f.postpone(b.t, rnd() % 5000); break;
        case 7: b.f.pause(b.t, rnd() % 3 ? 0 : rnd() % 300, b.log); break;
        default: if (b.real == blum::SILENT || b.real == blum::ODD) b.real = blum::OPEN;
      }
      b.run(rnd() % 90000);
      total = b.f.moves(b.t);
      CHECK(total <= 12);
    }
    CHECK(b.sends > 100 && b.unsafeSends == 0);
  }

  // The drive's answers, as recorded on 28.12.2026.
  const uint8_t link[3] = {0x51, 0xA7, 0xF3};
  uint8_t raw = 0;
  const uint8_t open[] = {0xF3, 0xA7, 0x51, 0xB0, 0x02, 0x2A, 0x03}, closed[] = {0xF3, 0xA7, 0x51, 0xB0, 0x02, 0xA7, 0x01};
  const uint8_t other[] = {0xF4, 0xA7, 0x51, 0xB0, 0x02, 0xA7, 0x03}, odd[] = {0xF3, 0xA7, 0x51, 0xB0, 0x02, 0xA7, 0x02};
  CHECK(blum::position(link, open, 7, &raw) == blum::OPEN && raw == 3);
  CHECK(blum::position(link, closed, 7, &raw) == blum::CLOSED);
  CHECK(blum::position(link, other, 7, &raw) == blum::SILENT);   // another drive's
  CHECK(blum::position(link, odd, 7, &raw) == blum::ODD && raw == 2);
  CHECK(blum::position(link, open, 0, &raw) == blum::SILENT);
  // The switch's counter shows the presses nobody heard.
  blum::Presses p;
  uint8_t down[7] = {0xF4, 0xDC, 0x92, 0x0A, 0x02, 1, 0}, up[14] = {0xF4, 0xDC, 0x92, 0x0B, 0x02, 1, 0, 0, 0, 0, 0, 5, 0x10, 0};
  CHECK(p.note(blum::TYPE_DOWN, down, 1000) && !p.note(blum::TYPE_DOWN, down, 1010));
  CHECK(!p.note(blum::TYPE_UP, up, 1100) && !p.note(blum::TYPE_UP, up, 1110));
  up[11] = 8;
  CHECK(p.note(blum::TYPE_UP, up, 9000) && p.heard == 2 && p.missed == 2);
  {  // Two switches on one drive, each with its own counter, by turns and at the same time.
    blum::Presses q;
    uint8_t d[2][7] = {{1, 1, 1, 0x0A, 2, 7, 0}, {2, 2, 2, 0x0A, 2, 7, 0}}, u[2][14] = {{1, 1, 1, 0x0B, 2}, {2, 2, 2, 0x0B, 2}};
    u[0][11] = 10;
    u[1][11] = 60;
    uint32_t t = 0xFFFFF000u;   // across the turn of millis()
    for (int k = 0; k < 20; k++) {
      int w = k % 3 == 1;
      d[w][5]++, u[w][11]++;
      CHECK(q.note(blum::TYPE_DOWN, d[w], t += 5000) && !q.note(blum::TYPE_UP, u[w], t += 100));
    }
    CHECK(q.heard == 20 && q.missed == 0);
    d[1][5] = ++d[0][5];
    u[0][11]++, u[1][11]++;
    CHECK(q.note(blum::TYPE_DOWN, d[0], t += 5000) && q.note(blum::TYPE_DOWN, d[1], t += 5));
    CHECK(!q.note(blum::TYPE_UP, u[0], t += 100) && !q.note(blum::TYPE_UP, u[1], t += 5));
    CHECK(q.heard == 22 && q.missed == 0);
    // A seventh takes the place of the one that has been quiet the longest, the second stays known.
    for (uint8_t id = 3; id <= 7; id++) {
      uint8_t other[7] = {id, id, id, 0x0A, 2, 7, 0};
      if (id == 4) q.note(blum::TYPE_UP, (u[1][11]++, u[1]), t += 1000);
      CHECK(q.note(blum::TYPE_DOWN, other, t += 1000));
    }
    u[1][11] += 3;
    CHECK(q.note(blum::TYPE_UP, u[1], t += 1000) && q.missed == 2);
    u[0][11] += 3;
    CHECK(q.note(blum::TYPE_UP, u[0], t += 1000) && q.missed == 2);
  }
  // Wi-Fi channels against 2404 and 2452 MHz.
  CHECK(blum::wifiClash(1) && !blum::wifiClash(6) && blum::wifiClash(9) && blum::wifiClash(11) && !blum::wifiClash(13));

  std::printf("rules: %d checks, %d failed\n", checks, failures);
  return failures != 0;
}
