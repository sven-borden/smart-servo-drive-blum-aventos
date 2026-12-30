// The rules that decide when a flap is closed. One Flap per cabinet flap: it
// is told about time, presses and the drive's answers, and says when to ask
// the drive or to send the recorded press.
//
// The recorded press is a toggle, so the rules that matter most are:
//   - it is sent only right after the drive has answered "open";
//   - it is never sent again to be safe: the board asks what came of it;
//   - an acknowledged press that did not close the flap is not repeated
//     (something is in the way): the board waits for a person.
//
// No Arduino dependency: test/test.cpp builds this on a computer.
#pragma once
#include <stdint.h>
#include "blum.h"

namespace flap {

static const uint32_t ASK_EVERY_MS = 60000;      // regular question
static const uint32_t ASK_SOON_MS = 15000;       // the last answer was missing or odd
static const uint32_t SETTLE_MS = 8000;          // a press was heard: let the flap finish moving
static const uint32_t CHECK_MS = 12000;          // after sending: ask what came of it
static const uint32_t CHECK_AGAIN_MS = 10000;
static const uint32_t RETRY_MS = 60000;          // before another warning
static const uint32_t ANSWER_FRESH_MS = 1500;    // an older "open" does not allow a send
static const uint32_t LISTEN_FIRST_MS = 250;     // between that "open" and the send: hear a switch pressed meanwhile
static const uint8_t SILENT_AFTER = 5;           // questions without an answer before it is reported
static const uint8_t ODD_AFTER = 5;              // the same for answers that are neither open nor closed
static const uint8_t MAX_TRIES = 3;              // sends that never reached the drive
static const uint32_t BLUM_WINDOW_MS = 600000;   // Blum: at most 10 moves in 10 minutes
static const uint8_t BLUM_MOVES = 9;             // one kept in reserve for a person
static const uint32_t DAY_MS = 86400000;

static const uint16_t DELAY_MIN_S = 60, DELAY_MAX_S = 3600, DELAY_DEFAULT_S = 300;
static const uint8_t WARN_MIN_S = 3, WARN_MAX_S = 60, WARN_DEFAULT_S = 5;

struct Settings {
  bool autoClose = true;
  uint16_t delayS = DELAY_DEFAULT_S;
};

enum State : uint8_t { UNKNOWN, CLOSED, OPEN, WARNING, SENT, BLOCKED };
inline const char* stateName(State s) {
  static const char* const N[] = {"unknown", "closed", "open", "warning", "closing", "blocked"};
  return N[s];
}

enum Kind : uint8_t {
  K_BOOT, K_PRESS, K_OPENED, K_CLOSED, K_WARNING, K_SENT, K_NOT_SENT, K_AUTOCLOSED, K_BLOCKED, K_KEPT_OPEN, K_ODD,
  K_SILENT, K_ANSWERS, K_RESTING, K_LEARNED, K_REMOVED, K_MODULE, K_COUNT
};
inline const char* kindName(Kind k) {
  static const char* const N[K_COUNT] = {"boot",    "press",     "opened",  "closed",    "warning", "sent",
                                         "not_sent", "autoclosed", "blocked", "kept_open", "odd",     "silent",
                                         "answers", "resting",   "learned", "removed",   "module"};
  return N[k];
}

struct Sink {
  virtual void event(Kind k, int value) = 0;
  virtual ~Sink() {}
};

enum Act : uint8_t { NOTHING, ASK, SEND };
enum Outcome : uint8_t { ACKED, UNSURE, NOT_SENT, CALLED_OFF };   // called off: the button, just before it went out
enum Trouble : uint8_t { FINE, NO_ANSWER, NO_SENSE };   // why the board cannot close a flap: its drive's answers

inline bool reached(uint32_t now, uint32_t at) { return (int32_t)(now - at) >= 0; }
inline uint32_t later(uint32_t a, uint32_t b) { return (int32_t)(a - b) >= 0 ? a : b; }

class Flap {
 public:
  State state = UNKNOWN;
  blum::Position answer = blum::SILENT;   // the last one
  uint8_t raw = 0;                        // its position byte
  uint32_t answerMs = 0, sinceMs = 0;     // when; and since when it is closed, or not
  bool answered = false;                  // at least once since the start

  // added: just recorded, not found after a start. If it is open, that very
  // press opened it.
  void start(uint32_t now, bool added = false) {
    *this = Flap();
    added_ = added;
    sinceMs = now;
    nextAsk_ = now + 3000;
  }

  // What to do now. After ASK the caller must call onPosition(), after SEND onSent().
  Act tick(uint32_t now, const Settings& cfg) {
    if (paused_ && reached(now, pausedUntil_)) endPause(now);
    if (state == WARNING) {
      if (!counting(cfg)) {
        enter(OPEN, now);
      } else if (reached(now, warnUntil_)) {
        if (!goSend_ || now - answerMs > ANSWER_FRESH_MS) {
          goSend_ = false;
          return ASK;
        }
        return now - answerMs < LISTEN_FIRST_MS ? NOTHING : SEND;
      } else {
        return NOTHING;
      }
    }
    if (reached(now, nextAsk_)) return ASK;
    // The time is up. A drive that is silent or makes no sense is asked at
    // nextAsk_ only, or the questions would never pause.
    if (state == OPEN && counting(cfg) && reached(now, due(cfg)) && !pressPending_ && !silent_ && !odd_) return ASK;
    return NOTHING;
  }

  void onPress(uint32_t now, Sink& out) {
    out.event(K_PRESS, 0);
    note(now);
    pressPending_ = true;
    pressMs_ = now;
    forced_ = goSend_ = false;
    // Someone is at the flap: no warning, no send, look again once it has moved.
    if (state == WARNING || state == SENT || state == BLOCKED) enter(OPEN, now);
    countFrom_ = now;
    notBefore_ = now;
    tries_ = 0;
    nextAsk_ = now + SETTLE_MS;
  }

  void onPosition(uint32_t now, blum::Position p, uint8_t rawByte, const Settings& cfg, uint8_t warnS, Sink& out) {
    bool pressed = pressPending_;
    pressPending_ = false;
    nextAsk_ = now + ASK_EVERY_MS;
    forgetOld(now);
    if (p == blum::SILENT) return onSilence(now, out);
    if (silent_ >= SILENT_AFTER) out.event(K_ANSWERS, rawByte);
    silent_ = 0;
    if (p == blum::ODD && (answer != blum::ODD || raw != rawByte)) out.event(K_ODD, rawByte);
    odd_ = p == blum::ODD ? (uint8_t)(odd_ < 200 ? odd_ + 1 : odd_) : 0;
    answer = p;
    raw = rawByte;
    answerMs = now;
    answered = true;
    if (p == blum::CLOSED) {
      if (state == SENT) out.event(K_AUTOCLOSED, 0);
      else if (state != CLOSED && state != UNKNOWN) out.event(K_CLOSED, 0);
      if (state != CLOSED) enter(CLOSED, now);
      tries_ = 0;
      forced_ = goSend_ = false;
      return;
    }
    // Open, or neither open nor closed. The time counts either way, but only
    // an exact "open" ever leads to a warning or a send.
    if (state == UNKNOWN || state == CLOSED) {
      bool found = state == UNKNOWN && !added_;   // it was open when the board started
      countFrom_ = pressed ? pressMs_ : now;
      notBefore_ = now;
      enter(OPEN, now);
      sinceMs = countFrom_;
      out.event(K_OPENED, found ? 1 : 0);
    }
    if (p == blum::ODD) {
      if (odd_ >= ODD_AFTER) forced_ = false;
      if (state == WARNING) hold(now);
      if (state == SENT && ++checks_ >= 3) block(now, rawByte, out);
      if (state == SENT) nextAsk_ = now + CHECK_AGAIN_MS;
      else if (odd_ < ODD_AFTER) nextAsk_ = now + ASK_SOON_MS;
      return;
    }
    if (state == WARNING) {
      goSend_ = true;   // tick() sends at once, while this answer is fresh
    } else if (state == SENT) {
      if (acked_ || ++tries_ >= MAX_TRIES) block(now, rawByte, out);
      else hold(now);   // it never arrived: warn and try once more in a minute
    } else if (state == OPEN && counting(cfg) && reached(now, due(cfg))) {
      if (moves(now) >= BLUM_MOVES) {
        out.event(K_RESTING, moves(now));
        notBefore_ = now + ASK_EVERY_MS;
      } else {
        enter(WARNING, now);
        warnUntil_ = now + warnS * 1000UL;
        goSend_ = false;
        out.event(K_WARNING, warnS);
      }
    }
  }

  void onSent(uint32_t now, Outcome o, Sink& out) {
    goSend_ = false;
    if (o == CALLED_OFF) return;   // keepOpen() follows
    forced_ = false;
    if (o == NOT_SENT) {
      out.event(K_NOT_SENT, 0);
      if (++tries_ >= MAX_TRIES) block(now, raw, out);
      else hold(now);
      return;
    }
    out.event(K_SENT, o == ACKED ? 1 : 0);
    note(now);
    enter(SENT, now);
    acked_ = o == ACKED;
    checks_ = 0;
    nextAsk_ = now + CHECK_MS;
  }

  // The button: the whole time again. False if there is nothing to put off; it
  // still counts for a flap that turns out to be open.
  bool keepOpen(uint32_t now, Sink& out) {
    countAgain(now);
    if (state != OPEN && state != WARNING) return false;
    enter(OPEN, now);
    notBefore_ = now;
    forced_ = goSend_ = false;
    nextAsk_ = now + ASK_EVERY_MS;
    out.event(K_KEPT_OPEN, 0);
    return true;
  }

  // From the website: not closed by itself for so many seconds, also if it is
  // closed and opened again meanwhile. 0 ends it, and then the whole time counts
  // again. The website repeats it with every answer, so only the first one calls
  // off a "close now".
  void pause(uint32_t now, uint32_t seconds, Sink& out) {
    if (!seconds) {
      if (paused_) endPause(now);
      return;
    }
    pausedUntil_ = now + seconds * 1000;
    if (paused_) return;
    paused_ = true;
    if (state == WARNING) keepOpen(now, out);
    forced_ = false;
  }
  // Seconds until that is over, 0 if it is not on.
  uint32_t pausedS(uint32_t now) const {
    return paused_ && !reached(now, pausedUntil_) ? (pausedUntil_ - now + 999) / 1000 : 0;
  }

  // "Close now" on the board's page: the same warning and the same checks,
  // without the wait.
  bool closeNow(uint32_t now) {
    if (state == BLOCKED) enter(OPEN, now);
    if (state != OPEN) return false;
    forced_ = true;
    notBefore_ = now;
    tries_ = 0;
    nextAsk_ = now;
    return true;
  }

  // The settings changed: an open flap gets the whole time again, so that a new
  // setting never closes it at once.
  void recount(uint32_t now) {
    countAgain(now);
    forced_ = false;
    if (state == WARNING) hold(now);
  }

  // Ask later: the module is busy with something else.
  void postpone(uint32_t now, uint32_t ms) { nextAsk_ = later(nextAsk_, now + ms); }

  // Whether the drive's answers are of any use. Reported at the same moment as
  // the events "silent" and "odd".
  Trouble trouble() const { return silent_ >= SILENT_AFTER ? NO_ANSWER : (odd_ >= ODD_AFTER ? NO_SENSE : FINE); }

  bool counting(const Settings& cfg) const { return (cfg.autoClose && !paused_) || forced_; }
  uint32_t due(const Settings& cfg) const {
    return forced_ ? notBefore_ : later(countFrom_ + cfg.delayS * 1000UL, notBefore_);
  }
  // Seconds until the warning, -1 if none is coming.
  int32_t left(uint32_t now, const Settings& cfg) const {
    if (state != OPEN || !counting(cfg)) return -1;
    int32_t ms = (int32_t)(due(cfg) - now);
    return ms < 0 ? 0 : (ms + 999) / 1000;
  }
  // Moves in the last 10 minutes, as far as the board knows.
  int moves(uint32_t now) const {
    int n = 0;
    for (int i = 0; i < nMoves_; i++) n += now - moveMs_[i] < BLUM_WINDOW_MS;
    return n;
  }

 private:
  void countAgain(uint32_t now) {
    countFrom_ = now;
    if (pressPending_) pressMs_ = now;
  }
  void endPause(uint32_t now) {
    paused_ = false;
    countAgain(now);
  }
  void enter(State s, uint32_t now) {
    if (state == UNKNOWN || (state == CLOSED) != (s == CLOSED)) sinceMs = now;
    state = s;
  }
  void hold(uint32_t now) {
    enter(OPEN, now);
    notBefore_ = now + RETRY_MS;
    goSend_ = false;
  }
  void block(uint32_t now, int value, Sink& out) {
    enter(BLOCKED, now);
    out.event(K_BLOCKED, value);
  }
  void onSilence(uint32_t now, Sink& out) {
    if (silent_ < 200 && ++silent_ == SILENT_AFTER) out.event(K_SILENT, 0);
    if (silent_ >= SILENT_AFTER) forced_ = false;   // "close now" does not wait for hours
    if (state == WARNING) hold(now);   // no answer, no send
    if (state == SENT) {
      if (checks_ < 4 && ++checks_ < 4) nextAsk_ = now + CHECK_AGAIN_MS;
      else if (!acked_) {   // one that did arrive is not sent again: asked every minute what came of it
        if (++tries_ >= MAX_TRIES) block(now, raw, out);
        else hold(now);
      }
    } else if (silent_ < SILENT_AFTER) {
      nextAsk_ = now + ASK_SOON_MS;
    }
  }
  // millis() starts over after 49.7 days, and a moment more than half of that
  // ago looks like one to come. What is long past is moved up in time.
  void forgetOld(uint32_t now) {
    if (reached(now, notBefore_)) notBefore_ = now;
    if (now - countFrom_ > DAY_MS) countFrom_ = now - DAY_MS;
    if (now - sinceMs > 40 * DAY_MS) sinceMs = now - 40 * DAY_MS;
    if (now - answerMs > 40 * DAY_MS) answerMs = now - 40 * DAY_MS;
    int n = 0;
    for (int i = 0; i < nMoves_; i++)
      if (now - moveMs_[i] < BLUM_WINDOW_MS) moveMs_[n++] = moveMs_[i];
    nMoves_ = n;
  }
  void note(uint32_t now) {
    if (nMoves_ == MAX) {
      for (int i = 1; i < MAX; i++) moveMs_[i - 1] = moveMs_[i];
      nMoves_--;
    }
    moveMs_[nMoves_++] = now;
  }

  static const int MAX = 12;
  uint32_t moveMs_[MAX] = {};
  int nMoves_ = 0;
  uint32_t nextAsk_ = 0, countFrom_ = 0, notBefore_ = 0, warnUntil_ = 0, pressMs_ = 0, pausedUntil_ = 0;
  bool pressPending_ = false, goSend_ = false, forced_ = false, acked_ = false, paused_ = false, added_ = false;
  uint8_t silent_ = 0, odd_ = 0, checks_ = 0, tries_ = 0;
};

}  // namespace flap
