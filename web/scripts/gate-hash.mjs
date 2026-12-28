#!/usr/bin/env node
// Prints the value for FLAPS_GATE_PASSPHRASE_HASH.
//
//   pnpm gate:hash                            asks, without showing what is typed
//   printf '%s' 'the phrase' | pnpm gate:hash
//
// The passphrase is not taken as an argument: those show up in `ps` and in the
// shell's history.
import { createInterface } from "node:readline";
import { text } from "node:stream/consumers";
import { hashPassphrase } from "../src/lib/passphrase.mjs";

function ask(prompt) {
  return new Promise((resolve) => {
    const rl = createInterface({ input: process.stdin, output: process.stderr, terminal: true });
    rl._writeToOutput = (out) => {
      if (out.includes(prompt)) process.stderr.write(prompt);
    };
    rl.question(prompt, (answer) => {
      rl.close();
      process.stderr.write("\n");
      resolve(answer);
    });
  });
}

const passphrase = process.stdin.isTTY ? await ask("Passphrase: ") : await text(process.stdin);
if (passphrase.trim().length < 12) {
  console.error("At least 12 characters, please: it is all that stands between the internet and this site.");
  process.exit(1);
}
console.log(hashPassphrase(passphrase));
