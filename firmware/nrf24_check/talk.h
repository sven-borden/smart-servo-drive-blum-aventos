// Bookkeeping for the talk test: frames heard on Blum's own addresses, and
// which captured switch message the board may send again (replay).
//
// No Arduino dependency: test/test.cpp builds this on a computer.
#pragma once
#include <stdint.h>
#include <string.h>
#include "esb.h"

namespace talk {

// Port-Net's BlumServoDrive library (src/blum_servo_drive.cpp, addressFromID)
// builds a Blum address as 0xDD, then a 3-byte ID lowest byte first, then a
// pipe number. Addresses here are in the order they go on air.
inline void addrFromId(uint32_t id, uint8_t pipe, uint8_t out[5]) {
  out[0] = 0xDD;
  out[1] = (uint8_t)(id & 0xFF);
  out[2] = (uint8_t)((id >> 8) & 0xFF);
  out[3] = (uint8_t)((id >> 16) & 0xFF);
  out[4] = pipe;
}

// From the cabinet test of 2026-12-26 (r007.log): the switch sends to
// DD 51 A7 F3 01 and the drive acknowledges there; the switch's frames start
// with F4 DC 92. NAMED_ID was a wrong guess: FC 0B 48 in the 14-byte frame is
// the switch's battery voltage (3068 mV) and its press counter (see repeat.h),
// not a number of the drive. The talk test still tries it, as an address that
// should stay silent.
static const uint32_t LINK_ID = 0xF3A751;
static const uint32_t SWITCH_ID = 0xF4DC92;
static const uint32_t NAMED_ID = 0xFC0B48;

// Pipes of the talk test's listening. Pipes 1-5 share their first four bytes
// on air (the chip compares only the last one separately): DD 51 A7 F3, then
// 01, 02, 00, 03, 04. Pipe 0 takes a whole address of its own, chosen per step.
static const uint8_t PIPE_LAST[6] = {0xFF, 0x01, 0x02, 0x00, 0x03, 0x04};
inline void pipeAddr(const uint8_t extra[5], int pipe, uint8_t out[5]) {
  if (pipe == 0) { memcpy(out, extra, 5); return; }
  addrFromId(LINK_ID, PIPE_LAST[pipe], out);
}

// RF24 takes an address lowest register byte first, and the chip sends the
// highest byte first, so the library's order is the reverse of the air order.
inline void toRegister(const uint8_t air[5], uint8_t reg[5]) {
  for (int i = 0; i < 5; i++) reg[i] = air[4 - i];
}

// The chip hands over a fixed number of bytes after the matched address. 18
// bytes hold the switch's 14-byte frame whole (9 + 112 + 16 bits = 137) and
// end 192 us after the frame starts (8 + 40 + 144 bits at 1 Mbps). The drive's
// answer starts 130 us after a frame ends: 259 us after the start of the
// 7-byte frame (129 us long) and 315 us after the 14-byte one (185 us long),
// so the chip is listening again in time to catch both answers.
static const uint8_t WIDTH = 18;

struct Heard {
  uint32_t ms;
  uint8_t ch, pipe, width;
  int8_t step, prompt;   // test step, prompt window (-1: away from the prompts)
  bool closePress;       // heard near a prompt that closes the flap with the switch
  uint8_t addr[5];
  bool full;             // the whole frame was captured and its CRC-16 is right
  uint8_t len, pid;
  bool noAck;
  uint8_t n;             // payload bytes captured: len if full, fewer if cut
  uint8_t payload[32];
};

enum Decoded { NOT_A_FRAME = 0, WHOLE = 1, CUT = 2 };

// raw: the `width` bytes after `addr`. A frame longer than the capture is
// returned as CUT, with the payload bytes that fit and no CRC check.
inline int decodeExact(const uint8_t addr[5], const uint8_t* raw, int width, Heard& h) {
  if (width < 1 || width > 32) return NOT_A_FRAME;
  uint8_t buf[37];
  memcpy(buf, addr, 5);
  memcpy(buf + 5, raw, width);
  const int total = (5 + width) * 8;
  if (total < 49) return NOT_A_FRAME;
  uint32_t pcf = esb::bitsAt(buf, 40, 9);
  int len = (int)(pcf >> 3);
  if (len > 32) return NOT_A_FRAME;
  memcpy(h.addr, addr, 5);
  h.width = (uint8_t)width;
  h.len = (uint8_t)len;
  h.pid = (uint8_t)((pcf >> 1) & 3);
  h.noAck = pcf & 1;
  int nb = 49 + len * 8;
  if (nb + 16 <= total) {
    if (esb::crc16(buf, 0, nb) != esb::bitsAt(buf, nb, 16)) return NOT_A_FRAME;
    h.full = true;
    h.n = (uint8_t)len;
  } else {
    h.full = false;
    int fit = (total - 49) / 8;
    h.n = (uint8_t)(fit < len ? fit : len);
  }
  for (int i = 0; i < h.n; i++) h.payload[i] = (uint8_t)esb::bitsAt(buf, 49 + i * 8, 8);
  return h.full ? WHOLE : CUT;
}

// The switch's frames seen so far: payload byte 4 is 0x02 and byte 3 the
// message type, 0x0A (7 bytes, first) or 0x0B (14 bytes, second, with 0x10 at
// byte 12 for "open"). Port-Net's drive-to-drive frames have 0x01 at byte 4
// and the command at byte 5.
enum Kind { K_EMPTY, K_SWITCH, K_DRIVE, K_OTHER };
inline int kindOf(const Heard& h) {
  if (h.len == 0) return K_EMPTY;
  if (h.n >= 5 && h.payload[4] == 0x02) return K_SWITCH;
  if (h.n >= 6 && h.payload[4] == 0x01) return K_DRIVE;
  return K_OTHER;
}
inline int switchType(const Heard& h) { return kindOf(h) == K_SWITCH ? h.payload[3] : -1; }

// What the board sends to replay a "close" press: the switch's 0x0A and 0x0B
// frames from the most recent close press where both were captured whole, on
// the same channel and address, the 0x0B within 1.5 s of the 0x0A. Failing
// that, the most recent whole 0x0B of a close press alone. anyPress: open
// presses count too (the switch sends the same message for both).
struct Replay {
  bool ok;
  bool withShort;
  uint8_t ch;
  uint8_t addr[5];
  uint8_t shortLen, longLen;
  uint8_t shortP[32], longP[32];
  uint32_t gapMs;    // between the two frames as captured, 20 to 200 ms
  int8_t fromStep;
};

inline Replay planReplay(const Heard* hs, int n, bool anyPress = false) {
  Replay r;
  memset(&r, 0, sizeof r);
  int bestLong = -1, bestShort = -1, aloneLong = -1;
  for (int i = 0; i < n; i++) {
    const Heard& l = hs[i];
    if (!l.full || !(l.closePress || anyPress) || switchType(l) != 0x0B) continue;
    aloneLong = i;
    for (int j = i - 1; j >= 0; j--) {
      const Heard& s = hs[j];
      if (l.ms - s.ms > 1500) break;
      if (!s.full || switchType(s) != 0x0A || s.ch != l.ch || memcmp(s.addr, l.addr, 5) != 0) continue;
      bestLong = i;
      bestShort = j;
      break;
    }
  }
  int li = bestLong >= 0 ? bestLong : aloneLong;
  if (li < 0) return r;
  const Heard& l = hs[li];
  r.ok = true;
  r.ch = l.ch;
  memcpy(r.addr, l.addr, 5);
  r.longLen = l.len;
  memcpy(r.longP, l.payload, l.len);
  r.fromStep = l.step;
  if (bestLong >= 0) {
    const Heard& s = hs[bestShort];
    r.withShort = true;
    r.shortLen = s.len;
    memcpy(r.shortP, s.payload, s.len);
    uint32_t gap = l.ms - s.ms;
    r.gapMs = gap < 20 ? 20 : (gap > 200 ? 200 : gap);
  }
  return r;
}

// Why a send did not finish. reg is the module's register image as RF24's
// encodeRadioDetails() gives it (43 bytes, registers 0x00-0x1D without
// 0x18-0x1B), read right after the send was given up, before anything is
// cleared. Offsets in that image:
enum { REG_CONFIG = 0, REG_SETUP_AW = 3, REG_RF_CH = 5, REG_RF_SETUP = 6, REG_STATUS = 7, REG_OBSERVE_TX = 8,
       REG_FIFO_STATUS = 35, REG_IMAGE_LEN = 43 };
enum TxFault {
  TXF_NO_ANSWER,     // every register reads FF: nothing drives MISO (a wire, or no supply)
  TXF_ZEROS,         // every register reads 00: MISO held low, or no supply
  TXF_RESTARTED,     // registers back to their factory values: the chip restarted, its supply dropped
  TXF_POWERED_DOWN,  // set up, but its power-up bit is off
  TXF_NOT_SENT,      // set up and powered, the frame still waits to go: CE did not reach the chip
  TXF_STUCK,         // set up and powered, retransmissions under way or done, no end reported
  TXF_LATE,          // the send did finish, after the deadline: the board was held up, not the module
  TXF_OTHER,
  TXF_COUNT
};
inline int classifyTxFault(const uint8_t reg[REG_IMAGE_LEN]) {
  uint8_t config = reg[REG_CONFIG], status = reg[REG_STATUS], fifo = reg[REG_FIFO_STATUS];
  // CONFIG bit 7 always reads 0 on a working chip.
  if (config == 0xFF && status == 0xFF && reg[REG_SETUP_AW] == 0xFF) return TXF_NO_ANSWER;
  if (config == 0x00 && status == 0x00 && reg[REG_SETUP_AW] == 0x00) return TXF_ZEROS;
  // After reset CONFIG is 08; RF24's begin() sets the three interrupt masks
  // (70) and nothing in the sketch clears them.
  if ((config & 0x70) != 0x70) return TXF_RESTARTED;
  if (!(config & 0x02)) return TXF_POWERED_DOWN;
  if (status & 0x30) return TXF_LATE;   // TX_DS or MAX_RT
  if (!(fifo & 0x10)) return (reg[REG_OBSERVE_TX] & 0x0F) ? TXF_STUCK : TXF_NOT_SENT;
  return TXF_OTHER;
}
inline const char* txFaultName(int k) {
  switch (k) {
    case TXF_NO_ANSWER: return "no answer (every register reads FF): a loose wire, or no supply";
    case TXF_ZEROS: return "every register reads 00: the MISO wire, or no supply";
    case TXF_RESTARTED: return "the module had RESTARTED (registers back to factory values): its supply dropped";
    case TXF_POWERED_DOWN: return "the module was powered down";
    case TXF_NOT_SENT: return "the frame was never sent although the module was ready: the CE wire (GPIO 1)";
    case TXF_STUCK: return "the module had not reported the end of the send (retransmissions done, frame still queued, settings intact)";
    case TXF_LATE: return "the send finished late: the board was held up, not the module";
    default: return "the registers look normal";
  }
}

}  // namespace talk
