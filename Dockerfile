# Volter Strike game server in Docker (any VPS / NAS / home server with Docker).
#   cd VolterStrike_Server
#   docker compose -f deploy/docker-compose.yml up -d --build
FROM alpine:3.20 AS build
RUN apk add --no-cache gcc musl-dev
COPY vs_server.c /src/vs_server.c
RUN gcc -O2 -static -o /src/vs_server /src/vs_server.c

FROM alpine:3.20
RUN adduser -D -H -u 10001 volter && mkdir -p /app /data && chown volter /data
COPY --from=build /src/vs_server /app/vs_server
COPY VolterStrike.html /app/VolterStrike.html
USER volter
EXPOSE 8080
VOLUME ["/data"]
ENTRYPOINT ["/app/vs_server", "--public", "--port", "8080", "--data", "/data"]
