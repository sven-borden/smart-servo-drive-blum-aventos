// The exchange with the board: what it sends, and the text it gets back.
// The board's side is siteTick() in firmware/autoclose/autoclose.ino.
import { z } from "zod";

export const DELAY = { min: 60, max: 3600 } as const;
export const WARN = { min: 3, max: 60 } as const;
export const NAME_BYTES = 23;
export const HOLD_MINUTES = 60;

const flag = z.union([z.literal(0), z.literal(1)]).transform((v) => v === 1);
const MOST = 2_147_483_647;   // what an integer column holds
const count = z.number().int().min(0).max(MOST);
const number = z.number().int().min(-MOST).max(MOST);

export const message = z.object({
  fw: z.string().max(20),
  boot: count,
  up: count,
  rev: count,
  dirty: flag,
  edit: count.optional(),   // which change made it dirty; firmware 1.0.0 does not say
  module: flag,
  faults: count,
  buzzer: flag,
  warn: z.number().int().min(WARN.min).max(WARN.max),
  quiet: count.optional(),   // seconds left without the buzzer; firmware before 1.2.0 knows neither this nor "hold"
  rssi: number.optional(),
  channel: number.optional(),
  flaps: z
    .array(
      z.object({
        id: z.string().regex(/^[0-9A-F]{6}$/),
        name: z.string().max(NAME_BYTES),
        state: z.enum(["unknown", "closed", "open", "warning", "closing", "blocked"]),
        trouble: z.number().int().min(0).max(2).default(0),
        auto: flag,
        delay: z.number().int().min(DELAY.min).max(DELAY.max),
        for: count,
        left: number.min(-1),
        hold: count.default(0),   // seconds left in which it is not closed by itself
        asked: number.min(-1),
        ears: flag,
        heard: count,
        missed: count,
      }),
    )
    .max(20),
  events: z
    .array(
      z.object({
        seq: count.min(1),
        ago: count,
        flap: z.string().regex(/^([0-9A-F]{6})?$/),
        kind: z.string().regex(/^[a-z_]{1,20}$/),
        value: number,
      }),
    )
    .max(100),
});
export type Message = z.infer<typeof message>;

export interface Settings {
  rev: number;
  buzzer: boolean;
  warn_s: number;
  /** Seconds left without the buzzer; undefined for a board that does not know "quiet" and "hold". */
  quiet?: number | undefined;
  flaps: { id: string; name: string; auto_close: boolean; delay_s: number; hold?: number }[];
}

/** A name the board can keep: one line, 23 bytes, cut between two characters. */
export function boardName(name: string): string {
  let out = "";
  for (const char of name.replace(/[\p{Cc}\p{Zl}\p{Zp}]/gu, " ").trim()) {
    if (Buffer.byteLength(out + char) > NAME_BYTES) break;
    out += char;
  }
  return out.trim();
}

// "rev" numbers the settings, which the board keeps. "quiet" and "hold" are no
// settings: they are seconds from now, sent every time, counted down by the board.
export function reply(settings: Settings, ack: number): string {
  const { quiet } = settings;
  const lines = ["flaps 1", `rev ${settings.rev}`, `ack ${ack}`, `set buzzer ${Number(settings.buzzer)}`, `set warn ${settings.warn_s}`];
  if (quiet !== undefined) lines.push(`set quiet ${quiet}`);
  for (const flap of settings.flaps) {
    lines.push(`flap ${flap.id} auto ${Number(flap.auto_close)}`, `flap ${flap.id} delay ${flap.delay_s}`, `flap ${flap.id} name ${flap.name}`);
    if (quiet !== undefined) lines.push(`flap ${flap.id} hold ${flap.hold ?? 0}`);
  }
  return `${lines.join("\n")}\nend\n`;
}

const CLOCK = new Intl.DateTimeFormat("en-GB", { timeZone: "Europe/Zurich", hour: "2-digit", minute: "2-digit", second: "2-digit", hourCycle: "h23" });
const seconds = (time: string) => time.split(":").reduce((sum, part, i) => sum + Number(part) * 60 ** (2 - i), 0);

/** Seconds until the quiet hours end, 0 outside them. `from` and `to` are Swiss times such as "22:00". */
export function quietLeft(from: string | null, to: string | null, now = new Date()): number {
  if (!from || !to) return 0;
  const start = seconds(from), end = seconds(to), at = seconds(CLOCK.format(now));
  const inside = start < end ? at >= start && at < end : at >= start || at < end;
  return inside ? (end - at + 86_400) % 86_400 : 0;
}
