# Print the reports of the kernel's checkers from its log, and exit 1 if there are any.
# Strict KCSAN also finds many races inside the kernel itself. Of those, only the reports count where
# this module makes one of the two accesses, directly or by copying to or from user space.
{ sub(/^\[ *[0-9.]+\] ?/, "") }
/^=+$/ { finish(); next }
/^BUG: KCSAN/ { inside = 1; own = 0; text = ""; other++ }
inside {
  text = text $0 "\n"
  if (access && (/\[kmodring/ || (/copy_(to|from)_user/ && !copied))) { if (/\[kmodring/) own = 1; else copied = 1 }
  else { access = 0; copied = 0 }
  if (/^ *(read|write|read-write|assert no).* (of|to) .* by /) { access = 1; copied = 0 }
  next
}
/WARNING: See https:/ { next }  # boot notice about a CPU mitigation, not a report
/BUG:|WARNING:|UBSAN|Oops|Unable to handle|kmemleak: [1-9]|DEBUG_LOCKS|possible recursive|circular locking|INFO: (task|rcu|trying)/ { print; found++ }
function finish() {
  if (inside && own) { printf "%s", text; found++ }
  inside = 0; access = 0
}
END {
  finish()
  printf "reports: %d", found
  if (other) printf " (KCSAN: %d in all, the others inside the kernel)", other
  print ""
  exit found > 0
}
