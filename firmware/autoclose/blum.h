// What the board knows about Blum's radio: addresses, the switch's two frames,
// the drive's answer about the flap's position. All of it measured at the
// cabinet, see research/cabinet and firmware/nrf24_check/README.md.
//
// No Arduino dependency: test/test.cpp builds this on a computer.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "esb.h"

namespace blum {

static const uint8_t CHANNELS[3] = {4, 52, 10};   // in the order they are tried

// A drive's address on air is DD, its three link bytes, then a pipe number:
// 01 takes the switch's messages, 02 answers with the flap's position.
static const uint8_t PIPE_PRESS = 0x01, PIPE_STATE = 0x02;
static const int LINK = 3;

inline void address(const uint8_t link[LINK], uint8_t pipe, uint8_t out[5]) {
  out[0] = 0xDD;
  memcpy(out + 1, link, LINK);
  out[4] = pipe;
}
// RF24 takes an address in the reverse of the order it goes on air.
inline void toRegister(const uint8_t air[5], uint8_t reg[5]) {
  for (int i = 0; i < 5; i++) reg[i] = air[4 - i];
}

// One press of a switch: 7 bytes when the button goes down, 14 when it comes
// up, and the time between them.
static const int SHORT_LEN = 7, LONG_LEN = 14;
static const uint8_t TYPE_DOWN = 0x0A, TYPE_UP = 0x0B;
struct Recording {
  uint8_t link[LINK];
  uint8_t down[SHORT_LEN];
  uint8_t up[LONG_LEN];
  uint16_t gapMs;
};

// The press recorded on 27.12.2026 (research/cabinet/2026-12-27-r012.log),
// which moved the flap 6 times out of 6 on 27 and 28.12.2026.
inline Recording firstFlap() {
  Recording r = {{0x51, 0xA7, 0xF3},
                 {0xF4, 0xDC, 0x92, 0x0A, 0x02, 0xC6, 0x00},
                 {0xF4, 0xDC, 0x92, 0x0B, 0x02, 0x86, 0x00, 0xDC, 0x00, 0xFC, 0x0B, 0x59, 0x10, 0x00},
                 171};
  return r;
}

// A flap is known by its drive's link bytes, as text: "51A7F3".
inline void idText(const uint8_t link[LINK], char out[7]) { snprintf(out, 7, "%02X%02X%02X", link[0], link[1], link[2]); }

struct Frame {
  uint8_t len;
  uint8_t p[32];
};

// Exact listening: the chip matched the whole address and hands over the
// `width` bytes after it. False unless the frame is whole and its CRC right.
static const uint8_t WIDTH = 18;
inline bool decodeExact(const uint8_t addr[5], const uint8_t* raw, int width, Frame& f) {
  uint8_t buf[37];
  if (width < 4 || width > 32) return false;
  memcpy(buf, addr, 5);
  memcpy(buf + 5, raw, (size_t)width);
  esb::Frame e;
  if (!esb::decode(buf, 5 + width, e, 5, 0, 0xDD)) return false;
  f.len = e.len;
  memcpy(f.p, e.payload, 32);
  return true;
}

// Listening to two switches at once. The chip needs the byte that comes last on
// air to differ between its pipes ("The LSByte must be unique for all six
// pipes", nRF24L01+ product specification, 7.6), and every press address ends
// in 01: with both, pipe 0 hears nothing. So the chip compares the first four
// bytes only, whose last one is the drive's own, and hands over the fifth as the
// first byte of what follows. Every switch heard so far had 01 there; one with
// another number would be just as welcome.
static const uint8_t EAR = 4, EAR_WIDTH = WIDTH + 1;
inline void earRegister(const uint8_t link[LINK], uint8_t reg[EAR]) {
  uint8_t air[5];
  address(link, PIPE_PRESS, air);
  for (int i = 0; i < EAR; i++) reg[i] = air[EAR - 1 - i];
}
inline bool earsClash(const uint8_t a[LINK], const uint8_t b[LINK]) { return a[LINK - 1] == b[LINK - 1]; }
inline bool decodeEar(const uint8_t link[LINK], const uint8_t* raw, Frame& f) {
  uint8_t air[5];
  address(link, raw[0], air);
  return decodeExact(air, raw + 1, WIDTH, f);
}

// TYPE_DOWN or TYPE_UP for a switch's frame, else -1.
inline int pressType(const uint8_t* p, int len) {
  if (len != SHORT_LEN && len != LONG_LEN) return -1;
  if (p[4] != 0x02) return -1;
  if (p[3] == TYPE_DOWN && len == SHORT_LEN) return TYPE_DOWN;
  if (p[3] == TYPE_UP && len == LONG_LEN) return TYPE_UP;
  return -1;
}

// The drive's answer on pipe 02: its link bytes in reverse, B0 02, a byte that
// varies, then the position. 03 open and 01 closed in 14 of 14 readings. Any
// other value is reported as odd: 02 and 00 came up at the cabinets, probably
// from a flap on the move.
enum Position : uint8_t { SILENT, OPEN, CLOSED, ODD };
inline Position position(const uint8_t link[LINK], const uint8_t* ack, int len, uint8_t* raw) {
  *raw = 0;
  if (len < 7 || ack[0] != link[2] || ack[1] != link[1] || ack[2] != link[0]) return SILENT;
  *raw = ack[6];
  return ack[6] == 0x03 ? OPEN : (ack[6] == 0x01 ? CLOSED : ODD);
}

// Groups the frames into presses, and counts the presses nobody heard from the
// jumps of the switch's own counter (byte 11 of the long frame). A flap has a
// switch on either side, and Blum lets a drive have six. They all send to the
// drive's address, each with its own ID in front (bytes 0 to 2) and its own
// counter, so each is followed on its own.
inline bool sameSwitch(const uint8_t* a, const uint8_t* b) { return !memcmp(a, b, 3); }
struct Presses {
  static const int SWITCHES = 6;
  struct Switch {
    uint8_t id[3] = {0, 0, 0};
    bool used = false, haveCount = false, haveDown = false, waitUp = false;
    uint8_t lastCount = 0, lastDown5 = 0;
    uint16_t downOnly = 0;   // since lastCount: heard by their short frame only
    uint32_t downMs = 0, heardMs = 0;
  };
  uint32_t heard = 0, missed = 0;
  Switch switches[SWITCHES];

  // The switch that sent p; a new one takes a free place, or that of the one
  // that has been quiet the longest.
  Switch& sender(const uint8_t* p, uint32_t ms) {
    Switch* place = &switches[0];
    for (Switch& w : switches) {
      if (w.used && sameSwitch(w.id, p)) return w;
      if (place->used && (!w.used || ms - w.heardMs > ms - place->heardMs)) place = &w;
    }
    *place = Switch();
    place->used = true;
    memcpy(place->id, p, 3);
    return *place;
  }

  // Returns true for the first frame heard of a new press.
  bool note(int type, const uint8_t* p, uint32_t ms) {
    if (type != TYPE_DOWN && type != TYPE_UP) return false;
    Switch& w = sender(p, ms);
    w.heardMs = ms;
    if (type == TYPE_DOWN) {
      if (w.haveDown && p[5] == w.lastDown5 && ms - w.downMs < 3000) return false;   // the same frame again
      w.haveDown = w.waitUp = true;
      w.lastDown5 = p[5];
      w.downMs = ms;
      heard++;
      w.downOnly++;
      return true;
    }
    uint8_t c = p[11];
    if (w.haveCount && c == w.lastCount) return false;
    bool joined = w.waitUp && ms - w.downMs <= 10000;
    w.waitUp = false;
    if (joined) w.downOnly--;
    else heard++;
    if (w.haveCount) {
      uint8_t skipped = (uint8_t)(c - w.lastCount - 1);
      // A jump of more than 100 is a new battery in the switch, not misses.
      if (skipped <= 100 && skipped > w.downOnly) missed += (uint32_t)(skipped - w.downOnly);
    }
    w.haveCount = true;
    w.lastCount = c;
    w.downOnly = 0;
    return !joined;
  }
};

// 20 MHz Wi-Fi channels reach 10 MHz either side. True if one touches the two
// frequencies the board uses, 2404 and 2452 MHz.
inline bool wifiClash(int ch) {
  if (ch < 1 || ch > 13) return false;
  int mid = 2407 + 5 * ch;
  auto near = [&](int f) { return (mid > f ? mid - f : f - mid) <= 11; };
  return near(2404) || near(2452);
}

}  // namespace blum
