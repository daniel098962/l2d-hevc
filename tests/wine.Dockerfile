FROM debian:trixie-slim
RUN apt-get update && apt-get install -y --no-install-recommends wine wine64 ffmpeg && rm -rf /var/lib/apt/lists/*
