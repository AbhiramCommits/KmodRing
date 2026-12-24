# Tools and headers for building the module, the debug kernels and the guest's initramfs.
FROM debian:trixie
RUN apt-get update && apt-get install -y --no-install-recommends \
      build-essential bc bison flex libssl-dev libelf-dev dwarves python3 python3-ply python3-git codespell \
      busybox-static cpio kmod sparse xz-utils linux-source-6.12 linux-perf \
      $(case $(dpkg --print-architecture) in arm64) echo linux-headers-arm64;; amd64) echo linux-headers-amd64 qemu-system-x86;; esac) \
    && rm -rf /var/lib/apt/lists/*
RUN cd /usr/src && tar xf linux-source-6.12.tar.xz && rm linux-source-6.12.tar.xz
RUN apt-get update && cd /tmp && apt-get download $(ls /usr/src | sed -n 's/^linux-headers-\([0-9].*-\(arm64\|amd64\)\)$/linux-image-\1/p' | head -1) \
    && dpkg -x linux-image-*.deb /guest && rm linux-image-*.deb && rm -rf /var/lib/apt/lists/*
