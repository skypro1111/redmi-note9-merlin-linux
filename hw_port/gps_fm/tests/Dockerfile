FROM debian:trixie-slim
RUN apt-get -qq update && apt-get -qq install -y --no-install-recommends python3 python3-numpy python3-pytest e2fsprogs erofs-utils binutils util-linux file >/dev/null && rm -rf /var/lib/apt/lists/*
