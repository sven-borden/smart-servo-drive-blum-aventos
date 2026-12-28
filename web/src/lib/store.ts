// Everything the site keeps, in Postgres.
import { createHash, randomBytes } from "node:crypto";
import pg from "pg";
import { boardName, HOLD_MINUTES, type Message, quietLeft, reply, type Settings } from "./sync.ts";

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
  buzzer: boolean;
  warn_s: number;
  last_seen: Date | null;
  started_at: Date | null;
  firmware: string | null;
  module_ok: boolean | null;
  module_faults: number | null;
  wifi_dbm: number | null;
  wifi_channel: number | null;
  timed: boolean;
  quiet_from: string | null;
  quiet_to: string | null;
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

const BOARD =
  "id, name, created_at, rev, board_rev, buzzer, warn_s, last_seen, started_at, firmware, module_ok, module_faults, wifi_dbm, wifi_channel, timed, quiet_from, quiet_to, told_at";

export async function boards(): Promise<Board[]> {
  return (await db().query<Board>(`select ${BOARD} from boards order by id`)).rows;
}
/** From left to right, as they hang. */
export async function flaps(): Promise<Flap[]> {
  return (await db().query<Flap>("select * from flaps where removed_at is null order by board_id, place, name, id")).rows;
}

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

// What is undefined stays as it is.

export async function setBoard(boardId: number, change: { buzzer?: boolean | undefined; warnS?: number | undefined }): Promise<void> {
  await db().query(
    `update boards set buzzer = coalesce($2, buzzer), warn_s = coalesce($3, warn_s), rev = rev + 1
     where id = $1 and rev > 0 and (buzzer, warn_s) is distinct from (coalesce($2::boolean, buzzer), coalesce($3::integer, warn_s))`,
    [boardId, change.buzzer, change.warnS],
  );
}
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

/** No buzzer between two Swiss times, or null for none. */
export async function setQuiet(boardId: number, from: string | null, to: string | null): Promise<void> {
  await db().query("update boards set quiet_from = $2, quiet_to = $3 where id = $1", [boardId, from, to]);
}
/** For an hour the board does not close this flap by itself; or that hour ends now. */
export async function setHold(boardId: number, id: string, hold: boolean): Promise<void> {
  await db().query(
    `update flaps f set hold_until = case when $3 then now() + make_interval(mins => $4) end
     from boards b where b.id = f.board_id and b.timed and f.board_id = $1 and f.id = $2 and f.removed_at is null`,
    [boardId, id, hold, HOLD_MINUTES],
  );
}
/** The cabinet's width in cm, for the drawing. */
export async function setWidth(boardId: number, id: string, width: number): Promise<void> {
  await db().query("update flaps set width = $3 where board_id = $1 and id = $2", [boardId, id, width]);
}
/** Changes places with the neighbour on the left (-1) or on the right (1). */
export async function moveFlap(boardId: number, id: string, by: -1 | 1): Promise<void> {
  await transaction(async (c) => {
    await c.query("select 1 from boards where id = $1 for update", [boardId]);
    const { rows } = await c.query<{ id: string }>("select id from flaps where board_id = $1 and removed_at is null order by place, name, id", [boardId]);
    const order = rows.map((row) => row.id);
    const at = order.indexOf(id);
    if (at < 0 || !order[at + by]) return;
    order.splice(at + by, 0, ...order.splice(at, 1));
    await c.query("update flaps f set place = o.place from unnest($2::text[]) with ordinality o (id, place) where f.board_id = $1 and f.id = o.id", [boardId, order]);
  });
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
    // by then the site's may be newer.
    const boardWins = (m.dirty && !board.taken) || board.rev === 0;
    await c.query(
      `update boards set last_seen = now(), started_at = now() - make_interval(secs => $2), firmware = $3, module_ok = $4,
         module_faults = $5, wifi_dbm = $6, wifi_channel = $7, board_rev = $8, timed = $9, told_at = null where id = $1`,
      [board.id, m.up, m.fw, m.module, m.faults, m.rssi ?? null, m.channel ?? null, m.rev, m.quiet !== undefined],
    );
    if (boardWins)
      await c.query(
        "update boards set buzzer = $2, warn_s = $3, rev = greatest(rev, $4) + 1, edit_boot = $5, edit_number = $6 where id = $1",
        [board.id, m.buzzer, m.warn, m.rev, m.boot, m.edit],
      );

    for (const flap of m.flaps) {
      await c.query(
        `insert into flaps as f (board_id, id, name, auto_close, delay_s, state, state_since, closes_at, answered_at, listened, heard, missed, trouble, held_until)
         values ($1, $2, $3, $4, $5, $6, now() - make_interval(secs => $7),
           case when $8 >= 0 then now() + make_interval(secs => $8) end,
           case when $9 >= 0 then now() - make_interval(secs => $9) end, $10, $11, $12, $14,
           case when $15 > 0 then now() + make_interval(secs => $15) end)
         on conflict (board_id, id) do update set
           name = case when $13 then excluded.name else f.name end,
           auto_close = case when $13 then excluded.auto_close else f.auto_close end,
           delay_s = case when $13 then excluded.delay_s else f.delay_s end,
           state = excluded.state, state_since = excluded.state_since, closes_at = excluded.closes_at,
           answered_at = excluded.answered_at, listened = excluded.listened, heard = excluded.heard, missed = excluded.missed, trouble = excluded.trouble,
           held_until = excluded.held_until, told_at = case when excluded.state = 'blocked' then f.told_at end, removed_at = null`,
        [board.id, flap.id, boardName(flap.name) || flap.id, flap.auto, flap.delay, flap.state, flap.for, flap.left, flap.asked, flap.ears, flap.heard, flap.missed, boardWins, flap.trouble, flap.hold],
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

    const { quiet_from, quiet_to, ...settings } = (
      await c.query<Omit<Settings, "flaps" | "quiet"> & Pick<Board, "quiet_from" | "quiet_to">>("select rev, buzzer, warn_s, quiet_from, quiet_to from boards where id = $1", [board.id])
    ).rows[0]!;
    const list = await c.query<Settings["flaps"][number]>(
      `select id, name, auto_close, delay_s, greatest(0, ceil(extract(epoch from coalesce(hold_until, now()) - now())))::int as hold
       from flaps where board_id = $1 and removed_at is null order by id`,
      [board.id],
    );
    return reply({ ...settings, quiet: m.quiet === undefined ? undefined : quietLeft(quiet_from, quiet_to), flaps: list.rows }, ack);
  });
}

// ---------- history ----------

const HAPPENED = `select e.at, e.seq, e.kind, e.value, b.name as board, coalesce(f.name, e.flap_id) as flap
  from events e join boards b on b.id = e.board_id
  left join flaps f on f.board_id = e.board_id and f.id = e.flap_id
  order by e.at desc, e.seq desc`;

export const PAGE = 100;
/** Newest first. `page` counts from 0. One more than PAGE is returned if there are older ones. */
export async function history(page: number): Promise<Happened[]> {
  return (await db().query<Happened>(`${HAPPENED} limit $1 offset $2`, [PAGE + 1, page * PAGE])).rows;
}
/** All of it, newest first. */
export async function wholeHistory(): Promise<Happened[]> {
  return (await db().query<Happened>(HAPPENED)).rows;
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
