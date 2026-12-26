// A simulated nRF24L01+ with just the behaviour nrf24_check relies on: register
// read-back, receive mode switched by CE, the 2-byte-address capture with CRC
// off, a 3-deep receive FIFO and the received-power detector. Transmissions
// on air come from sim::air (test/sim.cpp fills it).
#pragma once
#include "Arduino.h"
#include "SPI.h"

typedef enum { RF24_1MBPS = 0, RF24_2MBPS, RF24_250KBPS } rf24_datarate_e;
typedef enum { RF24_PA_MIN = 0, RF24_PA_LOW, RF24_PA_HIGH, RF24_PA_MAX } rf24_pa_dbm_e;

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
uint32_t rnd();
}  // namespace sim

class RF24 {
 public:
  RF24(uint8_t ce, uint8_t, uint32_t) : ce_(ce) { regs(ce); }
  bool begin(SPIClass*) {
    if (!present()) return false;
    Regs& r = regs(ce_);
    r = Regs();
    r.powered = true;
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
  void setPALevel(rf24_pa_dbm_e) { spi(1); }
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
  void setAutoAck(bool) { spi(1); }
  void disableDynamicPayloads() { spi(1); }
  void enableDynamicPayloads() { spi(1); }
  void enableAckPayload() { spi(1); }
  void enableDynamicAck() { spi(1); }
  void setRetries(uint8_t, uint8_t) { spi(1); }
  void disableCRC() { spi(1); regs(ce_).crc = false; }
  void setPayloadSize(uint8_t) { spi(1); }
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
    else r.p2 = a[0];
    r.en |= (uint8_t)(1 << pipe);
  }
  void openWritingPipe(const uint8_t*) { spi(1); }
  bool write(const void*, uint8_t, bool) { spi(3); return false; }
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
    uint8_t pipe;
    uint8_t raw[32];
  };
  struct Regs {
    uint8_t ch = 76, aw = 5, en = 3, p2 = 0xC3;
    uint8_t pipe[2][5] = {{0xE7, 0xE7, 0xE7, 0xE7, 0xE7}, {0xC2, 0xC2, 0xC2, 0xC2, 0xC2}};
    rf24_datarate_e rate = RF24_1MBPS;
    bool crc = true, rx = false, powered = false;
    uint64_t listenSince = 0, noiseClock = 0, listenedUs = 0;
    std::deque<Capture> fifo;
  };
  static std::map<uint8_t, Regs>& table() {
    static std::map<uint8_t, Regs> t;
    return t;
  }
  static Regs& regs(uint8_t ce) { return table()[ce]; }
  bool present() const { return ce_ == 1 ? sim::moduleA : false; }
  static void spi(int ops) { sim::nowUs += 4 + 3 * ops; }
  bool listening(const Regs& r) const { return r.powered && r.rx && sim::pinLevel[ce_ & 63]; }
  bool promiscuous(const Regs& r) const { return r.aw == 2 && !r.crc; }

  void push(Regs& r, uint8_t pipe, const uint8_t* bytes, size_t n) {
    if (r.fifo.size() >= 3) return;   // FIFO full: the chip drops the frame
    Capture c;
    c.pipe = pipe;
    for (int i = 0; i < 32; i++) c.raw[i] = (size_t)i < n ? bytes[i] : (uint8_t)(sim::rnd() >> 16);
    r.fifo.push_back(c);
  }

  void process() {
    Regs& r = regs(ce_);
    bool on = listening(r) && promiscuous(r);
    for (auto& t : sim::air) {
      if (t.done || t.endUs() > sim::nowUs) continue;
      t.done = true;
      bool heard = on && t.ch == r.ch && (t.twoM == (r.rate == RF24_2MBPS)) && r.listenSince + 130 <= t.startUs;
      if (!heard) continue;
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
