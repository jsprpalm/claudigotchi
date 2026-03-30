#!/usr/bin/env python3
"""Claudigotchi daemon — keeps serial port open and forwards state from FIFO to ESP32."""

import os
import sys
import signal
import serial
import json
import time

FIFO_PATH = "/tmp/claudigotchi.fifo"
SERIAL_PORT = "/dev/cu.usbmodem1101"
BAUD_RATE = 115200

def create_fifo():
    try:
        os.unlink(FIFO_PATH)
    except FileNotFoundError:
        pass
    os.mkfifo(FIFO_PATH)

def cleanup(sig=None, frame=None):
    try:
        os.unlink(FIFO_PATH)
    except FileNotFoundError:
        pass
    sys.exit(0)

def main():
    signal.signal(signal.SIGINT, cleanup)
    signal.signal(signal.SIGTERM, cleanup)

    create_fifo()
    print(f"Claudigotchi daemon started")
    print(f"  FIFO: {FIFO_PATH}")
    print(f"  Serial: {SERIAL_PORT}")

    ser = serial.Serial(
        SERIAL_PORT, BAUD_RATE, timeout=1,
        dsrdtr=False, rtscts=False
    )
    ser.dtr = False
    ser.rts = False
    time.sleep(0.5)
    ser.read(1000)  # drain boot output
    print("  Serial connected, draining boot output...")
    time.sleep(1)
    ser.read(1000)
    print("  Ready!")

    while True:
        # Opening FIFO blocks until a writer connects
        with open(FIFO_PATH, "r") as fifo:
            for line in fifo:
                line = line.strip()
                if not line:
                    continue
                try:
                    # Validate JSON
                    json.loads(line)
                    ser.write((line + "\n").encode())
                    ser.flush()
                    print(f"  -> {line}")
                except json.JSONDecodeError:
                    print(f"  !! bad JSON: {line}", file=sys.stderr)
                except serial.SerialException as e:
                    print(f"  !! serial error: {e}", file=sys.stderr)

if __name__ == "__main__":
    main()
