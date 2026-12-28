// Types of autoclose.ino. In their own header because the Arduino build
// declares the sketch's functions above any type defined in the .ino.
#pragma once
#include "blum.h"
#include "flap.h"

static const int MAX_FLAPS = 6;
static const int NAME_LEN = 24;   // bytes, the closing zero included

struct Slot {
  bool used = false;
  char name[NAME_LEN] = "";
  blum::Recording rec = {};
  flap::Settings cfg;
  flap::Flap f;
  blum::Presses presses;
};

// A slot as kept in flash.
struct StoredFlap {
  uint8_t version;
  uint8_t autoClose;
  uint16_t delayS;
  char name[NAME_LEN];
  blum::Recording rec;
};

struct Event {
  uint32_t seq, s;     // its number; when, in seconds since the start
  char id[7];          // the flap's, or empty: about the board
  flap::Kind kind;
  int16_t value;
};

enum LearnState : uint8_t { L_OFF, L_FIND, L_RECORD, L_CHECK, L_DONE, L_FAILED };

struct SendResult {
  bool acked;
  bool fault;          // the module stopped answering during the send
  uint8_t ch;
};

// The exchange with the website runs in its own task, so a slow server never
// holds up the radio. loop() owns the texts except in SITE_READY.
enum SiteState : uint8_t { SITE_IDLE, SITE_READY, SITE_DONE };
