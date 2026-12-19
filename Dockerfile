FROM ubuntu:26.04 AS build
RUN apt-get update && apt-get install -y --no-install-recommends gcc-riscv64-linux-gnu libc6-dev-riscv64-cross
WORKDIR /src
COPY server/ .
RUN riscv64-linux-gnu-gcc -O2 -Wall -Wextra -Werror -o /k3-remote main.c
RUN riscv64-linux-gnu-gcc -O3 -Wall -Wextra -Werror -o /k3-drm drm.c
FROM scratch
COPY --from=build /k3-remote /
COPY --from=build /k3-drm /
COPY server/output.py server/capture.py /

