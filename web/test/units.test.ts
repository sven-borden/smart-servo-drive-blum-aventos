// The parts that need neither a server nor a database.
import assert from "node:assert/strict";
import { test } from "node:test";
import { cookieOpens, cookieValue, crossSite, Limiter, nextPath, visitor } from "../src/lib/gate.ts";
import { hashPassphrase, isPassphrase } from "../src/lib/passphrase.mjs";
import { boardName, reply } from "../src/lib/sync.ts";
import { clashes, detail, time } from "../src/lib/words.ts";
import type { Flap } from "../src/lib/store.ts";

test("the passphrase", () => {
  const stored = hashPassphrase("quatre tasses et un bol");
  assert.match(stored, /^scrypt:32768:8:1:/);
  assert.ok(isPassphrase(" quatre tasses et un bol\n", stored));
  assert.ok(!isPassphrase("quatre tasses et un bol.", stored));
  assert.ok(!isPassphrase("", stored));
  assert.ok(!isPassphrase("anything", "nonsense"));
});

test("the cookie", () => {
  const value = cookieValue("hash", 1000);
  assert.ok(cookieOpens(value, "hash", 2000));
  assert.ok(!cookieOpens(value, "another", 2000), "a new passphrase closes it");
  assert.ok(!cookieOpens(value, "hash", 1000 + 181 * 86_400_000), "it ends");
  assert.ok(!cookieOpens(`9${value}`, "hash", 2000), "its end cannot be moved");
  assert.ok(!cookieOpens(undefined, "hash") && !cookieOpens("x", "hash") && !cookieOpens("a.b", "hash"));
});

test("wrong passphrases are counted per address and altogether", () => {
  const limiter = new Limiter();
  for (let i = 0; i < 10; i++) limiter.wrong("a", 0);
  assert.ok(limiter.blocked("a", 1) && !limiter.blocked("b", 1));
  for (let i = 0; i < 50; i++) limiter.wrong(`x${i}`, 0);
  assert.ok(limiter.blocked("b", 1));
  assert.ok(!limiter.blocked("a", 16 * 60_000));
  assert.equal(visitor(new Headers({ "x-forwarded-for": "1.1.1.1, 2.2.2.2" }), "3.3.3.3"), "2.2.2.2");
  assert.equal(visitor(new Headers(), "3.3.3.3"), "3.3.3.3");
});

test("forms from other websites", () => {
  assert.ok(!crossSite(new Headers({ "sec-fetch-site": "same-origin" })));
  assert.ok(crossSite(new Headers({ "sec-fetch-site": "cross-site" })));
  assert.ok(crossSite(new Headers({ "sec-fetch-site": "same-site" })), "another subdomain is another website");
  assert.ok(!crossSite(new Headers({ origin: "https://flaps.example", host: "flaps.example" })));
  assert.ok(crossSite(new Headers({ origin: "https://bad.example", host: "flaps.example" })));
  assert.ok(crossSite(new Headers({ origin: "null", host: "flaps.example" })) && crossSite(new Headers()));
});

test("after the passphrase, only a page of this site", () => {
  assert.equal(nextPath("/history?page=2"), "/history?page=2");
  for (const bad of [null, "", "//bad.example", "/\\bad.example", "https://bad.example", "/a\nb"]) assert.equal(nextPath(bad), "/");
});

test("what the board can read", () => {
  assert.equal(boardName("  Gläser\noben "), "Gläser oben");
  assert.equal(boardName("é".repeat(20)), "é".repeat(11), "23 bytes, no half letter");
  assert.equal(boardName("\u2028\u0007"), "");
  assert.equal(
    reply({ rev: 4, buzzer: true, warn_s: 5, flaps: [{ id: "51A7F3", name: "Glasses", auto_close: false, delay_s: 300 }] }, 9),
    "flaps 1\nrev 4\nack 9\nset buzzer 1\nset warn 5\nflap 51A7F3 auto 0\nflap 51A7F3 delay 300\nflap 51A7F3 name Glasses\nend\n",
  );
});

test("the words", () => {
  const now = new Date("2026-12-28T12:00:00Z");
  assert.equal(time(now), "13:00", "Swiss time");
  const flap = { state: "open", state_since: new Date(now.getTime() - 60_000), closes_at: new Date(now.getTime() + 240_000) } as Flap;
  assert.equal(detail(flap, now), "Open for 1 min. Closes in 4 min.");
  assert.equal(detail({ ...flap, closes_at: null }, now), "Open for 1 min. It stays open.");
  assert.deepEqual([1, 6, 7, 11, 13].map(clashes), [true, false, true, true, false]);
});
