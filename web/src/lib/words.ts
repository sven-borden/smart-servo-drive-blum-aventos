// The site's words and its Swiss dates.
import type { Board, Flap, Happened } from "./store.ts";

const zone = { timeZone: "Europe/Zurich" } as const;
const DAY = new Intl.DateTimeFormat("de-CH", { ...zone, day: "2-digit", month: "2-digit", year: "numeric" });
const TIME = new Intl.DateTimeFormat("de-CH", { ...zone, hour: "2-digit", minute: "2-digit" });
export const day = (at: Date) => DAY.format(at);
export const time = (at: Date) => TIME.format(at);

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

export function detail(flap: Flap, now = new Date()): string {
  if (lost(flap))
    return flap.trouble === 1
      ? "The board cannot close it. Check that the drive has power and that the board is close enough."
      : "The board does not close it. Move it with its switch.";
  if (flap.state === "blocked") return "Something kept it from closing. Close it with its switch.";
  if (flap.state === "closed") return `Since ${ago(flap.state_since, now)}.`;
  if (flap.state !== "open") return "";
  const open = `Open for ${ago(flap.state_since, now)}.`;
  if (!flap.closes_at) return `${open} It stays open.`;
  const left = Math.max(0, flap.closes_at.getTime() - now.getTime()) / 60_000;
  return `${open} ${left < 1 ? "Closes within a minute." : `Closes in ${Math.round(left)} min.`}`;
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
