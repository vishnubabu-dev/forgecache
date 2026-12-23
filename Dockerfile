FROM gcc:13-bookworm AS build
RUN apt-get update && apt-get install -y --no-install-recommends cmake && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY . .
RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
 && cmake --build build -j"$(nproc)" --target forgecache

FROM debian:bookworm-slim
RUN useradd --system --no-create-home forgecache && mkdir -p /data && chown forgecache /data
COPY --from=build /src/build/forgecache /usr/local/bin/forgecache
USER forgecache
# PORT (HTTP /health+/metrics) is injected by Render; cache protocol on CACHE_PORT.
ENV CACHE_PORT=6380 WAL_PATH=/data/forgecache.wal FSYNC=always
EXPOSE 6380
CMD ["forgecache"]
