#!/usr/bin/env bash
# Capture a Computherm Q3RF session with an fx2lafw logic analyzer (WSL-friendly).
#
#   ./capture.sh on 8          # wait for the first edge (trigger D0=r)
#   ./capture.sh learn 30 no   # record immediately, no trigger
#
# Use the trigger when you can provoke exactly one session. If the thermostat
# also transmits on its own, the trigger fires on that periodic frame and the
# window is over before you reach the device — then record without a trigger
# and use a long window; the decoder finds every session inside it.
set -u

NAME="${1:-capture}"
SECONDS_LONG="${2:-4}"
TRIGGER="${3:-yes}"
RATE=200000
SAMPLES=$(( RATE * SECONDS_LONG ))
OUT="$(dirname "$0")/${NAME}.sr"

bold() { printf '\033[1m%s\033[0m\n' "$*"; }

# 1. Is the analyzer visible? Under WSL the binding is released after every
#    libusb access, so it usually has to be re-attached before each capture.
if ! lsusb | grep -qi 'fx2lafw\|1d50:608c\|04b4:8613'; then
  if command -v powershell.exe >/dev/null 2>&1; then
    BUSID=$(cd /mnt/c && powershell.exe -NoProfile -Command "usbipd list" 2>/dev/null \
            | awk '/1d50:608c|04b4:8613/ {print $1; exit}' | tr -d '\r')
    if [ -n "${BUSID}" ]; then
      bold "Attaching the analyzer (busid ${BUSID}) to WSL…"
      (cd /mnt/c && powershell.exe -NoProfile -Command "usbipd attach --wsl --busid ${BUSID}" >/dev/null 2>&1)
      sleep 3
    fi
  fi
  lsusb | grep -qi 'fx2lafw\|1d50:608c\|04b4:8613' || {
    bold "Analyzer not found. On Windows run (admin PowerShell):"
    echo "    usbipd list"
    echo "    usbipd bind --busid <BUSID> --force"
    echo "    usbipd attach --wsl --busid <BUSID>"
    exit 1
  }
fi

# 2. Device node — WSL has no udev, so it may have to be created by hand.
LINE=$(lsusb | grep -i 'fx2lafw\|1d50:608c\|04b4:8613' | head -1)
BUS=$(echo "$LINE" | sed -E 's/Bus ([0-9]+).*/\1/')
DEV=$(echo "$LINE" | sed -E 's/.*Device ([0-9]+):.*/\1/')
NODE="/dev/bus/usb/${BUS}/${DEV}"
MINOR=$(( (10#$BUS - 1) * 128 + 10#$DEV - 1 ))

if [ ! -e "$NODE" ]; then
  bold "Missing $NODE — creating it (sudo will ask for your password):"
  sudo mkdir -p "/dev/bus/usb/${BUS}"
  sudo mknod -m 666 "$NODE" c 189 "$MINOR" || exit 1
fi

# 3. Make sure sigrok really sees the device
if ! sigrok-cli --scan 2>/dev/null | grep -q fx2lafw; then
  bold "sigrok cannot see the device even with the node present."
  echo "    Try: usbipd detach --busid <BUSID> ; usbipd attach --wsl --busid <BUSID>"
  exit 1
fi

# 4. Record
if [ "${TRIGGER}" = "no" ]; then
  bold "Recording ${SECONDS_LONG} s @ ${RATE} S/s, NO trigger  ->  ${OUT}"
  echo "   Recording starts NOW — act on the thermostat."
  sigrok-cli -d fx2lafw --config samplerate=${RATE} \
             --samples "${SAMPLES}" -o "${OUT}" || exit 1
else
  bold "Recording ${SECONDS_LONG} s @ ${RATE} S/s, trigger D0=r  ->  ${OUT}"
  echo "   Recording starts on the first rising edge of D0."
  sigrok-cli -d fx2lafw --config samplerate=${RATE} \
             -t D0=r --samples "${SAMPLES}" -o "${OUT}" || exit 1
fi

bold "Done: ${OUT}"
python3 "$(dirname "$0")/decode.py" "${OUT}"
