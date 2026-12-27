#!/usr/bin/env bash
# Copyright (c) 2026 Ioannis Brant-Ioannidis
# SPDX-License-Identifier: MIT
#
# Installs what fbmq is built with on Ubuntu 24.04, as root. ci.yml runs it.
#
# - libpq comes from postgresql.org's apt repository: fbmq needs libpq 17 or newer, Ubuntu 24.04 has 16. The
#   repository's key comes from Ubuntu's own postgresql-common package.
# - DuckDB is in no apt repository: its release and its license are downloaded and their checksums checked.
set -euo pipefail

duckdb=2.0.1
license_sha=075c33400ffcb0c586dd106a029d3e733e9da3693f8fcb9cebfc651c8a2f14e3
case "$(uname -m)" in
  x86_64)  arch=amd64; sha=e25502612fed533a243b61f23a2a574daad030e7e88906222a5f0ab30d06769e ;;
  aarch64) arch=arm64; sha=811e8b4d0226f5e531f583aadc798070ffb33b350e3823be563a2ebeb2c68593 ;;
  *) echo "unsupported machine: $(uname -m)" >&2; exit 1 ;;
esac

export DEBIAN_FRONTEND=noninteractive
apt-get update
apt-get install -y --no-install-recommends ca-certificates curl postgresql-common
# Installing a PostgreSQL server must not start one: the tests start their own.
mkdir -p /etc/postgresql-common/createcluster.d
echo "create_main_cluster = false" > /etc/postgresql-common/createcluster.d/fbmq.conf
. /etc/os-release
echo "deb [signed-by=/usr/share/postgresql-common/pgdg/apt.postgresql.org.asc] https://apt.postgresql.org/pub/repos/apt $VERSION_CODENAME-pgdg main" \
  > /etc/apt/sources.list.d/pgdg.list
apt-get update
apt-get install -y --no-install-recommends \
  libpcre2-dev libpq-dev libsqlite3-dev libmariadb-dev unixodbc-dev tdsodbc

tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
curl -fsSL --retry 3 -o "$tmp/duckdb.tar.gz" \
  "https://github.com/duckdb/duckdb/releases/download/v$duckdb/duckdb-shared-libs-linux-$arch.tar.gz"
curl -fsSL --retry 3 -o "$tmp/LICENSE" "https://raw.githubusercontent.com/duckdb/duckdb/v$duckdb/LICENSE"
printf '%s  %s\n' "$sha" "$tmp/duckdb.tar.gz" "$license_sha" "$tmp/LICENSE" | sha256sum -c -
tar -xzf "$tmp/duckdb.tar.gz" -C "$tmp"
install -m 644 "$tmp/duckdb.h" /usr/local/include/
install -m 755 "$tmp/libduckdb.so" /usr/local/lib/
install -D -m 644 "$tmp/LICENSE" /usr/local/share/doc/duckdb/LICENSE
ldconfig
