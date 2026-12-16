# SPDX-License-Identifier: BSD-2-Clause-Patent
FROM ubuntu:24.04
RUN printf 'Acquire::Retries "8";\n' >/etc/apt/apt.conf.d/80r && apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
    clang lld llvm qemu-system-arm qemu-efi-aarch64 mtools dosfstools ipxe-qemu fdisk e2fsprogs device-tree-compiler python3 patch >/dev/null
