"""Record the standalone sweep and measure bright-green pixels from the USB camera.

Run after uploading this directory's PlatformIO firmware. Requires pyserial,
OpenCV and ffmpeg on PATH. Results are written beside this script.
"""

import csv
import subprocess
import threading
import time
from pathlib import Path

import cv2
import numpy as np
import serial


ROOT = Path(__file__).resolve().parent
WIDTH, HEIGHT = 640, 480
FRAME_BYTES = WIDTH * HEIGHT * 3
SECONDS = 45


def main():
    command = [
        "ffmpeg", "-hide_banner", "-loglevel", "error", "-f", "dshow",
        "-video_size", f"{WIDTH}x{HEIGHT}", "-framerate", "15",
        "-i", "video=Logitech Webcam C930e", "-f", "rawvideo",
        "-pix_fmt", "bgr24", "pipe:1",
    ]
    camera = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    channel = [-1]
    messages = []
    done = threading.Event()
    port = serial.Serial("COM16", 115200, timeout=0.2)

    def read_serial():
        while not done.is_set():
            line = port.readline().decode("ascii", errors="ignore").strip()
            if not line:
                continue
            messages.append((time.monotonic(), line))
            parts = line.split(",")
            if len(parts) == 3 and parts[1] == "0x45":
                if parts[0] == "ON":
                    channel[0] = int(parts[2])
                elif parts[0] == "OFF":
                    channel[0] = -1
            print(line, flush=True)

    reader = threading.Thread(target=read_serial, daemon=True)
    reader.start()
    rows = []
    best = {}
    start = time.monotonic()
    try:
        while time.monotonic() - start < SECONDS:
            data = camera.stdout.read(FRAME_BYTES)
            if len(data) != FRAME_BYTES:
                raise RuntimeError("USB camera stopped delivering frames")
            frame = np.frombuffer(data, dtype=np.uint8).reshape(HEIGHT, WIDTH, 3)
            hsv = cv2.cvtColor(frame, cv2.COLOR_BGR2HSV)
            # Bright green LEDs have high saturation and brightness. The
            # relative ON/OFF change matters more than the absolute count.
            mask = cv2.inRange(hsv, (35, 90, 120), (90, 255, 255))
            score = int(cv2.countNonZero(mask))
            current = channel[0]
            rows.append((time.monotonic() - start, current, score))
            if current not in best or score > best[current][0]:
                best[current] = (score, frame.copy())
    finally:
        done.set()
        port.close()
        camera.terminate()
        camera.wait(timeout=5)

    with (ROOT / "observations.csv").open("w", newline="") as out:
        writer = csv.writer(out)
        writer.writerow(("seconds", "channel", "green_pixels"))
        writer.writerows(rows)
    with (ROOT / "serial.log").open("w", encoding="utf-8") as out:
        for instant, message in messages:
            out.write(f"{instant - start:.3f} {message}\n")
    for key, (score, frame) in sorted(best.items()):
        label = "off" if key < 0 else f"channel_{key:02d}"
        cv2.imwrite(str(ROOT / f"best_{label}.jpg"), frame)
        print(f"BEST,{label},{score}")


if __name__ == "__main__":
    main()
