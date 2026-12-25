FROM alpine:3.24

# Install system packages
RUN apk add --no-cache \
    build-base \
    curl \
    bash \
    linux-headers

# Install baseline C-coding and development tools
RUN apk add --no-cache \
  git \
  patch \
  diffutils \
  patchutils \
  vim \
  gcc \
  binutils \
  make \
  cmake \
  ninja-build \
  samurai

# Install libraries needed by the non-GUI qjs-* quickjs module bidings
RUN apk add --no-cache \
  brotli-dev \
  bzip2-dev \
  file-dev \
  libb2-dev \
  libcap-dev \
  libpq-dev \
  libressl-dev \
  libwebsockets-dev \
  lz4-dev \
  lzo-dev \
  mariadb-connector-c-dev \
  mbedtls-dev \
  sqlite-dev \
  xz-dev \
  zlib-dev \
  zstd-dev


WORKDIR /workspace
CMD ["/bin/sh"]
