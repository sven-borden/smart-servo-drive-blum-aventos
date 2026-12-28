// Every request passes here: the passphrase, forms from other websites, headers.
import { defineMiddleware } from "astro:middleware";
import { COOKIE, cookieOpens, crossSite } from "./lib/gate.ts";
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
      if (!cookieOpens(context.cookies.get(COOKIE)?.value, hash)) {
        const back = context.request.method === "GET" && pathname !== "/" ? `?next=${encodeURIComponent(pathname)}` : "";
        return context.redirect(`/enter${back}`, 303);
      }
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
