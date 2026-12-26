#!/bin/sh
# The Arduino build adds a declaration of every function of the .ino just
# above the first function definition. A type defined in the .ino below that
# point and used in any function's signature then fails to compile ("does not
# name a type"), although the computer-side build, which adds nothing, passes.
# This finds such types. Usage: prototypes.sh sketch.ino
awk '
function word(s, t) { return s ~ ("(^|[^A-Za-z0-9_])" t "([^A-Za-z0-9_]|$)") }
/^[ \t]*\/\// { next }
inSig {
  sig = sig " " $0
  if ($0 ~ /\{/) { sigs[++n] = sig; inSig = 0 }
  else if ($0 ~ /;/) inSig = 0
  next
}
/^(enum|struct|class)[ \t]/ {
  t = $2; if (t == "class") t = $3; sub(/[^A-Za-z0-9_].*/, "", t)
  if (t != "") { defLine[t] = NR }
  next
}
/^typedef[ \t].*;/ {
  t = $0; sub(/[ \t]*;.*/, "", t); sub(/.*[^A-Za-z0-9_]/, "", t); defLine[t] = NR; next
}
/^[A-Za-z_][A-Za-z0-9_:<>*&, \t]*[ \t*&][A-Za-z_][A-Za-z0-9_:]*\(/ {
  if ($0 ~ /^(return|else|if|for|while|switch|case|using|namespace|template)[^A-Za-z0-9_]/) next
  sig = $0
  if ($0 ~ /\{/) { sigs[++n] = sig; start[n] = NR }
  else if ($0 !~ /;/) { inSig = 1; start[n + 1] = NR }
  next
}
END {
  if (n == 0) exit 0
  first = start[1]; bad = 0
  for (t in defLine) {
    if (defLine[t] <= first) continue
    for (i = 1; i <= n; i++) {
      s = sigs[i]; sub(/\{.*/, "", s)
      if (word(s, t)) {
        printf "%s:%d: type %s is defined below the first function (line %d) and used in a signature: move it to a header\n", FILENAME, defLine[t], t, first
        bad = 1; break
      }
    }
  }
  exit bad
}' "$1"
