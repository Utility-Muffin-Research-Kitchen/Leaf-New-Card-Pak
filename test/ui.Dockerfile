FROM debian:trixie-slim
RUN apt-get update -qq && apt-get install -qqy --no-install-recommends gcc libc6-dev pkg-config libsdl2-dev libsdl2-ttf-dev \
	libsdl2-image-dev xvfb xdotool imagemagick python3 > /dev/null && rm -rf /var/lib/apt/lists/*
