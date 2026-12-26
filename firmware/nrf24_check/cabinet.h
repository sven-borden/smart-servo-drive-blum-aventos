// Bookkeeping for the guided cabinet test: which radio activity happened near
// a prompted press, and whether it stands out from the background.
//
// No Arduino dependency: test/test.cpp builds this on a computer.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>

namespace cab {

// Blum drive 23.A001 (AVENTOS HF top), FCC test report: three channels,
// 2404, 2410 and 2452 MHz, GFSK, Nordic Enhanced ShockBurst.
static const int NCH = 3;
static const uint8_t CHANNELS[NCH] = {4, 10, 52};
static const int MAX_PROMPTS = 2;

// A press is expected to show from 1 s before its prompt (the user is quick)
// to 6 s after it (the user is slow, the flap moves, the drive answers).
static const int32_t NEAR_BEFORE_MS = 1000;
static const int32_t NEAR_AFTER_MS = 6000;

// Activity on one channel during one part of a step.
struct Win {
  uint32_t events;   // rising edges of the received-power detector (RPD)
  uint32_t dwellUs;  // time spent listening on the channel
  uint16_t blum;     // frames whose address starts with 0xDD
  uint16_t other;    // frames with any other address, from its second sighting on
};

struct StepStats {
  Win near[MAX_PROMPTS][NCH];  // around each prompt
  Win away[NCH];               // the rest of the step
  uint32_t captures[3];        // raw captures per pipe
  void clear() { memset(this, 0, sizeof *this); }
};

// Index of the prompt whose window holds t (ms since the step started), or -1.
inline int nearPrompt(uint32_t t, const uint16_t* promptSec, int n) {
  for (int i = 0; i < n; i++) {
    int32_t d = (int32_t)t - (int32_t)promptSec[i] * 1000;
    if (d >= -NEAR_BEFORE_MS && d <= NEAR_AFTER_MS) return i;
  }
  return -1;
}

inline int channelIndex(uint8_t ch) {
  for (int i = 0; i < NCH; i++)
    if (CHANNELS[i] == ch) return i;
  return -1;
}

inline double rate(const Win& w) { return w.dwellUs ? w.events * 1e6 / w.dwellUs : 0.0; }

// Detector events per second expected without a press: the busier of the
// quiet step and the parts of this step away from any prompt.
inline double background(const StepStats& s, int c, double quietRate) {
  double away = rate(s.away[c]);
  return away > quietRate ? away : quietRate;
}

// Did the detector fire clearly more often near the press than the background
// explains? Events are treated as a Poisson count: the press window must beat
// the expected count by three standard deviations plus three events.
inline bool energyNear(const Win& w, double bgRate) {
  if (w.dwellUs < 200000) return false;  // under 0.2 s of listening: no verdict
  double expected = bgRate * w.dwellUs / 1e6;
  return w.events >= expected + 3.0 * sqrt(expected) + 3.0;
}

// The channel to listen on without hopping: most Blum frames near a press,
// then most frames of any address near a press, then clear energy near a press.
// Returns an index into CHANNELS, or `fallback` when nothing points anywhere.
inline int bestChannel(const StepStats& s, const double* quietRate, int nPrompts, int fallback) {
  int best = -1;
  uint32_t bestScore = 0;
  for (int pass = 0; pass < 3 && best < 0; pass++) {
    for (int c = 0; c < NCH; c++) {
      uint32_t score = 0;
      for (int p = 0; p < nPrompts; p++) {
        const Win& w = s.near[p][c];
        if (pass == 0) score += w.blum;
        else if (pass == 1) score += w.other;
        else if (energyNear(w, background(s, c, quietRate[c]))) score += w.events;
      }
      if (score > bestScore) { bestScore = score; best = c; }
    }
  }
  return best >= 0 ? best : fallback;
}

// Addresses of frames that do not start with 0xDD. One CRC-valid frame from
// noise turns up every few minutes; a real transmitter repeats its address.
struct AddrBook {
  uint8_t addr[8][5];
  uint16_t count[8];
  int n;
  void clear() { memset(this, 0, sizeof *this); }
  // Notes one sighting and returns how often the address has been seen.
  uint16_t note(const uint8_t* a) {
    for (int i = 0; i < n; i++)
      if (memcmp(addr[i], a, 5) == 0) return ++count[i];
    int slot = n < 8 ? n++ : 7;  // when full, the last slot is reused
    memcpy(addr[slot], a, 5);
    count[slot] = 1;
    return 1;
  }
  int repeated() const {
    int k = 0;
    for (int i = 0; i < n; i++) k += count[i] >= 2;
    return k;
  }
};

// One step of the guided test. Plain data; the sketch holds the list.
enum StepKind : uint8_t { STEP_CHECK, STEP_QUIET, STEP_LISTEN, STEP_SUMMARY };
enum RunIf : uint8_t { RUN_ALWAYS, RUN_IF_NO_FRAMES };
enum ChanMode : uint8_t { CH_HOP, CH_BEST };
enum RateMode : uint8_t { RATE_1M, RATE_2M, RATE_BEST };
enum PromptKind : uint8_t { PROMPT_SWITCH, PROMPT_FRONT };

struct StepDef {
  const char* title;
  const char* instruction;
  uint8_t kind;
  uint8_t runIf;
  uint8_t chanMode;
  uint8_t rateMode;
  bool wifiOff;       // the board's Wi-Fi goes off from WIFI_OFF_AT_S to the end of the step
  uint16_t seconds;
  uint8_t nPrompts;
  uint16_t promptSec[MAX_PROMPTS];
  uint8_t promptKind[MAX_PROMPTS];
  const char* promptText[MAX_PROMPTS];
};

// One character per 250 ms window: 0-9, then a-z for 10-35, then '+'.
inline char countChar(uint32_t n) {
  if (n < 10) return (char)('0' + n);
  if (n < 36) return (char)('a' + n - 10);
  return '+';
}

}  // namespace cab
