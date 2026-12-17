ARG UBUNTU=22.04
FROM --platform=linux/amd64 ubuntu:${UBUNTU}
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential pkg-config libgtk-4-dev libadwaita-1-dev libpoppler-glib-dev \
    xvfb xauth libgl1-mesa-dri mesa-vulkan-drivers weston dbus-x11 dpkg-dev fakeroot \
    adwaita-icon-theme librsvg2-common fonts-noto-cjk fonts-dejavu-core imagemagick python3 xdotool \
    && rm -rf /var/lib/apt/lists/*
