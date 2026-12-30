// The history as a file. With semicolons and a byte order mark, as Excel with
// Swiss settings wants it; Numbers takes both.
import type { APIRoute } from "astro";
import { wholeHistory } from "../lib/store.ts";
import { clock, day, happened, isoDay } from "../lib/words.ts";

/** A name such as "=1+1" stays text in a spreadsheet. */
const cell = (value: string) => {
  const text = /^[=+\-@\t]/.test(value) ? `'${value}` : value;
  return /[;"\r\n]/.test(text) ? `"${text.replaceAll('"', '""')}"` : text;
};

export const GET: APIRoute = async () => {
  const rows = (await wholeHistory()).map((e) => [day(e.at), clock(e.at), e.board, e.flap ?? "", happened(e)]);
  const csv = [["Date", "Time", "Board", "Flap", "What happened"], ...rows].map((row) => row.map(cell).join(";")).join("\r\n");
  const name = `flaps-${isoDay(new Date())}.csv`;   // the Swiss day: Greenwich has yesterday's until 1 or 2 in the morning
  return new Response(`\uFEFF${csv}\r\n`, { headers: { "Content-Type": "text/csv; charset=utf-8", "Content-Disposition": `attachment; filename="${name}"` } });
};
