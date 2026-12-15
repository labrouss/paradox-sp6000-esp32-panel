#!/usr/bin/env python3
"""First-time USB flash of the Paradox panel firmware + web UI (later updates go over the web UI).

    pip install platformio esptool
    python tools/flash.py --port COM5            # Windows
    python tools/flash.py --port /dev/ttyUSB0    # Linux / macOS
    python tools/flash.py --port COM5 --bin-dir paradox-panel-lolin32_oled   # binaries from CI, no build

Steps: builds firmware and the LittleFS image with PlatformIO, then writes bootloader, partition
table, OTA data, firmware and filesystem with esptool. --merge also writes build/full-image.bin
(single file at offset 0x0) for web flashers.
"""
import argparse
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FS_OFFSET = 0x390000  # must match partitions.csv (spiffs)


def run(cmd):
    print("+", " ".join(cmd))
    subprocess.run(cmd, cwd=ROOT, check=True)


def find_boot_app0():
    home = os.environ.get("PLATFORMIO_CORE_DIR", os.path.join(os.path.expanduser("~"), ".platformio"))
    p = os.path.join(home, "packages", "framework-arduinoespressif32", "tools", "partitions", "boot_app0.bin")
    if not os.path.exists(p):
        sys.exit("boot_app0.bin not found; run a PlatformIO build first (%s)" % p)
    return p


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", required=True, help="serial port of the ESP32 (COMx or /dev/ttyUSBx)")
    ap.add_argument("--env", default="lolin32_oled", help="PlatformIO environment (lolin32_oled_http = no TLS)")
    ap.add_argument("--baud", default="921600")
    ap.add_argument("--no-build", action="store_true", help="flash existing build output")
    ap.add_argument("--bin-dir", help="flash binaries downloaded from GitHub Actions / a Release (no local build)")
    ap.add_argument("--erase", action="store_true", help="erase the whole flash first (wipes users and settings)")
    ap.add_argument("--merge", action="store_true", help="also write build/full-image.bin")
    a = ap.parse_args()

    cert = os.path.join(ROOT, "data", "cert", "cert.pem")
    if not a.bin_dir and a.env != "lolin32_oled_http" and not os.path.exists(cert):
        print("No certificate in data/cert/ - the device will fall back to plain HTTP.")
        print("Create one with: tools/gen_cert.sh paradox-panel.local <device-ip>\n")

    if a.bin_dir:
        a.no_build = True
    if not a.no_build:
        run([sys.executable, "-m", "platformio", "run", "-e", a.env])
        run([sys.executable, "-m", "platformio", "run", "-e", a.env, "-t", "buildfs"])

    b = os.path.abspath(a.bin_dir) if a.bin_dir else os.path.join(ROOT, ".pio", "build", a.env)
    boot_app0 = os.path.join(b, "boot_app0.bin") if a.bin_dir else find_boot_app0()
    images = [
        ("0x1000", os.path.join(b, "bootloader.bin")),
        ("0x8000", os.path.join(b, "partitions.bin")),
        ("0xe000", boot_app0),
        ("0x10000", os.path.join(b, "firmware.bin")),
        (hex(FS_OFFSET), os.path.join(b, "littlefs.bin")),
    ]
    for _, p in images:
        if not os.path.exists(p):
            sys.exit("missing %s" % p)

    esptool = [sys.executable, "-m", "esptool", "--chip", "esp32", "--port", a.port, "--baud", a.baud]
    if a.erase:
        run(esptool + ["erase_flash"])
    args = []
    for off, p in images:
        args += [off, p]
    run(esptool + ["--before", "default_reset", "--after", "hard_reset", "write_flash", "-z",
                   "--flash_mode", "dio", "--flash_freq", "40m", "--flash_size", "4MB"] + args)

    if a.merge:
        os.makedirs(os.path.join(ROOT, "build"), exist_ok=True)
        run([sys.executable, "-m", "esptool", "--chip", "esp32", "merge_bin", "-o", "build/full-image.bin",
             "--flash_mode", "dio", "--flash_size", "4MB"] + args)

    print("\nDone. Watch the OLED: it shows the IP address and, on first boot, the setup code.")
    print("Serial log: python -m platformio device monitor -b 115200 --port", a.port)


if __name__ == "__main__":
    main()
