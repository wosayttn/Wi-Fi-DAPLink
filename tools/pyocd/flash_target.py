#!/usr/bin/env python3
"""Flash a .bin to a NuMicro target via pyOCD + Wi-Fi DAPLink board.

Usage:
  flash_target.py <file.bin> [--target m2l31kidae] [--pack NuMicroM23.pack]
                  [--base 0x0] [--host 100.100.67.5] [--frequency 4000000]
                  [--no-reset]

Uses the official CMSIS pack flash algorithm through pyOCD's
FileProgrammer: sector erase, program, verify. After programming the
target is reset and resumed unless --no-reset is given.
"""
import argparse
import time

from elaphurelink_pyocd import make_probe
from pyocd.core.session import Session
from pyocd.flash.file_programmer import FileProgrammer


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("file")
    ap.add_argument("--target", default="m2l31kidae")
    ap.add_argument("--pack", required=True,
                    help="path to CMSIS Device Family Pack (.pack)")
    ap.add_argument("--base", default="0x0")
    ap.add_argument("--host", default=None,
                    help="DAP board tailnet address (default 100.100.67.5)")
    ap.add_argument("--frequency", type=int, default=4000000)
    ap.add_argument("--no-reset", action="store_true")
    args = ap.parse_args()
    base = int(args.base, 0)

    probe = make_probe(host=args.host)
    session = Session(probe, options={
        "target_override": args.target,
        "pack": args.pack,
        "frequency": args.frequency,
    })
    t0 = time.monotonic()
    session.open()
    try:
        target = session.target
        print(f"target {target.part_number} "
              f"PDID=0x{target.read32(0x40000000):08x}", flush=True)
        programmer = FileProgrammer(session, chip_erase="sector")
        programmer.program(args.file, base_address=base, file_format="bin")
        print(f"programmed {args.file} at 0x{base:08x} "
              f"in {time.monotonic()-t0:.1f}s", flush=True)
        if not args.no_reset:
            target.reset_and_halt()
            target.resume()
            print("target reset and running", flush=True)
    finally:
        session.close()
    print("FLASH_OK")


if __name__ == "__main__":
    main()
