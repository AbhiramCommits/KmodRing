#!/bin/sh
# Do the checks notice a broken module? Plant one bug at a time in a copy, and expect a report.
# Usage: tests/planted.sh (needs the kasan and kcsan kernels of vm/build_kernel.sh)
set -eu
cd "$(dirname "$0")/.."
copy=$(mktemp -d)
trap 'rm -rf "$copy"' EXIT
cat > "$copy/guest.sh" <<'G'
insmod /kmodring.ko slot_count=4 slot_size=4096 && stress 10 && rmmod kmodring
G

plant() { # name, kernel, file, old text, new text, what the log must contain
  rm -rf "$copy/src"; mkdir "$copy/src"
  cp -r include kernel user tests vm Makefile "$copy/src/"
  cp "$copy/guest.sh" "$copy/src/tests/"
  python3 - "$copy/src/kernel/$3" "$4" "$5" <<'P'
import sys
path, old, new = sys.argv[1:]
text = open(path).read()
assert text.count(old) == 1, old
open(path, "w").write(text.replace(old, new))
P
  OUT="$copy/out" MEM=3000 LIMIT=120 KARGS=quiet "$copy/src/vm/run.sh" "$2" tests/guest.sh > "$copy/log" 2>&1 || true
  if grep -q "$6" "$copy/log"; then
    echo "found: $1 ($(grep -c "$6" "$copy/log") reports by $2)"
  else
    echo "MISSED: $1"; tail -20 "$copy/log"; exit 1
  fi
}

plant "one byte written behind the last slot" kasan kmodring_ring.c \
  "kmodring_max_payload(ring) - len);" "kmodring_max_payload(ring) - len + 1);" \
  "BUG: KASAN: .*kmodring_push"
plant "slot released before it is copied" kcsan kmodring_main.c \
  "if (copy_to_user(buf + done, rec, ring->slot_size)) {" \
  "kmodring_consume(ring, tail); if (copy_to_user(buf + done, rec, ring->slot_size)) {" \
  "BUG: KCSAN: data-race in kmodring_push"
plant "producers without their lock" kcsan kmodring_ring.c \
  '#include "kmodring.h"' '#include "kmodring.h"
#undef spin_lock_bh
#undef spin_unlock_bh
#define spin_lock_bh(lock) local_bh_disable()
#define spin_unlock_bh(lock) local_bh_enable()' \
  "BUG: KCSAN: data-race in kmodring_push"
