// Types of the talk test's replay step (nrf24_check.ino). In their own header
// for the same reason as self_result.h: the Arduino build declares the
// sketch's functions above any type defined in the .ino, so a type there
// cannot be used in a function signature.
#pragma once
#include <stdint.h>

enum ReplayState { R_OPEN, R_GATE, R_ASK, R_END };

struct SendResult {
  bool acked;
  bool fault;        // the module stopped answering during the send
  uint8_t ch, arc;
  uint16_t tries;    // frames handed to the module (each with up to 5 retransmissions)
};
