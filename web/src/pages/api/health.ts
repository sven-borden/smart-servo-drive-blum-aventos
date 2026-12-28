import type { APIRoute } from "astro";
import { db } from "../../lib/store.ts";

export const GET: APIRoute = async () => {
  try {
    await db().query("select 1");
    return Response.json({ ok: true });
  } catch {
    return Response.json({ ok: false }, { status: 503 });
  }
};
