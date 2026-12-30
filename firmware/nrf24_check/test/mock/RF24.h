// A simulated nRF24L01+ with just the behaviour nrf24_check relies on: register
// read-back, receive mode switched by CE, the 2-byte-address capture with CRC
// off, the 4- or 5-byte exact-address capture with a fixed width, a 3-deep receive
// FIFO, the received-power detector, and sending with acknowledgements.
// Transmissions on air come from sim::air (test/sim.cpp fills it); what the
// module sends goes to sim::onTx (test/sim.cpp answers it).
#pragma once
#include "Arduino.h"
#include "SPI.h"

typedef enum { RF24_1MBPS = 0, RF24_2MBPS, RF24_250KBPS } rf24_datarate_e;
typedef enum { RF24_PA_MIN = 0, RF24_PA_LOW, RF24_PA_HIGH, RF24_PA_MAX } rf24_pa_dbm_e;
typedef enum { RF24_CRC_DISABLED = 0, RF24_CRC_8, RF24_CRC_16 } rf24_crclength_e;

namespace sim {
struct Tx {
  uint64_t startUs;            // start of the preamble
  uint8_t ch;
  bool twoM;
  uint8_t preamble;            // 0xAA or 0x55
  std::vector<uint8_t> bytes;  // on-air bytes after the preamble: address, control field, payload, CRC
  bool goodspeed;              // the noise in front happens to read 00: pipe 0 catches it
  bool done = false;
  uint64_t endUs() const { return startUs + (8 + bytes.size() * 8) / (twoM ? 2 : 1); }
};
struct Burst {                 // energy only, for the power detector
  uint64_t startUs, endUs;
  uint8_t ch;
  uint32_t periodUs = 0, onUs = 0;   // 0: on all the time; else on for onUs every periodUs
  bool on(uint64_t t) const {
    if (t < startUs || t > endUs) return false;
    return !periodUs || (t - startUs) % periodUs < onUs;
  }
};
extern std::vector<Tx> air;
extern std::vector<Burst> bursts;
extern bool moduleA;           // module A soldered and answering
extern bool twoByteOk;         // the chip accepts a 2-byte address
extern double noisePerSec;     // random captures per second and pipe while listening
extern double rpdBurstsPerSec; // background bursts per second and channel on the detector
extern uint64_t corruptAtUs;   // when the channel register gets scrambled once (0: never)
extern uint64_t txHangAtUs;    // the first send from then on never completes, and the chip resets (0: never)
extern uint64_t txStuckAtUs;   // the first send from then on never starts, registers intact (CE lost; 0: never)
extern double clearRace;       // share of send ends whatHappened() clears unseen (the flag rose mid-command)
uint32_t rnd();
struct TxResult {
  bool acked;
  uint8_t arc;                     // retransmissions before the acknowledgement
  std::vector<uint8_t> ackPayload;
};
// The module sends a frame (one write(), all its retransmissions). air: the
// address in air order.
TxResult onTx(uint8_t ch, const uint8_t* air, const uint8_t* payload, uint8_t len, bool noAckCmd, int pa, bool autoAck,
              bool dpl, bool crc16);
}  // namespace sim

class RF24 {
 public:
  RF24(uint8_t ce, uint8_t, uint32_t) : ce_(ce) { regs(ce); }
  bool begin(SPIClass*) {
    if (!present()) return false;
    Regs& r = regs(ce_);
    r = Regs();
    r.powered = true;
    r.masks = true;   // RF24's begin() sets the three interrupt masks
    libAw_ = 5;
    spi(8);
    return true;
  }
  bool isChipConnected() {
    spi(1);
    return present() && regs(ce_).aw >= 3;
  }
  bool isPVariant() { return true; }
  void sprintfPrettyDetails(char* buf) { strcpy(buf, "(simulated module)"); }
  void setPALevel(rf24_pa_dbm_e pa) { spi(1); regs(ce_).pa = pa; }
  bool setDataRate(rf24_datarate_e r) {
    spi(2);
    if (!present()) return false;
    regs(ce_).rate = r;
    return true;
  }
  rf24_datarate_e getDataRate() {
    spi(1);
    return present() ? regs(ce_).rate : RF24_1MBPS;
  }
  void setChannel(uint8_t ch) {
    spi(1);
    regs(ce_).ch = ch > 125 ? 125 : ch;
    regs(ce_).plos = 0;   // writing RF_CH resets the lost-packet count
    regs(ce_).listenSince = sim::nowUs;
  }
  uint8_t getChannel() {
    spi(1);
    if (!present()) return 0;
    Regs& r = regs(ce_);
    if (sim::corruptAtUs && sim::nowUs >= sim::corruptAtUs) {
      sim::corruptAtUs = 0;
      r.ch = 0;   // as if a supply dip had reset the chip
    }
    return r.ch;
  }
  void setAutoAck(bool on) { spi(1); regs(ce_).enAA = on; }
  void disableDynamicPayloads() { spi(1); regs(ce_).dpl = false; }
  void enableDynamicPayloads() { spi(1); regs(ce_).dpl = true; }
  void enableAckPayload() { spi(1); regs(ce_).dpl = true; }
  void enableDynamicAck() { spi(1); }
  void setRetries(uint8_t delay, uint8_t count) {
    spi(1);
    regs(ce_).ard = delay & 15;
    regs(ce_).arcMax = count & 15;
  }
  void disableCRC() { spi(1); regs(ce_).crc = false; }
  void setCRCLength(rf24_crclength_e len) {
    spi(1);
    regs(ce_).crc = len != RF24_CRC_DISABLED;
    regs(ce_).crc16 = len == RF24_CRC_16;
  }
  void setPayloadSize(uint8_t w) { spi(1); regs(ce_).width = w < 1 ? 1 : (w > 32 ? 32 : w); }
  void setAddressWidth(uint8_t w) {
    spi(1);
    libAw_ = w;   // the library believes it, whatever the chip does
    if (w >= 3) regs(ce_).aw = w;
    else if (sim::twoByteOk) regs(ce_).aw = 2;
  }
  void openReadingPipe(uint8_t pipe, const uint8_t* a) {
    spi(1);
    Regs& r = regs(ce_);
    if (pipe < 2) memcpy(r.pipe[pipe], a, libAw_);   // RF24 writes as many bytes as its address width
    else if (pipe < 6) r.last[pipe] = a[0];           // pipes 2-5: only the lowest byte
    r.en |= (uint8_t)(1 << pipe);
  }
  void closeReadingPipe(uint8_t pipe) { spi(1); regs(ce_).en &= (uint8_t)~(1 << pipe); }
  void openWritingPipe(const uint8_t* a) { spi(2); memcpy(regs(ce_).tx, a, libAw_); }
  // One frame with its retransmissions; true when acknowledged (or sent with
  // the NO_ACK command, as the real chip reports it).
  bool write(const void* buf, uint8_t len, bool multicast) {
    spi(3 + len / 8);
    if (!present()) return false;
    Regs& r = regs(ce_);
    uint8_t air[5];
    for (int i = 0; i < 5; i++) air[i] = r.tx[4 - i];
    sim::TxResult res = sim::onTx(r.ch, air, (const uint8_t*)buf, len, multicast, r.pa, r.enAA, r.dpl, r.crc16);
    bool acked = res.acked && !multicast && r.enAA;
    int attempts = acked ? res.arc + 1 : (multicast || !r.enAA ? 1 : r.arcMax + 1);
    sim::nowUs += (uint64_t)attempts * (130 + 8 + 49 + len * 8 + 16 + (r.ard + 1) * 250);
    r.arc = acked ? res.arc : (multicast || !r.enAA ? 0 : r.arcMax);
    if (acked && !res.ackPayload.empty()) push(r, 0, res.ackPayload.data(), res.ackPayload.size(), true);
    return acked || multicast || !r.enAA;
  }
  bool write(const void* buf, uint8_t len) { return write(buf, len, false); }
  // Loads a frame and starts sending it; whatHappened() reports the end.
  void startFastWrite(const void* buf, uint8_t len, bool multicast, bool startTx = true) {
    spi(3 + len / 8);
    if (!present() || !startTx) return;
    Regs& r = regs(ce_);
    r.ptx = PendingTx();
    r.ptx.active = true;
    digitalWrite(ce_, HIGH);
    if (sim::txHangAtUs && sim::nowUs >= sim::txHangAtUs) {
      sim::txHangAtUs = 0;
      r = Regs();          // a supply dip: the chip resets in the middle of the send
      r.ch = 2;
      r.crc16 = false;
      r.ptx.hang = true;
      return;
    }
    if (sim::txStuckAtUs && sim::nowUs >= sim::txStuckAtUs) {
      sim::txStuckAtUs = 0;
      r.ptx.hang = true;   // CE never reached the chip: the frame waits in its FIFO
      r.arc = 0;
      return;
    }
    uint8_t air[5];
    for (int i = 0; i < 5; i++) air[i] = r.tx[4 - i];
    sim::TxResult res = sim::onTx(r.ch, air, (const uint8_t*)buf, len, multicast, r.pa, r.enAA, r.dpl, r.crc16);
    bool noAckWanted = multicast || !r.enAA;
    r.ptx.acked = res.acked && !noAckWanted;
    r.ptx.ok = r.ptx.acked || noAckWanted;
    int attempts = r.ptx.acked ? res.arc + 1 : (noAckWanted ? 1 : r.arcMax + 1);
    r.ptx.arc = r.ptx.acked ? res.arc : (noAckWanted ? 0 : r.arcMax);
    r.ptx.cycleUs = (uint64_t)attempts * (130 + 8 + 49 + len * 8 + 16 + (r.ard + 1) * 250);
    r.ptx.doneAt = sim::nowUs + r.ptx.cycleUs;
    r.ptx.ackPayload = res.ackPayload;
  }
  // Reads the status and clears every flag in one command, as RF24 does.
  void whatHappened(bool& txOk, bool& txFail, bool& rxReady) {
    spi(1);
    txOk = txFail = rxReady = false;
    if (!present()) { txOk = txFail = rxReady = true; return; }   // nobody drives MISO: the status reads 0xFF
    Regs& r = regs(ce_);
    uint8_t f = txFlags(r);
    if (f == 0x10 && sim::clearRace > 0 && (sim::rnd() % 10000) < sim::clearRace * 10000) {
      // MAX_RT rose after the status byte went out and the clear wiped it:
      // the frame is still queued and CE high, so the chip sends it all again.
      r.plos++;
      r.arc = r.arcMax;
      r.ptx.doneAt = sim::nowUs + r.ptx.cycleUs;
      return;
    }
    if (!f) return;
    txOk = f & 0x20;
    txFail = f & 0x10;
    rxReady = finishTx(r);
  }
  // NOP: the status byte, nothing cleared.
  uint8_t update() {
    spi(1);
    if (!present()) return 0xFF;
    Regs& r = regs(ce_);
    uint8_t f = txFlags(r);
    if (f == 0x20 && r.ptx.acked && !r.ptx.ackPayload.empty()) return 0x40 | 0x20;   // ack payload in pipe 0
    return (uint8_t)((r.fifo.empty() ? 0x0E : r.fifo.front().pipe << 1) | f);
  }
  uint8_t clearStatusFlags(uint8_t flags) {
    uint8_t st = update();
    if (!present()) return st;
    Regs& r = regs(ce_);
    if ((flags & 0x30) && txFlags(r)) finishTx(r);
    return st;
  }
  void ce(bool level) { digitalWrite(ce_, level ? HIGH : LOW); }
  uint8_t flush_tx() {
    spi(1);
    regs(ce_).ptx.active = false;
    return 0;
  }
  uint8_t getARC() { spi(1); return regs(ce_).arc; }
  // Registers 0x00-0x1D without 0x18-0x1B, as RF24 lays them out, then pins and speed.
  void encodeRadioDetails(uint8_t* d) {
    spi(30);
    memset(d, 0, 43);
    if (!present()) { memset(d, 0xFF, 38); return; }   // nobody drives MISO
    Regs& r = regs(ce_);
    d[0] = (uint8_t)((r.masks ? 0x70 : 0) | (r.crc ? 0x08 : 0) | (r.crc16 ? 0x04 : 0) | (r.powered ? 0x02 : 0) |
                     (r.rx ? 0x01 : 0));
    d[1] = r.enAA ? 0x3F : 0;
    d[2] = r.en;
    d[3] = (uint8_t)(r.aw >= 2 ? r.aw - 2 : 0);
    d[4] = (uint8_t)(r.ard << 4 | r.arcMax);
    d[5] = r.ch;
    d[6] = (uint8_t)(r.pa << 1 | (r.rate == RF24_2MBPS ? 0x08 : (r.rate == RF24_250KBPS ? 0x20 : 0)));
    d[7] = r.fifo.empty() ? 0x0E : (uint8_t)(r.fifo.front().pipe << 1);
    d[8] = (uint8_t)((r.plos > 15 ? 15 : r.plos) << 4 | (r.arc & 0x0F));
    memcpy(d + 24, r.tx, 5);
    d[35] = (uint8_t)((r.ptx.active ? 0x00 : 0x10) | (r.fifo.empty() ? 0x01 : 0));
    d[36] = r.dpl ? 0x3F : 0;
    d[37] = r.dpl ? 0x06 : 0;
  }
  uint8_t getDynamicPayloadSize() {
    spi(1);
    Regs& r = regs(ce_);
    return r.fifo.empty() ? 0 : r.fifo.front().len;
  }
  void flush_rx() { regs(ce_).fifo.clear(); }
  void startListening() {
    spi(3);
    Regs& r = regs(ce_);
    r.powered = true;
    r.rx = true;
    digitalWrite(ce_, HIGH);
  }
  void stopListening() {
    digitalWrite(ce_, LOW);
    delayMicroseconds(280);
    spi(3);
    regs(ce_).rx = false;
  }
  void powerDown() { spi(1); regs(ce_).powered = false; }
  bool available(uint8_t* pipe) {
    spi(2);
    if (!present()) return false;
    process();
    Regs& r = regs(ce_);
    if (r.fifo.empty()) return false;
    *pipe = r.fifo.front().pipe;
    return true;
  }
  void read(void* buf, uint8_t len) {
    spi(1 + len / 8);
    Regs& r = regs(ce_);
    if (r.fifo.empty()) return;
    memcpy(buf, r.fifo.front().raw, std::min<size_t>(len, 32));
    r.fifo.pop_front();
  }
  bool testRPD() {
    spi(1);
    if (!present()) return false;
    Regs& r = regs(ce_);
    if (!listening(r) || sim::nowUs < r.listenSince + 130) return false;
    for (auto& t : sim::air)
      if (t.ch == r.ch && sim::nowUs >= t.startUs && sim::nowUs <= t.endUs()) return true;
    for (auto& b : sim::bursts)
      if (b.ch == r.ch && b.on(sim::nowUs)) return true;
    return backgroundBurst(r.ch);
  }

  // Called by digitalWrite() on any pin.
  static void pinChanged(uint8_t pin, uint8_t level) {
    if (!table().count(pin)) return;
    if (level) table()[pin].listenSince = sim::nowUs;
  }

 private:
  struct Capture {
    uint8_t pipe, len;
    uint8_t raw[32];
  };
  struct PendingTx {
    bool active = false, hang = false, acked = false, ok = false;
    uint8_t arc = 0;
    uint64_t doneAt = 0, cycleUs = 0;
    std::vector<uint8_t> ackPayload;
  };
  struct Regs {
    PendingTx ptx;
    uint8_t ch = 76, aw = 5, en = 3;
    uint8_t pipe[2][5] = {{0xE7, 0xE7, 0xE7, 0xE7, 0xE7}, {0xC2, 0xC2, 0xC2, 0xC2, 0xC2}};
    uint8_t last[6] = {0, 0, 0xC3, 0xC4, 0xC5, 0xC6};
    uint8_t tx[5] = {0xE7, 0xE7, 0xE7, 0xE7, 0xE7};
    uint8_t width = 32, ard = 0, arcMax = 3, arc = 0, plos = 0;
    int pa = 0;
    rf24_datarate_e rate = RF24_1MBPS;
    bool crc = true, crc16 = true, enAA = true, dpl = false, rx = false, powered = false, masks = false;
    uint64_t listenSince = 0, noiseClock = 0, listenedUs = 0, busyUntil = 0;
    std::deque<Capture> fifo;
  };
  static std::map<uint8_t, Regs>& table() {
    static std::map<uint8_t, Regs> t;
    return t;
  }
  static Regs& regs(uint8_t ce) { return table()[ce]; }
  // TX_DS (20) or MAX_RT (10) once the pending frame's tries are over, else 0.
  static uint8_t txFlags(const Regs& r) {
    if (!r.ptx.active || r.ptx.hang || sim::nowUs < r.ptx.doneAt) return 0;
    return r.ptx.ok ? 0x20 : 0x10;
  }
  // The end of a send taken in: true if an acknowledgement payload arrived.
  bool finishTx(Regs& r) {
    r.ptx.active = false;
    r.arc = r.ptx.arc;
    if (r.ptx.acked && !r.ptx.ackPayload.empty()) {
      push(r, 0, r.ptx.ackPayload.data(), r.ptx.ackPayload.size(), true);
      return true;
    }
    return false;
  }
  bool present() const { return ce_ == 1 ? sim::moduleA : false; }
  static void spi(int ops) { sim::nowUs += 4 + 3 * ops; }
  bool listening(const Regs& r) const { return r.powered && r.rx && sim::pinLevel[ce_ & 63]; }
  // Auto-acknowledge on any pipe forces the chip's CRC on, whatever EN_CRC says.
  bool promiscuous(const Regs& r) const { return r.aw == 2 && !r.crc && !r.enAA; }
  bool exactMode(const Regs& r) const { return r.aw >= 4 && !r.crc && !r.enAA; }

  // The pipe whose whole address the frame starts with, or -1. Registers
  // hold the address lowest byte first; it goes on air highest byte first.
  // "The LSByte must be unique for all six pipes" (nRF24L01+ product
  // specification, 7.6): of two pipes that share it, the lower one is deaf, as
  // pipe 0 was at the cabinets from 28 to 30.12.2026.
  static int exactPipe(const Regs& r, const std::vector<uint8_t>& b) {
    if (b.size() < r.aw) return -1;
    auto lowest = [&](int p) { return p < 2 ? r.pipe[p][0] : r.last[p]; };
    for (int p = 0; p < 6; p++) {
      if (!(r.en & (1 << p))) continue;
      bool deaf = false;
      for (int q = p + 1; q < 6; q++) deaf |= (r.en & (1 << q)) && lowest(q) == lowest(p);
      if (deaf) continue;
      uint8_t reg[5];
      memcpy(reg, r.pipe[p < 2 ? p : 1], 5);
      reg[0] = lowest(p);
      bool same = true;
      for (int k = 0; k < r.aw; k++) same &= b[(size_t)k] == reg[r.aw - 1 - k];
      if (same) return p;
    }
    return -1;
  }

  void push(Regs& r, uint8_t pipe, const uint8_t* bytes, size_t n, bool exactLen = false) {
    if (r.fifo.size() >= 3) return;   // FIFO full: the chip drops the frame
    Capture c;
    c.pipe = pipe;
    c.len = exactLen ? (uint8_t)n : r.width;
    for (int i = 0; i < 32; i++) c.raw[i] = (size_t)i < n ? bytes[i] : (uint8_t)(sim::rnd() >> 16);
    r.fifo.push_back(c);
  }

  void process() {
    Regs& r = regs(ce_);
    bool on = listening(r) && promiscuous(r);
    bool exact = listening(r) && exactMode(r);
    for (auto& t : sim::air) {
      if (t.done || t.endUs() > sim::nowUs) continue;
      t.done = true;
      bool heard = (on || exact) && t.ch == r.ch && (t.twoM == (r.rate == RF24_2MBPS)) &&
                   r.listenSince + 130 <= t.startUs;
      if (!heard) continue;
      if (exact) {
        // A whole address match, then `width` bytes; frames that start while
        // the chip is still taking in those bytes are lost.
        if (t.startUs < r.busyUntil) continue;
        int p = exactPipe(r, t.bytes);
        if (p < 0) continue;
        push(r, (uint8_t)p, t.bytes.data() + r.aw, t.bytes.size() - r.aw);
        r.busyUntil = t.startUs + (8 + r.aw * 8 + r.width * 8) / (t.twoM ? 2 : 1);
        continue;
      }
      // Pipe 0 (on air 00 AA): the noise before the preamble read as 00.
      if (t.goodspeed && (r.en & 1) && r.pipe[0][0] == 0xAA && r.pipe[0][1] == 0x00 && t.preamble == 0xAA) {
        push(r, 0, t.bytes.data(), t.bytes.size());
        continue;
      }
      // Pipe 1 (on air AA DD): the preamble, then a first address byte of DD.
      if ((r.en & 2) && r.pipe[1][0] == 0xDD && r.pipe[1][1] == 0xAA && t.preamble == 0xAA && !t.bytes.empty() &&
          t.bytes[0] == 0xDD)
        push(r, 1, t.bytes.data() + 1, t.bytes.size() - 1);
    }
    // Noise that happens to match a 2-byte address: a steady rate per
    // second of listening, whatever the hops.
    uint64_t from = std::max(r.noiseClock, r.listenSince + 130);
    r.noiseClock = sim::nowUs;
    if (!on || sim::nowUs <= from) return;
    r.listenedUs += sim::nowUs - from;
    uint64_t period = (uint64_t)(1e6 / (sim::noisePerSec * 3));
    while (r.listenedUs >= period) {
      r.listenedUs -= period;
      uint8_t junk[32];
      for (auto& b : junk) b = (uint8_t)(sim::rnd() >> 16);
      push(r, (uint8_t)(sim::rnd() % 3), junk, 32);
    }
  }

  // Background on the detector: short bursts (Bluetooth adverts, Wi-Fi) at
  // about sim::rpdBurstsPerSec per channel, 400 us each.
  static bool backgroundBurst(uint8_t ch) {
    uint64_t slot = sim::nowUs / 400;
    uint32_t h = (uint32_t)(slot * 2654435761u) ^ (ch * 40503u);
    h ^= h >> 15;
    h *= 2246822519u;
    h ^= h >> 13;
    return (h % 1000000) < sim::rpdBurstsPerSec * 400;
  }

  uint8_t ce_;
  uint8_t libAw_ = 5;
};
