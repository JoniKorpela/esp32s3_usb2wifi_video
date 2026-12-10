"""Send a video file as raw bytes over the ESP32-S3 TinyUSB CDC port."""

import argparse
from pathlib import Path
import sys
import time

import serial


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("video_file", type=Path, help="encoded video file to stream")
    parser.add_argument("--port", required=True, help="ESP32-S3 CDC port, e.g. COM7")
    parser.add_argument(
        "--baud", type=int, default=921600,
        help="CDC line-coding value (USB CDC does not use a physical UART baud rate)",
    )
    parser.add_argument("--chunk-size", type=int, default=16384)
    parser.add_argument(
        "--rate", type=int, default=500_000,
        help="target input rate in bytes/second (default 500000, about 4 Mbit/s)",
    )
    args = parser.parse_args()
    if args.rate <= 0:
        parser.error("--rate must be greater than zero")

    total = 0
    start_time = time.perf_counter()
    try:
        with args.video_file.open("rb") as video, serial.Serial(
            args.port,
            baudrate=args.baud,
            timeout=1,
            write_timeout=None,
            rtscts=False,
            dsrdtr=False,
        ) as port:
            print(f"Sending {args.video_file} over {args.port}; Ctrl+C to stop")
            while True:
                block = video.read(args.chunk_size)
                if not block:
                    break
                pending = memoryview(block)
                while pending:
                    written = port.write(pending)
                    if not written:
                        raise serial.SerialTimeoutException("CDC write made no progress")
                    pending = pending[written:]
                total += len(block)
                if total % (1024 * 1024) < len(block):
                    print(f"Sent {total:,} bytes", flush=True)
                target_time = start_time + total / args.rate
                delay = target_time - time.perf_counter()
                if delay > 0:
                    time.sleep(delay)
            port.flush()
    except KeyboardInterrupt:
        print("\nStopped by user", file=sys.stderr)
    except (OSError, serial.SerialException) as exc:
        print(f"Send failed: {exc}", file=sys.stderr)
        return 1

    print(f"Finished: {total:,} bytes sent")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
