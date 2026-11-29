#!/usr/bin/env python3
"""Fake Deye inverter: minimal Modbus RTU slave (FC03 only) for bench-testing
the gateway's RS485 path without a real inverter.

Usage:
    ~/.platformio/penv/bin/python tools/fake_inverter.py /dev/cu.usbserial-140

Auto-direction transceivers (e.g. MAX13487) inject glitch bytes onto the bus,
so requests arrive glued together with garbage. This slave therefore scans the
byte stream with a sliding window and answers every valid FC03 frame it finds
for slave address 1.
"""

import struct
import sys
import time

import serial

SLAVE = 1

# Realistic overrides (deye_hybrid/deye_p3 register maps)
VALUES = {
    0x0000: 0x0003,   # device type: single-phase hybrid
    0x0001: 1,        # modbus address
    0x00B8: 80,       # Battery SOC, %
    0x00BA: 500,      # PV1 power, W
    0x00BB: 300,      # PV2 power, W
    0x00BE: 200,      # Battery power (discharge), W
    0x00A9: 150,      # Grid power, W (import)
    0x00B0: 900,      # Load power, W
}


def crc16(data: bytes) -> int:
    crc = 0xFFFF
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ 0xA001 if crc & 1 else crc >> 1
    return crc


def make_response(req: bytes) -> bytes:
    start = (req[2] << 8) | req[3]
    count = (req[4] << 8) | req[5]
    data = b"".join(
        struct.pack(">H", VALUES.get(start + i, (start + i) & 0xFFFF))
        for i in range(count)
    )
    resp = bytes([SLAVE, 0x03, count * 2]) + data
    return resp + struct.pack("<H", crc16(resp))


def main(port: str):
    s = serial.Serial(port, 9600, bytesize=8, parity="N", stopbits=1, timeout=0.02)
    print(f"[fake-inverter] listening on {port} @9600, slave {SLAVE}", flush=True)
    # some USB-RS485 dongles drive DE from RTS/DTR instead of auto-direction:
    # cycle through the combinations so we can spot which one (if any) works
    combos = [(False, False), (True, False), (False, True), (True, True)]
    combo_idx = 0
    buf = b""
    while True:
        chunk = s.read(512)
        if chunk:
            buf += chunk

        # sliding window: extract every valid 8-byte FC03 request for SLAVE
        i = 0
        answered = 0
        while i + 8 <= len(buf):
            req = buf[i:i + 8]
            if req[0] == SLAVE and req[1] == 0x03 and \
                    crc16(req[:6]) == struct.unpack("<H", req[6:8])[0]:
                start = (req[2] << 8) | req[3]
                count = (req[4] << 8) | req[5]
                rts, dtr = combos[combo_idx % len(combos)]
                combo_idx += 1
                s.rts = rts
                s.dtr = dtr
                s.write(make_response(req))
                s.flush()
                print(f"[fake-inverter] FC03 0x{start:04X}+{count} ok (rts={int(rts)} dtr={int(dtr)})", flush=True)
                i += 8
                answered += 1
            else:
                i += 1
        buf = buf[i:] if answered or i > 4096 else buf[i:]
        if not chunk and not answered:
            time.sleep(0.005)


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else "/dev/cu.usbserial-140")
