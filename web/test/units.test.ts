// The parts that need neither a server nor a database.
import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { readFileSync } from "node:fs";
import { fileURLToPath } from "node:url";
import { test } from "node:test";
import { cookieAges, cookieOpens, cookieValue, crossSite, Limiter, nextPath, visitor } from "../src/lib/gate.ts";
import { hashPassphrase, isPassphrase } from "../src/lib/passphrase.mjs";
import { lines } from "../src/lib/history.ts";
import { steps } from "../src/lib/steps.ts";
import type { Board, Flap, Step } from "../src/lib/store.ts";
import { boardName, reply } from "../src/lib/sync.ts";
import { phoneName, subscription } from "../src/lib/tell.ts";
import { caption, clashes, detail, foremost, headline, inTime, isoDay, lastKnown, lastPlan, sentence, settled, status, time, wifi } from "../src/lib/words.ts";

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
  // A device that is used gets its 180 days again, but not with every page: once 30 of them have passed.
  assert.ok(!cookieAges(value, 1000) && !cookieAges(value, 1000 + 29 * 86_400_000));
  assert.ok(cookieAges(value, 1000 + 31 * 86_400_000));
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
  assert.equal(nextPath("/history?day=2026-12-28&steps"), "/history?day=2026-12-28&steps");
  for (const bad of [null, "", "//bad.example", "/\\bad.example", "https://bad.example", "/a\nb"]) assert.equal(nextPath(bad), "/");
});

test("what the board can read", () => {
  assert.equal(boardName("  Gläser\noben "), "Gläser oben");
  assert.equal(boardName("é".repeat(20)), "é".repeat(11), "23 bytes, no half letter");
  assert.equal(boardName("\u2028\u0007"), "");
  assert.equal(
    reply({ rev: 4, warn_s: 5, flaps: [{ id: "51A7F3", name: "Glasses", auto_close: false, delay_s: 300, hold: 3540 }, { id: "273456", name: "Plates", auto_close: true, delay_s: 60, hold: 0 }] }, 9),
    "flaps 1\nrev 4\nack 9\nset warn 5\n" +
      "flap 51A7F3 auto 0\nflap 51A7F3 delay 300\nflap 51A7F3 name Glasses\nflap 51A7F3 hold 3540\n" +
      "flap 273456 auto 1\nflap 273456 delay 60\nflap 273456 name Plates\nflap 273456 hold 0\nend\n",
    "a zero ends a countdown, so it is sent too",
  );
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
  assert.equal(
    detail({ ...flap, state: "closed", closes_at: null, hold_until: new Date(now.getTime() + 3_600_000) }, now),
    "For 1 min. If it is opened before 14:00, it stays open until then.",
    "a closed flap is not one that is not closed",
  );
  assert.equal(detail({ ...flap, closes_at: null }, now), "For 1 min. The board counts the 5 min again when it has heard this.", "the board has not heard that it is to count");
  assert.deepEqual(
    sentence({ ...flap, closes_at: new Date(now.getTime() + 41_200) }, now),
    { text: "For 1 min. It closes by itself in ", left: 42, rest: " s." },
    "the last minute in seconds, for the page to count down",
  );
  assert.equal(detail({ ...flap, closes_at: new Date(now.getTime() - 20_000) }, now), "For 1 min. It closes by itself within a minute.");
  assert.equal(detail(flap, now, false), "For 1 min. The board cannot close it now: close it with its switch.", "no promise without the radio module");
  assert.equal(detail({ ...flap, state: "closed" }, now, false), "For 1 min.");
  // The board warns for 5 s from the moment the time was up; after that its button comes too late.
  const warned = (secondsAgo: number): Flap => ({ ...flap, state: "warning", closes_at: new Date(now.getTime() - secondsAgo * 1000) });
  assert.deepEqual(sentence(warned(1.5), now, true, 5), { text: "Press the board’s button within ", left: 4, rest: " s to keep it open." });
  assert.equal(detail(warned(6), now, true, 5), "", "nothing to press for any more");
  assert.equal(detail({ ...flap, state: "warning", closes_at: null }, now, true, 5), "Press the board’s button to keep it open.", "when it began is not known");
  assert.equal(status(flap).word, "Open");
  assert.equal(status({ ...flap, trouble: 1 }).word, "The drive does not answer");
  assert.match(detail({ ...flap, trouble: 2 }, now), /does not close it/);
  assert.deepEqual([1, 6, 7, 11, 13].map(clashes), [true, false, true, true, false]);
});

test("the headline says what matters most", () => {
  const now = new Date("2026-12-28T12:00:00Z");
  const board = { last_seen: now, module_ok: true } as Board;
  const flap = (state: Flap["state"], minutesAgo = 5, trouble = 0) => ({ name: "Left", state, trouble, state_since: new Date(now.getTime() - minutesAgo * 60_000) }) as Flap;
  const says = (...flaps: Flap[]) => headline(board, flaps, now).title;
  assert.equal(says(flap("closed"), flap("closed")), "Everything is closed");
  assert.equal(says(flap("closed"), flap("open")), "Left is open", "a flap that is alone in what it does is named");
  assert.equal(says(flap("open"), flap("open"), flap("closed")), "Two flaps are open");
  assert.equal(says(flap("open"), flap("warning")), "Left is about to close");
  assert.equal(says(flap("open"), flap("blocked"), flap("warning")), "Left did not close");
  assert.equal(says(flap("blocked"), flap("blocked")), "Two flaps did not close");
  assert.equal(says(flap("closed", 5, 1), flap("open")), "The drive of Left does not answer");
  assert.equal(says(flap("closed", 5, 1), flap("open", 5, 1)), "Two drives do not answer");
  assert.equal(says(flap("open", 5, 2)), "Left is neither open nor closed");
  assert.equal(says(flap("closing"), flap("closed")), "Left is closing");
  assert.equal(says(flap("closed"), flap("unknown")), "Asking the drive of Left");
  assert.equal(says(flap("unknown"), flap("unknown")), "Asking the drives");
  assert.equal(says(), "No flap yet");
  const late = new Date(now.getTime() + 14 * 60_000);
  assert.equal(headline(board, [flap("closed")], late).title, "No news from the board");
  assert.match(headline(board, [flap("closed")], late).text!, /^For 14 min\. It goes on closing/);
  assert.match(headline({ ...board, module_ok: false }, [flap("closed")], now).title, /radio module/);
  const last = flap("closed", 1);
  assert.equal(foremost([flap("closed", 9), last, flap("closed", 4)]), last, "of equals, the one that moved last");
  const soon = { ...flap("open", 9), closes_at: new Date(now.getTime() + 25_000) } as Flap;
  const later = { ...flap("open", 1), closes_at: new Date(now.getTime() + 240_000) } as Flap;
  assert.equal(foremost([later, soon, flap("closed")]), soon, "of open ones, the next to close");
  assert.equal(foremost([{ ...flap("open", 0), closes_at: null } as Flap, later]), later, "and one that closes before one that stays open");
});

test("a silent board, the words under a cabinet, and the last line", () => {
  const now = new Date("2026-12-28T15:00:00Z");
  const board = { last_seen: new Date("2026-12-28T14:52:00Z"), module_ok: true, rev: 3, board_rev: 3 } as Board;
  const open = { state: "open", trouble: 0, auto_close: true, delay_s: 300, state_since: new Date("2026-12-28T14:50:00Z"), closes_at: new Date("2026-12-28T14:55:00Z") } as Flap;
  // Silent for 8 minutes: what it said last, with the time, and what it was about to do.
  assert.equal(lastKnown(open, board, now), "Open at 15:52");
  assert.equal(lastPlan(open, now), "Opened at 15:50. The board was to close it at 15:55; it does that without this site.");
  assert.equal(lastPlan({ ...open, auto_close: false }, now), "Opened at 15:50. It stays open.");
  assert.equal(lastPlan({ ...open, state: "closed" }, now), "");
  assert.equal(lastKnown({ ...open, state: "closed" }, board, new Date("2026-12-29T08:00:00Z")), "Closed on 28.12.2026 at 15:52", "with the day, once it is another day");
  assert.equal(lastKnown({ ...open, trouble: 1 }, board, now), "No answer at 15:52");
  assert.equal(caption(open, board, now), "Open at 15:52");

  const live = { ...board, last_seen: now };
  const left = (seconds: number) => ({ ...open, closes_at: new Date(now.getTime() + seconds * 1000) });
  assert.equal(caption(left(170), live, now), "Open, 3 min left");
  assert.equal(caption(left(40), live, now), "Open, under 1 min left");
  assert.equal(caption({ ...open, closes_at: null, auto_close: false }, live, now), "Open, stays open");
  assert.equal(caption({ ...open, closes_at: null, hold_until: new Date(now.getTime() + 1_800_000) }, live, now), "Open until 16:30");
  assert.equal(caption({ ...open, state: "closed", closes_at: null }, live, now), "Closed");
  assert.equal(caption(left(170), { ...live, module_ok: false }, now), "Open", "no time where the board cannot close");
  assert.equal(caption({ ...left(170), trouble: 2 }, live, now), "Neither open nor closed");

  // The board says "warning" 2 s after the time is up. The page does not wait for that, but not for long either.
  const called = (secondsAgo: number) => ({ ...board, last_seen: new Date(now.getTime() - secondsAgo * 1000) });
  assert.equal(inTime(left(-2), called(20), now).state, "warning");
  assert.equal(inTime(left(5), called(20), now).state, "open");
  assert.equal(inTime(left(-30), called(40), now).state, "open");
  assert.equal(inTime(left(-2), { ...called(20), module_ok: false }, now).state, "open");
  assert.equal(inTime(left(-2), board, now).state, "open", "a silent board is not taken at its word");
  assert.equal(inTime({ ...left(-2), trouble: 1 }, called(20), now).state, "open");
  assert.equal(inTime({ ...left(-2), hold_until: new Date(now.getTime() + 60_000) }, called(20), now).state, "open");
  // A board that has called since and still says "open, no time left" waits for the drive's answer: nothing is foretold.
  assert.equal(inTime(left(-2), called(2), now).state, "open");
  assert.equal(inTime(left(-2), called(1), now).state, "open");

  assert.equal(settled(live, [open], now), "The board has these settings. Last news 0 s ago.");
  assert.equal(settled({ ...live, rev: 4 }, [open], now), "On its way to the board. It confirms within a minute.");
  assert.equal(settled(live, [{ ...open, hold_until: new Date(now.getTime() + 60_000) }], now), "On its way to the board. It confirms within a minute.", "an hour that the board has not heard of");
  assert.equal(settled({ ...board, rev: 4 }, [open], now), "The board gets this when it calls again.");
  assert.equal(settled(board, [open], now), "", "silent, and nothing waits: the headline has said it");
  assert.equal(settled({ ...board, last_seen: null }, [], now), "");

  assert.deepEqual([-58, -67, -70, -75].map((dbm) => wifi(dbm).text), ["Good (−58 dBm)", "Good (−67 dBm)", "Fair (−70 dBm)", "Fair (−75 dBm)"]);
  assert.deepEqual(wifi(-80), { text: "Weak (−80 dBm)", hint: " The board may drop out now and then." });
  assert.equal(isoDay(new Date("2026-12-30T23:30:00Z")), "2026-12-31", "the Swiss day");
});

test("the history has one line for each time a flap was open", () => {
  const start = Date.parse("2026-12-30T09:00:00Z");   // 10:00 in Switzerland
  let seq = 0;
  /** A step so many seconds after 10:00. */
  const at = (seconds: number, kind: string, value = 0, flap: string | null = "Left"): Step => ({
    at: new Date(start + seconds * 1000), seq: ++seq, kind, value, flap, board: "Kitchen", board_id: 1, flap_id: flap && `0000${flap.length}${flap.charCodeAt(0).toString(16).toUpperCase()}`.slice(-6),
  });
  const until = new Date(start + 86_400_000);
  const told = (steps: Step[], now = false) => lines(steps, until, now).map((line) => `${time(line.at)} ${line.flap ?? line.board}: ${line.text}`);

  // The usual one: the switch, 8 s later "opened", the warning, the board's press, closed.
  assert.deepEqual(told([at(0, "press"), at(8, "opened"), at(308, "warning", 5), at(313, "sent", 1), at(325, "autoclosed")]), ["10:00 Left: Open 5 min, closed by the board"]);
  // A press that the drive did not get, and the second one a minute later.
  assert.deepEqual(told([at(8, "opened"), at(308, "warning", 5), at(313, "sent"), at(385, "warning", 5), at(390, "sent", 1), at(402, "autoclosed")]), ["10:00 Left: Open 7 min, closed by the board at the second try"]);
  assert.deepEqual(told([at(8, "opened"), at(313, "not_sent"), at(390, "not_sent"), at(460, "sent", 1), at(472, "autoclosed")]), ["10:00 Left: Open 8 min, closed by the board at the third try"]);
  // Closed with its switch, which is heard as a press too.
  assert.deepEqual(told([at(0, "press"), at(8, "opened"), at(120, "press"), at(128, "closed")]), ["10:00 Left: Open 2 min, closed by someone"]);
  // The board's button, twice.
  assert.deepEqual(told([at(0, "opened"), at(300, "warning", 5), at(302, "kept_open"), at(602, "warning", 5), at(604, "kept_open"), at(904, "warning", 5), at(909, "sent", 1), at(921, "autoclosed")]), ["10:00 Left: Open 15 min, kept open with the button twice, closed by the board"]);
  // Something in the way.
  assert.deepEqual(told([at(0, "opened"), at(300, "warning", 5), at(305, "sent", 1), at(317, "blocked", 3), at(1200, "closed")]), ["10:00 Left: Open 20 min, did not close by itself, closed by someone"]);
  assert.deepEqual(told([at(0, "opened"), at(300, "resting", 9), at(360, "warning", 5), at(365, "sent", 1), at(377, "autoclosed")]), ["10:00 Left: Open 6 min, waited after too many moves, closed by the board"]);

  // Open when the board started: since when is not known.
  assert.deepEqual(told([at(0, "boot", 0, null), at(2, "opened", 1), at(302, "warning", 5), at(307, "sent", 1), at(319, "autoclosed")]), ["10:00 Kitchen: The board started", "10:00 Left: Open when the board started, closed by the board after 5 min"]);
  // A flap that is added is asked at once. One that is caught moving says "neither open nor closed" in the answer that opens its line.
  assert.deepEqual(told([at(0, "learned"), at(3, "opened", 1), at(200, "closed")]), ["10:00 Left: Flap added", "10:00 Left: Open when it was added, closed by someone after 3 min"]);
  assert.deepEqual(told([at(0, "press"), at(8, "odd", 2), at(8, "opened"), at(23, "closed")]), ["10:00 Left: Open 15 s, closed by someone"]);
  assert.deepEqual(told([at(8, "opened"), at(300, "warning", 5), at(305, "sent", 1), at(317, "odd", 2), at(322, "autoclosed")]), ["10:00 Left: Open 5 min, closed by the board"]);
  assert.deepEqual(told([at(0, "odd", 2), at(600, "opened"), at(660, "closed")]), ["10:00 Left: Neither open nor closed (02)", "10:10 Left: Open 1 min, closed by someone"]);
  // A new start in the middle: the board no longer knows of the opening.
  assert.deepEqual(told([at(0, "opened"), at(180, "boot", 0, null), at(182, "opened", 1), at(482, "closed")]), [
    "10:00 Left: Open 3 min, until the board started again",
    "10:03 Kitchen: The board started",
    "10:03 Left: Open when the board started, closed by someone after 5 min",
  ]);

  // Without an end: still open if the steps reach up to now, or open for longer than what was read.
  assert.deepEqual(told([at(0, "opened")], true), ["10:00 Left: Still open"]);
  assert.deepEqual(told([at(0, "opened"), at(300, "warning", 5), at(305, "sent", 1), at(317, "blocked", 3)], true), ["10:00 Left: Still open, did not close by itself"]);
  assert.deepEqual(told([at(2, "opened", 1)], true), ["10:00 Left: Open when the board started, still open"]);
  assert.deepEqual(told([at(0, "opened")]), ["10:00 Left: Open for more than a day"]);
  assert.deepEqual(lines([at(0, "opened")], new Date(start + 2.6 * 86_400_000), false)[0]!.text, "Open for more than 2 days", "whole days, rounded down");
  // The end was never told.
  assert.deepEqual(told([at(0, "opened"), at(600, "opened"), at(660, "closed")]), ["10:00 Left: Opened", "10:10 Left: Open 1 min, closed by someone"]);

  // Two flaps at once, each with its own line, and what is about no opening.
  assert.deepEqual(
    told([at(0, "opened"), at(10, "opened", 0, "Right"), at(60, "module", 0, null), at(90, "module", 1, null), at(130, "closed", 0, "Right"), at(300, "autoclosed"), at(400, "silent", 0, "Right"), at(500, "learned", 0, "Center")]),
    [
      "10:00 Left: Open 5 min, closed by the board",
      "10:00 Right: Open 2 min, closed by someone",
      "10:01 Kitchen: The radio module stopped answering",
      "10:01 Kitchen: The radio module answers",
      "10:06 Right: The drive stopped answering",
      "10:08 Center: Flap added",
    ],
  );
  // Opened and closed again before the board could ask: two presses and nothing else. A press long before an opening stands alone.
  assert.deepEqual(told([at(0, "press"), at(5, "press"), at(600, "press"), at(1200, "press"), at(1208, "opened"), at(1300, "closed")]), ["10:00 Left: Switch pressed twice", "10:10 Left: Switch pressed", "10:20 Left: Open 2 min, closed by someone"]);
  // What ends an opening that began before the steps is a line of its own.
  assert.deepEqual(told([at(0, "warning", 5), at(5, "sent", 1), at(17, "autoclosed")]), ["10:00 Left: Warning given", "10:00 Left: Closing press sent", "10:00 Left: Closed by the board"]);
});

test("the dark colours are the brand's own", () => {
  // borden.css is generated and has them for a page that sets data-theme. The
  // site follows the device instead, with a copy that must not drift.
  const read = (file: string) => readFileSync(new URL(`../src/styles/${file}`, import.meta.url), "utf8");
  const tokens = (css: string) => [...css.matchAll(/^\s*(--[\w-]+):\s*([^;]+);/gm)].map(([, name, value]) => `${name}: ${value}`);
  const brand = /\[data-theme="dark"\] \{\n([^}]*)\}/.exec(read("borden.css"))![1]!;
  const site = /@media \(prefers-color-scheme: dark\) \{\n\s*:root \{\n([^}]*)\}/.exec(read("site.css"))![1]!;
  assert.ok(tokens(brand).length > 20);
  assert.deepEqual(tokens(site), tokens(brand));
});

test("the server ends when it is told to", async () => {
  const exit = fileURLToPath(new URL("../docker/exit.mjs", import.meta.url));
  const child = spawn(process.execPath, ["--import", exit, "-e", "console.log('up'); setInterval(() => {}, 1000)"], { stdio: ["ignore", "pipe", "inherit"] });
  await new Promise((resolve) => child.stdout.once("data", resolve));
  const ended = new Promise((resolve) => child.once("exit", (code, signal) => resolve([code, signal])));
  child.kill("SIGTERM");
  assert.deepEqual(await ended, [0, null], "by itself, not only because the system ends it");
});
