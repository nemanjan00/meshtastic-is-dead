#!/usr/bin/env bash
# hackmesh flashing/identify helper — Heltec Wireless Paper V2 (and T-Pager).
#
# These boards enumerate over an external CP2102 UART bridge (Silicon Labs
# 10c4:ea60) as /dev/ttyUSB*. Multiple units share CP2102 serial "0001", so the
# ONLY reliable way to tell them apart is the ESP32-S3 MAC (read over the port).
#
# Usage:
#   scripts/flash.sh list                 # list ttyUSB ports + each chip's MAC
#   scripts/flash.sh flash <port> [env]   # build (if needed) + upload; env defaults to heltec-paper
#   scripts/flash.sh mac <port>           # just read the MAC on a port
#
# NOTE (Arch host rule): never `pacman -Sy`. Serial is group uucp/root; if a
# port is not writable, add yourself to the group (usermod -aG uucp $USER;
# re-login) or run this with sudo.
set -euo pipefail
cd "$(dirname "$0")/.."   # hackmesh/

ENV_DEFAULT="heltec-paper"

read_mac() {
  local port="$1"
  esptool --port "$port" --before default-reset --after hard-reset read-mac 2>/dev/null \
    | awk '/^MAC:/{print $2; exit}'
}

case "${1:-}" in
  list)
    shopt -s nullglob
    ports=(/dev/ttyUSB* /dev/ttyACM*)
    if [ ${#ports[@]} -eq 0 ]; then echo "no ttyUSB*/ttyACM* ports found"; exit 1; fi
    printf "%-16s %s\n" "PORT" "MAC (ESP32-S3)"
    for p in "${ports[@]}"; do
      printf "%-16s %s\n" "$p" "$(read_mac "$p" || echo '??')"
    done
    ;;
  mac)
    read_mac "${2:?usage: flash.sh mac <port>}"
    ;;
  flash)
    port="${2:?usage: flash.sh flash <port> [env]}"
    env="${3:-$ENV_DEFAULT}"
    echo ">> reading MAC on $port ..."; read_mac "$port" || true
    echo ">> building + uploading env=$env to $port"
    pio run -e "$env" -t upload --upload-port "$port"
    echo ">> done. monitor with: pio device monitor -p $port -b 115200"
    ;;
  *)
    grep -E '^#( |$)' "$0" | sed 's/^# \{0,1\}//'
    exit 1
    ;;
esac
