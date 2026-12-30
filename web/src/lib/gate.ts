// Who may see the site: whoever knows the passphrase. It opens with a signed
// cookie that lasts 180 days and gets its days again while the device is used;
// a new passphrase closes every open browser.
import { createHmac, timingSafeEqual } from "node:crypto";

export const COOKIE = "flaps_gate";
const DAYS = 180;
// A cookie with fewer days left than this is given again: at most once in 30
// days for a device, and never with every page.
const RENEW_BELOW_DAYS = 150;
const COOKIE_SECONDS = DAYS * 86400;

/** How the cookie is set, by the page that takes the passphrase and by each later visit. */
export const cookieOptions = (secure: boolean) => ({ httpOnly: true, maxAge: COOKIE_SECONDS, path: "/", sameSite: "lax", secure }) as const;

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

/** Whether a cookie that opens is old enough to be given again. */
export function cookieAges(value: string | undefined, now = Date.now()): boolean {
  return Number((value ?? "").split(".")[0]) - now < RENEW_BELOW_DAYS * 86_400_000;
}

// 10 wrong passphrases in 15 minutes per address. 600 from everywhere: high,
// because at that number the owner is locked out too. An address of the home
// network is most often a proxy that does not say who is behind it, as at
// borden.ch: there everybody shares one count, so it is 100.
const WINDOW = 15 * 60_000;
const HOME = /^(?:10|127|192\.168|172\.(?:1[6-9]|2\d|3[01]))\./;
export class Limiter {
  #wrong: { from: string; at: number }[] = [];
  blocked(from: string, now = Date.now()): boolean {
    this.#wrong = this.#wrong.filter((w) => now - w.at < WINDOW);
    return this.#wrong.length >= 600 || this.#wrong.filter((w) => w.from === from).length >= (HOME.test(from) ? 100 : 10);
  }
  wrong(from: string, now = Date.now()): void {
    this.#wrong.push({ from, at: now });
  }
}

/** The visitor's address: the last hop of X-Forwarded-For, which the proxy writes itself. */
export function visitor(headers: Headers, socket: string): string {
  return network(headers.get("x-forwarded-for")?.split(",").at(-1)?.trim() || socket);
}

/** An IPv6 connection has a whole /64 of addresses to choose from, so it counts as one. */
function network(address: string): string {
  const v4 = /^::ffff:([\d.]+)$/i.exec(address)?.[1];
  if (v4 || !address.includes(":")) return v4 ?? address;
  const [left = [], right] = address.split("::").map((part) => part.split(":").filter(Boolean));
  const gap = right ? Math.max(0, 8 - left.length - right.length) : 0;
  const groups = [...left, ...Array<string>(gap).fill("0"), ...(right ?? [])];
  return groups.slice(0, 4).map((group) => parseInt(group, 16).toString(16)).join(":");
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
