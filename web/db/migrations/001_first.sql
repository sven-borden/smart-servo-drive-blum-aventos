-- A board: the ESP32 with its radio module. The website keeps the settings, the
-- board fetches them; the rest is what the board last told.
create table boards (
  id            integer generated always as identity primary key,
  name          text        not null,
  key_hash      bytea       not null unique,        -- SHA-256 of the key the board sends
  created_at    timestamptz not null default now(),
  rev           integer     not null default 0,     -- number of the settings; 0: the board has not told its own yet
  board_rev     integer     not null default 0,     -- the number the board last had
  edit_boot     bigint,                             -- the last change made on the board that was taken:
  edit_number   integer,                            -- its boot, and its number within it
  buzzer        boolean     not null default false,
  warn_s        integer     not null default 5 check (warn_s between 3 and 60),
  last_seen     timestamptz,
  started_at    timestamptz,
  firmware      text,
  module_ok     boolean,                            -- the radio module answers
  module_faults integer,
  wifi_dbm      integer,
  wifi_channel  integer
);

create table flaps (
  board_id    integer     not null references boards on delete cascade,
  id          text        not null check (id ~ '^[0-9A-F]{6}$'),   -- the drive's address
  name        text        not null,
  auto_close  boolean     not null,
  delay_s     integer     not null check (delay_s between 60 and 3600),
  state       text        not null,
  trouble     integer     not null default 0,       -- 1: the drive does not answer, 2: neither open nor closed
  state_since timestamptz not null,
  closes_at   timestamptz,                          -- when the warning comes, if one is coming
  answered_at timestamptz,                          -- the drive's last answer
  listened    boolean     not null default false,   -- its switch is heard, not only its drive asked
  heard       integer     not null default 0,
  missed      integer     not null default 0,
  removed_at  timestamptz,                          -- the board no longer has it; kept for the history
  primary key (board_id, id)
);

create table events (
  board_id integer     not null references boards on delete cascade,
  boot     bigint      not null,                    -- a number the board draws at each start
  seq      integer     not null,                    -- counts from 1 within it
  at       timestamptz not null,
  flap_id  text,                                    -- null: about the board
  kind     text        not null,
  value    integer     not null,
  primary key (board_id, boot, seq)
);
create index events_newest on events (at desc, seq desc);
