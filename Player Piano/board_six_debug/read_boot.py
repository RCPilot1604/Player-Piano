"""Read 12 seconds of serial output after opening the controller on COM16."""

import time
import serial

with serial.Serial("COM16", 115200, timeout=0.5) as port:
    port.dtr = False
    port.rts = True
    time.sleep(0.1)
    port.rts = False
    deadline = time.monotonic() + 12
    while time.monotonic() < deadline:
        line = port.readline()
        if line:
            print(line.decode("ascii", errors="ignore").strip(), flush=True)
