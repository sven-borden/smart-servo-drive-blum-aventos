// Applies the files of db/migrations that this database does not have yet, in
// the order of their names, each in one transaction.
import { readdir, readFile } from "node:fs/promises";
import pg from "pg";

const folder = new URL("./migrations/", import.meta.url);

export async function migrate(url) {
  const db = new pg.Client({ connectionString: url });
  await db.connect();
  try {
    await db.query("select pg_advisory_lock(727274)"); // two containers may start at once
    await db.query("create table if not exists migrations (name text primary key, applied_at timestamptz not null default now())");
    const { rows } = await db.query("select name from migrations");
    const applied = new Set(rows.map((row) => row.name));
    const files = (await readdir(folder)).filter((name) => name.endsWith(".sql")).sort();
    for (const name of files) {
      if (applied.has(name)) continue;
      const sql = await readFile(new URL(name, folder), "utf8");
      await db.query("begin");
      await db.query(sql);
      await db.query("insert into migrations (name) values ($1)", [name]);
      await db.query("commit");
      console.log(`flaps: applied ${name}`);
    }
  } finally {
    await db.end();
  }
}

if (import.meta.main) {
  if (!process.env.DATABASE_URL) {
    console.error("flaps: DATABASE_URL is not set");
    process.exit(1);
  }
  await migrate(process.env.DATABASE_URL);
}
