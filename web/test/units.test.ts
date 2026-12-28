// The parts that need neither a server nor a database.
import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { fileURLToPath } from "node:url";
import { test } from "node:test";
import { cookieOpens, cookieValue, crossSite, Limiter, nextPath, visitor } from "../src/lib/gate.ts";
import { hashPassphrase, isPassphrase } from "../src/lib/passphrase.mjs";
import { steps } from "../src/lib/steps.ts";
import type { Board, Flap } from "../src/lib/store.ts";
import { boardName, quietLeft, reply } from "../src/lib/sync.ts";
import { phoneName, subscription } from "../src/lib/tell.ts";
import { clashes, detail, foremost, headline, status, time } from "../src/lib/words.ts";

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
  for (let i = 0; i < 100; i++) limiter.wrong(`x${i}`, 0);
  assert.ok(!limiter.blocked("b", 1), "a hundred addresses do not lock the owner out");
  for (let i = 0; i < 490; i++) limiter.wrong(`x${i}`, 0);
  assert.ok(limiter.blocked("b", 1));
  assert.ok(!limiter.blocked("a", 16 * 60_000));
  const proxied = new Limiter();
  for (let i = 0; i < 99; i++) proxied.wrong("192.168.1.50", 0);
  assert.ok(!proxied.blocked("192.168.1.50", 1), "one stranger behind the same proxy does not lock the household out");
  proxied.wrong("192.168.1.50", 0);
  assert.ok(proxied.blocked("192.168.1.50", 1) && !proxied.blocked("192.168.1.51", 1));
  for (let i = 0; i < 10; i++) proxied.wrong("172.32.0.1", 0);
  assert.ok(proxied.blocked("172.32.0.1", 1), "no address of a home network");
  assert.equal(visitor(new Headers({ "x-forwarded-for": "1.1.1.1, 2.2.2.2" }), "3.3.3.3"), "2.2.2.2");
  assert.equal(visitor(new Headers(), "3.3.3.3"), "3.3.3.3");
  assert.equal(visitor(new Headers(), "::ffff:3.3.3.3"), "3.3.3.3");
  assert.equal(visitor(new Headers(), "2001:db8:0:1::5"), "2001:db8:0:1");
  assert.equal(visitor(new Headers(), "2001:DB8::1:aaaa:bbbb:cccc:dddd"), "2001:db8:0:1", "one connection, however its addresses are written");
  assert.equal(visitor(new Headers(), "::1"), "0:0:0:0");
  assert.ok(visitor(new Headers({ "x-forwarded-for": "1:2:3:4:5:6:7:8:9::a" }), ""));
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
    "a board that does not know the countdowns gets none",
  );
  const flaps = [{ id: "51A7F3", name: "Glasses", auto_close: true, delay_s: 300, hold: 3540 }, { id: "273456", name: "Plates", auto_close: true, delay_s: 60, hold: 0 }];
  const lines = reply({ rev: 4, buzzer: true, warn_s: 5, quiet: 0, flaps }, 9).split("\n");
  for (const line of ["set quiet 0", "flap 51A7F3 hold 3540", "flap 273456 hold 0"]) assert.ok(lines.includes(line), `${line}: a zero ends a countdown, so it is sent too`);
});

test("the quiet hours", () => {
  const at = (iso: string) => quietLeft("22:00:00", "07:00:00", new Date(iso));
  assert.equal(at("2026-12-28T20:59:59Z"), 0, "21:59:59 in Switzerland");
  assert.equal(at("2026-12-28T21:00:00Z"), 9 * 3600);
  assert.equal(at("2026-12-28T23:30:00Z"), 6.5 * 3600, "past midnight");
  assert.equal(at("2026-12-29T05:59:00Z"), 60);
  assert.equal(at("2026-12-29T06:00:00Z"), 0);
  assert.equal(at("2026-07-01T20:00:00Z"), 9 * 3600, "in summer two hours from UTC");
  const noon = new Date("2026-12-28T12:00:00Z");
  assert.equal(quietLeft("12:30", "14:00", noon), 3600, "within one day");
  assert.equal(quietLeft(null, null, noon), 0);
});

test("the steps of the minutes", () => {
  assert.deepEqual(steps(5), { less: 4, more: 6 });
  assert.deepEqual(steps(7.5), { less: 7, more: 8 });
  assert.deepEqual([steps(1).less, steps(60).more], [1, 60]);
});

test("only the push services get messages", () => {
  const keys = { p256dh: Buffer.alloc(65, 4).toString("base64url"), auth: Buffer.alloc(16).toString("base64url") };
  const takes = (endpoint: string, k = keys) => subscription.safeParse({ endpoint, keys: k }).success;
  for (const good of ["https://web.push.apple.com/Qabc", "https://fcm.googleapis.com/fcm/send/abc", "https://updates.push.services.mozilla.com/wpush/v2/x", "https://wns2-am3p.notify.windows.com/w/?token=x"])
    assert.ok(takes(good), good);
  for (const bad of [
    "http://web.push.apple.com/x", "https://192.168.1.51/x", "https://push.apple.com.bad.example/x", "https://badpush.apple.com.example/x", "https://localhost/x",
    "https://evilpush.apple.com/x", "https://web.push.apple.com:8443/x", "https://a:b@web.push.apple.com/x", "https://127.0.0.1;.push.apple.com/x", "nonsense",
  ])
    assert.ok(!takes(bad), bad);
  assert.ok(!takes("https://web.push.apple.com/Qabc", { ...keys, auth: "short" }));
  assert.equal(phoneName("Mozilla/5.0 (iPhone; CPU iPhone OS 26_1 like Mac OS X)"), "iPhone");
  assert.equal(phoneName("Mozilla/5.0 (Linux; Android 16) Chrome/140"), "Android phone");
  assert.equal(phoneName(""), "Browser");
});

test("the words", () => {
  const now = new Date("2026-12-28T12:00:00Z");
  assert.equal(time(now), "13:00", "Swiss time");
  const flap = { state: "open", trouble: 0, auto_close: true, delay_s: 300, state_since: new Date(now.getTime() - 60_000), closes_at: new Date(now.getTime() + 240_000) } as Flap;
  assert.equal(detail(flap, now), "For 1 min. It closes by itself in 4 min.");
  assert.equal(detail({ ...flap, closes_at: null, auto_close: false }, now), "For 1 min. It stays open.");
  assert.equal(detail({ ...flap, state: "closed", closes_at: null }, now), "For 1 min. Once open, it closes by itself after 5 min.");
  assert.equal(detail({ ...flap, hold_until: new Date(now.getTime() + 3_600_000) }, now), "For 1 min. It is not closed by itself before 14:00.");
  assert.equal(detail({ ...flap, hold_until: now }, now), "For 1 min. It closes by itself in 4 min.", "the hour is over");
  assert.equal(status(flap).word, "Open");
  assert.equal(status({ ...flap, trouble: 1 }).word, "The drive does not answer");
  assert.match(detail({ ...flap, trouble: 2 }, now), /does not close it/);
  assert.deepEqual([1, 6, 7, 11, 13].map(clashes), [true, false, true, true, false]);
});

test("the headline says what matters most", () => {
  const now = new Date("2026-12-28T12:00:00Z");
  const board = { last_seen: now, module_ok: true } as Board;
  const flap = (state: Flap["state"], minutesAgo = 5, trouble = 0) => ({ state, trouble, state_since: new Date(now.getTime() - minutesAgo * 60_000) }) as Flap;
  const says = (...flaps: Flap[]) => headline(board, flaps, now).title;
  assert.equal(says(flap("closed"), flap("closed")), "Everything is closed");
  assert.equal(says(flap("closed"), flap("open")), "One flap is open");
  assert.equal(says(flap("open"), flap("open"), flap("closed")), "Two flaps are open");
  assert.equal(says(flap("open"), flap("warning")), "One flap is about to close");
  assert.equal(says(flap("open"), flap("blocked"), flap("warning")), "One flap did not close");
  assert.equal(says(flap("closed", 5, 1), flap("open")), "One drive does not answer");
  assert.equal(says(flap("open", 5, 2)), "One flap is neither open nor closed");
  assert.equal(says(), "No flap yet");
  const late = new Date(now.getTime() + 14 * 60_000);
  assert.equal(headline(board, [flap("closed")], late).title, "No news from the board");
  assert.match(headline(board, [flap("closed")], late).text!, /^For 14 min\. It goes on closing/);
  assert.match(headline({ ...board, module_ok: false }, [flap("closed")], now).title, /radio module/);
  const last = flap("closed", 1);
  assert.equal(foremost([flap("closed", 9), last, flap("closed", 4)]), last, "of equals, the one that moved last");
});

test("the server ends when it is told to", async () => {
  const exit = fileURLToPath(new URL("../docker/exit.mjs", import.meta.url));
  const child = spawn(process.execPath, ["--import", exit, "-e", "console.log('up'); setInterval(() => {}, 1000)"], { stdio: ["ignore", "pipe", "inherit"] });
  await new Promise((resolve) => child.stdout.once("data", resolve));
  const ended = new Promise((resolve) => child.once("exit", (code, signal) => resolve([code, signal])));
  child.kill("SIGTERM");
  assert.deepEqual(await ended, [0, null], "by itself, not only because the system ends it");
});
