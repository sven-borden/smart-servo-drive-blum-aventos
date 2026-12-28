-- The kitchen on the home page, an hour without closing, quiet nights, and
-- messages to the phones.
alter table flaps
  add column place      integer not null default 1000,   -- from left to right; a new flap hangs on the right
  add column width      integer not null default 60 check (width between 30 and 120),   -- the cabinet's, in cm; only drawn
  add column hold_until timestamptz,                     -- asked for on the site: not closed by itself before
  add column held_until timestamptz,                     -- the same, as the board last told it
  add column told_at    timestamptz;                     -- the phones know that it did not close

alter table boards
  add column timed      boolean not null default false,  -- its firmware knows "hold" and "quiet" (1.2.0 and later)
  add column quiet_from time,                            -- no buzzer between these two, Swiss time
  add column quiet_to   time,
  add column told_at    timestamptz,                     -- the phones know that it is silent
  add constraint quiet_both check ((quiet_from is null) = (quiet_to is null));

-- The browsers that asked for messages, as their push service names them.
create table phones (
  id         integer generated always as identity primary key,
  endpoint   text        not null unique,
  p256dh     text        not null,                       -- the two keys a message is encrypted with
  auth       text        not null,
  name       text        not null,                       -- "iPhone", from what the browser says of itself
  created_at timestamptz not null default now()
);

-- What the push services know this site by (VAPID). Made at the first use, so
-- that nobody has to; a new one would end every phone's subscription.
create table push_key (
  only_one    boolean primary key default true check (only_one),
  public_key  text not null,
  private_key text not null
);
