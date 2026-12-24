#!/bin/sh
# Run a script in a Linux guest with the module.
# Usage: vm/run.sh debian|kasan|kcsan GUEST_SCRIPT [arguments]
# Needs Docker, plus KVM on Linux or Apple silicon on macOS. Debug kernels come from build_kernel.sh.
set -eu
cd "$(dirname "$0")/.."
kernel=$1; shift
out=${OUT:-$PWD/.vm}
mkdir -p "$out"
docker run --rm -m 4g -e PERF -v kmodring-kernels:/k:ro -v "$PWD":/w:ro -v "$out":/out -w /w kmodring-dev \
  vm/pack.sh "$kernel" /out "$@"
cpus=${CPUS:-4} mem=${MEM:-1024} limit=${LIMIT:-600}
if [ "$(uname)" = Darwin ]; then
  if [ vm/vmrun.swift -nt "$out/vmrun" ]; then
    swiftc -O -o "$out/vmrun" vm/vmrun.swift
    printf '%s' '<plist version="1.0"><dict><key>com.apple.security.virtualization</key><true/></dict></plist>' > "$out/e.plist"
    codesign -s - --entitlements "$out/e.plist" -f "$out/vmrun"
  fi
  "$out/vmrun" "$out/kernel-$kernel" "$out/initrd-$kernel" "$cpus" "$mem" "$limit" "${KARGS:-}"
else
  docker run --rm --device /dev/kvm -v "$out":/out:ro kmodring-dev timeout "$limit" qemu-system-x86_64 \
    -M q35,accel=kvm -cpu host -smp "$cpus" -m "$mem" -nographic -no-reboot -nic none -device virtio-rng-pci \
    -kernel "/out/kernel-$kernel" -initrd "/out/initrd-$kernel" -append "console=ttyS0 panic=-1 loglevel=7 kunit.enable=1 log_buf_len=64M ${KARGS:-}"
fi | tee "$out/log-$kernel" | tr -d '\r'
tr -d '\r' < "$out/log-$kernel" | grep -q "^guest: passed" && tr -d '\r' < "$out/log-$kernel" | grep -q "^guest: no kernel reports"
