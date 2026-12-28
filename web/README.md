# Flaps, the website

Settings and history for the auto-close board
([`firmware/autoclose`](../firmware/autoclose)). Astro on Node, with Postgres.

The board does not need it. It keeps its own settings and closes the flaps with
the site down or the Wi-Fi off. The site adds:

- the settings from anywhere: auto-close on or off for each flap, after how many
  minutes, its name, the length of the warning, the buzzer;
- the state of each flap, a few seconds old;
- a history: opened, closed by hand, closed by the board, did not close.

It cannot move a flap. It only answers the board's own calls, and the answer has
no line for that. Someone who gets into the site can change the settings, not
open or close anything.

## Putting it on Coolify

The same way as Popote: one application built from its Dockerfile, one Postgres
beside it.

1. **Database**: in the project, add a PostgreSQL 17 resource. Copy its internal
   URL.
2. **Application**: add this repository, branch `main`, build pack Dockerfile,
   base directory `/web`, port 3000.
3. **Domain**: for example `https://flaps.borden.ch`. Coolify gets the
   certificate. The board trusts the two roots of Let's Encrypt, so another
   certificate authority would not work.
4. **Environment variables**, both as secrets:

   | Name | Value |
   | --- | --- |
   | `DATABASE_URL` | the internal URL of step 1 |
   | `FLAPS_GATE_PASSPHRASE_HASH` | from `pnpm gate:hash`, which asks for the passphrase |

5. Deploy. The container brings the database up to date and then starts; it stops
   with a message if a variable is missing. The health check is `/api/health`.
6. Turn on the scheduled backup of the database if the history matters to you.

## Connecting the board

1. On the site, open Board, say where the board is, and choose "Make its key". The
   key is shown once.
2. On the board's own page (`http://flaps.local`, or `http://192.168.4.1` on its
   own Wi-Fi), under Connections, Website, enter the site's address and the key.

The settings of the board go to the site first. After that the last change wins,
wherever it was made. If both sides were changed between two calls, the board's
stay. A page saves only the fields that were changed on it, so one left open
since yesterday undoes nothing.

## Working on it

```
docker compose up -d db
cp .env.example .env       # and fill in the passphrase's hash
pnpm install
pnpm db:migrate
pnpm dev
```

| Command | |
| --- | --- |
| `pnpm check` | types |
| `pnpm test` | the tests; `pnpm build` first |

With `TEST_DATABASE_URL` set to a database whose name ends in `_test`, the tests
also run the built site over HTTP, and the real firmware, compiled for the
computer, against it. That last one needs a C++ compiler.

## Who can get in

One passphrase opens the site for 180 days on a browser. Ten wrong tries from one
address, or one IPv6 connection, close the door to it for 15 minutes. A new passphrase logs every browser out.
The board has a key of its own, of which the database keeps only the hash; "Make
a new key" ends the old one.

The names of the flaps and the times they are used are personal data: they say
when someone is in the kitchen. They stay in your database.
