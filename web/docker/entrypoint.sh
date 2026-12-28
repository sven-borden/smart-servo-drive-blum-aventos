#!/bin/sh
# Brings the database up to date, then becomes the server. A failed step stops
# the container: Coolify then keeps the version that runs.
set -eu

for name in DATABASE_URL FLAPS_GATE_PASSPHRASE_HASH; do
  eval "value=\${$name:-}"
  if [ -z "$value" ]; then
    echo "flaps: $name is not set; refusing to start" >&2
    exit 1
  fi
done

node db/migrate.mjs
exec "$@"
