// The site's words and its Swiss dates.
import type { Board, Flap, Happened } from "./store.ts";

const zone = { timeZone: "Europe/Zurich" } as const;
const DAY = new Intl.DateTimeFormat("de-CH", { ...zone, day: "2-digit", month: "2-digit", year: "numeric" });
const TIME = new Intl.DateTimeFormat("de-CH", { ...zone, hour: "2-digit", minute: "2-digit" });
const CLOCK = new Intl.DateTimeFormat("de-CH", { ...zone, hour: "2-digit", minute: "2-digit", second: "2-digit" });
export const day = (at: Date) => DAY.format(at);
export const time = (at: Date) => TIME.format(at);
export const clock = (at: Date) => CLOCK.format(at);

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

export function detail(flap: Flap, now = new Date()): string {
  if (lost(flap))
    return flap.trouble === 1
      ? "The board cannot close it. Check that the drive has power and that the board is close enough."
      : "The board does not close it. Move it with its switch.";
  if (flap.state === "blocked") return "Something kept it from closing. Close it with its switch.";
  if (flap.state === "warning") return "Press the board’s button to keep it open.";
  if (flap.state === "closing" || flap.state === "unknown") return "";
  const since = `For ${ago(flap.state_since, now)}.`;
  const hold = heldUntil(flap, now);
  if (hold) return `${since} It is not closed by itself before ${time(hold)}.`;
  if (!flap.auto_close) return flap.state === "open" ? `${since} It stays open.` : `${since} Once open, it stays open.`;
  if (flap.state === "closed") return `${since} Once open, it closes by itself after ${minutes(flap.delay_s)} min.`;
  if (!flap.closes_at) return since;
  const left = Math.max(0, flap.closes_at.getTime() - now.getTime()) / 60_000;
  return `${since} It closes by itself ${left < 1 ? "within a minute" : `in ${Math.round(left)} min`}.`;
}

/** 450 s are 7.5 minutes. */
export const minutes = (seconds: number) => String(Math.round((seconds / 60) * 100) / 100);

// What matters most comes first: this decides the headline, and which flap the
// home page opens with.
const ORDER = ["blocked", "lost", "warning", "closing", "open", "unknown", "closed"] as const;
const rank = (flap: Flap) => ORDER.indexOf(lost(flap) ? "lost" : flap.state);

/** The flap to show first: the most urgent, and of these the one that moved last. */
export const foremost = (flaps: Flap[]): Flap | undefined =>
  [...flaps].sort((a, b) => rank(a) - rank(b) || b.state_since.getTime() - a.state_since.getTime())[0];

const COUNT = ["No", "One", "Two", "Three", "Four", "Five", "Six"];
const count = (n: number, one: string, more: string) => `${COUNT[n] ?? n} ${n === 1 ? one : more}`;

/** The home page in one sentence, and a second one where something has to be done. */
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
  if (lost(first))
    return { title: same.every((flap) => flap.trouble === 1) ? count(n, "drive does not answer", "drives do not answer") : count(n, "flap is neither open nor closed", "flaps are neither open nor closed") };
  switch (first.state) {
    case "blocked": return { title: count(n, "flap did not close", "flaps did not close") };
    case "warning": return { title: count(n, "flap is about to close", "flaps are about to close") };
    case "closing": return { title: count(n, "flap is closing", "flaps are closing") };
    case "open": return { title: count(n, "flap is open", "flaps are open") };
    case "unknown": return { title: "Asking the drives" };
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
