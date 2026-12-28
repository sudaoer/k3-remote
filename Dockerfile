FROM ubuntu:26.04 AS build
RUN apt-get update && apt-get install -y --no-install-recommends gcc-riscv64-linux-gnu libc6-dev-riscv64-cross
WORKDIR /src
RUN apt-get download libwayland-dev && dpkg-deb -x libwayland-dev_*.deb /wayland
COPY server/ .
RUN riscv64-linux-gnu-gcc -O2 -Wall -Wextra -Werror -shared -fPIC -I/wayland/usr/include \
    -o /k3-pointer.so pointer.c -ldl
RUN riscv64-linux-gnu-gcc -O2 -Wall -Wextra -Werror -o /k3-remote main.c
RUN riscv64-linux-gnu-gcc -O3 -Wall -Wextra -Werror -o /k3-drm drm.c
ADD --checksum=sha256:1d2ef81fed28faa32104d6821e55fa9711f51a90e6ec6371efa5b212fb9c5a6e https://archive.spacemit.com/bianbu4/pool/main/m/mpp/mpp_1.0.1_riscv64.deb /tmp/mpp.deb
RUN dpkg-deb -x /tmp/mpp.deb /mpp && inc=/mpp/usr/include/spacemit_mpp && \
    riscv64-linux-gnu-gcc -O2 -Wall -Wextra -Werror -I$inc -I$inc/sys -I$inc/venc \
    -o /k3-venc venc.c -pthread -L/mpp/usr/lib -lspacemit_mpp
FROM scratch
COPY --from=build /k3-pointer.so /
COPY --from=build /k3-remote /
COPY --from=build /k3-drm /
COPY --from=build /k3-venc /
COPY server/output.py server/capture.py server/audio.py server/k3_cursor.py /

