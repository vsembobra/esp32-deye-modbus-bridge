#!/usr/bin/env python3
"""Print ESP32 serial output for a bounded interval without leaving a monitor running."""
import sys
import time

import serial

port = sys.argv[1] if len(sys.argv) > 1 else "/dev/cu.usbmodem1101"
seconds = float(sys.argv[2]) if len(sys.argv) > 2 else 35
with serial.Serial(port, 115200, timeout=0.2) as ser:
    if "--reset" in sys.argv:
        ser.setDTR(False)
        ser.setRTS(True)
        time.sleep(0.1)
        ser.setRTS(False)
        time.sleep(0.05)
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        data = ser.read(ser.in_waiting or 1)
        if data:
            print(data.decode("utf-8", errors="replace"), end="", flush=True)
