# syntax=docker/dockerfile:1
FROM debian:trixie-20261123-slim

ARG DEV_UID=1000
ARG DEV_GID=1000

RUN apt-get update \
    && apt-get install -y --no-install-recommends \
        bash \
        ca-certificates \
        clang-format \
        clang-tidy \
        cmake \
        curl \
        g++ \
        git \
        jq \
        less \
        libboost-dev \
        libgtest-dev \
        libsecp256k1-dev \
        libspdlog-dev \
        libssl-dev \
        libstdc++6 \
        ninja-build \
        openssh-client \
        procps \
        python3 \
        ripgrep \
        unzip \
        xz-utils \
    && rm -rf /var/lib/apt/lists/*

RUN groupadd --gid "${DEV_GID}" dev \
    && useradd --uid "${DEV_UID}" --gid "${DEV_GID}" \
        --create-home --shell /bin/bash dev \
    && install -d -o dev -g dev \
        /home/dev/.cache \
        /workspace/base-prop-amm \
        /workspace/base-prop-amm/build

ENV LANG=C.UTF-8 \
    XDG_CACHE_HOME=/home/dev/.cache

WORKDIR /workspace/base-prop-amm
USER dev

CMD ["sleep", "infinity"]
