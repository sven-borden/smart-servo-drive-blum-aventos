// The built site, over HTTP, with a real Postgres.
import assert from "node:assert/strict";
import { after, before, test } from "node:test";
import { PASSPHRASE, start, url } from "./server.ts";

const message = (change: object = {}) => ({
  fw: "1.0.0", boot: 77, up: 100, rev: 0, dirty: 0, module: 1, faults: 0, warn: 5, rssi: -58, channel: 6, clash: 0,
  flaps: [{ id: "51A7F3", name: "Flap 1", state: "open", auto: 1, delay: 300, for: 60, left: 240, raw: 3, asked: 5, ears: 1, heard: 4, missed: 1 }],
  events: [{ seq: 1, ago: 60, flap: "51A7F3", kind: "opened", value: 0 }],
  ...change,
});

test("the site", { skip: !url && "TEST_DATABASE_URL is not set" }, async (t) => {
  let s!: Awaited<ReturnType<typeof start>>;
  before(async () => { s = await start("site"); });
  after(() => s?.stop());
  let key = "";
  const sync = (body: unknown, k = key) =>
    fetch(`${s.site}/api/device/sync`, { method: "POST", headers: { authorization: `Bearer ${k}`, "content-type": "application/json" }, body: JSON.stringify(body) });
  /** Waits until a query of the site waits for a lock; returns its process. */
  const waiting = async (): Promise<number> => {
    for (let i = 0; i < 100; i++) {
      const { rows } = await s.db.query("select pid from pg_stat_activity where wait_event_type = 'Lock' and pg_backend_pid() = any(pg_blocking_pids(pid))");
      if (rows[0]) return rows[0].pid;
      await new Promise((resolve) => setTimeout(resolve, 20));
    }
    throw new Error("nothing waits");
  };
  const line = async (r: Response, start: string) => (await r.text()).split("\n").find((l) => l.startsWith(start))?.slice(start.length);

  await t.test("shows nothing without the passphrase", async () => {
    for (const path of ["/", "/history", "/history.csv", "/settings", "/board"]) {
      const r = await s.visit(path);
      assert.equal(r.status, 303);
      assert.match(r.headers.get("location")!, /^\/enter/);
    }
    assert.equal((await s.send("/board", { act: "add", name: "x" })).status, 303);
    assert.equal((await s.db.query("select 1 from boards")).rowCount, 0);
    assert.equal((await s.visit("/api/push", { method: "POST", body: JSON.stringify({ act: "find", endpoint: "x" }) })).status, 303);
    assert.equal((await s.send("/enter", { passphrase: "wrong" })).status, 401);
    assert.match((await s.visit("/enter")).headers.get("content-security-policy")!, /default-src 'self'/);
  });

  await t.test("opens with it", async () => {
    const r = await s.open();
    assert.equal(r.status, 303);
    assert.match(r.headers.get("set-cookie")!, /HttpOnly/);
    const behindProxy = await s.send("/enter", { passphrase: PASSPHRASE }, { "x-forwarded-proto": "https" });
    assert.match(behindProxy.headers.get("set-cookie")!, /Secure/);
    assert.match(await (await s.visit("/")).text(), /No board yet/);
  });

  await t.test("refuses forms from other websites", async () => {
    assert.equal((await s.send("/board", { act: "add", name: "x" }, { "sec-fetch-site": "cross-site" })).status, 403);
  });

  await t.test("refuses a board without its key, and nonsense", async () => {
    key = await s.key();
    assert.equal((await sync(message(), "another-key")).status, 401);
    assert.equal((await fetch(`${s.site}/api/device/sync`, { method: "POST" })).status, 401);
    assert.equal((await sync({ hello: 1 })).status, 400);
    assert.equal((await sync(message({ warn: 500 }))).status, 400);
    assert.match(await (await s.visit("/")).text(), /has not called yet/);
  });

  await t.test("takes the settings of a board it meets for the first time", async () => {
    const r = await sync(message({ warn: 7 }));
    assert.equal(r.status, 200);
    const text = await r.text();
    assert.match(text, /^flaps 1\nrev 1\nack 1\nset warn 7\nflap 51A7F3 auto 1\n/);
    assert.ok(text.endsWith("\nend\n"));
    const page = await (await s.visit("/")).text();
    assert.match(page, /Flap 1/);
    assert.match(page, /Flap 1 is open/, "the headline names the flap");
    assert.match(page, /It closes by itself in 4 min/);
    assert.match(page, /The board has these settings/, "they are the board's own: nothing is on its way");
  });

  await t.test("stores an event once, however often it is sent", async () => {
    await sync(message({ rev: 1 }));
    await sync(message({ rev: 1 }));
    assert.equal((await s.db.query("select 1 from events")).rowCount, 1);
    await sync(message({ rev: 1, boot: 78 })); // after a restart the numbers start again
    assert.equal((await s.db.query("select 1 from events")).rowCount, 2);
  });

  await t.test("gives the board the settings changed on the site", async () => {
    const { rows } = await s.db.query("select id from boards");
    const board = String(rows[0].id);
    const saved = await s.send("/settings", { act: "flap", board, flap: "51A7F3", name: "Gläser <oben>", width: "90" });
    assert.equal(saved.status, 303);
    assert.equal(saved.headers.get("location"), `/settings?at=f-${board}-51A7F3&said=saved#f-${board}-51A7F3`, "back to the cabinet, not to the top");
    assert.match(await (await s.visit(saved.headers.get("location")!)).text(), /<span class="bc-status bc-status--success" role="status">\s*Saved\s*<\/span>/);
    assert.equal((await s.send("/", { board, flap: "51A7F3", minutes: "7.5" })).headers.get("location"), `/?flap=${board}-51A7F3`);
    assert.equal((await s.send("/", { board, flap: "51A7F3", auto: "off" })).status, 303);
    assert.equal((await s.send("/settings", { act: "warning", board, warn: "10" })).status, 303);
    const page = await (await s.visit("/")).text();
    assert.match(page, /On its way to the board\. It confirms within a minute\./);
    assert.ok(page.includes("Gläser &lt;oben&gt;"));
    assert.match(page, /class="cab w90"/);
    const text = await (await sync(message({ rev: 1 }))).text();
    for (const l of ["rev 5", "set warn 10", "flap 51A7F3 auto 0", "flap 51A7F3 delay 450", "flap 51A7F3 name Gläser <oben>"])
      assert.ok(text.split("\n").includes(l), l);
    // Saved again without a change, or out of range: nothing new for the board.
    await s.send("/settings", { act: "warning", board, warn: "10" });
    await s.send("/settings", { act: "warning", board, warn: "1000" });
    await s.send("/settings", { act: "flap", board, flap: "51A7F3", name: "Gläser <oben>", width: "7" });
    await s.send("/", { board, flap: "51A7F3", minutes: "900" });
    assert.equal(await line(await sync(message({ rev: 5 })), "rev "), "5");
  });

  await t.test("takes a change made on the board", async () => {
    const m = message({ rev: 5, dirty: 1, warn: 20 });
    m.flaps[0]!.delay = 600;
    const r = await sync(m);
    const text = await r.text();
    assert.match(text, /rev 6\n/);
    assert.match(text, /set warn 20\n/);
    assert.match(text, /delay 600\n/);
    assert.match(await (await s.visit("/")).text(), /The board has these settings/, "what the board changed is not on its way to the board");
  });

  await t.test("takes it once, even if the answer got lost", async () => {
    const m = message({ rev: 6, dirty: 1, boot: 90, edit: 3, warn: 21 });
    assert.match(await (await sync(m)).text(), /rev 7\n/);
    const { rows } = await s.db.query("select id from boards");
    await s.send("/settings", { act: "warning", board: String(rows[0].id), warn: "30" });
    const again = await (await sync(m)).text();
    assert.match(again, /rev 8\n/);
    assert.match(again, /set warn 30\n/, "what was changed on the site meanwhile stays");
    assert.match(await (await sync(message({ rev: 8, dirty: 1, boot: 90, edit: 4, warn: 22 }))).text(), /set warn 22\n/, "the next change counts");
  });

  await t.test("saves only what was changed on the page", async () => {
    const shown = async () => [...(await (await s.visit("/settings")).text()).matchAll(/name="was" value="([^"]*)"/g)].map((m) => m[1]!.replaceAll("&amp;", "&"));
    const was = await shown();
    assert.equal(was.length, 2);
    const { rows } = await s.db.query("select id from boards");
    const board = String(rows[0].id);
    // Meanwhile, elsewhere: another name.
    await s.send("/settings", { act: "flap", board, flap: "51A7F3", name: "Tassen", width: "60" });
    // The old page: only the width and the seconds were changed on it.
    await s.send("/settings", { act: "flap", board, flap: "51A7F3", ...Object.fromEntries(new URLSearchParams(was[0])), width: "80", was: was[0]! });
    await s.send("/settings", { act: "warning", board, ...Object.fromEntries(new URLSearchParams(was[1])), warn: "8", was: was[1]! });
    assert.deepEqual((await s.db.query("select name, width from flaps where id = '51A7F3'")).rows[0], { name: "Tassen", width: 80 });
    assert.deepEqual((await s.db.query("select warn_s from boards")).rows[0], { warn_s: 8 });
    // Saved again as it was: the 8 seconds stay.
    await s.send("/settings", { act: "warning", board, ...Object.fromEntries(new URLSearchParams(was[1])), was: was[1]! });
    assert.equal((await s.db.query("select warn_s from boards")).rows[0].warn_s, 8);
  });

  await t.test("refuses numbers it cannot keep", async () => {
    assert.equal((await sync(message({ rssi: 1e12 }))).status, 400);
    const far = message();
    far.flaps[0]!.left = 1e10;
    assert.equal((await sync(far)).status, 400);
  });

  await t.test("says when a drive does not answer", async () => {
    const m = message();
    (m.flaps[0] as { trouble?: number }).trouble = 1;
    await sync(m);
    assert.match(await (await s.visit("/")).text(), /The drive does not answer/);
  });

  await t.test("saving and a board's call never wait for each other", async () => {
    const { rows } = await s.db.query("select id from boards");
    await s.db.query("begin; select 1 from boards for update");   // as a board's call does first
    const saved = s.send("/settings", { act: "flap", board: String(rows[0].id), flap: "51A7F3", name: "Verres" });
    await waiting();
    await s.db.query("select 1 from flaps for update nowait");   // and then: the flap is free
    await s.db.query("commit");
    assert.equal((await saved).status, 303);
    assert.equal((await s.db.query("select name from flaps where id = '51A7F3'")).rows[0].name, "Verres");
  });

  await t.test("lives on when the database drops a connection", async () => {
    await s.db.query("begin; select 1 from boards for update");
    const call = sync(message());
    await s.db.query("select pg_terminate_backend($1)", [await waiting()]);
    assert.equal((await call).status, 500);
    await s.db.query("commit");
    assert.equal((await sync(message())).status, 200);
  });

  await t.test("follows the board's list of flaps", async () => {
    const second = { ...message().flaps[0]!, id: "273456", name: "Plates", state: "closed", left: -1 };
    await sync(message({ rev: 4, dirty: 1, flaps: [...message().flaps, second] }));
    assert.match(await (await s.visit("/")).text(), /Plates/);
    await sync(message({ rev: 5, dirty: 1, events: [{ seq: 2, ago: 3, flap: "273456", kind: "removed", value: 0 }] }));
    assert.doesNotMatch(await (await s.visit("/")).text(), /Plates/);
    assert.match(await (await s.visit("/history")).text(), /Plates/, "its history keeps the name");
  });

  await t.test("says when the board is silent", async () => {
    await s.db.query("update boards set last_seen = now() - interval '10 minutes'");
    const page = await (await s.visit("/")).text();
    assert.match(page, /No news from the board/);
    assert.match(page, /For 10 min\. It goes on closing/);
    // What it said last, with the time, and not as if the flap had stayed open since.
    assert.match(page, /Open (at|on \d\d\.\d\d\.\d{4} at) \d\d:\d\d</);
    assert.match(page, /The board was to close it (at|on \d\d\.\d\d\.\d{4} at) \d\d:\d\d; it does that without this site\./);
    assert.doesNotMatch(page, /Keep open for 1 h|<progress/);
  });

  await t.test("shows the history in pages", async () => {
    await s.db.query(`insert into events select (select id from boards), 5, n, now() - n * interval '1 hour', '51A7F3', 'autoclosed', 0 from generate_series(1, 150) n`);
    const first = await (await s.visit("/history")).text();
    assert.match(first, /Closed by the board/);
    assert.match(first, /page=1/);
    assert.equal(first.match(/class="when"/g)?.length, 100);
    const second = await (await s.visit("/history?page=1")).text();
    assert.ok(second.match(/class="when"/g)!.length > 50);
    assert.equal((await s.visit("/history?page=-3")).status, 200);
  });

  await t.test("a new key ends the old one", async () => {
    const { rows } = await s.db.query("select id from boards");
    await s.send("/board", { act: "key", board: String(rows[0].id) });
    assert.equal((await sync(message())).status, 200, "not without the tick");
    const made = await s.send("/board", { act: "key", sure: "on", board: String(rows[0].id) });
    assert.equal(made.status, 303, "the key is not in the form's own answer, which a reload would send again");
    const fresh = await s.shown(made);
    assert.ok(fresh);
    assert.equal(await s.shown(made), undefined, "shown once");
    assert.match(await (await s.visit(made.headers.get("location")!)).text(), /The key was shown once/);
    assert.equal((await sync(message())).status, 401);
    assert.equal((await sync(message(), fresh)).status, 200);
    await s.send("/board", { act: "remove", board: String(rows[0].id) });
    assert.equal((await s.db.query("select 1 from boards")).rowCount, 1, "not without the tick");
    await s.send("/board", { act: "remove", sure: "on", board: String(rows[0].id) });
    assert.equal((await s.db.query("select 1 from events")).rowCount, 0);
  });

  await t.test("stops counting on a guesser", async () => {
    let last = 0;
    for (let i = 0; i < 12; i++) last = (await s.send("/enter", { passphrase: "wrong" }, { "x-forwarded-for": "9.9.9.9" })).status;
    assert.equal(last, 429);
    assert.equal((await s.send("/enter", { passphrase: "wrong" }, { "x-forwarded-for": "8.8.8.8" })).status, 401);
  });
});
