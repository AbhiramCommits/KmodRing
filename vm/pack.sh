#!/bin/sh
# In the image of vm/Dockerfile: build the module for KERNEL and pack an initramfs in OUT.
# Usage: vm/pack.sh debian|kasan|kcsan OUT GUEST_SCRIPT [arguments for the script]
set -eu
kernel=$1 out=$2 script=$3; shift 3
rm -rf /tmp/src /tmp/root; mkdir -p /tmp/src /tmp/root/bin "$out"
cp -r include kernel user tests Makefile /tmp/src/
if [ "$kernel" = debian ]; then
  kdir=$(ls -d /usr/src/linux-headers-*[0-9a-z]-"$(dpkg --print-architecture)")
  cp /guest/boot/vmlinuz-* "$out/kernel-$kernel"
  # The drivers of the hypervisor's random device. An unseeded generator makes every system call slow,
  # because the kernel takes a random stack offset for each.
  for m in rng-core virtio-rng; do
    find /guest -name "$m.ko*" -exec cp {} /tmp/root/ \;
  done
  xz -dq /tmp/root/*.ko.xz 2>/dev/null || true
else
  kdir=/k/$kernel
  cp "$(ls "$kdir"/arch/*/boot/*Image | head -1)" "$out/kernel-$kernel"  # x86 lists it twice (arch/x86_64 is a link)
fi
make -s -C /tmp/src module KDIR="$kdir" W=1
make -s -C /tmp/src programs LDFLAGS=-static
cp /tmp/src/kernel/*.ko /tmp/root/
cp /tmp/src/user/kmodring_reader /tmp/src/user/kmodring_bench /tmp/src/tests/selftest /tmp/src/tests/stress /tmp/root/bin/
cp /bin/busybox /tmp/root/bin/; cp vm/init /tmp/root/init; cp "$script" /tmp/root/guest.sh; cp vm/reports.awk /tmp/root/; chmod +x /tmp/root/init
mkdir -p /tmp/root/proc /tmp/root/sys /tmp/root/dev /tmp/root/tmp; echo "$@" > /tmp/root/args
if [ -n "${PERF:-}" ]; then # perf and the libraries it needs
  cp "$(ls /usr/bin/perf_* 2>/dev/null | head -1 || true)" /tmp/root/bin/perf 2>/dev/null || cp /usr/bin/perf /tmp/root/bin/perf
  ldd /tmp/root/bin/perf | grep -o '/[^ ]*' | while read -r l; do mkdir -p "/tmp/root$(dirname "$l")"; cp -L "$l" "/tmp/root$l"; done
fi
(cd /tmp/root && find . | cpio -o -H newc 2>/dev/null | gzip -1) > "$out/initrd-$kernel"
