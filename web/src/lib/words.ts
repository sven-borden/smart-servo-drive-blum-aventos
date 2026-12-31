// The site's words and its Swiss dates.
import type { Board, Flap, Happened } from "./store.ts";

const zone = { timeZone: "Europe/Zurich" } as const;
const DAY = new Intl.DateTimeFormat("de-CH", { ...zone, day: "2-digit", month: "2-digit", year: "numeric" });
const TIME = new Intl.DateTimeFormat("de-CH", { ...zone, hour: "2-digit", minute: "2-digit" });
const CLOCK = new Intl.DateTimeFormat("de-CH", { ...zone, hour: "2-digit", minute: "2-digit", second: "2-digit" });
const WEEKDAY = new Intl.DateTimeFormat("en-GB", { ...zone, weekday: "long" });
export const day = (at: Date) => DAY.format(at);
export const time = (at: Date) => TIME.format(at);
export const clock = (at: Date) => CLOCK.format(at);
export const weekday = (at: Date) => WEEKDAY.format(at);
/** The Swiss day as 2026-12-30, for addresses and file names. */
export const isoDay = (at: Date) => day(at).split(".").reverse().join("-");
/** "at 15:52" for a moment of today, "on 28.12.2026 at 15:52" for one of another day. */
export const when = (at: Date, now = new Date()) => (day(at) === day(now) ? `at ${time(at)}` : `on ${day(at)} at ${time(at)}`);

export function ago(from: Date, now = new Date()): string {
  const s = Math.max(0, Math.round((now.getTime() - from.getTime()) / 1000));
  if (s < 60) return `${s} s`;
  if (s < 5400) return `${Math.round(s / 60)} min`;
  if (s < 129_600) return `${Math.round(s / 3600)} h`;
  return `${Math.round(s / 86_400)} days`;
}

/** The board speaks every 30 s; after 2 minutes something is wrong. */
export const silent = (board: Board, now = new Date()) => !board.last_seen || now.getTime() - board.last_seen.getTime() > 120_000;

const STATE: Record<Flap["state"], { word: string; kind: "success" | "warning" | "info" }> = {
  unknown: { word: "Asking the drive", kind: "info" },
  closed: { word: "Closed", kind: "success" },
  open: { word: "Open", kind: "info" },
  warning: { word: "Closes in a moment", kind: "warning" },
  closing: { word: "Closing", kind: "info" },
  blocked: { word: "Did not close", kind: "warning" },
};

/** A drive that says nothing useful matters more than what was last known. */
const lost = (flap: Flap) => flap.trouble > 0 && flap.state !== "blocked";

export function status(flap: Flap): (typeof STATE)[Flap["state"]] {
  if (!lost(flap)) return STATE[flap.state];
  return { word: flap.trouble === 1 ? "The drive does not answer" : "Neither open nor closed", kind: "warning" };
}

/** Until when it is not closed by itself, if that is still to come. */
export const heldUntil = (flap: Flap, now = new Date()) => (flap.hold_until && flap.hold_until > now ? flap.hold_until : undefined);

// The warning begins when the time is up, and the board says so 2 s later. The
// page does not wait for that: for 10 s it takes the board at its word. While
// the board warns, "closes_at" stays the moment at which the warning began.
const DUE_MS = 10_000;
/**
 * The flap as the page shows it: about to close as soon as its time is up.
 * Only while the board has not called since: a board that says "open, no time
 * left" is waiting for the drive's answer, and nobody knows for how long.
 */
export function inTime(flap: Flap, board: Board, now = new Date()): Flap {
  const over = flap.closes_at ? now.getTime() - flap.closes_at.getTime() : -1;
  const foretold = flap.closes_at && board.last_seen && flap.closes_at > board.last_seen;
  const due = flap.state === "open" && over >= 0 && over <= DUE_MS && foretold && flap.auto_close && !flap.trouble && board.module_ok && !silent(board, now) && !heldUntil(flap, now);
  return due ? { ...flap, state: "warning" } : flap;
}

/**
 * The sentence under a flap's name. Where seconds run it comes in two halves
 * around them, and the page counts them down by itself.
 * `canClose` is false while the radio module does not answer; `warnS` is how
 * long the board warns before it closes a flap.
 */
export function sentence(flap: Flap, now = new Date(), canClose = true, warnS?: number): { text: string; left?: number; rest?: string } {
  if (lost(flap))
    return {
      text:
        flap.trouble === 1
          ? "The board cannot close it. Check that the drive has power and that the board is close enough."
          : "The board does not close it. Move it with its switch.",
    };
  if (flap.state === "blocked") return { text: "Something kept it from closing. Close it with its switch." };
  if (flap.state === "warning") {
    // The button counts while the board warns, and "closes_at" is when that began. After it the page asks for nothing:
    // the board says "closing" 2 s late, and a press in those seconds would come too late.
    if (!flap.closes_at || !warnS) return { text: "Press the board’s button to keep it open." };
    const left = (flap.closes_at.getTime() + warnS * 1000 - now.getTime()) / 1000;
    return left <= 0 ? { text: "" } : { text: "Press the board’s button within ", left: Math.ceil(left), rest: " s to keep it open." };
  }
  if (flap.state === "closing" || flap.state === "unknown") return { text: "" };
  const open = flap.state === "open";
  const since = `For ${ago(flap.state_since, now)}.`;
  if (!canClose) return { text: open ? `${since} The board cannot close it now: close it with its switch.` : since };
  const hold = heldUntil(flap, now);
  if (hold) return { text: open ? `${since} It is not closed by itself before ${time(hold)}.` : `${since} If it is opened before ${time(hold)}, it stays open until then.` };
  if (!flap.auto_close) return { text: open ? `${since} It stays open.` : `${since} Once open, it stays open.` };
  if (!open) return { text: `${since} Once open, it closes by itself after ${minutes(flap.delay_s)} min.` };
  // The board counts only what it knows: a setting or the end of an hour that it has not heard of yet starts the time again.
  if (!flap.closes_at) return { text: `${since} The board counts the ${minutes(flap.delay_s)} min again when it has heard this.` };
  const left = (flap.closes_at.getTime() - now.getTime()) / 1000;
  if (left >= 60) return { text: `${since} It closes by itself in ${Math.round(left / 60)} min.` };
  // The time is up and the board has not warned: it is asking the drive first.
  if (left <= 0) return { text: `${since} It closes by itself within a minute.` };
  return { text: `${since} It closes by itself in `, left: Math.ceil(left), rest: " s." };
}
export function detail(flap: Flap, now = new Date(), canClose = true, warnS?: number): string {
  const { text, left, rest } = sentence(flap, now, canClose, warnS);
  return left === undefined ? text : `${text}${left}${rest}`;
}

/** 450 s are 7.5 minutes. */
export const minutes = (seconds: number) => String(Math.round((seconds / 60) * 100) / 100);

// ---------- a board that is silent ----------

const LAST: Record<Flap["state"], string> = { unknown: "Not known", closed: "Closed", open: "Open", warning: "Closing", closing: "Closing", blocked: "Not closed" };
/** What a silent board last said of a flap, with the time it said so. */
export function lastKnown(flap: Flap, board: Board, now = new Date()): string {
  const word = lost(flap) ? (flap.trouble === 1 ? "No answer" : "Neither open nor closed") : LAST[flap.state];
  return board.last_seen ? `${word} ${when(board.last_seen, now)}` : word;
}
/** And what the board was about to do with an open flap then, as far as that is known. */
export function lastPlan(flap: Flap, now = new Date()): string {
  if (lost(flap) || flap.state !== "open") return "";
  const opened = `Opened ${when(flap.state_since, now)}.`;
  if (!flap.auto_close) return `${opened} It stays open.`;
  if (!flap.closes_at) return opened;
  return `${opened} The board was to close it ${when(flap.closes_at, now)}; it does that without this site.`;
}

/** The words under a cabinet in the drawing. */
export function caption(flap: Flap, board: Board, now = new Date()): string {
  if (silent(board, now)) return lastKnown(flap, board, now);
  const { word } = status(flap);
  if (lost(flap) || flap.state !== "open" || !board.module_ok) return word;
  const hold = heldUntil(flap, now);
  if (hold) return `Open until ${time(hold)}`;
  if (!flap.auto_close) return "Open, stays open";
  if (!flap.closes_at) return word;
  const left = (flap.closes_at.getTime() - now.getTime()) / 60_000;
  return left < 1 ? "Open, under 1 min left" : `Open, ${Math.round(left)} min left`;
}

/** Whether the board has what the site holds: the settings, and each hour that a flap is kept open. */
export const taken = (board: Board, flaps: Flap[], now = new Date()) =>
  board.rev === board.board_rev && flaps.every((flap) => !heldUntil(flap, now) === !(flap.held_until && flap.held_until > now));
/**
 * The last line of a kitchen. The board takes a change with its next call, 30 s
 * later at most, and says that it has it with the call after that one.
 */
export function settled(board: Board, flaps: Flap[], now = new Date()): string {
  if (!board.last_seen) return "";
  const has = taken(board, flaps, now);
  if (silent(board, now)) return has ? "" : "The board gets this when it calls again.";
  return has ? `The board has these settings. Last news ${ago(board.last_seen, now)} ago.` : "On its way to the board. It confirms within a minute.";
}

// What matters most comes first: this decides the headline, and which flap the
// home page opens with.
const ORDER = ["blocked", "lost", "warning", "closing", "open", "unknown", "closed"] as const;
const rank = (flap: Flap) => ORDER.indexOf(lost(flap) ? "lost" : flap.state);
/** When an open flap closes, for those that do. */
const closes = (flap: Flap) => (flap.state === "open" && flap.closes_at ? flap.closes_at.getTime() : Infinity);

/** The flap to show first: the most urgent; of open ones the next to close; of equals the one that moved last. */
export const foremost = (flaps: Flap[]): Flap | undefined =>
  [...flaps].sort((a, b) => rank(a) - rank(b) || (closes(a) === closes(b) ? 0 : closes(a) - closes(b)) || b.state_since.getTime() - a.state_since.getTime())[0];

const COUNT = ["No", "One", "Two", "Three", "Four", "Five", "Six"];
const count = (n: number, one: string, more: string) => `${COUNT[n] ?? n} ${n === 1 ? one : more}`;

/** The home page in one sentence, and a second one where something has to be done. A flap that is alone in what it does is named. */
export function headline(board: Board, flaps: Flap[], now = new Date()): { title: string; text?: string } {
  if (!board.last_seen) return { title: "The board has not called yet" };
  if (silent(board, now))
    return {
      title: "No news from the board",
      text: `For ${ago(board.last_seen, now)}. It goes on closing the flaps without this site. If it has power, check the home Wi-Fi.`,
    };
  if (!board.module_ok)
    return { title: "The radio module does not answer", text: "The board cannot close anything. Unplug it, plug it in again, and check the module’s wires." };
  const first = foremost(flaps);
  if (!first) return { title: "No flap yet", text: "Add the first one on the board’s own page." };
  const same = flaps.filter((flap) => rank(flap) === rank(first));
  const n = same.length;
  const one = n === 1 ? first.name : undefined;
  if (lost(first)) {
    if (same.every((flap) => flap.trouble === 1)) return { title: one ? `The drive of ${one} does not answer` : count(n, "drive does not answer", "drives do not answer") };
    return { title: one ? `${one} is neither open nor closed` : count(n, "flap is neither open nor closed", "flaps are neither open nor closed") };
  }
  switch (first.state) {
    case "blocked": return { title: one ? `${one} did not close` : count(n, "flap did not close", "flaps did not close") };
    case "warning": return { title: one ? `${one} is about to close` : count(n, "flap is about to close", "flaps are about to close") };
    case "closing": return { title: one ? `${one} is closing` : count(n, "flap is closing", "flaps are closing") };
    case "open": return { title: one ? `${one} is open` : count(n, "flap is open", "flaps are open") };
    case "unknown": return { title: one ? `Asking the drive of ${one}` : "Asking the drives" };
    case "closed": return { title: "Everything is closed" };
  }
}

const HAPPENED: Record<string, string> = {
  boot: "The board started",
  press: "Switch pressed",
  opened: "Opened",
  closed: "Closed",
  warning: "Warning given",
  sent: "Closing press sent",
  not_sent: "The drive did not take the press",
  autoclosed: "Closed by the board",
  blocked: "Did not close",
  kept_open: "Kept open with the button",
  odd: "Neither open nor closed",
  silent: "The drive stopped answering",
  answers: "The drive answers again",
  resting: "Waited: too many moves in 10 minutes",
  learned: "Flap added",
  removed: "Flap removed",
};
export function happened(e: Pick<Happened, "kind" | "value">): string {
  if (e.kind === "module") return e.value ? "The radio module answers" : "The radio module stopped answering";
  if (e.kind === "opened" && e.value) return "Open when the board started";
  if (e.kind === "odd") return `Neither open nor closed (${e.value.toString(16).padStart(2, "0").toUpperCase()})`;
  return HAPPENED[e.kind] ?? e.kind;
}

/** 20 MHz Wi-Fi channels that touch Blum's 2404 or 2452 MHz. */
export const clashes = (channel: number) => channel === 1 || (channel >= 7 && channel <= 11);

/**
 * How well the board hears the home Wi-Fi, with a real minus sign. The words
 * follow the usual rule of thumb: -67 dBm and better carries anything, and
 * below about -75 dBm a connection drops now and then.
 */
export function wifi(dbm: number): { text: string; hint: string } {
  const level = `${dbm < 0 ? "−" : ""}${Math.abs(dbm)} dBm`;
  if (dbm >= -67) return { text: `Good (${level})`, hint: "" };
  if (dbm >= -75) return { text: `Fair (${level})`, hint: "" };
  return { text: `Weak (${level})`, hint: " The board may drop out now and then." };
}
