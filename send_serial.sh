#!/usr/bin/env bash
set -euo pipefail

PORT="${1:-/dev/cu.PL2303G-USBtoUART112230}"  # change if needed
BAUD="${2:-9600}"
PERIOD="${3:-0.5}"                            # 500 ms

# 8N1, no flow control, ignore modem ctrl, no local echo
stty -f "$PORT" "$BAUD" cs8 -parenb -cstopb -ixon -ixoff -crtscts clocal -echo

# start reader to echo incoming bytes
stdbuf -o0 cat < "$PORT" &
READER_PID=$!

# open port once for writing
exec 3> "$PORT"

running=1
trap 'running=0' INT TERM

echo "Sending random weight (1490-1499 KG) every ${PERIOD}s to $PORT at $BAUD baud. Press Ctrl+C to stop."
echo "----------------------------------------"

while (( running )); do
  # Generate random number between 0 and 9, add to 1490
  RANDOM_DIGIT=$((RANDOM % 10))
  WEIGHT=$((1490 + RANDOM_DIGIT))
  MSG="${WEIGHT} KG"
  
  # Send message with carriage return AND newline for better terminal compatibility
  printf "%s\r\n" "$MSG" >&3 || break
  # Also show on console what we're sending
  echo "[SENT] $MSG"
  sleep "$PERIOD"
done

echo ""
echo "Stopped."

# cleanup
kill "$READER_PID" 2>/dev/null || true
wait "$READER_PID" 2>/dev/null || true
exec 3>&-
