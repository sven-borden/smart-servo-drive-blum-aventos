// Who may see the site: whoever knows the passphrase. It opens with a signed
// cookie that lasts 180 days; a new passphrase closes every open browser.
import { createHmac, timingSafeEqual } from "node:crypto";

export const COOKIE = "flaps_gate";
const DAYS = 180;
export const COOKIE_SECONDS = DAYS * 86400;

const sign = (text: string, hash: string) => createHmac("sha256", `flaps gate ${hash}`).update(text).digest("base64url");

export function cookieValue(hash: string, now = Date.now()): string {
  const until = String(now + COOKIE_SECONDS * 1000);
  return `${until}.${sign(until, hash)}`;
}

export function cookieOpens(value: string | undefined, hash: string, now = Date.now()): boolean {
  const [until, signature] = (value ?? "").split(".");
  if (!until || !signature) return false;
  const given = Buffer.from(signature);
  const wanted = Buffer.from(sign(until, hash));
  return given.length === wanted.length && timingSafeEqual(given, wanted) && Number(until) > now;
}

// 10 wrong passphrases in 15 minutes per address, 60 from everywhere.
const WINDOW = 15 * 60_000;
export class Limiter {
  #wrong: { from: string; at: number }[] = [];
  blocked(from: string, now = Date.now()): boolean {
    this.#wrong = this.#wrong.filter((w) => now - w.at < WINDOW);
    return this.#wrong.length >= 60 || this.#wrong.filter((w) => w.from === from).length >= 10;
  }
  wrong(from: string, now = Date.now()): void {
    this.#wrong.push({ from, at: now });
  }
}

/** The visitor's address: the last hop of X-Forwarded-For, which the proxy writes itself. */
export function visitor(headers: Headers, socket: string): string {
  return headers.get("x-forwarded-for")?.split(",").at(-1)?.trim() || socket;
}

/** True for a form sent from another website. */
export function crossSite(headers: Headers): boolean {
  const site = headers.get("sec-fetch-site");
  if (site) return site !== "same-origin" && site !== "none";
  const origin = headers.get("origin");
  if (!origin) return true;
  return !URL.canParse(origin) || new URL(origin).host !== headers.get("host");
}

/** Where to go after the passphrase: a path of this site, never another one. */
export function nextPath(value: string | null): string {
  return value && /^\/(?![/\\])[\w\-./?=&%]*$/.test(value) ? value : "/";
}
