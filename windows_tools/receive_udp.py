"""Receive the ESP32 UDP video stream and save its raw video bytes."""

import argparse
from pathlib import Path
import socket
import sys


MAX_DATAGRAM_SIZE = 1316


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output_file", type=Path, help="where to save the raw video bytes")
    parser.add_argument("--bind", default="0.0.0.0", help="local address to listen on")
    parser.add_argument("--port", type=int, default=5000)
    args = parser.parse_args()

    total = 0
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        sock.bind((args.bind, args.port))
        print(f"Listening on {args.bind}:{args.port}; writing to {args.output_file}")
        with args.output_file.open("wb") as output:
            while True:
                datagram, sender = sock.recvfrom(MAX_DATAGRAM_SIZE)
                if not datagram:
                    continue

                output.write(datagram)
                total += len(datagram)
                if total % (1024 * 1024) < len(datagram):
                    print(f"Received {total:,} bytes from {sender[0]}", flush=True)
    except KeyboardInterrupt:
        print(f"\nStopped; saved {total:,} bytes to {args.output_file}")
    except OSError as exc:
        print(f"Receive failed: {exc}", file=sys.stderr)
        return 1
    finally:
        sock.close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
