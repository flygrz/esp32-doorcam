#!/usr/bin/env python3

import argparse
import hashlib
import pathlib


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("firmware", type=pathlib.Path)
    parser.add_argument("version")
    parser.add_argument("--output", type=pathlib.Path, required=True)
    arguments = parser.parse_args()

    contents = arguments.firmware.read_bytes()
    arguments.output.mkdir(parents=True, exist_ok=True)
    (arguments.output / "firmware.bin").write_bytes(contents)
    digest = hashlib.sha256(contents).hexdigest()
    manifest = (
        f"version={arguments.version}\n"
        f"sha256={digest}\n"
        "path=/firmware/firmware.bin\n"
        f"size={len(contents)}\n"
    )
    (arguments.output / "manifest.txt").write_text(
        manifest, encoding="ascii"
    )
    print(f"Prepared OTA version {arguments.version}: {digest}")


if __name__ == "__main__":
    main()
