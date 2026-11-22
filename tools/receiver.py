#!/usr/bin/env python3

import argparse
import os
import pathlib
import socket
import tempfile


def receive_exact(connection: socket.socket, size: int, destination) -> None:
    remaining = size
    while remaining:
        chunk = connection.recv(min(65536, remaining))
        if not chunk:
            raise ConnectionError("client disconnected during transfer")
        destination.write(chunk)
        remaining -= len(chunk)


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


def handle(connection: socket.socket, incoming: pathlib.Path, output: pathlib.Path,
           token: str) -> None:
    temporary_path = None
    try:
        fields = receive_line(connection).decode("ascii").split(" ", 4)
        if len(fields) != 5 or fields[0] != "DOORCAM1" or fields[1] != token:
            connection.sendall(b"DENIED\n")
            return

        _, _, device, filename, size_text = fields
        if pathlib.Path(filename).name != filename:
            connection.sendall(b"BAD_FILENAME\n")
            return
        size = int(size_text)
        if size <= 0 or size > 20 * 1024 * 1024 * 1024:
            connection.sendall(b"BAD_SIZE\n")
            return

        incoming_device = incoming / device
        incoming_device.mkdir(parents=True, exist_ok=True)
        with tempfile.NamedTemporaryFile(dir=incoming_device, delete=False) as temporary:
            receive_exact(connection, size, temporary)
            temporary_path = pathlib.Path(temporary.name)

        destination = output / device / filename
        destination.parent.mkdir(parents=True, exist_ok=True)
        os.replace(temporary_path, destination)
        connection.sendall(b"OK\n")
    except (ConnectionError, OSError, UnicodeError, ValueError) as error:
        connection.sendall(f"ERROR {error}\n".encode("utf-8", "replace"))
    finally:
        if temporary_path is not None and temporary_path.exists():
            temporary_path.unlink()


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--listen", default="0.0.0.0")
    parser.add_argument("--port", type=int, default=23456)
    parser.add_argument("--token", required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    arguments = parser.parse_args()

    incoming = arguments.output / ".incoming"
    incoming.mkdir(parents=True, exist_ok=True)
    arguments.output.mkdir(parents=True, exist_ok=True)

    with socket.socket() as server:
        server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        server.bind((arguments.listen, arguments.port))
        server.listen()
        while True:
            connection, address = server.accept()
            with connection:
                handle(connection, incoming, arguments.output, arguments.token)


if __name__ == "__main__":
    main()
