FROM ubuntu:22.04

ENV DEBIAN_FRONTEND=noninteractive
ENV DEPOT_TOOLS_UPDATE=0
ENV PATH=/opt/depot_tools:$PATH

RUN dpkg --add-architecture i386 \
    && apt-get update && apt-get install -y --no-install-recommends \
      ca-certificates curl git gnupg python3 python3-setuptools python-is-python3 \
      unzip zip wget xz-utils pkg-config build-essential \
      gperf bison flex \
      gcc-multilib g++-multilib \
      libc6:i386 libstdc++6:i386 libgcc-s1:i386 \
      ninja-build openjdk-17-jdk ccache \
    && rm -rf /var/lib/apt/lists/*

RUN git clone --depth=1 https://chromium.googlesource.com/chromium/tools/depot_tools.git /opt/depot_tools

WORKDIR /work
