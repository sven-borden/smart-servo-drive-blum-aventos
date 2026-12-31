-- A third message to the phones: the board calls, but its radio module does not
-- answer, so it cannot close anything.
alter table boards
  add column module_since   timestamptz,   -- since when the module does not answer, as far as the site has heard
  add column module_told_at timestamptz;   -- the phones know that
