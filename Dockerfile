FROM debian:bookworm-slim AS builder

RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential \
    cmake \
    git \
    ca-certificates \
    libasio-dev \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /app

COPY CMakeLists.txt ./
COPY src ./src
COPY clients/cli ./clients/cli

RUN cmake -B build -DCMAKE_BUILD_TYPE=Release && \
    cmake --build build --target search_server search -j"$(nproc)"

FROM builder AS test

COPY tests ./tests

RUN cmake -B build -DBUILD_TESTS=ON && \
    cmake --build build --target unit_tests -j"$(nproc)" && \
    ctest --test-dir build --output-on-failure

FROM debian:bookworm-slim AS runtime

RUN apt-get update && apt-get install -y --no-install-recommends \
    libstdc++6 \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /app

COPY --from=builder /app/build/search_server /app/search_server
COPY --from=builder /app/build/search /app/search
COPY clients/web /app/web

EXPOSE 8080

CMD ["/app/search_server"]