# SPDX-License-Identifier: MIT

# ---- builder ----
# Debian 13's compiler is GCC 14.
FROM debian:trixie AS builder
RUN apt-get update && \
    apt-get install -y --no-install-recommends \
        bison ca-certificates cmake curl flex g++-14 git jq make ninja-build patch perl \
        pkg-config python3 python3-venv tar unzip zip && \
    rm -rf /var/lib/apt/lists/*
ENV CXX=g++-14 CC=gcc-14 VCPKG_ROOT=/vcpkg
WORKDIR /build

# The dependencies, before the source so that an edit does not build them again. Their debug
# libraries are of no use here.
COPY vcpkg.json ./
RUN git clone -q https://github.com/microsoft/vcpkg "$VCPKG_ROOT" && \
    git -C "$VCPKG_ROOT" checkout -q "$(jq -r '."builtin-baseline"' vcpkg.json)" && \
    "$VCPKG_ROOT/bootstrap-vcpkg.sh" -disableMetrics && \
    for triplet in x64-linux arm64-linux; do \
        echo 'set(VCPKG_BUILD_TYPE release)' >> "$VCPKG_ROOT/triplets/$triplet.cmake"; \
    done && \
    "$VCPKG_ROOT/vcpkg" install --x-install-root=build/release/vcpkg_installed

COPY . .
# `-N` or `-dev.N` for a fix release or a pre-release, from the release tag.
ARG EROS_VERSION_SUFFIX=
RUN cmake --preset release -DEROS_VERSION_SUFFIX="$EROS_VERSION_SUFFIX" && \
    cmake --build --preset release --target eros-engine-cpp && \
    cmake --install build/release --prefix /out --strip

# ---- runtime ----
FROM debian:trixie-slim
# The link is where libpq looks for the roots of `sslmode=verify-ca` and `verify-full` when the
# database URL names no `sslrootcert`; upstream trusts the public web's roots there.
RUN apt-get update && \
    apt-get install -y --no-install-recommends ca-certificates libstdc++6 && \
    rm -rf /var/lib/apt/lists/* && \
    mkdir /root/.postgresql && \
    ln -s /etc/ssl/certs/ca-certificates.crt /root/.postgresql/root.crt

COPY --from=builder /out/bin/eros-engine-cpp /usr/local/bin/eros-engine-cpp
COPY --from=builder /out/share/doc/eros-engine-cpp /usr/share/doc/eros-engine-cpp
COPY carried/examples/model_config.toml /etc/eros-engine/model_config.toml
COPY carried/examples/personas /etc/eros-engine/personas
COPY carried/crates/eros-engine-store/migrations /etc/eros-engine/migrations

ENV BIND_ADDR=0.0.0.0:8080 \
    MODEL_CONFIG_PATH=/etc/eros-engine/model_config.toml \
    RUST_LOG=info

EXPOSE 8080
ENTRYPOINT ["/usr/local/bin/eros-engine-cpp"]
CMD ["serve"]
