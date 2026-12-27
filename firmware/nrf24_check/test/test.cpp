// Computer-side test of esb.h (the sniffer's frame decoder), cabinet.h (the
// cabinet test's bookkeeping) and talk.h (the talk test's decoder and replay).
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "../cabinet.h"
#include "../esb.h"
#include "../talk.h"
#include "../repeat.h"

// A frame as exact listening captures it: the `width` bytes after the address.
static void exactCapture(const uint8_t addr[5], const uint8_t* pl, int len, int pid, int width, uint8_t* raw) {
  uint8_t air[48];
  esb::encode(air, sizeof air, 0, addr, 5, pl, len, pid, false);
  std::memcpy(raw, air + 5, width);
}

static talk::Heard heardFrame(uint32_t ms, uint8_t ch, const uint8_t* pl, int len, bool closePress, int step) {
  talk::Heard h;
  std::memset(&h, 0, sizeof h);
  uint8_t addr[5], raw[32];
  talk::addrFromId(talk::LINK_ID, 1, addr);
  exactCapture(addr, pl, len, 1, talk::WIDTH, raw);
  talk::decodeExact(addr, raw, talk::WIDTH, h);
  h.ms = ms;
  h.ch = ch;
  h.closePress = closePress;
  h.prompt = 0;
  h.step = (int8_t)step;
  return h;
}

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); failures++; } } while (0)

int main() {
  // CRC-16/CCITT-FALSE check value: "123456789" gives 0x29B1.
  const uint8_t check[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
  CHECK(esb::crc16(check, 0, 72) == 0x29B1);

  // A Blum-like frame: address DD + 3 ID bytes + pipe byte, 13-byte payload.
  const uint8_t addr[5] = {0xDD, 0x42, 0x72, 0xFC, 0x02};
  const uint8_t pl[13] = {0xFC, 0x72, 0x42, 0x00, 0x01, 0x26, 0x00, 0x91, 0xDD, 0xCE, 0xAB, 0xBA, 0x01};
  for (int shift = 0; shift <= 8; shift++) {
    for (int noAck = 0; noAck <= 1; noAck++) {
      uint8_t raw[32];
      int n = esb::encode(raw, sizeof raw, shift, addr, 5, pl, 13, 2, noAck);
      CHECK(n == 40 + 9 + 104 + 16);
      esb::Frame f;
      CHECK(esb::decode(raw, 32, f, 5, 8, 0xDD));
      CHECK(f.shift == shift);
      CHECK(f.len == 13 && f.pid == 2 && f.noAck == (bool)noAck);
      CHECK(std::memcmp(f.addr, addr, 5) == 0 && std::memcmp(f.payload, pl, 13) == 0);
      // One flipped payload bit must break the CRC.
      raw[(shift + 60) / 8] ^= (uint8_t)(0x80 >> ((shift + 60) % 8));
      CHECK(!esb::decode(raw, 32, f, 5, 8, 0xDD));
    }
  }

  // Pipe 1 of the sniffer matches "AA DD" on air, so its capture starts at the
  // second address byte; the sketch puts DD back in front before decoding.
  {
    uint8_t air[40];
    esb::encode(air, sizeof air, 0, addr, 5, pl, 13, 1, false);
    uint8_t buf[33];
    buf[0] = 0xDD;
    std::memcpy(buf + 1, air + 1, 32);
    esb::Frame f;
    CHECK(esb::decode(buf, 33, f, 5, 0, 0xDD));
    CHECK(f.len == 13 && std::memcmp(f.payload, pl, 13) == 0);
  }

  // A 3-byte address (what the self-test listens on) and an empty ACK frame.
  {
    uint8_t raw[32];
    esb::encode(raw, sizeof raw, 0, addr, 3, pl, 0, 1, false);
    esb::Frame f;
    CHECK(esb::decode(raw, 32, f, 3, 0));
    CHECK(f.len == 0 && f.pid == 1 && !f.noAck);
  }

  // The first-byte filter rejects other addresses.
  {
    const uint8_t other[5] = {0xE7, 0xE7, 0xE7, 0xE7, 0xE7};
    uint8_t raw[32];
    esb::encode(raw, sizeof raw, 0, other, 5, pl, 4, 0, false);
    esb::Frame f;
    CHECK(!esb::decode(raw, 32, f, 5, 8, 0xDD));
    CHECK(esb::decode(raw, 32, f, 5, 8, -1));
  }

  // Random noise: CRC false positives. With the 0xDD filter about none; with
  // any address and 17 bit offsets (pipes 0 and 2 of the sniffer) about one in
  // 10 000 captures, which is why such addresses must come back to count.
  {
    std::srand(1);
    int hitsDD = 0, hitsAny = 0;
    cab::AddrBook book;
    book.clear();
    for (int i = 0; i < 200000; i++) {
      uint8_t raw[32];
      for (auto& b : raw) b = (uint8_t)std::rand();
      esb::Frame f;
      if (esb::decode(raw, 32, f, 5, 8, 0xDD)) hitsDD++;
      if (esb::decode(raw, 32, f, 5, 16, -1)) {
        hitsAny++;
        book.note(f.addr, -1);   // away from any prompt
      }
    }
    std::printf("noise false positives in 200000 captures: %d with DD, %d with any address (%d repeated)\n", hitsDD,
                hitsAny, book.repeated());
    CHECK(hitsDD <= 2);
    CHECK(hitsAny < 60);
    CHECK(book.repeated() == 0);
    // A real transmitter: the same address after two different presses.
    const uint8_t a1[5] = {0x12, 0x34, 0x56, 0x78, 0x9A};
    int slot = book.note(a1, 3);
    book.note(a1, 3);
    CHECK(book.windows(slot) == 1 && book.repeated() == 0);   // twice after one press is not enough
    book.note(a1, 4);
    CHECK(book.windows(slot) == 2 && book.repeated() == 1 && book.best() == slot);
    const uint8_t noise[5] = {0x55, 0xAA, 0x55, 0x00, 0xFF};
    CHECK(cab::plainAddress(noise) && !cab::plainAddress(a1));
  }

  // cabinet.h: prompt windows, the detector verdict, the channel choice.
  {
    const uint16_t prompts[2] = {6, 24};
    CHECK(cab::nearPrompt(4999, prompts, 2) == -1);
    CHECK(cab::nearPrompt(5000, prompts, 2) == 0);
    CHECK(cab::nearPrompt(12000, prompts, 2) == 0);
    CHECK(cab::nearPrompt(12001, prompts, 2) == -1);
    CHECK(cab::nearPrompt(23500, prompts, 2) == 1);
    CHECK(cab::channelIndex(52) == 2 && cab::channelIndex(5) == -1);

    // Window verdicts, with background shaped like the board's first run at
    // home: mostly 0-3 events per window, now and then one burst of 20-35.
    int8_t slotPrompt[160];
    for (int t = 0; t < 160; t++) slotPrompt[t] = (int8_t)cab::nearPrompt(t * 250 + 125, prompts, 2);
    uint16_t counts[160];
    std::srand(7);
    for (auto& c : counts) c = (uint16_t)(std::rand() % 4);
    cab::WindowVerdict v = cab::windowSignal(counts, slotPrompt, 160, 0);
    CHECK(v.windows == 28 && !v.signal);
    counts[30] = 27;                          // one burst near press 1, as on ch 52 in that run
    counts[100] = 11; counts[101] = 34; counts[102] = 10;   // three busy windows near press 2
    CHECK(!cab::windowSignal(counts, slotPrompt, 160, 0).signal);
    CHECK(!cab::windowSignal(counts, slotPrompt, 160, 1).signal);
    for (int t = 26; t < 36; t++) counts[t] = 9;   // 2.5 s of steady activity after press 1
    v = cab::windowSignal(counts, slotPrompt, 160, 0);
    CHECK(v.signal && v.busy >= 10);
    CHECK(cab::binomialTail(28, 0, 0.05) == 1.0);
    CHECK(cab::binomialTail(28, 4, 0.05) > 0.04 && cab::binomialTail(28, 4, 0.05) < 0.06);

    int detector[3] = {0, 0, 0};
    cab::StepStats s;
    s.clear();
    CHECK(cab::bestChannel(s, detector, 2, 0) == 0);         // nothing anywhere: the fallback
    s.near[1][2].other = 3;
    CHECK(cab::bestChannel(s, detector, 2, 0) == 2);         // repeated other-address frames on ch 52
    s.near[0][1].blum = 1;
    CHECK(cab::bestChannel(s, detector, 2, 0) == 1);         // a Blum frame beats them
    s.clear();
    detector[2] = 2;
    CHECK(cab::bestChannel(s, detector, 2, 0) == 2);         // only the detector points at ch 52
  }

  // talk.h: addresses, as recorded at the cabinet on 2026-12-26 (r007.log).
  {
    uint8_t a[5], reg[5], extra[5];
    talk::addrFromId(talk::LINK_ID, 1, a);
    const uint8_t link01[5] = {0xDD, 0x51, 0xA7, 0xF3, 0x01};
    CHECK(std::memcmp(a, link01, 5) == 0);
    talk::toRegister(a, reg);
    CHECK(reg[0] == 0x01 && reg[4] == 0xDD);
    talk::addrFromId(talk::SWITCH_ID, 1, extra);
    talk::pipeAddr(extra, 0, a);
    CHECK(a[0] == 0xDD && a[1] == 0x92 && a[2] == 0xDC && a[3] == 0xF4 && a[4] == 0x01);
    talk::pipeAddr(extra, 3, a);
    CHECK(std::memcmp(a, link01, 4) == 0 && a[4] == 0x00);
    talk::pipeAddr(extra, 5, a);
    CHECK(a[4] == 0x04);
  }

  // talk.h: exact decoding of the recorded frames at the capture width.
  {
    uint8_t link[5], raw[32];
    talk::addrFromId(talk::LINK_ID, 1, link);
    const uint8_t s7[7] = {0xF4, 0xDC, 0x92, 0x0A, 0x02, 0x7E, 0x00};
    const uint8_t s14[14] = {0xF4, 0xDC, 0x92, 0x0B, 0x02, 0xE9, 0x00, 0x8C, 0x00, 0xFC, 0x0B, 0x48, 0x10, 0x00};
    talk::Heard h;
    exactCapture(link, s7, 7, 1, talk::WIDTH, raw);
    CHECK(talk::decodeExact(link, raw, talk::WIDTH, h) == talk::WHOLE);
    CHECK(h.full && h.len == 7 && h.n == 7 && h.pid == 1 && !h.noAck && std::memcmp(h.payload, s7, 7) == 0);
    CHECK(talk::kindOf(h) == talk::K_SWITCH && talk::switchType(h) == 0x0A);
    exactCapture(link, s14, 14, 2, talk::WIDTH, raw);
    CHECK(talk::decodeExact(link, raw, talk::WIDTH, h) == talk::WHOLE);
    CHECK(h.len == 14 && h.pid == 2 && std::memcmp(h.payload, s14, 14) == 0 && talk::switchType(h) == 0x0B);
    // 18 bytes is the least that holds the 14-byte frame whole.
    exactCapture(link, s14, 14, 2, 17, raw);
    CHECK(talk::decodeExact(link, raw, 17, h) == talk::CUT);
    exactCapture(link, s14, 14, 2, 11, raw);
    CHECK(talk::decodeExact(link, raw, 11, h) == talk::CUT && h.n == 9 && !h.full && h.len == 14);
    CHECK(std::memcmp(h.payload, s14, 9) == 0 && talk::switchType(h) == 0x0B);
    exactCapture(link, nullptr, 0, 2, talk::WIDTH, raw);   // the drive's empty acknowledgement
    CHECK(talk::decodeExact(link, raw, talk::WIDTH, h) == talk::WHOLE && h.len == 0 && talk::kindOf(h) == talk::K_EMPTY);
    exactCapture(link, s7, 7, 1, talk::WIDTH, raw);
    raw[3] ^= 0x10;                                        // one bit off: the CRC catches it
    CHECK(talk::decodeExact(link, raw, talk::WIDTH, h) == talk::NOT_A_FRAME);
    const uint8_t drive[13] = {0xFC, 0x72, 0x42, 0x00, 0x01, 0x26, 0x00, 0x91, 0xDD, 0xCE, 0xAB, 0xBA, 0x01};
    exactCapture(link, drive, 13, 0, talk::WIDTH, raw);
    CHECK(talk::decodeExact(link, raw, talk::WIDTH, h) == talk::WHOLE && talk::kindOf(h) == talk::K_DRIVE &&
          talk::switchType(h) == -1);
  }

  // talk.h: which recorded frames the replay sends.
  {
    const uint8_t o7[7] = {0xF4, 0xDC, 0x92, 0x0A, 0x02, 0x7E, 0x00};
    const uint8_t o14[14] = {0xF4, 0xDC, 0x92, 0x0B, 0x02, 0xE9, 0x00, 0x8C, 0x00, 0xFC, 0x0B, 0x48, 0x10, 0x00};
    const uint8_t c7[7] = {0xF4, 0xDC, 0x92, 0x0A, 0x02, 0x52, 0x00};
    const uint8_t c14[14] = {0xF4, 0xDC, 0x92, 0x0B, 0x02, 0x8A, 0x00, 0x8C, 0x00, 0xFC, 0x0B, 0x48, 0x01, 0x00};
    talk::Heard hs[8];
    int n = 0;
    hs[n++] = heardFrame(1000, 4, o7, 7, false, 1);
    hs[n++] = heardFrame(1092, 4, o14, 14, false, 1);
    CHECK(!talk::planReplay(hs, n).ok);                 // only an open press: nothing to replay
    hs[n++] = heardFrame(15000, 4, c7, 7, true, 1);
    hs[n++] = heardFrame(15000, 4, nullptr, 0, true, 1);
    hs[n++] = heardFrame(15090, 4, c14, 14, true, 1);
    talk::Replay r = talk::planReplay(hs, n);
    CHECK(r.ok && r.withShort && r.ch == 4 && r.gapMs == 90 && r.fromStep == 1);
    CHECK(r.shortLen == 7 && std::memcmp(r.shortP, c7, 7) == 0 && r.longLen == 14 && std::memcmp(r.longP, c14, 14) == 0);
    CHECK(r.addr[0] == 0xDD && r.addr[4] == 0x01);
    // A later close press on channel 52 whose 7-byte frame was heard on
    // another channel only: its 14-byte frame goes alone... unless an earlier
    // pair exists, which wins.
    hs[n++] = heardFrame(40000, 52, c7, 7, true, 2);
    hs[n - 1].ch = 4;
    hs[n++] = heardFrame(40080, 52, c14, 14, true, 2);
    r = talk::planReplay(hs, n);
    CHECK(r.ok && r.withShort && r.ch == 4 && r.fromStep == 1);
    talk::Heard alone[1] = {heardFrame(5000, 52, c14, 14, true, 3)};
    r = talk::planReplay(alone, 1);
    CHECK(r.ok && !r.withShort && r.ch == 52 && r.longLen == 14);
    alone[0].full = false;                               // a cut frame is never replayed
    CHECK(!talk::planReplay(alone, 1).ok);
    talk::Heard gap[2] = {heardFrame(0, 4, c7, 7, true, 1), heardFrame(5, 4, c14, 14, true, 1)};
    CHECK(talk::planReplay(gap, 2).gapMs == 20);         // gaps are kept between 20 and 200 ms
  }

  // repeat.h: presses heard and missed, from the frames recorded on 27.12.2026.
  {
    auto s7 = [](uint32_t ms, uint8_t b5) {
      const uint8_t p[7] = {0xF4, 0xDC, 0x92, 0x0A, 0x02, b5, 0x00};
      return heardFrame(ms, 4, p, 7, false, 1);
    };
    auto s14 = [](uint32_t ms, uint8_t b5, uint8_t count) {
      const uint8_t p[14] = {0xF4, 0xDC, 0x92, 0x0B, 0x02, b5, 0x00, 0xDC, 0x00, 0xFC, 0x0B, count, 0x10, 0x00};
      return heardFrame(ms, 4, p, 14, false, 1);
    };
    rep::PressCounter c;
    c.clear();
    CHECK(c.note(s7(1000, 0x86)) && !c.note(s14(1090, 0xCE, 0x56)));     // whole
    CHECK(!c.note(s14(1092, 0xCE, 0x56)) && !c.note(s7(1093, 0x86)));     // the same frames again
    CHECK(c.heard == 1 && c.whole == 1 && c.missed == 0);
    CHECK(c.note(s7(9000, 0xC6)) && !c.note(s14(9170, 0x86, 0x59)));      // 57 and 58 not heard
    CHECK(c.heard == 2 && c.missed == 2);
    CHECK(c.note(s14(20000, 0x0A, 0x5A)));                                // the 14-byte frame alone
    CHECK(c.note(s7(30000, 0x0D)));                                       // the 7-byte frame alone (5B)
    CHECK(c.note(s14(50000, 0x11, 0x5C)));                                // so nothing missed before 5C
    CHECK(c.heard == 5 && c.whole == 2 && c.longOnly == 2 && c.shortOnly() == 1 && c.missed == 2);
    CHECK(c.note(s14(60000, 0x12, 0x02)) && c.jumps == 1 && c.missed == 2);   // a new battery
    c.clear();
    c.note(s14(0, 1, 0xFF));
    c.note(s14(9000, 2, 0x01));                                           // over the end of the byte: 00 missed
    CHECK(c.missed == 1 && c.jumps == 0);
    talk::Heard h = s14(0, 1, 0x59);
    CHECK(rep::heldMs(h.payload) == 220 && rep::batteryMv(h.payload) == 3068);

    talk::Replay r = rep::recordedClose();
    CHECK(r.ok && r.shortLen == 7 && r.longLen == 14 && r.longP[11] == 0x59 && r.addr[0] == 0xDD && r.addr[4] == 0x01);
    talk::Heard open[2] = {s7(1000, 0x86), s14(1090, 0xCE, 0x56)};
    CHECK(!talk::planReplay(open, 2).ok && talk::planReplay(open, 2, true).ok);   // open presses only when asked

    int moves = 0;
    for (auto& rd : rep::ROUNDS) moves += rd.n;
    CHECK(moves <= 10);

    rep::Sample s[4];
    std::memset(s, 0, sizeof s);
    for (int i = 0; i < 4; i++) { s[i].open = i & 1; s[i].len = 7; s[i].p[6] = i & 1 ? 0x10 : 0x01; s[i].p[2] = (uint8_t)i; }
    CHECK(rep::stateByte(s, 4) == 6 && rep::stateByte(s, 3) == rep::SB_TOO_FEW);
    s[3].p[6] = 0x01;
    CHECK(rep::stateByte(s, 4) == rep::SB_NONE);
  }

  if (failures) { std::fprintf(stderr, "%d failure(s)\n", failures); return 1; }
  // Why a send did not finish, from the register image.
  {
    uint8_t g[talk::REG_IMAGE_LEN];
    auto image = [&](uint8_t config, uint8_t status, uint8_t fifo, uint8_t observe) {
      memset(g, 0, sizeof g);
      g[talk::REG_CONFIG] = config;
      g[talk::REG_SETUP_AW] = 3;
      g[talk::REG_STATUS] = status;
      g[talk::REG_FIFO_STATUS] = fifo;
      g[talk::REG_OBSERVE_TX] = observe;
    };
    memset(g, 0xFF, sizeof g);
    CHECK(talk::classifyTxFault(g) == talk::TXF_NO_ANSWER);
    memset(g, 0, sizeof g);
    CHECK(talk::classifyTxFault(g) == talk::TXF_ZEROS);
    image(0x08, 0x0E, 0x11, 0);   // reset values
    CHECK(talk::classifyTxFault(g) == talk::TXF_RESTARTED);
    image(0x7C, 0x0E, 0x01, 0);
    CHECK(talk::classifyTxFault(g) == talk::TXF_POWERED_DOWN);
    image(0x7E, 0x0E, 0x01, 0);   // set up, powered, frame waiting, no retransmission yet
    CHECK(talk::classifyTxFault(g) == talk::TXF_NOT_SENT);
    image(0x7E, 0x0E, 0x01, 3);
    CHECK(talk::classifyTxFault(g) == talk::TXF_STUCK);
    image(0x7E, 0x1E, 0x11, 5);   // MAX_RT set: it did finish
    CHECK(talk::classifyTxFault(g) == talk::TXF_LATE);
    image(0x7E, 0x0E, 0x11, 0);
    CHECK(talk::classifyTxFault(g) == talk::TXF_OTHER);
    CHECK(strstr(talk::txFaultName(talk::TXF_RESTARTED), "RESTARTED") != nullptr);
  }

  std::puts("esb, cabinet, talk and repeat: passed");
  return 0;
}
