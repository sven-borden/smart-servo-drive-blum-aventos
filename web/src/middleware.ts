// Every request passes here: the passphrase, forms from other websites, headers.
import { defineMiddleware } from "astro:middleware";
import { addressFor } from "./lib/address.ts";
import { COOKIE, cookieAges, cookieOpens, cookieOptions, cookieValue, crossSite } from "./lib/gate.ts";
import { startClock } from "./lib/tell.ts";

// The first request comes from the health check, seconds after the start.
startClock();

// Open without the passphrase: the page that asks for it, the health check, and
// the board, which has its own key.
const OPEN = new Set(["/enter", "/api/health", "/api/device/sync"]);

const HEADERS = {
  "Content-Security-Policy": "default-src 'self'; frame-ancestors 'none'; form-action 'self'; base-uri 'none'; object-src 'none'",
  "Referrer-Policy": "same-origin",
  "X-Content-Type-Options": "nosniff",
  "X-Robots-Tag": "noindex, nofollow",
};

export const onRequest = defineMiddleware(async (context, next) => {
  const { pathname } = context.url;
  const respond = async (): Promise<Response> => {
    const hash = process.env["FLAPS_GATE_PASSPHRASE_HASH"];
    if (!OPEN.has(pathname)) {
      if (!hash) return new Response("FLAPS_GATE_PASSPHRASE_HASH is not set.", { status: 503 });
      const cookie = context.cookies.get(COOKIE)?.value;
      if (!cookieOpens(cookie, hash)) {
        // Back to the same page afterwards, with what it was asked for: a day of the history, a cabinet.
        const back = context.request.method === "GET" && pathname !== "/" ? `?next=${encodeURIComponent(pathname + context.url.search)}` : "";
        return context.redirect(`/enter${back}`, 303);
      }
      // A device that is used is not asked again: its 180 days begin anew.
      if (cookieAges(cookie)) context.cookies.set(COOKIE, cookieValue(hash), cookieOptions(addressFor(context.request, context.url).startsWith("https:")));
    }
    if (context.request.method !== "GET" && context.request.method !== "HEAD" && pathname !== "/api/device/sync" && crossSite(context.request.headers))
      return new Response("This form came from another website.", { status: 403 });
    return next();
  };
  const response = await respond();
  for (const [name, value] of Object.entries(HEADERS)) response.headers.set(name, value);
  if (!response.headers.has("Cache-Control")) response.headers.set("Cache-Control", "no-store");
  return response;
});
