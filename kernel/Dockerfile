FROM ubuntu:26.04 AS toolchain
RUN apt-get update && apt-get install -y --no-install-recommends gcc-riscv64-linux-gnu gcc make flex bison libelf-dev libssl-dev bc kmod python3 cpio xz-utils
ENV ARCH=riscv CROSS_COMPILE=riscv64-linux-gnu-
WORKDIR /linux
ARG VERSION
ARG SOURCE_SHA256
COPY cache/${VERSION}/linux.tar.gz /tmp/linux.tar.gz
RUN echo "$SOURCE_SHA256  /tmp/linux.tar.gz" | sha256sum -c - && tar -xzf /tmp/linux.tar.gz --strip-components=1
ARG HEADERS_SHA256
ARG CONFIG_SHA256
ARG SYMVERS_SHA256
COPY cache/${VERSION}/headers.deb /tmp/headers.deb
COPY cache/${VERSION}/config .config
RUN echo "$HEADERS_SHA256  /tmp/headers.deb" | sha256sum -c - && \
    echo "$CONFIG_SHA256  .config" | sha256sum -c - && \
    dpkg-deb -x /tmp/headers.deb /headers && cp /headers/usr/src/linux-headers-${VERSION%-*}-generic/Module.symvers . && \
    echo "$SYMVERS_SHA256  Module.symvers" | sha256sum -c -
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

