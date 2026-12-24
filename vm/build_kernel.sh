#!/bin/sh
# Build a small debug kernel in /k/NAME. Usage: vm/build_kernel.sh kasan|kcsan
set -eu
name=$1
here=$(cd "$(dirname "$0")" && pwd)
out=/k/$name
case $(uname -m) in aarch64) arch=arm64; image=arch/arm64/boot/Image ;; *) arch=amd64; image=arch/x86/boot/bzImage ;; esac
mkdir -p "$out"
cat "$here/debug.config" "$here/arch-$arch.config" "$here/$name.config" > "$out/fragment"
cd /usr/src/linux-source-6.12
make -s O="$out" KCONFIG_ALLCONFIG="$out/fragment" allnoconfig
# Every checker that was asked for must really be on.
grep '=y$' "$here/$name.config" | while read -r line; do
  grep -qx "$line" "$out/.config" || { echo "missing in .config: $line"; exit 1; }
done
grep '=y$' "$here/debug.config" | while read -r line; do
  grep -qx "$line" "$out/.config" || echo "note: not set: $line"
done
make -s O="$out" -j"${JOBS:-6}" "$(basename "$image")" modules
ls -la "$out/$image"
