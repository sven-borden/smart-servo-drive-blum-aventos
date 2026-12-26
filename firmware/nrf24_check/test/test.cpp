// Computer-side test of esb.h (the sniffer's frame decoder) and cabinet.h
// (the cabinet test's bookkeeping).
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "../cabinet.h"
#include "../esb.h"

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

  if (failures) { std::fprintf(stderr, "%d failure(s)\n", failures); return 1; }
  std::puts("esb and cabinet: passed");
  return 0;
}
