// Computer-side test of esb.h, the frame decoder the sniffer uses.
#include <cstdio>
#include <cstdlib>
#include <cstring>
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

  // Random noise: count CRC false positives with the 0xDD filter (expected ~0).
  {
    std::srand(1);
    int hits = 0;
    for (int i = 0; i < 200000; i++) {
      uint8_t raw[32];
      for (auto& b : raw) b = (uint8_t)std::rand();
      esb::Frame f;
      if (esb::decode(raw, 32, f, 5, 8, 0xDD)) hits++;
    }
    std::printf("noise false positives: %d in 200000 captures\n", hits);
    CHECK(hits <= 2);
  }

  if (failures) { std::fprintf(stderr, "%d failure(s)\n", failures); return 1; }
  std::puts("esb: passed");
  return 0;
}
