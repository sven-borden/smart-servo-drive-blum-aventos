// Where the board reports and fetches its settings. The answer has no line that
// moves a flap, and the board would not know one: see firmware/autoclose.
import type { APIRoute } from "astro";
import { sync } from "../../../lib/store.ts";
import { message } from "../../../lib/sync.ts";
import { tell } from "../../../lib/tell.ts";

const plain = (text: string, status: number) => new Response(text, { status, headers: { "Content-Type": "text/plain; charset=utf-8" } });

export const POST: APIRoute = async ({ request }) => {
  const key = /^Bearer (\S{1,100})$/.exec(request.headers.get("authorization") ?? "")?.[1];
  if (!key) return plain("no key\n", 401);
  const body = message.safeParse(await request.json().catch(() => undefined));
  if (!body.success) {
    console.warn("flaps: a board's message was not understood:", body.error.issues.slice(0, 5).map((i) => `${i.path.join(".")} ${i.message}`).join("; "));
    return plain("not understood\n", 400);
  }
  const answer = await sync(key, body.data);
  if (!answer) return plain("unknown key\n", 401);
  void tell();   // the board does not wait for the phones
  return plain(answer, 200);
};
