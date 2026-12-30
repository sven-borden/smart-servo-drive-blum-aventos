# Flaps, the website

Settings and history for the auto-close board
([`firmware/autoclose`](../firmware/autoclose)). Astro on Node, with Postgres.

The board does not need it. It keeps its own settings and closes the flaps with
the site down or the Wi-Fi off. The site adds:

- the kitchen: the cabinets as they hang, which flap is open, and in one sentence
  what matters now, a few seconds old;
- the settings from anywhere: auto-close on or off for each flap, after how many
  minutes, its name, and the length of the warning;
- a flap that stays open for an hour, for cooking or putting the dishes away;
- messages to the phones: a flap that did not close, a board that has been silent
  for 10 minutes, a board that has been without its radio module for as long;
- a history of one year: a page for each day with one line for each time a flap
  was open, every step on request and as a CSV file, and the week in numbers.

It cannot move a flap. It only answers the board's own calls, and the answer has
no line for that. Someone who gets into the site can change the settings, not
open or close anything.

## On Coolify

It runs at https://flaps.borden.ch, set up like Popote: one application built
from its Dockerfile, one Postgres beside it, in a project of their own.

1. **Database**: a PostgreSQL 17 resource, with a backup every night at 03:00 UTC,
   14 kept.
2. **Application**: this repository through the GitHub App, build pack Dockerfile,
   base directory `/web`, port 3000, health check `/api/health`. Watch paths
   `web/**`, so that a change of the firmware builds nothing.
3. **Image**: "Use a Build Server" is on, so `pc-build` builds the image and pushes
   it to `ghcr.io/sven-borden/flaps`; the Coolify server pulls it from there.
4. **Domain**: `http://flaps.borden.ch`, with http. The Synology in front ends TLS
   with the certificate of borden.ch, from ZeroSSL, and passes plain http on. A new
   name needs a rule in its reverse proxy and that certificate chosen for it. The
   board trusts the roots of ZeroSSL and of Let's Encrypt
   ([`roots.h`](../firmware/autoclose/roots.h)), no others.
5. **Environment variables**:

   | Name | Value |
   | --- | --- |
   | `DATABASE_URL` | the internal URL of step 1, a secret |
   | `FLAPS_GATE_PASSPHRASE_HASH` | from `pnpm gate:hash`, which asks for the passphrase, a secret |
   | `FLAPS_ADDRESS` | `https://flaps.borden.ch`, because the server itself sees only http |

6. Deploy. The container brings the database up to date and then starts; it stops
   with a message if one of the first two is missing.

## Messages to the phones

Settings, "Messages on this device". An iPhone allows them only for a site that
was added to the Home Screen and opened from there (iOS 16.4 or later).

They are web push: encrypted for that one browser and handed to its maker's
service (Apple, Google, Mozilla or Microsoft), which wakes the phone. The service
sees that a message goes to this phone, not what it says. The key that signs them
is made at the first use and kept in the database: with a database that starts
empty, every phone has to turn its messages on again.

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

One passphrase opens the site on a browser, for 180 days after the last visit: a
device that is used is not asked again, and each one can forget the passphrase in
the settings. Ten wrong tries from one
address, or one IPv6 connection, close the door to it for 15 minutes. At
borden.ch the proxies do not pass the visitor's address on, so all visitors count
as one, with 100 tries. From everywhere together it is 600. A new passphrase logs every browser out. The phones that
receive messages are listed in the settings and removed there.

The board has a key of its own, of which the database keeps only the hash; "Make
a new key" ends the old one.

The names of the flaps and the times they are used are personal data: they say
when someone is in the kitchen. They stay in your database, for one year.
