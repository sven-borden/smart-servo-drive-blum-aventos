// The drawing, the countdowns, the messages to the phones and the history as a
// file, on the built site with a real Postgres.
import assert from "node:assert/strict";
import { createDecipheriv, createECDH, createPublicKey, hkdfSync, randomBytes, verify } from "node:crypto";
import { createServer, type IncomingHttpHeaders } from "node:http";
import type { AddressInfo } from "node:net";
import { after, before, test } from "node:test";
import { start, url } from "./server.ts";

const flap = (id: string, name: string, change: object = {}) =>
  ({ id, name, state: "closed", trouble: 0, auto: 1, delay: 300, for: 60, left: -1, hold: 0, raw: 1, asked: 5, ears: 1, heard: 0, missed: 0, ...change });
const message = (change: object = {}) => ({
  fw: "1.3.0", boot: 77, up: 100, rev: 1, dirty: 0, edit: 0, module: 1, faults: 0, warn: 5, rssi: -58, channel: 6,
  flaps: [flap("51A7F3", "Glasses"), flap("273456", "Plates"), flap("AB12CD", "Pantry")],
  events: [],
  ...change,
});

/** A phone and its push service in one: it keeps what it was sent, decrypted (RFC 8291, aes128gcm). */
async function phone() {
  const ecdh = createECDH("prime256v1");
  const p256dh = ecdh.generateKeys();
  const auth = randomBytes(16);
  const got: { note: { title: string; body: string; tag: string }; headers: IncomingHttpHeaders }[] = [];
  let answer = 201, asked = 0;
  const server = createServer(async (request, response) => {
    const chunks: Buffer[] = [];
    for await (const chunk of request) chunks.push(chunk);
    const body = Buffer.concat(chunks);
    const salt = body.subarray(0, 16), sender = body.subarray(21, 21 + body[20]!), sealed = body.subarray(21 + body[20]!);
    const secret = ecdh.computeSecret(sender);
    const ikm = Buffer.from(hkdfSync("sha256", secret, auth, Buffer.concat([Buffer.from("WebPush: info\0"), p256dh, sender]), 32));
    const key = Buffer.from(hkdfSync("sha256", ikm, salt, "Content-Encoding: aes128gcm\0", 16));
    const nonce = Buffer.from(hkdfSync("sha256", ikm, salt, "Content-Encoding: nonce\0", 12));
    const open = createDecipheriv("aes-128-gcm", key, nonce).setAuthTag(sealed.subarray(-16));
    const plain = Buffer.concat([open.update(sealed.subarray(0, -16)), open.final()]);
    if (answer < 300) got.push({ note: JSON.parse(plain.subarray(0, plain.lastIndexOf(2)).toString()), headers: request.headers });
    asked++;
    response.writeHead(answer).end();
  });
  await new Promise<void>((resolve) => server.listen(0, "127.0.0.1", resolve));
  return {
    got,
    endpoint: `http://127.0.0.1:${(server.address() as AddressInfo).port}/a-phone`,
    keys: { p256dh: p256dh.toString("base64url"), auth: auth.toString("base64url") },
    answers(status: number) { answer = status; asked = 0; },
    asked: () => asked,
    stop: () => { server.close(); server.closeAllConnections(); },
  };
}

test("the extras", { skip: !url && "TEST_DATABASE_URL is not set" }, async (t) => {
  let s!: Awaited<ReturnType<typeof start>>;
  let site!: typeof import("../src/lib/tell.ts") & typeof import("../src/lib/store.ts");
  let mobile!: Awaited<ReturnType<typeof phone>>;
  let key = "", board = "";
  before(async () => {
    s = await start("extras");
    process.env["DATABASE_URL"] = s.href;
    site = { ...(await import("../src/lib/tell.ts")), ...(await import("../src/lib/store.ts")) };
    mobile = await phone();
    await s.open();
    key = await s.key();
    board = String((await s.db.query("select id from boards")).rows[0].id);
    await sync(message({ rev: 0 }));
  });
  after(async () => {
    mobile?.stop();
    await site?.db().end();
    await s?.stop();
  });
  const sync = async (body: unknown) => {
    const r = await fetch(`${s.site}/api/device/sync`, { method: "POST", headers: { authorization: `Bearer ${key}`, "content-type": "application/json" }, body: JSON.stringify(body) });
    assert.equal(r.status, 200);
    return (await r.text()).split("\n");
  };
  const home = async (path = "/") => (await s.visit(path)).text();
  const push = async (body: object) => s.visit("/api/push", { method: "POST", headers: { "content-type": "application/json" }, body: JSON.stringify(body) });
  const until = async (done: () => boolean | Promise<boolean>, what: string) => {
    for (let i = 0; i < 100; i++) {
      if (await done()) return;
      await new Promise((resolve) => setTimeout(resolve, 20));
    }
    assert.fail(what);
  };
  const blocked = message({ flaps: [flap("51A7F3", "Glasses", { state: "blocked", for: 2 }), flap("273456", "Plates"), flap("AB12CD", "Pantry")] });

  await t.test("the cabinets change places", async () => {
    const order = async () => [...(await home()).matchAll(/<b class="label">(\w+)<\/b>/g)].map((m) => m[1]).join(" ");
    const asks = /Do the cabinets hang in this order\?/;
    assert.equal(await order(), "Glasses Plates Pantry", "as the board lists them, whatever their names, until somebody says how they hang");
    assert.match(await home(), asks);
    assert.match(await home("/settings"), /This order is right/);
    assert.equal((await s.send("/", { board, order: "right" })).headers.get("location"), "/");
    assert.equal(await order(), "Glasses Plates Pantry");
    assert.doesNotMatch(await home(), asks, "somebody has said so");
    assert.doesNotMatch(await home("/settings"), /This order is right/);
    const moved = await s.send("/settings", { act: "right", board, flap: "51A7F3" });
    assert.equal(moved.headers.get("location"), `/settings?at=f-${board}-51A7F3&said=moved#f-${board}-51A7F3`);
    assert.equal(await order(), "Plates Glasses Pantry");
    await s.send("/settings", { act: "left", board, flap: "AB12CD" });
    assert.equal(await order(), "Plates Pantry Glasses");
    await s.send("/settings", { act: "right", board, flap: "51A7F3" });
    await s.send("/settings", { act: "left", board, flap: "273456" });
    await s.send("/settings", { act: "left", board, flap: "FFFFFF" });
    assert.equal(await order(), "Plates Pantry Glasses", "the ends stay the ends");
    await sync(message({ flaps: [...message().flaps, flap("0A0B0C", "Aprons")] }));
    assert.equal(await order(), "Plates Pantry Glasses Aprons", "a new one hangs on the right, whatever its name");
    await sync(message());
    assert.equal((await s.db.query("select rev from boards")).rows[0].rev, 1, "the board has nothing to do with it");
  });

  await t.test("the page shows the flap that was asked for", async () => {
    assert.match(await home(`/?flap=${board}-273456`), /<section aria-label="Plates"/);
    assert.match(await home(`/?flap=nonsense`), /<section aria-label="\w+"/);
  });

  await t.test("a flap is kept open for an hour", async () => {
    const open = message({ flaps: [flap("51A7F3", "Glasses", { state: "open", left: 240 }), flap("273456", "Plates"), flap("AB12CD", "Pantry")] });
    assert.ok((await sync(open)).includes("flap 51A7F3 hold 0"));
    assert.match(await home(), /Keep open for 1 h/);
    await s.send("/", { board, flap: "51A7F3", hold: "on" });
    let page = await home();
    assert.match(page, /It is not closed by itself before \d\d:\d\d\./);
    assert.match(page, /Let it close by itself again/);
    assert.match(page, /On its way to the board/);
    const line = (await sync(open)).find((l) => l.startsWith("flap 51A7F3 hold "))!;
    assert.ok(Number(line.split(" ").at(-1)) > 3590, line);
    await sync({ ...open, flaps: open.flaps.map((f, i) => (i ? f : { ...f, left: -1, hold: 3580 })) });
    page = await home();
    assert.match(page, /The board has these settings/);
    await s.send("/", { board, flap: "51A7F3", hold: "off" });
    page = await home();
    assert.match(page, /On its way to the board/);
    assert.match(page, /The board counts the 5 min again when it has heard this\./);
    assert.ok((await sync(message())).includes("flap 51A7F3 hold 0"));
  });

  await t.test("takes the subscription of a real push service only", async () => {
    const { keys } = mobile;
    assert.equal((await push({ act: "on", subscription: { endpoint: mobile.endpoint, keys } })).status, 400);
    assert.equal((await push({ act: "on" })).status, 400);
    const endpoint = "https://web.push.apple.com/test";
    const { id } = (await (await push({ act: "on", subscription: { endpoint, expirationTime: null, keys } })).json()) as { id: number };
    assert.ok(id > 0);
    assert.deepEqual(await (await push({ act: "on", subscription: { endpoint, keys } })).json(), { id }, "the same phone again");
    assert.deepEqual(await (await push({ act: "find", endpoint })).json(), { id });
    assert.match(await home("/settings"), /1 device receives[^]*since \d\d\.\d\d\.\d{4}, \d\d:\d\d</);
    await push({ act: "off", endpoint });
    assert.deepEqual(await (await push({ act: "find", endpoint })).json(), {});
    assert.deepEqual(await (await push({ act: "test", endpoint })).json(), { sent: false });
  });

  // From here on the phone is a server of this test; the site would not take its address.
  const connect = () => s.db.query("insert into phones (endpoint, p256dh, auth, name) values ($1, $2, $3, 'iPhone')", [mobile.endpoint, mobile.keys.p256dh, mobile.keys.auth]);

  await t.test("sends a test, signed with the site's key", async () => {
    await connect();
    assert.deepEqual(await (await push({ act: "test", endpoint: mobile.endpoint })).json(), { sent: true });
    const { note, headers } = mobile.got.shift()!;
    assert.equal(note.body, "Messages reach this device.");
    assert.equal(headers["urgency"], "high");
    assert.equal(headers["content-encoding"], "aes128gcm");
    const [, token, k] = /^vapid t=(.+), k=(.+)$/.exec(headers["authorization"]!)!;
    const page = await home("/settings");
    assert.ok(page.includes(`data-key="${k}"`), "the key the phones subscribe with");
    const point = Buffer.from(k!, "base64url");
    const jwk = { kty: "EC", crv: "P-256", x: point.subarray(1, 33).toString("base64url"), y: point.subarray(33).toString("base64url") };
    const [head, claims, signature] = token!.split(".");
    assert.ok(verify("sha256", Buffer.from(`${head}.${claims}`), { key: createPublicKey({ key: jwk, format: "jwk" }), dsaEncoding: "ieee-p1363" }, Buffer.from(signature!, "base64url")));
    assert.equal(JSON.parse(Buffer.from(claims!, "base64url").toString()).aud, new URL(mobile.endpoint).origin);
  });

  await t.test("tells the phone once that a flap did not close", async () => {
    await sync(blocked);
    await until(() => mobile.got.length > 0, "no message came");
    assert.deepEqual(mobile.got.map((m) => m.note.title), ["Glasses did not close"]);
    assert.match(mobile.got[0]!.note.body, /^(At|On \d\d\.\d\d\.\d{4} at) \d\d:\d\d, something kept it from closing\. /, "with the time: it may be read much later");
    assert.match(await home(), /Glasses did not close[^]*Message sent at \d\d:\d\d\./);
    await sync(blocked);
    await site.tell();
    assert.equal(mobile.got.length, 1, "not again for the same");
    await sync(message());
    await sync(blocked);
    await until(() => mobile.got.length === 2, "but again the next time");
    await sync(message());
    mobile.got.length = 0;
  });

  await t.test("tries again when the push service has a bad moment", async () => {
    mobile.answers(503);
    await sync(blocked);
    const told = async () => (await s.db.query("select told_at from flaps where id = '51A7F3'")).rows[0].told_at !== null;
    await until(async () => mobile.asked() === 1 && !(await told()), "the site keeps it for later");
    await site.tell();   // as the clock does every minute
    assert.equal(await told(), false);
    mobile.answers(201);
    await site.tell();
    assert.equal(mobile.got.length, 1);
    assert.equal(await told(), true);
    await sync(message());
    mobile.got.length = 0;
  });

  await t.test("tells the phone when the board is silent for 10 minutes", async () => {
    const long = new Date(0);   // the site has been up for ever
    await s.db.query("update boards set last_seen = now() - interval '9 minutes'");
    await site.tell(long);
    assert.equal(mobile.got.length, 0);
    await s.db.query("update boards set last_seen = now() - interval '11 minutes'");
    await site.tell(new Date());
    assert.equal(mobile.got.length, 0, "a site that has just started has not listened for 10 minutes itself");
    await site.tell(long);
    await site.tell(long);
    assert.deepEqual(mobile.got.map((m) => m.note.title), ["No news from the board"]);
    assert.match(mobile.got[0]!.note.body, /^Its last call was (at|on \d\d\.\d\d\.\d{4} at) \d\d:\d\d\. /);
    assert.match(await home(), /No news from the board[^]*Message sent at/);
    await sync(message());
    assert.equal((await s.db.query("select told_at from boards")).rows[0].told_at, null);
    mobile.got.length = 0;
  });

  await t.test("tells the phone when the board has been without its radio module for 10 minutes", async () => {
    const since = async () => (await s.db.query("select module_since, module_told_at from boards")).rows[0] as { module_since: Date | null; module_told_at: Date | null };
    await sync(message({ module: 0 }));
    await site.tell();
    assert.ok((await since()).module_since, "the site notes since when");
    assert.equal(mobile.got.length, 0, "not at once: a module can answer again after a moment");
    assert.doesNotMatch(await home(), /Message sent at/);
    await s.db.query("update boards set module_since = now() - interval '11 minutes'");
    await sync(message({ module: 0 }));
    await until(() => mobile.got.length > 0, "no message came");
    await site.tell();
    assert.deepEqual(mobile.got.map((m) => m.note.title), ["The board cannot close the flaps"], "once");
    assert.match(mobile.got[0]!.note.body, /^Its radio module stopped answering (at|on \d\d\.\d\d\.\d{4} at) \d\d:\d\d\. Unplug the board/);
    assert.match(await home(), /The radio module does not answer[^]*Message sent at \d\d:\d\d\./);
    // It answers again: the next time counts from its own beginning.
    await sync(message());
    assert.deepEqual(await since(), { module_since: null, module_told_at: null });
    await sync(message({ module: 0 }));
    await site.tell();
    assert.equal(mobile.got.length, 1);
    // A board that is silent as well has its own message, and the site no longer knows about its module.
    await s.db.query("update boards set module_since = now() - interval '11 minutes', last_seen = now() - interval '3 minutes'");
    await site.tell();
    assert.equal(mobile.got.length, 1);
    await sync(message());
    mobile.got.length = 0;
  });

  await t.test("forgets a phone that is gone", async () => {
    mobile.answers(410);
    assert.deepEqual(await (await push({ act: "test", endpoint: mobile.endpoint })).json(), { sent: false });
    assert.equal((await site.phones()).length, 0);
    mobile.answers(201);
    await connect();
    await s.send("/settings", { act: "phone", phone: String((await site.phones())[0]!.id) });
    assert.equal((await site.phones()).length, 0, "or one removed on the page");
  });

  await t.test("gives the history as a file", async () => {
    await s.send("/settings", { act: "flap", board, flap: "273456", name: '=1+1;"x"' });
    await s.db.query("insert into events values ($1, 1, 1, '2026-12-24T17:05:09Z', '51A7F3', 'autoclosed', 0), ($1, 1, 2, '2026-12-24T18:00:00Z', '273456', 'opened', 0)", [board]);
    const r = await s.visit("/history.csv");
    const today = new Intl.DateTimeFormat("sv-SE", { timeZone: "Europe/Zurich" }).format(new Date());
    assert.equal(r.headers.get("content-disposition"), `attachment; filename="flaps-${today}.csv"`, "the Swiss day, also between midnight and 1 or 2 in the morning");
    const text = Buffer.from(await r.arrayBuffer()).toString();
    assert.equal(text, [
      "\uFEFFDate;Time;Board;Flap;What happened",
      `24.12.2026;19:00:00;Kitchen;"'=1+1;""x""";Opened`,
      "24.12.2026;18:05:09;Kitchen;Glasses;Closed by the board",
      "",
    ].join("\r\n"));
  });

  await t.test("counts the week, and keeps one year", async () => {
    await s.db.query("delete from events");
    const add = (seq: number, ago: string, kind: string, value = 0) => s.db.query("insert into events values ($1, 2, $2, now() - $3::interval, '51A7F3', $4, $5)", [board, seq, ago, kind, value]);
    await add(1, "1 day", "opened");
    await add(2, "1 day", "autoclosed");
    await add(3, "2 days", "opened", 1);
    await add(4, "8 days", "opened");
    await add(5, "364 days", "blocked");
    await add(6, "367 days", "blocked");
    assert.deepEqual(await site.numbers(7), { opened: 1, autoclosed: 1, blocked: 0 });
    assert.deepEqual(await site.numbers(30, Number(board)), { opened: 2, autoclosed: 1, blocked: 0 });
    assert.match(await home(), /Openings, 7 days<\/dt>\s*<dd class="bc-stat__value">1</);
    await site.forget();
    assert.deepEqual((await s.db.query("select seq from events order by seq")).rows.map((r) => r.seq), [1, 2, 3, 4, 5]);
  });

  await t.test("can be installed", async () => {
    const manifest = await (await fetch(`${s.site}/manifest.webmanifest`)).json() as { icons: { src: string; sizes: string }[]; display: string };
    assert.equal(manifest.display, "standalone");
    for (const { src, sizes } of [...manifest.icons, { src: "/apple-touch-icon.png", sizes: "180x180" }, { src: "/badge-96.png", sizes: "96x96" }]) {
      const png = Buffer.from(await (await fetch(s.site + src)).arrayBuffer());
      assert.equal(`${png.readUInt32BE(16)}x${png.readUInt32BE(20)}`, sizes, src);
    }
    assert.match((await fetch(`${s.site}/sw.js`)).headers.get("content-type")!, /javascript/);
  });
});
