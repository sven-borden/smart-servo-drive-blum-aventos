// Decoding of Nordic Enhanced ShockBurst (ESB) frames from a raw capture.
//
// On air an ESB frame with dynamic payloads is, bit by bit, most significant
// bit first: preamble (8), address (24..40), packet control field (9: payload
// length 6, PID 2, NO_ACK 1), payload (0..32 bytes), CRC (8 or 16). The CRC-16
// is CRC-16/CCITT-FALSE (polynomial 0x1021, start 0xFFFF) over the address,
// the control field and the payload, which are not byte aligned because the
// control field is 9 bits long (nRF24L01+ product specification 1.0, 7.3).
//
// The sniffer captures with the chip's own CRC off and a fixed 32-byte payload,
// so the bytes it hands over are the frame after some prefix. decode() looks for
// a frame with a valid CRC at every bit offset up to maxShift.
//
// No Arduino dependency: test/test.cpp builds this on a computer.
#pragma once
#include <stdint.h>
#include <string.h>

namespace esb {

inline int bitAt(const uint8_t* b, int i) { return (b[i >> 3] >> (7 - (i & 7))) & 1; }

inline uint32_t bitsAt(const uint8_t* b, int start, int n) {
  uint32_t v = 0;
  for (int i = 0; i < n; i++) v = (v << 1) | bitAt(b, start + i);
  return v;
}

// CRC-16/CCITT-FALSE over nbits bits starting at bit `start`.
inline uint16_t crc16(const uint8_t* b, int start, int nbits, uint16_t crc = 0xFFFF) {
  for (int i = 0; i < nbits; i++) {
    int in = bitAt(b, start + i);
    int top = (crc >> 15) & 1;
    crc = (uint16_t)(crc << 1);
    if (top ^ in) crc ^= 0x1021;
  }
  return crc;
}

struct Frame {
  uint8_t addr[5];      // address bytes in the order they were sent
  uint8_t addrLen;      // 3..5
  uint8_t len;          // payload length from the control field
  uint8_t pid;          // packet id, 0..3, changes with every new packet
  bool noAck;           // NO_ACK bit as it was on air
  uint8_t payload[32];
  int shift;            // bit offset in the capture where the address starts
};

// Looks for a frame with an addrLen-byte address and a 16-bit CRC in raw[0..nbytes).
// firstByte >= 0 keeps only frames whose first address byte is that value.
inline bool decode(const uint8_t* raw, int nbytes, Frame& f, int addrLen = 5,
                   int maxShift = 8, int firstByte = -1) {
  const int total = nbytes * 8;
  const int abits = addrLen * 8;
  for (int s = 0; s <= maxShift; s++) {
    if (s + abits + 9 + 16 > total) break;
    if (firstByte >= 0 && (int)bitsAt(raw, s, 8) != firstByte) continue;
    uint32_t pcf = bitsAt(raw, s + abits, 9);
    int len = (int)(pcf >> 3);
    if (len > 32) continue;
    int nb = abits + 9 + len * 8;
    if (s + nb + 16 > total) continue;
    if (crc16(raw, s, nb) != bitsAt(raw, s + nb, 16)) continue;
    memset(&f, 0, sizeof f);
    f.addrLen = (uint8_t)addrLen;
    for (int i = 0; i < addrLen; i++) f.addr[i] = (uint8_t)bitsAt(raw, s + i * 8, 8);
    f.len = (uint8_t)len;
    f.pid = (uint8_t)((pcf >> 1) & 3);
    f.noAck = pcf & 1;
    for (int i = 0; i < len; i++) f.payload[i] = (uint8_t)bitsAt(raw, s + abits + 9 + i * 8, 8);
    f.shift = s;
    return true;
  }
  return false;
}

// Builds the on-air bits of a frame (without preamble) into out, starting at bit
// `shift`. Returns the number of bits written. Used by the tests.
inline int encode(uint8_t* out, int outBytes, int shift, const uint8_t* addr, int addrLen,
                  const uint8_t* payload, int len, int pid, bool noAck) {
  memset(out, 0, outBytes);
  int pos = shift;
  auto put = [&](uint32_t v, int n) {
    for (int i = n - 1; i >= 0; i--, pos++)
      if ((v >> i) & 1) out[pos >> 3] |= (uint8_t)(0x80 >> (pos & 7));
  };
  for (int i = 0; i < addrLen; i++) put(addr[i], 8);
  put((uint32_t)((len << 3) | ((pid & 3) << 1) | (noAck ? 1 : 0)), 9);
  for (int i = 0; i < len; i++) put(payload[i], 8);
  uint16_t c = crc16(out, shift, pos - shift);
  put(c, 16);
  return pos - shift;
}

}  // namespace esb
