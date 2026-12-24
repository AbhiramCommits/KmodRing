#!/bin/sh
# In the image of vm/Dockerfile: build with all warnings as errors, sparse, and checkpatch.
set -eu
rm -rf /tmp/check; mkdir /tmp/check; cp -r include kernel user tests Makefile /tmp/check/
cd /tmp/check
kdir=$(ls -d /usr/src/linux-headers-*[0-9a-z]-"$(dpkg --print-architecture)")
make module KDIR="$kdir" W=1 C=2 CF="-Wsparse-error" KCFLAGS=-Werror
make programs
rm -f kernel/*.mod.c
# An out-of-tree module needs LINUX_VERSION_CODE to build on several kernels.
/usr/src/linux-source-6.12/scripts/checkpatch.pl --no-tree --strict --terse --file --max-line-length=100 \
  --ignore LINUX_VERSION_CODE,CONSTANT_COMPARISON,SPDX_LICENSE_TAG kernel/*.[ch] include/uapi/*.h
