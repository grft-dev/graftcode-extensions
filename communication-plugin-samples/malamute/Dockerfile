FROM debian:bookworm-slim

RUN apt-get update \
    && apt-get install -y --no-install-recommends \
        build-essential \
        autoconf \
        automake \
        libtool \
        pkg-config \
        git \
        ca-certificates \
        libzmq3-dev \
        libczmq-dev \
    && rm -rf /var/lib/apt/lists/*

RUN git clone --depth 1 https://github.com/zeromq/malamute.git /tmp/malamute \
    && cd /tmp/malamute \
    && ./autogen.sh \
    && ./configure \
    && make -j"$(nproc)" \
    && make install \
    && ldconfig \
    && rm -rf /tmp/malamute

COPY malamute.cfg /etc/malamute.cfg

EXPOSE 9999

CMD ["malamute", "-f", "/etc/malamute.cfg"]
