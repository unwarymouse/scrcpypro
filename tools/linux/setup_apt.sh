#!/usr/bin/env bash
# Installs the build dependencies system-wide (Ubuntu 24.04). Needs sudo.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
mapfile -t pkgs < <(grep -v '^\s*$' "$here/packages.txt" | tr -d '\r')
sudo apt-get update
sudo apt-get install -y "${pkgs[@]}"
