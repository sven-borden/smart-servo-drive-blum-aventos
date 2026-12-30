// Starts the built site on an empty database of its own. Needs `pnpm build` and
// TEST_DATABASE_URL, whose database is emptied: its name must end in _test.
import { spawn } from "node:child_process";
import { createServer } from "node:net";
import { fileURLToPath } from "node:url";
import pg from "pg";
import { migrate } from "../db/migrate.mjs";
import { hashPassphrase } from "../src/lib/passphrase.mjs";

export const url = process.env["TEST_DATABASE_URL"];
export const PASSPHRASE = "a passphrase for tests";

const freePort = () =>
  new Promise<number>((resolve) => {
    const s = createServer().listen(0, "127.0.0.1", () => {
      const { port } = s.address() as { port: number };
      s.close(() => resolve(port));
    });
  });

export async function start(schema: string) {
  if (!url || !new URL(url).pathname.endsWith("_test")) throw new Error("TEST_DATABASE_URL must name a database ending in _test");
  const own = new URL(url);
  own.searchParams.set("options", `-c search_path=${schema}`);   // so that test files can run side by side
  const db = new pg.Client({ connectionString: own.href });
  await db.connect();
  await db.query(`drop schema if exists ${schema} cascade; create schema ${schema}`);
  await migrate(own.href);
  await migrate(own.href); // a second start changes nothing
  const port = await freePort();
  const site = `http://127.0.0.1:${port}`;
  const hash = hashPassphrase(PASSPHRASE);
  const child = spawn(process.execPath, [fileURLToPath(new URL("../dist/server/entry.mjs", import.meta.url))], {
    env: { ...process.env, HOST: "127.0.0.1", PORT: String(port), DATABASE_URL: own.href, FLAPS_GATE_PASSPHRASE_HASH: hash },
    stdio: ["ignore", "ignore", "inherit"],
  });
  for (let i = 0; ; i++) {
    const ok = await fetch(`${site}/api/health`).then((r) => r.ok, () => false);
    if (ok) break;
    if (i > 100) throw new Error("the site did not start");
    await new Promise((resolve) => setTimeout(resolve, 100));
  }

  let cookie = "";
  const visit = (path: string, init: RequestInit = {}) =>
    fetch(site + path, { redirect: "manual", ...init, headers: { cookie, "sec-fetch-site": "same-origin", ...init.headers } });
  const send = (path: string, fields: Record<string, string>, headers = {}) =>
    visit(path, { method: "POST", body: new URLSearchParams(fields), headers });
  return {
    db,
    /** The database's address, for a test that calls the site's own functions. */
    href: own.href,
    site,
    /** What the site has of the passphrase: its cookies are signed with it. */
    hash,
    visit,
    send,
    async open() {
      const r = await send("/enter", { passphrase: PASSPHRASE });
      cookie = r.headers.get("set-cookie")?.split(";")[0] ?? "";
      return r;
    },
    /** The key on the page that a form of /board leads to, if it shows one. */
    async shown(answer: Response) {
      const html = await (await visit(answer.headers.get("location")!)).text();
      return /<p class="key"[^>]*>([\w-]{32})<\/p>/.exec(html)?.[1];
    },
    /** Connects a board through the page and returns its key. */
    async key(name = "Kitchen") {
      return (await this.shown(await send("/board", { act: "add", name })))!;
    },
    async stop() {
      child.kill();
      await db.end();
    },
  };
}
