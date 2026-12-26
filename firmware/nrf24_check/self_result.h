// Result of one direction of the clone self-test (nrf24_check.ino, "self").
// In its own header because the Arduino build declares the sketch's functions
// above any type defined in the .ino, so a struct there cannot be used in a
// function signature.
#pragma once

struct SelfResult {
  int heard[2];     // test packets heard: [0] ack requested, [1] no ack requested
  int noAck[2];     // of those, how many had the NO_ACK bit set on air
  int airReversed;  // 1: address sent highest byte first, 0: lowest first, -1: unknown
};
