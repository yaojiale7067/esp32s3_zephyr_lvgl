"""Capture N seconds of serial output and print the interesting lines.

Usage:  python scripts/seriallog.py [PORT] [SECONDS]
Defaults: COM5, 8 seconds.
"""

import re
import sys
import time

import serial

PORT = sys.argv[1] if len(sys.argv) > 1 else "COM5"
SECONDS = float(sys.argv[2]) if len(sys.argv) > 2 else 8.0

KEYS = ("main:", "ILI9341", "RDDID", "ft6336", "Booting", "display", "err", "panic")

try:
    ser = serial.Serial(PORT, 115200, timeout=1)
except Exception as exc:            # noqa: BLE001 - report and exit
    print(f"[zlog] cannot open {PORT}: {exc}")
    sys.exit(1)

# pulse reset so we always capture from boot
ser.setDTR(False)
time.sleep(0.1)
ser.setRTS(True)
time.sleep(0.15)
ser.setRTS(False)
time.sleep(0.3)

buf = bytearray()
deadline = time.time() + SECONDS
while time.time() < deadline:
    chunk = ser.read(32768)
    if chunk:
        buf += chunk
ser.close()

text = re.sub(r"\x1b\[[0-9;]*m", "", buf.decode("utf-8", "replace"))
lines = [ln.strip() for ln in text.replace("\r", "\n").split("\n") if ln.strip()]

print(f"[zlog] {len(lines)} lines")
for ln in lines:
    if any(k in ln for k in KEYS):
        print(ln[:160])
