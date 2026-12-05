#!/usr/bin/env python3

import argparse
import datetime
import hashlib
import os
import pathlib
import socket
import subprocess
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse


def receive_exact(connection: socket.socket, size: int, destination) -> bytes:
    remaining = size
    digest = hashlib.sha256()
    while remaining:
        chunk = connection.recv(min(65536, remaining))
        if not chunk:
            raise ConnectionError("client disconnected during transfer")
        destination.write(chunk)
        digest.update(chunk)
        remaining -= len(chunk)
    return digest.digest()


def receive_line(connection: socket.socket) -> bytes:
    line = bytearray()
    while len(line) < 4096:
        byte = connection.recv(1)
        if not byte:
            raise ConnectionError("client disconnected before request header")
        if byte == b"\n":
            return bytes(line)
        line.extend(byte)
    raise ValueError("request header is too long")


def handle(connection: socket.socket, staging: pathlib.Path, token: str) -> None:
    temporary_path = None
    try:
        fields = receive_line(connection).decode("ascii").split(" ", 5)
        if len(fields) != 6 or fields[0] != "DOORCAM2" or fields[1] != token:
            connection.sendall(b"DENIED\n")
            return

        _, _, device, filename, size_text, expected_hash = fields
        if pathlib.Path(filename).name != filename:
            connection.sendall(b"BAD_FILENAME\n")
            return
        if pathlib.Path(device).name != device:
            connection.sendall(b"BAD_DEVICE\n")
            return
        size = int(size_text)
        if size <= 0 or size > 20 * 1024 * 1024 * 1024:
            connection.sendall(b"BAD_SIZE\n")
            return
        if len(expected_hash) != 64:
            connection.sendall(b"BAD_HASH\n")
            return

        device_dir = staging / device
        device_dir.mkdir(parents=True, exist_ok=True)
        with tempfile.NamedTemporaryFile(dir=device_dir, delete=False) as temporary:
            digest = receive_exact(connection, size, temporary)
            temporary_path = pathlib.Path(temporary.name)

        if digest.hex() != expected_hash.lower():
            connection.sendall(b"BAD_CHECKSUM\n")
            return

        destination = device_dir / filename
        os.replace(temporary_path, destination)
        temporary_path = None
        connection.sendall(b"OK\n")
    except (ConnectionError, OSError, UnicodeError, ValueError) as error:
        try:
            connection.sendall(f"ERROR {error}\n".encode("utf-8", "replace"))
        except OSError:
            pass
    finally:
        if temporary_path is not None and temporary_path.exists():
            temporary_path.unlink()


def parse_marker(marker: pathlib.Path) -> dict[str, str]:
    values = {}
    for line in marker.read_text(encoding="utf-8", errors="strict").splitlines():
        key, separator, value = line.partition("=")
        if separator:
            values[key.strip()] = value.strip()
    return values


def process_event(marker: pathlib.Path, smb_output: pathlib.Path) -> bool:
    values = parse_marker(marker)
    avi_name = values.get("avi")
    wav_name = values.get("wav")
    if not avi_name or pathlib.Path(avi_name).name != avi_name:
        return False
    if wav_name and pathlib.Path(wav_name).name != wav_name:
        return False

    directory = marker.parent
    avi = directory / avi_name
    wav = directory / wav_name if wav_name else None
    if not avi.exists() or (wav is not None and not wav.exists()):
        return False

    day = datetime.datetime.now().strftime("%Y%m%d")
    target_directory = smb_output / day
    target_directory.mkdir(parents=True, exist_ok=True)
    output = target_directory / f"{avi.stem}.mp4"
    temporary = output.with_suffix(".part.mp4")

    command = ["ffmpeg", "-hide_banner", "-loglevel", "error", "-y",
               "-i", str(avi)]
    if wav is not None:
        command += ["-i", str(wav), "-c:v", "copy", "-c:a", "aac",
                    "-shortest", str(temporary)]
    else:
        command += ["-c:v", "copy", str(temporary)]
    result = subprocess.run(command, check=False)
    if result.returncode != 0:
        temporary.unlink(missing_ok=True)
        return False

    os.replace(temporary, output)
    avi.unlink()
    if wav is not None:
        wav.unlink()
    marker.unlink()
    return True


def processor(staging: pathlib.Path, smb_output: pathlib.Path) -> None:
    while True:
        for marker in sorted(staging.glob("*/*.done")):
            try:
                if process_event(marker, smb_output):
                    print(f"Published {marker.stem}.mp4", flush=True)
            except (OSError, UnicodeError, ValueError, subprocess.SubprocessError) as error:
                print(f"Event processing failed for {marker}: {error}", flush=True)
        time.sleep(5)


def start_firmware_server(directory: pathlib.Path, control: pathlib.Path,
                          logs: pathlib.Path, token: str, port: int) -> None:
    control.mkdir(parents=True, exist_ok=True)
    logs.mkdir(parents=True, exist_ok=True)

    class FirmwareHandler(BaseHTTPRequestHandler):
        def do_GET(self) -> None:
            if self.headers.get("Authorization") != f"Bearer {token}":
                self.send_error(401)
                return
            parsed = urlparse(self.path)
            if parsed.path == "/diagnostics/config":
                device = parse_qs(parsed.query).get("device", [""])[0]
                if pathlib.Path(device).name != device or not device:
                    self.send_error(400)
                    return
                control_file = control / f"{device}.txt"
                body = (control_file.read_text(encoding="utf-8")
                        if control_file.exists() else "remote_logging=0\n")
                self.send_response(200)
                self.send_header("Content-Length", str(len(body.encode())))
                self.send_header("Content-Type", "text/plain")
                self.end_headers()
                self.wfile.write(body.encode())
                return
            if parsed.path not in ("/firmware/manifest.txt",
                                   "/firmware/firmware.bin"):
                self.send_error(404)
                return
            path = directory / pathlib.Path(parsed.path).name
            if not path.is_file():
                self.send_error(404)
                return
            size = path.stat().st_size
            self.send_response(200)
            self.send_header("Content-Length", str(size))
            self.send_header(
                "Content-Type",
                "text/plain" if path.suffix == ".txt" else
                "application/octet-stream",
            )
            self.end_headers()
            with path.open("rb") as source:
                self.wfile.write(source.read())

        def do_POST(self) -> None:
            if self.headers.get("Authorization") != f"Bearer {token}":
                self.send_error(401)
                return
            parsed = urlparse(self.path)
            if parsed.path != "/diagnostics/log":
                self.send_error(404)
                return
            device = parse_qs(parsed.query).get("device", [""])[0]
            if pathlib.Path(device).name != device or not device:
                self.send_error(400)
                return
            try:
                length = int(self.headers.get("Content-Length", "0"))
            except ValueError:
                self.send_error(400)
                return
            if length <= 0 or length > 65536:
                self.send_error(413)
                return
            body = self.rfile.read(length).decode("utf-8", "replace")
            device_log = logs / f"{device}.log"
            with device_log.open("a", encoding="utf-8") as output:
                output.write(
                    f"=== {time.strftime('%Y-%m-%dT%H:%M:%S%z')} ===\n"
                )
                output.write(body)
            self.send_response(200)
            self.send_header("Content-Length", "0")
            self.end_headers()

        def log_message(self, fmt: str, *args) -> None:
            return

    server = ThreadingHTTPServer(("0.0.0.0", port), FirmwareHandler)
    threading.Thread(target=server.serve_forever, daemon=True).start()


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--listen", default="0.0.0.0")
    parser.add_argument("--port", type=int, default=23456)
    token_group = parser.add_mutually_exclusive_group(required=True)
    token_group.add_argument("--token")
    token_group.add_argument("--token-file", type=pathlib.Path)
    parser.add_argument("--staging", type=pathlib.Path, required=True)
    parser.add_argument("--smb-output", type=pathlib.Path, required=True)
    parser.add_argument("--firmware-dir", type=pathlib.Path, required=True)
    parser.add_argument("--ota-port", type=int, default=23500)
    arguments = parser.parse_args()
    token = arguments.token
    if arguments.token_file is not None:
        token = arguments.token_file.read_text(encoding="utf-8").strip()

    arguments.staging.mkdir(parents=True, exist_ok=True)
    arguments.firmware_dir.mkdir(parents=True, exist_ok=True)
    if not arguments.smb_output.is_dir():
        parser.error(f"SMB output is not mounted: {arguments.smb_output}")

    thread = threading.Thread(
        target=processor,
        args=(arguments.staging, arguments.smb_output),
        daemon=True,
    )
    thread.start()
    diagnostics_root = arguments.staging.parent / "remote-diagnostics"
    start_firmware_server(
        arguments.firmware_dir,
        diagnostics_root / "control",
        diagnostics_root / "logs",
        token,
        arguments.ota_port,
    )

    with socket.socket() as server:
        server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        server.bind((arguments.listen, arguments.port))
        server.listen()
        while True:
            connection, _ = server.accept()
            with connection:
                handle(connection, arguments.staging, token)


if __name__ == "__main__":
    main()
