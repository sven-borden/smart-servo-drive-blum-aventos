// The built site, over HTTP, with a real Postgres.
import assert from "node:assert/strict";
import { after, before, test } from "node:test";
import { PASSPHRASE, start, url } from "./server.ts";

const message = (change: object = {}) => ({
  fw: "1.0.0", boot: 77, up: 100, rev: 0, dirty: 0, module: 1, faults: 0, buzzer: 0, warn: 5, rssi: -58, channel: 6, clash: 0,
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
  const line = async (r: Response, start: string) => (await r.text()).split("\n").find((l) => l.startsWith(start))?.slice(start.length);

  await t.test("shows nothing without the passphrase", async () => {
    for (const path of ["/", "/history", "/board"]) {
      const r = await s.visit(path);
      assert.equal(r.status, 303);
      assert.match(r.headers.get("location")!, /^\/enter/);
    }
    assert.equal((await s.send("/board", { act: "add", name: "x" })).status, 303);
    assert.equal((await s.db.query("select 1 from boards")).rowCount, 0);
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
    assert.match(text, /^flaps 1\nrev 1\nack 1\nset buzzer 0\nset warn 7\nflap 51A7F3 auto 1\n/);
    assert.ok(text.endsWith("\nend\n"));
    const page = await (await s.visit("/")).text();
    assert.match(page, /Flap 1/);
    assert.match(page, /Closes in 4 min/);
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
    assert.equal((await s.send("/", { board, flap: "51A7F3", name: "Gläser <oben>", minutes: "7.5" })).status, 303); // no "auto": off
    assert.equal((await s.send("/", { board, warn: "10", buzzer: "on" })).status, 303);
    const page = await (await s.visit("/")).text();
    assert.match(page, /takes the new settings/);
    assert.ok(page.includes("Gläser &lt;oben&gt;"));
    const text = await (await sync(message({ rev: 1 }))).text();
    for (const l of ["rev 3", "set buzzer 1", "set warn 10", "flap 51A7F3 auto 0", "flap 51A7F3 delay 450", "flap 51A7F3 name Gläser <oben>"])
      assert.ok(text.split("\n").includes(l), l);
    // Saved again without a change, or out of range: nothing new for the board.
    await s.send("/", { board, warn: "10", buzzer: "on" });
    await s.send("/", { board, warn: "1000" });
    await s.send("/", { board, flap: "51A7F3", name: "x", minutes: "900" });
    assert.equal(await line(await sync(message({ rev: 3 })), "rev "), "3");
  });

  await t.test("takes a change made on the board", async () => {
    const m = message({ rev: 3, dirty: 1, warn: 20 });
    m.flaps[0]!.delay = 600;
    const r = await sync(m);
    const text = await r.text();
    assert.match(text, /rev 4\n/);
    assert.match(text, /set warn 20\n/);
    assert.match(text, /delay 600\n/);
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
    assert.match(page, /No news from the board for 10 min/);
    assert.match(page, /Last seen: open/);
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
    const html = await (await s.send("/board", { act: "key", board: String(rows[0].id) })).text();
    assert.match(html, /class="key"/);
    assert.equal((await sync(message())).status, 401);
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
