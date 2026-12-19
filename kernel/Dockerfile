FROM ubuntu:26.04 AS toolchain
RUN apt-get update && apt-get install -y --no-install-recommends gcc-riscv64-linux-gnu gcc make flex bison libelf-dev libssl-dev bc kmod python3 cpio xz-utils
ENV ARCH=riscv CROSS_COMPILE=riscv64-linux-gnu-
WORKDIR /linux
COPY cache/linux.tar.gz /tmp/linux.tar.gz
RUN echo "b207350668ab96c20ed47810cc4857efe4424a139ee7fc645c39f834f443bc81  /tmp/linux.tar.gz" | sha256sum -c - && tar -xzf /tmp/linux.tar.gz --strip-components=1
COPY cache/headers.deb /tmp/headers.deb
COPY cache/config .config
RUN echo "f7610a7c54b874ebbb15ee1413d2ad4f32bbc144e4580a470a2725d0b13a376c  /tmp/headers.deb" | sha256sum -c - && \
    echo "079eb54e7be2cf073c8ba11d29826b3e8ea6e743281bec1ec95bba6f2cbe1b9e  .config" | sha256sum -c - && \
    dpkg-deb -x /tmp/headers.deb /headers && cp /headers/usr/src/linux-headers-6.18.3-generic/Module.symvers . && \
    echo "c71510784151ed390426e484b29d2226ae0a656c189eeb4a40c1e7dd1d37155b  Module.symvers" | sha256sum -c -
RUN apt-get install -y --no-install-recommends pahole && pahole --version
ENV LOCALVERSION=-generic
RUN scripts/config --module DRM_VKMS --module DRM_GEM_SHMEM_HELPER && make olddefconfig && make -j8 modules_prepare && cat include/generated/utsrelease.h && scripts/diffconfig .config.old .config | head -60
RUN mkdir /ext && cd drivers/gpu/drm && cp -r vkms drm_gem_shmem_helper.c drm_fbdev_shmem.c /ext/ && \
    grep -E '^(drm_shmem_helper-|obj-\$\(CONFIG_DRM_(GEM_SHMEM_HELPER|VKMS)\))' Makefile > /ext/Makefile && \
    echo 'ccflags-y += -I/linux/drivers/gpu/drm' >> /ext/Makefile
RUN make -j8 M=/ext modules && mkdir /modules && cp /ext/drm_shmem_helper.ko /ext/vkms/vkms.ko /modules/ && \
    riscv64-linux-gnu-strip --strip-debug /modules/*.ko && modinfo /modules/vkms.ko
FROM scratch
COPY --from=toolchain /modules/ /

