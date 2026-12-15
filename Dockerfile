# syntax=docker/dockerfile:1
FROM debian:trixie-20261123-slim AS foundry-tools

ARG TARGETARCH

# The upstream v1.10.0 ARM64 image contains no-op forge/cast binaries.
ADD https://github.com/foundry-rs/foundry/releases/download/v1.10.0/foundry_v1.10.0_linux_${TARGETARCH}.tar.gz /tmp/foundry.tar.gz
RUN set -eu; \
    case "$TARGETARCH" in \
        amd64) checksum=90729233bd9a683b872783ae2e3217fb56876fa2a3c37185f13e39dca8525041 ;; \
        arm64) checksum=1ab8802cd11919914ee36ac57c6ca19b27a4b9b0a749f6fe2b9771f78fc83ec0 ;; \
        *) echo "Unsupported Foundry architecture: $TARGETARCH" >&2; exit 1 ;; \
    esac; \
    printf '%s  /tmp/foundry.tar.gz\n' "$checksum" | sha256sum --check; \
    mkdir -p /opt/foundry; \
    tar -xzf /tmp/foundry.tar.gz -C /opt/foundry forge cast anvil

FROM debian:trixie-20261123-slim AS foundry

RUN apt-get update \
    && apt-get install -y --no-install-recommends ca-certificates git libudev1 \
    && rm -rf /var/lib/apt/lists/*

COPY --from=foundry-tools /opt/foundry/ /usr/local/bin/

RUN set -eu; \
    for tool in forge cast anvil; do \
        version=$("$tool" --version); \
        case "$version" in \
            "$tool Version: 1.10.0"*) ;; \
            *) printf 'Unexpected %s version output: %s\n' "$tool" "$version" >&2; exit 1 ;; \
        esac; \
    done

FROM foundry AS anvil

RUN groupadd --gid 1000 foundry \
    && useradd --uid 1000 --gid foundry --create-home foundry \
    && install -d -o foundry -g foundry /workspace/base-prop-amm/build/anvil

USER foundry

FROM foundry AS dev

ARG DEV_UID=1000
ARG DEV_GID=1000

RUN apt-get update \
    && apt-get install -y --no-install-recommends \
        bash \
        clang-format \
        clang-tidy \
        cmake \
        curl \
        g++ \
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
