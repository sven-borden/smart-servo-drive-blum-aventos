// Types of the guided tests' replay steps (nrf24_check.ino). In their own header
// for the same reason as self_result.h: the Arduino build declares the
// sketch's functions above any type defined in the .ino, so a type there
// cannot be used in a function signature.
#pragma once
#include <stdint.h>

enum TestId { TEST_CABINET, TEST_TALK, TEST_REPEAT };

enum ReplayState { R_OPEN, R_GATE, R_ASK, R_END };

// A round of the repeat test: wait for the user's press, wait for the
// confirmation, a short pause after asking the drive for its state, the
// question whether the flap moved, the state again, the end of the round.
enum RoundState { Q_PRESS, Q_GATE, Q_SEND, Q_ASK, Q_AFTER, Q_END };

struct SendResult {
  bool acked;
  bool fault;        // the module stopped answering during the send
  uint8_t ch, arc;
  uint16_t tries;    // frames handed to the module (each with up to 5 retransmissions)
};
