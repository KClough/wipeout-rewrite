FROM --platform=linux/arm64 debian:trixie
RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential cmake ninja-build git ca-certificates pkg-config python3 \
    libdrm-dev libgbm-dev libegl-dev libgles-dev libasound2-dev libudev-dev zlib1g-dev \
    && rm -rf /var/lib/apt/lists/*
