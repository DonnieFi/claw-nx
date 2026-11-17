FROM ubuntu:24.04

ENV DEBIAN_FRONTEND=noninteractive \
    LANG=C.UTF-8 \
    LC_ALL=C.UTF-8

# QNX Software Center is a GTK app, and mkqnximage boots with qemu-system-x86_64
# on a bridge named virbr0. qemu-user is omitted so this image does not register
# binfmt handlers on the Debian host.
RUN printf '#!/bin/sh\nexit 101\n' > /usr/sbin/policy-rc.d \
    && chmod +x /usr/sbin/policy-rc.d \
    && apt-get update \
    && apt-get install -y --no-install-recommends \
        qemu-system-x86 \
        qemu-system-gui \
        qemu-utils \
        qemu-block-extra \
        bridge-utils \
        iproute2 \
        iptables \
        dnsmasq-base \
        ca-certificates \
        curl \
        sudo \
        bash \
        procps \
        libgtk-3-0 \
        libxss1 \
        libnss3 \
        libasound2t64 \
        libxrender1 \
        libxtst6 \
        libxi6 \
        libxrandr2 \
        libx11-6 \
        libxext6 \
        libcanberra-gtk3-module \
        binutils \
    && rm -rf /var/lib/apt/lists/* \
    && mkdir -p /etc/qemu /usr/local/etc/qemu \
    && printf 'allow virbr0\n' > /etc/qemu/bridge.conf \
    && ln -sf /etc/qemu/bridge.conf /usr/local/etc/qemu/bridge.conf \
    && if [ -e /usr/lib/qemu/qemu-bridge-helper ]; then chmod u+s /usr/lib/qemu/qemu-bridge-helper; fi

COPY scripts/qnx-entrypoint /usr/local/bin/qnx-entrypoint
COPY scripts/qnx-doctor /usr/local/bin/qnx-doctor
COPY scripts/qnx-install /usr/local/bin/qnx-install
COPY scripts/qnx-boot /usr/local/bin/qnx-boot
RUN chmod 755 /usr/local/bin/qnx-entrypoint /usr/local/bin/qnx-doctor \
        /usr/local/bin/qnx-install /usr/local/bin/qnx-boot

ENTRYPOINT ["/usr/local/bin/qnx-entrypoint"]
CMD ["up"]
