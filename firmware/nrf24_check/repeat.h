// Bookkeeping for the repeat test and for counting presses: which message is
// sent again, what each round does, which switch presses were heard or missed,
// and whether the drive's answer shows the flap's position.
//
// No Arduino dependency: test/test.cpp builds this on a computer.
#pragma once
#include <stdint.h>
#include <string.h>
#include "talk.h"

namespace rep {

// The close press recorded on 27.12.2026 (r012.log, step 3, press counter 59),
// which closed the flap when it was replayed that day. The repeat test sends
// this same message every time, as the final device would.
inline talk::Replay recordedClose() {
  static const uint8_t S7[7] = {0xF4, 0xDC, 0x92, 0x0A, 0x02, 0xC6, 0x00};
  static const uint8_t S14[14] = {0xF4, 0xDC, 0x92, 0x0B, 0x02, 0x86, 0x00, 0xDC, 0x00, 0xFC, 0x0B, 0x59, 0x10, 0x00};
  talk::Replay r;
  memset(&r, 0, sizeof r);
  r.ok = r.withShort = true;
  r.ch = 4;
  talk::addrFromId(talk::LINK_ID, 0x01, r.addr);
  r.shortLen = sizeof S7;
  r.longLen = sizeof S14;
  memcpy(r.shortP, S7, sizeof S7);
  memcpy(r.longP, S14, sizeof S14);
  r.gapMs = 171;
  r.fromStep = -1;
  return r;
}

// A round is a list of legs. The user presses the switch in the first two
// kinds; the board sends in the others, each time only once the user confirms.
enum LegKind : uint8_t {
  LEG_OPEN,         // the user opens the flap with the switch
  LEG_CLOSE,        // the user closes it with the switch
  LEG_SEND,         // the board sends with the flap open: does it close?
  LEG_SEND_CLOSED,  // the board sends with the flap closed: does it open?
  LEG_SEND_AGAIN    // only if that opened it: the same message twice running
};
inline bool sendLeg(uint8_t k) { return k >= LEG_SEND; }

static const int N_ROUNDS = 4;
static const int MAX_LEGS = 4;
struct RoundDef {
  uint8_t n;
  uint8_t legs[MAX_LEGS];
};
// At most 10 flap moves in all, Blum's limit for the drive in 10 minutes:
// 2 + 2 + 4 + 2.
static const RoundDef ROUNDS[N_ROUNDS] = {
    {2, {LEG_OPEN, LEG_SEND, 0, 0}},
    {2, {LEG_OPEN, LEG_SEND, 0, 0}},
    {4, {LEG_OPEN, LEG_CLOSE, LEG_SEND_CLOSED, LEG_SEND_AGAIN}},
    {2, {LEG_OPEN, LEG_SEND, 0, 0}},
};

enum { MOVED_UNSAID = -1, MOVED_NO = 0, MOVED_YES = 1, MOVED_BACK = 2 };

// One message the board sent, and what came of it.
struct Sent {
  uint8_t round, kind;    // round from 1, LegKind
  uint8_t count;          // the message's press counter (byte 11)
  bool fresh;             // a press heard in this test, not the one of 27.12.2026
  bool acked7, acked14, fault;
  uint8_t ch;             // channel of the 14-byte frame
  uint16_t tries;         // times the 14-byte frame was handed to the module
  // The user's answer. MOVED_BACK: the message arrived twice (an
  // acknowledgement got lost and the board sent again) and a drive that
  // toggles moved the flap there and back.
  int8_t moved;
  bool refused() const { return moved == MOVED_NO && acked14; }
};

// The switch's frames, as decoded from the recordings of 26 and 27.12.2026:
// a 7-byte frame when the button goes down, a 14-byte one when it comes up.
// In the 14-byte frame, bytes 7-8 look like the time held in ms, 9-10 like the
// battery in mV (both low byte first), and byte 11 goes up by one per press.
inline uint16_t heldMs(const uint8_t* p) { return (uint16_t)(p[7] | p[8] << 8); }
inline uint16_t batteryMv(const uint8_t* p) { return (uint16_t)(p[9] | p[10] << 8); }

// Groups the switch's frames into presses, and finds the presses nobody heard
// from the jumps of byte 11. A press of which only the 7-byte frame was heard
// has no counter of its own, but explains one step of the next jump.
struct PressCounter {
  uint16_t heard;      // presses with at least one frame
  uint16_t whole;      // both frames
  uint16_t longOnly;   // the 14-byte frame alone
  uint16_t missed;     // presses with no frame at all, from byte 11
  uint16_t jumps;      // byte 11 moved by more than 100: a new battery, not misses
  bool haveCount, pending;
  uint8_t lastCount, lastShort5;
  uint16_t unexplained;   // presses since lastCount heard by their 7-byte frame only
  uint32_t shortMs;
  bool haveShort;

  void clear() { memset(this, 0, sizeof *this); }
  uint16_t shortOnly() const { return (uint16_t)(heard - whole - longOnly); }

  // Returns true if this frame is the first one heard of a new press.
  bool note(const talk::Heard& h) {
    int type = talk::switchType(h);
    if (!h.full) return false;
    if (type == 0x0A && h.len == 7) {
      // The same frame again (a retransmission) keeps its byte 5.
      if (haveShort && h.payload[5] == lastShort5 && h.ms - shortMs < 3000) return false;
      haveShort = pending = true;
      lastShort5 = h.payload[5];
      shortMs = h.ms;
      heard++;
      unexplained++;
      return true;
    }
    if (type != 0x0B || h.len != 14) return false;
    uint8_t c = h.payload[11];
    if (haveCount && c == lastCount) return false;
    bool joined = pending && h.ms - shortMs <= 5000;
    pending = false;
    if (joined) {
      whole++;
      unexplained--;
    } else {
      longOnly++;
      heard++;
    }
    if (haveCount) {
      uint8_t skipped = (uint8_t)(c - lastCount - 1);
      if (skipped > 100) jumps++;
      else if (skipped > unexplained) missed += (uint16_t)(skipped - unexplained);
    }
    haveCount = true;
    lastCount = c;
    unexplained = 0;
    return !joined;
  }
};

// What the drive's acknowledgement on pipe 02 carried, with the flap's
// position as the user confirmed it.
struct Sample {
  bool open;
  uint8_t len;
  uint8_t p[32];
};
static const int MAX_SAMPLES = 12;
enum { SB_TOO_FEW = -1, SB_NONE = -2 };
// The byte that has one value in every sample with the flap open and another
// in every sample with it closed. Needs two samples of each.
inline int stateByte(const Sample* s, int n) {
  int nOpen = 0, nClosed = 0, firstOpen = -1, firstClosed = -1, len = 32;
  for (int i = 0; i < n; i++) {
    if (s[i].len < len) len = s[i].len;
    if (s[i].open) { if (!nOpen++) firstOpen = i; }
    else if (!nClosed++) firstClosed = i;
  }
  if (nOpen < 2 || nClosed < 2) return SB_TOO_FEW;
  for (int b = 0; b < len; b++) {
    uint8_t o = s[firstOpen].p[b], c = s[firstClosed].p[b];
    bool steady = o != c;
    for (int i = 0; i < n; i++) steady &= s[i].p[b] == (s[i].open ? o : c);
    if (steady) return b;
  }
  return SB_NONE;
}

}  // namespace rep
