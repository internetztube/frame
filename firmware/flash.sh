#!/bin/zsh
# Waits for the board (it deep-sleeps with the stock firmware), backs up the
# flash once, then uploads our firmware. Wake it with BOOT held + tap RESET.
set -e
cd "$(dirname "$0")"
PY=~/.platformio/penv/bin/python # pioarduino's esptool 5 lives there
ET=(-m esptool)
setopt nullglob
echo "waiting for board..."
while true; do P=(/dev/cu.usbmodem*); [[ -n "$P" ]] && break; sleep 0.2; done
echo "port: $P"
pkill -f firmware/monitor.py || true # it would eat esptool's bytes
# one backup per board (by MAC), before our firmware first lands on it
mkdir -p ../backup
ID=$($PY $ET --port $P --after no_reset flash_id)
MAC=$(echo "$ID" | awk '/^MAC:/{print $2}' | tr -d ':')
if [[ -n "$MAC" && ! -f ../backup/original-$MAC.bin ]]; then
  echo "$ID" > ../backup/chip-$MAC.txt
  # stock partitions end at 0x400000, the remaining 12 MB are unused
  $PY $ET --port $P --baud 921600 --after no_reset read_flash 0 0x400000 ../backup/original-$MAC.bin
fi
pio run -e ${1:-frame} -t upload --upload-port $P # ./flash.sh c6 for the Seengreat board
nohup $PY "$PWD/monitor.py" >/dev/null 2>&1 &
echo "monitor running, log in firmware/serial.log"
