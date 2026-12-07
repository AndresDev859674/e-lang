#!/usr/bin/env python3
"""Tiny TCP client used by `make test-advanced`.

Connects to 127.0.0.1:<port>, sends "ping\n", and writes the echoed reply to
stdout. Retries briefly so the server has time to reach accept().
"""
import socket
import sys
import time


def main() -> int:
    port = int(sys.argv[1])
    last = None
    sock = None
    for _ in range(50):
        try:
            sock = socket.create_connection(("127.0.0.1", port), timeout=2)
            break
        except OSError as exc:
            last = exc
            time.sleep(0.1)
    if sock is None:
        print(f"net_client: cannot connect: {last}", file=sys.stderr)
        return 1

    try:
        sock.sendall(b"ping\n")
        sys.stdout.write(sock.recv(64).decode())
    finally:
        sock.close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
