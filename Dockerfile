FROM debian:bookworm-slim AS build

RUN apt-get update \
    && apt-get install --no-install-recommends -y \
       build-essential cmake libboost-dev \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY CMakeLists.txt ./
COPY include ./include
COPY src ./src
COPY tests ./tests

RUN cmake -S . -B build \
      -DCMAKE_BUILD_TYPE=Release \
      -DPROXY_BUILD_TESTS=OFF \
    && cmake --build build --parallel \
    && cmake --install build --prefix /opt/proxy

FROM debian:bookworm-slim AS runtime

RUN useradd --system --uid 10001 --no-create-home proxy
COPY --from=build /opt/proxy/bin/async-forward-proxy /usr/local/bin/async-forward-proxy

USER proxy
EXPOSE 8080
ENTRYPOINT ["async-forward-proxy"]

