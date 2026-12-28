// Everything the site keeps, in Postgres.
import { createHash, randomBytes } from "node:crypto";
import pg from "pg";
import { boardName, type Message, reply, type Settings } from "./sync.ts";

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
  "id, name, created_at, rev, board_rev, buzzer, warn_s, last_seen, started_at, firmware, module_ok, module_faults, wifi_dbm, wifi_channel";

export async function boards(): Promise<Board[]> {
  return (await db().query<Board>(`select ${BOARD} from boards order by id`)).rows;
}
export async function flaps(): Promise<Flap[]> {
  return (await db().query<Flap>("select * from flaps where removed_at is null order by board_id, name, id")).rows;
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
         module_faults = $5, wifi_dbm = $6, wifi_channel = $7, board_rev = $8 where id = $1`,
      [board.id, m.up, m.fw, m.module, m.faults, m.rssi ?? null, m.channel ?? null, m.rev],
    );
    if (boardWins)
      await c.query(
        "update boards set buzzer = $2, warn_s = $3, rev = greatest(rev, $4) + 1, edit_boot = $5, edit_number = $6 where id = $1",
        [board.id, m.buzzer, m.warn, m.rev, m.boot, m.edit],
      );

    for (const flap of m.flaps) {
      await c.query(
        `insert into flaps as f (board_id, id, name, auto_close, delay_s, state, state_since, closes_at, answered_at, listened, heard, missed, trouble)
         values ($1, $2, $3, $4, $5, $6, now() - make_interval(secs => $7),
           case when $8 >= 0 then now() + make_interval(secs => $8) end,
           case when $9 >= 0 then now() - make_interval(secs => $9) end, $10, $11, $12, $14)
         on conflict (board_id, id) do update set
           name = case when $13 then excluded.name else f.name end,
           auto_close = case when $13 then excluded.auto_close else f.auto_close end,
           delay_s = case when $13 then excluded.delay_s else f.delay_s end,
           state = excluded.state, state_since = excluded.state_since, closes_at = excluded.closes_at,
           answered_at = excluded.answered_at, listened = excluded.listened, heard = excluded.heard, missed = excluded.missed, trouble = excluded.trouble,
           removed_at = null`,
        [board.id, flap.id, boardName(flap.name) || flap.id, flap.auto, flap.delay, flap.state, flap.for, flap.left, flap.asked, flap.ears, flap.heard, flap.missed, boardWins, flap.trouble],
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

    const settings = (await c.query<Omit<Settings, "flaps">>("select rev, buzzer, warn_s from boards where id = $1", [board.id])).rows[0]!;
    const list = await c.query<Settings["flaps"][number]>(
      "select id, name, auto_close, delay_s from flaps where board_id = $1 and removed_at is null order by id",
      [board.id],
    );
    return reply({ ...settings, flaps: list.rows }, ack);
  });
}

// ---------- history ----------

export const PAGE = 100;
/** Newest first. `page` counts from 0. One more than PAGE is returned if there are older ones. */
export async function history(page: number): Promise<Happened[]> {
  const { rows } = await db().query<Happened>(
    `select e.at, e.seq, e.kind, e.value, b.name as board, coalesce(f.name, e.flap_id) as flap
     from events e join boards b on b.id = e.board_id
     left join flaps f on f.board_id = e.board_id and f.id = e.flap_id
     order by e.at desc, e.seq desc limit $1 offset $2`,
    [PAGE + 1, page * PAGE],
  );
  return rows;
}

export interface Month { opened: number; autoclosed: number; blocked: number }
export async function lastMonth(): Promise<Month> {
  const { rows } = await db().query<Month>(
    `select count(*) filter (where kind = 'opened')::int as opened,
            count(*) filter (where kind = 'autoclosed')::int as autoclosed,
            count(*) filter (where kind = 'blocked')::int as blocked
     from events where at > now() - interval '30 days'`,
  );
  return rows[0]!;
}
