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
// Raw captures are kept on flash only in these windows.
static const int32_t NEAR_BEFORE_MS = 1000;
static const int32_t NEAR_AFTER_MS = 6000;

// Activity on one channel during one part of a step.
struct Win {
  uint32_t events;   // rising edges of the received-power detector (RPD)
  uint32_t dwellUs;  // time spent listening on the channel
  uint16_t blum;     // frames whose address starts with 0xDD
  uint16_t other;    // frames with another address, once it has come after two presses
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

// P(X >= k) for X ~ Binomial(n, p).
inline double binomialTail(int n, int k, double p) {
  if (k <= 0) return 1.0;
  if (k > n) return 0.0;
  double term = pow(1.0 - p, n);  // P(X = 0)
  double below = 0.0;
  for (int i = 0; i < k; i++) {
    below += term;
    term *= (double)(n - i) / (i + 1) * p / (1.0 - p);
  }
  double tail = 1.0 - below;
  return tail < 0 ? 0 : tail;
}

// The detector's verdict for one press, from its events per 250 ms window.
// Background in the 2.4 GHz band comes in bursts (Wi-Fi, Bluetooth), so a
// sum of events is easily fooled by one burst. Instead: a window is busy when
// it beats the 95th percentile of the windows away from every prompt in the
// same step; the press shows when unusually many windows near it are busy
// (binomial tail below 0.1 %, and at least 4 windows, a second in all).
// slotPrompt[s] is the prompt index of window s, -1 away from prompts.
struct WindowVerdict {
  int busy;        // busy windows near the press
  int windows;     // windows near the press
  uint16_t limit;  // events a window must exceed to be busy
  bool signal;
};

inline WindowVerdict windowSignal(const uint16_t* counts, const int8_t* slotPrompt, int nSlots, int prompt) {
  WindowVerdict v = {0, 0, 0, false};
  uint16_t away[200];
  int nAway = 0;
  for (int s = 0; s < nSlots && s < 200; s++)
    if (slotPrompt[s] < 0) away[nAway++] = counts[s];
  for (int s = 0; s < nSlots; s++)
    if (slotPrompt[s] == prompt) v.windows++;
  if (nAway < 20 || !v.windows) return v;
  for (int i = 1; i < nAway; i++)  // insertion sort, at most 200 values
    for (int j = i; j > 0 && away[j - 1] > away[j]; j--) {
      uint16_t t = away[j];
      away[j] = away[j - 1];
      away[j - 1] = t;
    }
  v.limit = away[(nAway - 1) * 95 / 100];
  int above = 0;
  for (int i = 0; i < nAway; i++) above += away[i] > v.limit;
  double p0 = (double)above / nAway;
  if (p0 < 0.02) p0 = 0.02;
  for (int s = 0; s < nSlots; s++)
    if (slotPrompt[s] == prompt && counts[s] > v.limit) v.busy++;
  v.signal = v.busy >= 4 && binomialTail(v.windows, v.busy, p0) < 0.001;
  return v;
}

// The channel to listen on without hopping: most Blum frames near a press,
// then most repeated other-address frames near a press, then the most presses
// the detector saw. Returns an index into CHANNELS, or `fallback`.
inline int bestChannel(const StepStats& s, const int* detectorPresses, int nPrompts, int fallback) {
  int best = -1;
  uint32_t bestScore = 0;
  for (int pass = 0; pass < 3 && best < 0; pass++) {
    for (int c = 0; c < NCH; c++) {
      uint32_t score = 0;
      if (pass == 2) score = (uint32_t)detectorPresses[c];
      else
        for (int p = 0; p < nPrompts; p++) score += pass == 0 ? s.near[p][c].blum : s.near[p][c].other;
      if (score > bestScore) { bestScore = score; best = c; }
    }
  }
  return best >= 0 ? best : fallback;
}

// Addresses of frames that do not start with 0xDD. Random noise makes one
// CRC-valid frame every 10 000 captures or so, and the noise this receiver
// hears is not quite random (long runs of 55 and AA), so an address counts
// only once it has turned up after two different presses.
struct AddrBook {
  uint8_t addr[8][5];
  uint16_t count[8];
  uint16_t prompts[8];  // bit i: seen near prompt window i (step * 2 + prompt)
  int n;
  void clear() { memset(this, 0, sizeof *this); }
  // Notes one sighting; promptId < 0 means away from any prompt. Returns the slot.
  int note(const uint8_t* a, int promptId) {
    int i = 0;
    while (i < n && memcmp(addr[i], a, 5) != 0) i++;
    if (i == n) {
      i = n < 8 ? n++ : 7;  // when full, the last slot is reused
      memcpy(addr[i], a, 5);
      count[i] = 0;
      prompts[i] = 0;
    }
    count[i]++;
    if (promptId >= 0 && promptId < 16) prompts[i] |= (uint16_t)(1u << promptId);
    return i;
  }
  int windows(int i) const {
    int k = 0;
    for (uint16_t m = prompts[i]; m; m &= (uint16_t)(m - 1)) k++;
    return k;
  }
  int repeated() const {
    int k = 0;
    for (int i = 0; i < n; i++) k += windows(i) >= 2;
    return k;
  }
  int best() const {
    int b = 0;
    for (int i = 1; i < n; i++)
      if (windows(i) > windows(b) || (windows(i) == windows(b) && count[i] > count[b])) b = i;
    return b;
  }
};

// Addresses made only of 00, FF, 55 and AA bytes are what noise looks like
// to this receiver; they never count as a transmitter.
inline bool plainAddress(const uint8_t* a) {
  for (int i = 0; i < 5; i++)
    if (a[i] != 0x00 && a[i] != 0xFF && a[i] != 0x55 && a[i] != 0xAA) return false;
  return true;
}

// One step of the guided test. Plain data; the sketch holds the list.
// STEP_EXACT, STEP_PROBE and STEP_REPLAY belong to the talk test (talk.h),
// STEP_ROUND to the repeat test (repeat.h).
enum StepKind : uint8_t { STEP_CHECK, STEP_QUIET, STEP_LISTEN, STEP_SUMMARY, STEP_EXACT, STEP_PROBE, STEP_REPLAY,
                          STEP_ROUND };
enum RunIf : uint8_t { RUN_ALWAYS, RUN_IF_NO_FRAMES };
enum ChanMode : uint8_t { CH_HOP, CH_BEST };
enum RateMode : uint8_t { RATE_1M, RATE_2M, RATE_BEST };
// PROMPT_SWITCH: press the switch to open the flap; PROMPT_CLOSE: to close it.
enum PromptKind : uint8_t { PROMPT_SWITCH, PROMPT_FRONT, PROMPT_CLOSE };
inline bool switchPrompt(uint8_t kind) { return kind == PROMPT_SWITCH || kind == PROMPT_CLOSE; }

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
