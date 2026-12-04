# SPDX-License-Identifier: BSD-3-Clause
# Chapter 29: a container image for a static DPDK application (TEXT ONLY:
# there is no Docker daemon on the course machine; container_unshare.sh shows
# the same isolation with unshare). Multi-stage: build with the DPDK SDK,
# ship only the static binary and the libraries it still needs at run time.
FROM ubuntu:24.04 AS build
RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential pkg-config meson ninja-build python3-pyelftools \
        libnuma-dev libpcap-dev libarchive-dev ca-certificates curl xz-utils
ARG DPDK_VER=26.11
RUN curl -fsSL https://fast.dpdk.org/rel/dpdk-${DPDK_VER}.tar.xz | tar xJ -C /opt \
 && cd /opt/dpdk-${DPDK_VER} \
 && meson setup build -Dplatform=generic -Ddefault_library=static \
        -Denable_drivers=net/ice,net/iavf,net/virtio,net/af_xdp,mempool/ring,bus/pci,bus/vdev \
 && ninja -C build install
COPY hello_dpdk.c /src/
RUN gcc -O2 /src/hello_dpdk.c -o /hello_dpdk \
        $(pkg-config --cflags libdpdk) $(pkg-config --libs --static libdpdk)

FROM ubuntu:24.04
RUN apt-get update && apt-get install -y --no-install-recommends \
        libnuma1 libpcap0.8 libarchive13 && rm -rf /var/lib/apt/lists/*
COPY --from=build /hello_dpdk /usr/local/bin/hello_dpdk
# no root inside the container: hugepages come from a volume owned by uid 10001
USER 10001:10001
# -a: the VF the SR-IOV device plugin assigned (passed in by the entrypoint
# from PCIDEVICE_* environment variables); --in-memory: no runtime files
ENTRYPOINT ["/usr/local/bin/hello_dpdk", "--in-memory", "-l", "2-3"]
