// "Messages on this device": the settings page hands over, looks up, tries or
// takes back the browser's push subscription. Behind the passphrase.
import type { APIRoute } from "astro";
import { z } from "zod";
import { addPhone, findPhone, phoneName, removePhone, send, subscription, tell } from "../../lib/tell.ts";

const endpoint = z.string().max(2000);
const request = z.discriminatedUnion("act", [
  z.object({ act: z.literal("on"), subscription }),
  z.object({ act: z.enum(["find", "off", "test"]), endpoint }),
]);

export const POST: APIRoute = async ({ request: r }) => {
  const body = request.safeParse(await r.json().catch(() => undefined));
  if (!body.success) return Response.json({ error: "not understood" }, { status: 400 });
  if (body.data.act === "on") {
    const id = await addPhone(body.data.subscription, phoneName(r.headers.get("user-agent") ?? ""));
    if (!id) return Response.json({ error: "too many devices" }, { status: 409 });
    void tell();   // what is wrong just now is news to this phone
    return Response.json({ id });
  }
  const phone = await findPhone(body.data.endpoint);
  if (body.data.act === "test")
    return Response.json({ sent: Boolean(phone) && (await send(phone!, { title: "Flaps", body: "Messages reach this device.", tag: "test" })) });
  if (phone && body.data.act === "off") await removePhone(phone.id);
  return Response.json({ id: phone?.id });
};
