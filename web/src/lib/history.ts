// The history as people read it: one line for each time a flap was open, which
// says how that ended. The board reports every step (switch, opened, warning,
// press, closed); all of them stay in the database, in "Every step" and in the
// file.
import type { Step } from "./store.ts";
import { ago, happened } from "./words.ts";

export interface Line {
  /** When it began: this decides its place in the list, and its day. */
  at: Date;
  flap: string | null;
  board: string;
  text: string;
}

interface Opening {
  first: Step;
  /** It was open already when the board first asked, after its start or after the flap was added: since when is not known. */
  found?: "Open when the board started" | "Open when it was added";
  tries: number;
  kept: number;
  rested: boolean;
  blocked: boolean;
}

/**
 * How an opening ended: closed by the board or by someone, cut off by a new
 * start of the board, open to this moment, open beyond what was read, or never
 * told (the next thing heard of the flap is that it opened again).
 */
type End = "board" | "someone" | "start" | "open" | "long" | "lost";

// The board hears a switch, lets the flap move for 8 s and then asks the drive:
// a press this long before "opened" belongs to that opening.
const NEAR_MS = 20_000;
// Presses with nothing after them, as when a flap is opened and closed again
// within those 8 s: this close together they are one line.
const TOGETHER_MS = 60_000;
// A flap that is added is asked at once, and one that is caught moving says
// "neither open nor closed" in the same answer that opens the line.
const ADDED_MS = 60_000;
const SAME_ANSWER_MS = 2_000;

const TRY = ["", "", "second", "third", "fourth", "fifth"];
const TIMES = ["", "", " twice", " three times"];
const times = (n: number) => TIMES[n] ?? ` ${n} times`;

function told(o: Opening, end: End, at: Date): string {
  const notes: string[] = [];
  if (o.kept) notes.push(`kept open with the button${times(o.kept)}`);
  if (o.rested) notes.push("waited after too many moves");
  if (o.blocked) notes.push("did not close by itself");
  const long = ago(o.first.at, at);
  const said = (head: string) => [head, ...notes].join(", ");
  switch (end) {
    case "open":
      return said(o.found ? `${o.found}, still open` : "Still open");
    case "long": {
      // Whole days, rounded down: it was open at least this long.
      const days = Math.floor((at.getTime() - o.first.at.getTime()) / 86_400_000);
      const more = days > 1 ? `more than ${days} days` : "more than a day";
      return said(o.found ? `${o.found}, for ${more}` : `Open for ${more}`);
    }
    case "lost":
      return said(o.found ?? happened(o.first));
    case "board":
      notes.push(o.tries > 1 ? `closed by the board at the ${TRY[o.tries] ?? `${o.tries}th`} try` : "closed by the board");
      break;
    case "someone":
      notes.push("closed by someone");
      break;
    case "start":
      notes.push("until the board started again");
  }
  return o.found ? `${said(o.found)} after ${long}` : said(`Open ${long}`);
}

/**
 * The steps, oldest first, as lines, oldest first. `until` is where the steps
 * end. With `now` that is this moment, and an opening without an end is still
 * open; without it, it lasted longer than what was read.
 */
export function lines(steps: Step[], until: Date, now: boolean): Line[] {
  const out: Line[] = [];
  const open = new Map<string, Opening>();
  const presses = new Map<string, Step[]>();   // those that belong to no opening
  const added = new Map<string, Date>();
  const odd = new Map<string, Line>();          // the last "neither open nor closed" outside an opening
  const key = (e: Step) => `${e.board_id} ${e.flap_id ?? ""}`;
  const line = (e: Step, text: string): Line => {
    const made = { at: e.at, flap: e.flap, board: e.board, text };
    out.push(made);
    return made;
  };
  const near = (earlier: Date | undefined, later: Date, ms: number) => earlier !== undefined && later.getTime() - earlier.getTime() <= ms;
  const close = (o: Opening, end: End, at: Date) => {
    line(o.first, told(o, end, at));
    open.delete(key(o.first));
  };

  for (const e of steps) {
    const k = key(e);
    const o = open.get(k);
    switch (e.kind) {
      case "press":
        if (!o) presses.set(k, [...(presses.get(k) ?? []), e]);
        break;
      case "opened": {
        if (o) close(o, "lost", e.at);
        presses.set(k, (presses.get(k) ?? []).filter((p) => !near(p.at, e.at, NEAR_MS)));
        const moving = odd.get(k);
        if (moving && near(moving.at, e.at, SAME_ANSWER_MS)) out.splice(out.indexOf(moving), 1);
        const found = e.value !== 1 ? undefined : near(added.get(k), e.at, ADDED_MS) ? "Open when it was added" : "Open when the board started";
        open.set(k, { first: e, ...(found && { found }), tries: 0, kept: 0, rested: false, blocked: false });
        break;
      }
      case "odd":
        // Within an opening it is one of its steps: the flap was asked while it moved.
        if (!o) odd.set(k, line(e, happened(e)));
        break;
      case "learned":
        added.set(k, e.at);
        line(e, happened(e));
        break;
      case "closed":
      case "autoclosed":
        if (o) close(o, e.kind === "autoclosed" ? "board" : "someone", e.at);
        else line(e, happened(e));
        break;
      case "warning":
      case "sent":
      case "not_sent":
      case "kept_open":
      case "resting":
      case "blocked":
        if (!o) line(e, happened(e));
        else if (e.kind === "sent" || e.kind === "not_sent") o.tries++;
        else if (e.kind === "kept_open") o.kept++;
        else if (e.kind === "resting") o.rested = true;
        else if (e.kind === "blocked") o.blocked = true;
        break;
      case "boot":
        // What the board knew of its flaps is gone: a flap that is still open is found open, one that is closed says nothing.
        for (const other of [...open.values()]) if (other.first.board_id === e.board_id) close(other, "start", e.at);
        line(e, happened(e));
        break;
      default:
        if (o && e.kind === "removed") close(o, "lost", e.at);
        line(e, happened(e));
    }
  }
  for (const o of [...open.values()]) close(o, now ? "open" : "long", until);
  for (const alone of presses.values()) {
    for (let i = 0; i < alone.length; ) {
      let n = 1;
      while (alone[i + n] && alone[i + n]!.at.getTime() - alone[i + n - 1]!.at.getTime() <= TOGETHER_MS) n++;
      line(alone[i]!, `Switch pressed${times(n)}`);
      i += n;
    }
  }
  return out.sort((a, b) => a.at.getTime() - b.at.getTime());
}
