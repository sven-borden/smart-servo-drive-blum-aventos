// Messages to the phones: a flap that did not close, a board that has been
// silent for 10 minutes, and one that has been without its radio module for as
// long. Web push: the message goes, encrypted for one browser, to the service of
// that browser's maker, which wakes the phone.
import { generateRequestDetails, generateVAPIDKeys } from "web-push";
import { z } from "zod";
import { address } from "./address.ts";
import { db, forget } from "./store.ts";
import { when } from "./words.ts";

export interface Phone { id: number; endpoint: string; p256dh: string; auth: string; name: string; created_at: Date }
interface Note { title: string; body: string; tag: string }

const SILENT_MINUTES = 10;
const MODULE_MINUTES = 10;   // a module that answers again after a moment is not worth a message
const MOST_PHONES = 20;

// ---------- the phones ----------

// This server posts to the address that a browser names, so only the makers'
// own services are taken: Apple, Google, Mozilla and Microsoft.
const SERVICES = /^(?:fcm\.googleapis\.com|(?:[a-z0-9-]+\.)+(?:push\.apple\.com|push\.services\.mozilla\.com|notify\.windows\.com))$/;
function isService(endpoint: string): boolean {
  if (!URL.canParse(endpoint)) return false;
  const { protocol, hostname, port, username, password } = new URL(endpoint);
  return protocol === "https:" && !port && !username && !password && SERVICES.test(hostname);
}
const bytes = (n: number) => z.string().max(200).refine((v) => /^[\w-]+=*$/.test(v) && Buffer.from(v, "base64url").length === n);
export const subscription = z.object({
  endpoint: z.string().max(2000).refine(isService),
  keys: z.object({ p256dh: bytes(65), auth: bytes(16) }),
});

export async function phones(): Promise<Phone[]> {
  return (await db().query<Phone>("select * from phones order by id")).rows;
}
/** Its number, or undefined if there are too many. The same browser again keeps its number. */
export async function addPhone(s: z.infer<typeof subscription>, name: string): Promise<number | undefined> {
  const { rows } = await db().query<{ id: number }>(
    `insert into phones (endpoint, p256dh, auth, name) select $1, $2, $3, $4
     where (select count(*) from phones where endpoint <> $1) < $5
     on conflict (endpoint) do update set p256dh = excluded.p256dh, auth = excluded.auth, name = excluded.name returning id`,
    [s.endpoint, s.keys.p256dh, s.keys.auth, name, MOST_PHONES],
  );
  return rows[0]?.id;
}
export async function findPhone(endpoint: string): Promise<Phone | undefined> {
  return (await db().query<Phone>("select * from phones where endpoint = $1", [endpoint])).rows[0];
}
export async function removePhone(id: number): Promise<void> {
  await db().query("delete from phones where id = $1", [id]);
}

/** What a browser calls itself, in a word. */
export function phoneName(userAgent: string): string {
  for (const name of ["iPhone", "iPad", "Android", "Windows", "Macintosh", "Linux"])
    if (userAgent.includes(name)) return { Android: "Android phone", Windows: "Windows computer", Macintosh: "Mac", Linux: "Linux computer" }[name] ?? name;
  return "Browser";
}

// ---------- sending ----------

/** What the push services know this site by. Made once, and kept: another one would end every subscription. */
export async function pushKey(): Promise<{ publicKey: string; privateKey: string }> {
  const read = () => db().query<{ publicKey: string; privateKey: string }>(`select public_key as "publicKey", private_key as "privateKey" from push_key`);
  const known = (await read()).rows[0];
  if (known) return known;
  const made = generateVAPIDKeys();
  await db().query("insert into push_key (public_key, private_key) values ($1, $2) on conflict do nothing", [made.publicKey, made.privateKey]);
  return (await read()).rows[0]!;
}

/** True if the phone's push service took the message. A phone that is gone is forgotten. */
export async function send(phone: Phone, note: Note): Promise<boolean> {
  const site = address();
  try {
    const { endpoint, method, headers, body } = generateRequestDetails(
      { endpoint: phone.endpoint, keys: { p256dh: phone.p256dh, auth: phone.auth } },
      JSON.stringify(note),
      // The subject tells the service whose messages these are. Apple refuses one that is no real address.
      { vapidDetails: { subject: site?.startsWith("https:") ? site : "mailto:flaps@localhost", ...(await pushKey()) }, TTL: 6 * 3600, urgency: "high" },
    );
    const { "Content-Length": _, ...rest } = headers as Record<string, string>;
    const response = await fetch(endpoint, {
      method,
      headers: Object.fromEntries(Object.entries(rest).map(([name, value]) => [name, String(value)])),
      body: new Uint8Array(body),
      redirect: "error",
      signal: AbortSignal.timeout(10_000),
    });
    if (response.status === 404 || response.status === 410) await removePhone(phone.id);
    else if (!response.ok) console.warn(`flaps: ${new URL(endpoint).hostname} refused a message: ${response.status}`);
    return response.ok;
  } catch (error) {
    console.warn(`flaps: no message to phone ${phone.id}:`, error instanceof Error ? error.message : error);
    return false;
  }
}

async function sendAll(note: Note): Promise<boolean> {
  const sent = await Promise.all((await phones()).map((phone) => send(phone, note)));
  return sent.includes(true);
}

const capital = (text: string) => text.charAt(0).toUpperCase() + text.slice(1);

// Each thing is marked as told before it is sent, so that a second server, as
// during a new version's start, does not send it too. If no phone could be
// reached the mark goes away, and the next minute tries again.
async function news(up: Date): Promise<void> {
  if (!(await db().query("select 1 from phones limit 1")).rowCount) return;
  // Every message says when it happened: it may be read much later, and a second
  // one about the same flap takes the place of the first.
  const blocked = await db().query<{ board_id: number; id: string; name: string; at: Date }>(
    `update flaps f set told_at = now()
     from (select board_id, id from flaps where state = 'blocked' and told_at is null and removed_at is null for update skip locked) t
     where f.board_id = t.board_id and f.id = t.id
     returning f.board_id, f.id, f.name,
       coalesce((select max(e.at) from events e where e.board_id = f.board_id and e.flap_id = f.id and e.kind = 'blocked'), now()) as at`,
  );
  for (const flap of blocked.rows) {
    const sent = await sendAll({
      title: `${flap.name} did not close`,
      body: `${capital(when(flap.at))}, something kept it from closing. Close it with its switch.`,
      tag: `${flap.board_id}-${flap.id}`,
    });
    if (!sent) await db().query("update flaps set told_at = null where board_id = $1 and id = $2", [flap.board_id, flap.id]);
  }
  // A site that was down has heard nothing itself, so the time counts from its own start.
  const quiet = await db().query<{ id: number; last_seen: Date }>(
    `update boards b set told_at = now()
     from (select id from boards where told_at is null and greatest(last_seen, $1) < now() - make_interval(mins => $2) and last_seen is not null for update skip locked) t
     where b.id = t.id returning b.id, b.last_seen`,
    [up, SILENT_MINUTES],
  );
  for (const board of quiet.rows) {
    const sent = await sendAll({
      title: "No news from the board",
      body: `Its last call was ${when(board.last_seen)}. It goes on closing the flaps without the site. If it has power, check the home Wi-Fi.`,
      tag: `board-${board.id}`,
    });
    if (!sent) await db().query("update boards set told_at = null where id = $1", [board.id]);
  }
  // The board calls, and says that its radio module does not answer: it closes
  // nothing, and nothing else would tell. Not for a board that is silent as well:
  // that has its own message, and the site no longer knows about its module.
  const deaf = await db().query<{ id: number; module_since: Date }>(
    `update boards b set module_told_at = now()
     from (select id from boards where module_told_at is null and module_ok = false and module_since < now() - make_interval(mins => $1)
             and last_seen > now() - interval '2 minutes' for update skip locked) t
     where b.id = t.id returning b.id, b.module_since`,
    [MODULE_MINUTES],
  );
  for (const board of deaf.rows) {
    const sent = await sendAll({
      title: "The board cannot close the flaps",
      body: `Its radio module stopped answering ${when(board.module_since)}. Unplug the board, plug it in again, and check the module’s wires.`,
      tag: `module-${board.id}`,
    });
    if (!sent) await db().query("update boards set module_told_at = null where id = $1", [board.id]);
  }
}

// ---------- the clock ----------

const state = ((globalThis as { flapsClock?: { up: Date; last: Promise<void>; timer?: NodeJS.Timeout; forgot: number } }).flapsClock ??= {
  up: new Date(),
  last: Promise.resolve(),
  forgot: 0,
});

/** Sends what the phones do not know yet, one round after the other. Never fails. */
export function tell(up = state.up): Promise<void> {
  state.last = state.last.then(() => news(up)).catch((error: Error) => console.error("flaps: the phones could not be told:", error.message));
  return state.last;
}

/** Once a minute: the messages. Once a day: the history older than a year goes. */
export function startClock(): void {
  state.timer ??= setInterval(async () => {
    await tell();
    if (Date.now() - state.forgot < 86_400_000) return;
    await forget().then(() => { state.forgot = Date.now(); }, (error: Error) => console.error("flaps: old history could not be removed:", error.message));
  }, 60_000);
}
