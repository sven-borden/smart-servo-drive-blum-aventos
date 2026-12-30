// Everything the site keeps, in Postgres.
import { createHash, randomBytes } from "node:crypto";
import pg from "pg";
import { boardName, HOLD_MINUTES, type Message, reply, type Settings } from "./sync.ts";

let pool: pg.Pool | undefined;
export function db(): pg.Pool {
  if (!pool) {
    const connectionString = process.env["DATABASE_URL"];
    if (!connectionString) throw new Error("DATABASE_URL is not set");
    pool = new pg.Pool({ connectionString, max: 5, connectionTimeoutMillis: 5000 });
    pool.on("error", (error) => console.error("flaps: database connection lost:", error.message));
  }
  return pool;
}

async function transaction<T>(work: (c: pg.PoolClient) => Promise<T>): Promise<T> {
  const client = await db().connect();
  // Without this, a connection that breaks between two queries ends the whole server.
  const lost = (error: Error) => console.error("flaps: database connection lost:", error.message);
  client.on("error", lost);
  try {
    await client.query("begin");
    const result = await work(client);
    await client.query("commit");
    return result;
  } catch (error) {
    await client.query("rollback").catch(() => {});
    throw error;
  } finally {
    client.off("error", lost);
    client.release();
  }
}

export interface Board {
  id: number;
  name: string;
  created_at: Date;
  rev: number;
  board_rev: number;
  warn_s: number;
  last_seen: Date | null;
  started_at: Date | null;
  firmware: string | null;
  module_ok: boolean | null;
  module_faults: number | null;
  module_told_at: Date | null;
  wifi_dbm: number | null;
  wifi_channel: number | null;
  told_at: Date | null;
}
export interface Flap {
  board_id: number;
  id: string;
  name: string;
  auto_close: boolean;
  delay_s: number;
  state: Message["flaps"][number]["state"];
  trouble: number;
  state_since: Date;
  closes_at: Date | null;
  answered_at: Date | null;
  listened: boolean;
  heard: number;
  missed: number;
  place: number;
  width: number;
  hold_until: Date | null;
  held_until: Date | null;
  told_at: Date | null;
}
export interface Happened {
  at: Date;
  seq: number;
  kind: string;
  value: number;
  flap: string | null;
  board: string;
}

// The table also has buzzer, timed, quiet_from and quiet_to, unused since the
// buzzer was given up on 2026-12-28.
const BOARD =
  "id, name, created_at, rev, board_rev, warn_s, last_seen, started_at, firmware, module_ok, module_faults, module_told_at, wifi_dbm, wifi_channel, told_at";

export async function boards(): Promise<Board[]> {
  return (await db().query<Board>(`select ${BOARD} from boards order by id`)).rows;
}
/** From left to right, as they hang. */
export async function flaps(): Promise<Flap[]> {
  return (await db().query<Flap>("select * from flaps where removed_at is null order by board_id, place, name, id")).rows;
}
// The site cannot know how the cabinets hang. Until somebody says so, a flap's
// place is this number or more: new ones line up on the right, in the order the
// board lists them. Arranged cabinets count from 1.
const UNPLACED = 1000;
/** True once somebody has put a board's cabinets in order, or has said that the order is right. */
export const arranged = (own: Flap[]) => own.some((flap) => flap.place < UNPLACED);

// ---------- the board's key ----------

const keyHash = (key: string) => createHash("sha256").update(key).digest();

/** A new board. The key is returned once and only its hash kept. */
export async function addBoard(name: string): Promise<string> {
  const key = randomBytes(24).toString("base64url");
  await db().query("insert into boards (name, key_hash) values ($1, $2)", [name, keyHash(key)]);
  return key;
}
export async function newKey(boardId: number): Promise<string | undefined> {
  const key = randomBytes(24).toString("base64url");
  const { rowCount } = await db().query("update boards set key_hash = $2 where id = $1", [boardId, keyHash(key)]);
  return rowCount ? key : undefined;
}
export async function removeBoard(boardId: number): Promise<void> {
  await db().query("delete from boards where id = $1", [boardId]);
}

// ---------- settings ----------

export async function setWarning(boardId: number, seconds: number): Promise<void> {
  await db().query("update boards set warn_s = $2, rev = rev + 1 where id = $1 and rev > 0 and warn_s <> $2", [boardId, seconds]);
}
/** What is undefined stays as it is. */
export async function setFlap(
  boardId: number,
  id: string,
  change: { name?: string | undefined; autoClose?: boolean | undefined; delayS?: number | undefined },
): Promise<void> {
  // The board's row is locked first, as in sync(): in the other order the two could wait for each other.
  await db().query(
    `with board as materialized (select id from boards where id = $1 for update),
     changed as (
       update flaps f set name = coalesce($3, name), auto_close = coalesce($4, auto_close), delay_s = coalesce($5, delay_s)
       from board where f.board_id = board.id and f.id = $2 and removed_at is null
         and (name, auto_close, delay_s) is distinct from
             (coalesce($3::text, name), coalesce($4::boolean, auto_close), coalesce($5::integer, delay_s))
       returning board_id)
     update boards set rev = rev + 1 where id in (select board_id from changed)`,
    [boardId, id, change.name, change.autoClose, change.delayS],
  );
}

// The rest is not told to the board as a setting, so "rev" stays.

/** For an hour the board does not close this flap by itself; or that hour ends now. */
export async function setHold(boardId: number, id: string, hold: boolean): Promise<void> {
  await db().query(
    `update flaps set hold_until = case when $3 then now() + make_interval(mins => $4) end
     where board_id = $1 and id = $2 and removed_at is null`,
    [boardId, id, hold, HOLD_MINUTES],
  );
}
/** The cabinet's width in cm, for the drawing. */
export async function setWidth(boardId: number, id: string, width: number): Promise<void> {
  await db().query("update flaps set width = $3 where board_id = $1 and id = $2", [boardId, id, width]);
}
/** Numbers a board's cabinets from the left, after `change` has moved them; nothing happens if it says false. */
async function arrange(boardId: number, change: (order: string[]) => boolean): Promise<void> {
  await transaction(async (c) => {
    await c.query("select 1 from boards where id = $1 for update", [boardId]);
    const { rows } = await c.query<{ id: string }>("select id from flaps where board_id = $1 and removed_at is null order by place, name, id", [boardId]);
    const order = rows.map((row) => row.id);
    if (!change(order)) return;
    await c.query("update flaps f set place = o.place from unnest($2::text[]) with ordinality o (id, place) where f.board_id = $1 and f.id = o.id", [boardId, order]);
  });
}
/** Changes places with the neighbour on the left (-1) or on the right (1). */
export async function moveFlap(boardId: number, id: string, by: -1 | 1): Promise<void> {
  await arrange(boardId, (order) => {
    const at = order.indexOf(id);
    if (at < 0 || !order[at + by]) return false;
    order.splice(at + by, 0, ...order.splice(at, 1));
    return true;
  });
}
/** The cabinets hang as the page shows them. */
export async function keepOrder(boardId: number): Promise<void> {
  await arrange(boardId, (order) => order.length > 0);
}

// ---------- the exchange ----------

/** Takes a board's message in and returns the answer, or undefined for an unknown key. */
export async function sync(key: string, m: Message): Promise<string | undefined> {
  return transaction(async (c) => {
    // The lock keeps two exchanges, or an exchange and a change on the site, in line.
    const { rows } = await c.query<{ id: number; rev: number; taken: boolean }>(
      "select id, rev, coalesce(edit_boot = $2 and edit_number = $3, false) as taken from boards where key_hash = $1 for update",
      [keyHash(key), m.boot, m.edit],
    );
    const board = rows[0];
    if (!board) return undefined;

    // Settings changed on the board win, and those of a board met for the first
    // time. A change that was taken already comes again if the answer got lost:
    // by then the site's may be newer. Where the board wins, the site then holds
    // what the board has, under the number that the answer gives it: so
    // "board_rev" is that number at once, and no page says that the board still
    // has to take something.
    const boardWins = (m.dirty && !board.taken) || board.rev === 0;
    await c.query(
      `update boards set last_seen = now(), started_at = now() - make_interval(secs => $2), firmware = $3, module_ok = $4,
         module_since = case when $4 then null else coalesce(module_since, now()) end,
         module_told_at = case when $4 then null else module_told_at end,
         module_faults = $5, wifi_dbm = $6, wifi_channel = $7, board_rev = $8, told_at = null where id = $1`,
      [board.id, m.up, m.fw, m.module, m.faults, m.rssi ?? null, m.channel ?? null, m.rev],
    );
    if (boardWins)
      await c.query(
        "update boards set warn_s = $2, rev = greatest(rev, $3) + 1, board_rev = greatest(rev, $3) + 1, edit_boot = $4, edit_number = $5 where id = $1",
        [board.id, m.warn, m.rev, m.boot, m.edit],
      );

    for (const flap of m.flaps) {
      await c.query(
        `insert into flaps as f (board_id, id, name, auto_close, delay_s, state, state_since, closes_at, answered_at, listened, heard, missed, trouble, held_until, place)
         values ($1, $2, $3, $4, $5, $6, now() - make_interval(secs => $7),
           case when $8 >= 0 then now() + make_interval(secs => $8) end,
           case when $9 >= 0 then now() - make_interval(secs => $9) end, $10, $11, $12, $14,
           case when $15 > 0 then now() + make_interval(secs => $15) end,
           (select coalesce(max(place), $16::int - 1) + 1 from flaps where board_id = $1 and removed_at is null))
         on conflict (board_id, id) do update set
           name = case when $13 then excluded.name else f.name end,
           auto_close = case when $13 then excluded.auto_close else f.auto_close end,
           delay_s = case when $13 then excluded.delay_s else f.delay_s end,
           state = excluded.state, state_since = excluded.state_since,
           closes_at = case when excluded.state = 'warning' then coalesce(excluded.closes_at, f.closes_at) else excluded.closes_at end,
           answered_at = excluded.answered_at, listened = excluded.listened, heard = excluded.heard, missed = excluded.missed, trouble = excluded.trouble,
           held_until = excluded.held_until, told_at = case when excluded.state = 'blocked' then f.told_at end, removed_at = null`,
        [board.id, flap.id, boardName(flap.name) || flap.id, flap.auto, flap.delay, flap.state, flap.for, flap.left, flap.asked, flap.ears, flap.heard, flap.missed, boardWins, flap.trouble, flap.hold, UNPLACED],
      );
    }
    await c.query("update flaps set removed_at = now() where board_id = $1 and removed_at is null and not (id = any($2))", [
      board.id,
      m.flaps.map((flap) => flap.id),
    ]);

    // An answer that got lost makes the board send the same events again.
    let ack = 0;
    for (const e of m.events) {
      await c.query(
        `insert into events (board_id, boot, seq, at, flap_id, kind, value)
         values ($1, $2, $3, now() - make_interval(secs => $4), $5, $6, $7) on conflict do nothing`,
        [board.id, m.boot, e.seq, e.ago, e.flap || null, e.kind, e.value],
      );
      ack = Math.max(ack, e.seq);
    }
    // While the board warns it counts no time, so "closes_at" stays what it was:
    // the moment the time was up. The event says more exactly when the warning
    // began, and the page counts the seconds of the warning from there.
    await c.query(
      `update flaps f set closes_at = w.at
       from (select flap_id, max(at) as at from events where board_id = $1 and kind = 'warning' and at > now() - interval '2 minutes' group by flap_id) w
       where f.board_id = $1 and f.id = w.flap_id and f.state = 'warning' and f.removed_at is null`,
      [board.id],
    );

    const settings = (await c.query<Omit<Settings, "flaps">>("select rev, warn_s from boards where id = $1", [board.id])).rows[0]!;
    const list = await c.query<Settings["flaps"][number]>(
      `select id, name, auto_close, delay_s, greatest(0, ceil(extract(epoch from coalesce(hold_until, now()) - now())))::int as hold
       from flaps where board_id = $1 and removed_at is null order by id`,
      [board.id],
    );
    return reply({ ...settings, flaps: list.rows }, ack);
  });
}

// ---------- history ----------

const HAPPENED = `select e.at, e.seq, e.kind, e.value, b.name as board, coalesce(f.name, e.flap_id) as flap
  from events e join boards b on b.id = e.board_id
  left join flaps f on f.board_id = e.board_id and f.id = e.flap_id
  order by e.at desc, e.seq desc`;

/** All of it, newest first. */
export async function wholeHistory(): Promise<Happened[]> {
  return (await db().query<Happened>(HAPPENED)).rows;
}

/** A step with what tells the flaps and the boards apart, whatever their names. */
export interface Step extends Happened { board_id: number; flap_id: string | null }
/**
 * What happened from one moment up to another, oldest first. Within one start
 * of a board its own count decides the order, not the time: the site works the
 * time out from each call, and two calls can be a few seconds apart in that.
 */
export async function between(from: Date, to: Date): Promise<Step[]> {
  const { rows } = await db().query<Step>(
    `select at, seq, kind, value, board_id, flap_id, board, flap from (
       select e.at, e.boot, e.seq, e.kind, e.value, e.board_id, e.flap_id, b.name as board, coalesce(f.name, e.flap_id) as flap,
              max(e.at) over (partition by e.board_id, e.boot order by e.seq) as said
       from events e join boards b on b.id = e.board_id
       left join flaps f on f.board_id = e.board_id and f.id = e.flap_id
       where e.at >= $1 and e.at < $2
     ) s order by said, board_id, boot, seq`,
    [from, to],
  );
  return rows;
}

export interface Day { from: Date; to: Date; before: Date | null; after: Date | null }
/**
 * A Swiss day, given as 2026-12-30: its first moment and the first one after
 * it, 23 or 25 hours apart when the clocks change, and the nearest moments
 * before and after it at which something happened.
 */
export async function dayOf(day: string): Promise<Day> {
  const { rows } = await db().query<Day>(
    `with d as (select ($1::date)::timestamp at time zone 'Europe/Zurich' as "from", ($1::date + 1)::timestamp at time zone 'Europe/Zurich' as "to")
     select d."from", d."to", (select max(at) from events where at < d."from") as before, (select min(at) from events where at >= d."to") as after from d`,
    [day],
  );
  return rows[0]!;
}
/** When the oldest and the newest step were, if there is any. */
export async function span(): Promise<{ first: Date | null; last: Date | null }> {
  return (await db().query<{ first: Date | null; last: Date | null }>("select min(at) as first, max(at) as last from events")).rows[0]!;
}

export interface Numbers { opened: number; autoclosed: number; blocked: number }
/** What happened in the last `days` days. A flap found open when the board started was not opened then. */
export async function numbers(days: number, boardId?: number): Promise<Numbers> {
  const { rows } = await db().query<Numbers>(
    `select count(*) filter (where kind = 'opened' and value = 0)::int as opened,
            count(*) filter (where kind = 'autoclosed')::int as autoclosed,
            count(*) filter (where kind = 'blocked')::int as blocked
     from events where at > now() - make_interval(days => $1) and board_id = coalesce($2, board_id)`,
    [days, boardId],
  );
  return rows[0]!;
}

/** What is older than a year goes, and with it the flaps removed that long ago. */
export async function forget(): Promise<void> {
  await db().query("delete from events where at < now() - interval '1 year'");
  await db().query("delete from flaps where removed_at < now() - interval '1 year'");
}
