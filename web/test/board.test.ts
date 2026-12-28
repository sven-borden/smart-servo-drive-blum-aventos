// The firmware itself against the site: autoclose.ino, compiled for this
// computer with its simulated flap, talks to the built site over HTTP. Needs a
// C++17 compiler besides what site.test.ts needs.
import assert from "node:assert/strict";
import { execFileSync, spawn, spawnSync } from "node:child_process";
import { mkdtempSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { createInterface } from "node:readline";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { start, url } from "./server.ts";

const cxx = process.env["CXX"] ?? "c++";
/** The time in Switzerland, so many ms from now, as a page's field has it. */
const swiss = (ms: number) => new Intl.DateTimeFormat("en-GB", { timeZone: "Europe/Zurich", hour: "2-digit", minute: "2-digit", hourCycle: "h23" }).format(Date.now() + ms);
const skip = !url ? "TEST_DATABASE_URL is not set" : spawnSync(cxx, ["--version"]).error ? "no C++ compiler" : false;

test("the board and the site understand each other", { skip }, async () => {
  const firmware = fileURLToPath(new URL("../../firmware/autoclose/test/", import.meta.url));
  const sim = join(mkdtempSync(join(tmpdir(), "flaps-")), "sim");
  execFileSync(cxx, ["-std=c++17", "-O1", "-Imock", "-I../../nrf24_check/test/mock", "-include", "board.h", "sim.cpp", "-o", sim], { cwd: firmware });
  const s = await start("board");
  let stop = () => {};
  try {
    await s.open();
    const key = await s.key();
    const child = spawn(sim, ["--site", s.site, key]);
    stop = () => child.kill();
    const ended = new Promise((resolve) => child.on("close", resolve));
    const lines: string[] = [];
    const said = createInterface({ input: child.stdout })[Symbol.asyncIterator]();
    const next = async (start = "delay ") => {
      for (;;) {
        const { value, done } = await said.next();
        assert.ok(!done, `the board stopped: ${lines.join(" / ")}`);
        lines.push(value);
        assert.doesNotMatch(value, /NOT:/);
        if (value.startsWith(start)) return value;
      }
    };

    // The board's settings, one of them changed on its own page, are on the site.
    assert.equal(await next(), 'delay 420 warn 5 buzzer 0 name Gläser "oben" <1> rev 2');
    const page = await (await s.visit("/")).text();
    assert.match(page, /Closed/);
    assert.match(page, /<output>7 min/);
    const { rows } = await s.db.query("select kind from events order by seq");
    const kinds = rows.map((row) => row.kind);
    assert.deepEqual(kinds, ["boot", "press", "opened", "warning", "sent", "autoclosed"]);

    // And the other way.
    const board = String((await s.db.query("select id from boards")).rows[0].id);
    await s.send("/settings", { act: "flap", board, flap: "51A7F3", name: "Tassen" });
    await s.send("/", { board, flap: "51A7F3", minutes: "10" });
    await s.send("/settings", { act: "warning", board, warn: "15", buzzer: "on" });
    child.stdin.write("\n");
    assert.equal(await next(), "delay 600 warn 15 buzzer 1 name Tassen rev 5");

    // An hour without closing, and a night of 24 hours less a minute, so that it is night now.
    await s.send("/", { board, flap: "51A7F3", hold: "on" });
    await s.send("/settings", { act: "warning", board, warn: "15", quiet: "on", from: swiss(-60_000), to: swiss(-120_000) });
    child.stdin.write("\n");
    const [, hold, quiet] = /^hold (\d+) quiet (\d+)$/.exec(await next("hold "))!.map(Number);
    assert.ok(hold! > 3500 && hold! <= 3600, `hold ${hold}`);
    assert.ok(quiet! > 86_100 && quiet! < 86_400, `quiet ${quiet}`);
    assert.equal(await ended, 0);
  } finally {
    stop();
    await s.stop();
  }
});
