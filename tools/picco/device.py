#!/usr/bin/env python3
"""Control and record Picco USB diagnostics. See docs/picco-diagnostics.md."""

from __future__ import annotations

import argparse
import json
import sys
import time
from pathlib import Path

import serial


class NoModemSignalsSerial(serial.Serial):
    """Avoid pyserial's normal DTR/RTS ioctls, which can reset ESP32 boards."""

    def _update_dtr_state(self):
        pass

    def _update_rts_state(self):
        pass


def checksum(data: bytes) -> int:
    value = 2166136261
    for byte in data:
        value = ((value ^ byte) * 16777619) & 0xFFFFFFFF
    return value


def cpu_busy(previous: dict, current: dict) -> list[float] | None:
    elapsed = current["clock_us"] - previous["clock_us"]
    if not 0 < elapsed < 2**32 or current["uptime_ms"] < previous["uptime_ms"]:
        return None
    busy = []
    for core in range(2):
        idle = (current[f"idle{core}_us"] - previous[f"idle{core}_us"]) % 2**32
        if idle > elapsed:
            return None
        busy.append(round(100 * (1 - idle / elapsed), 2))
    return busy


class Device:
    def __init__(self, port: str, trace=None):
        self.serial = NoModemSignalsSerial(port=None, baudrate=115200, timeout=0.2, write_timeout=2)
        self.serial.port = port
        self.serial.open()
        self.trace = trace
        self.pending = bytearray()

    def close(self):
        self.serial.close()

    def record(self, kind: str, **fields):
        entry = {"host_time": time.time(), "kind": kind, **fields}
        if self.trace:
            print(json.dumps(entry, ensure_ascii=True), file=self.trace, flush=True)

    def line(self, deadline: float) -> str:
        while time.monotonic() < deadline:
            if b"\n" in self.pending:
                raw, _, remainder = self.pending.partition(b"\n")
                self.pending = bytearray(remainder)
                line = raw.rstrip(b"\r").decode("utf-8", errors="replace")
                self.record("serial", line=line)
                return line
            part = self.serial.read(min(256, self.serial.in_waiting or 1))
            self.pending.extend(part)
            if len(self.pending) > 4096:
                self.record("discarded_oversized_line", bytes=len(self.pending))
                self.pending.clear()
        raise TimeoutError("No complete response from the Picco")

    def request(self, command: str, expected: str, timeout: float = 5) -> list[str]:
        self.record("command", command=command)
        self.serial.write(b"\0\n" + (command + "\n").encode("ascii"))
        deadline = time.monotonic() + timeout
        while True:
            line = self.line(deadline)
            parts = line.split()
            if parts[:2] == ["@diag", "error"]:
                raise RuntimeError("Device rejected command: " + " ".join(parts[2:]))
            if parts[:2] == ["@diag", expected]:
                return parts[2:]

    def stats(self):
        values = self.request("D STATS", "stats")
        names = ("uptime_ms", "cpu_mhz", "ram_free", "ram_total", "ram_min_free", "ram_largest",
                 "psram_free", "psram_total", "psram_min_free", "psram_largest", "max_loop_ms",
                 "loop_stack_low_water_bytes", "activity", "clock_us", "idle0_us", "idle1_us")
        if len(values) != len(names):
            raise RuntimeError("Malformed stats response")
        result = dict(zip(names, [*(int(x) for x in values[:12]), values[12],
                                  *(int(x) for x in values[13:])], strict=True))
        self.record("stats", **result)
        return result

    def frame(self, destination: Path):
        metadata = self.request("D FRAME", "frame")
        if len(metadata) != 5:
            raise RuntimeError("Malformed frame response")
        size, width, height, orientation = map(int, metadata[:4])
        expected_hash = int(metadata[4], 16)
        if size != (width * height + 7) // 8 or not 0 < size <= 100_000:
            raise RuntimeError("Unexpected frame dimensions")
        data = bytearray()
        try:
            while len(data) < size:
                offset = len(data)
                chunk = self.request(f"D READ {offset}", "data")
                if len(chunk) != 2 or int(chunk[0]) != offset:
                    raise RuntimeError("Frame response offset mismatch")
                block = bytes.fromhex(chunk[1])
                if len(block) != min(32, size - offset):
                    raise RuntimeError("Incomplete frame response")
                data.extend(block)
            if checksum(data) != expected_hash:
                raise RuntimeError("Frame checksum mismatch")
            # PBM uses 1 for black; CrossPoint's framebuffer uses 0 for black.
            pixels = bytes(byte ^ 0xFF for byte in data)
            with destination.open("xb") as output:
                output.write(f"P4\n{width} {height}\n".encode("ascii") + pixels)
            self.record("frame", path=str(destination), orientation=orientation, checksum=f"{expected_hash:08x}")
            return {"path": str(destination), "width": width, "height": height, "orientation": orientation}
        finally:
            try:
                self.request("D END", "end", timeout=2)
            except (RuntimeError, TimeoutError, serial.SerialException):
                pass


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", help="Explicit USB serial port")
    parser.add_argument("--trace", type=Path, help="Write sensitive serial output to this local JSONL file")
    subs = parser.add_subparsers(dest="action", required=True)
    for name in ("on", "off", "status", "stats", "state"):
        subs.add_parser(name)
    subs.add_parser("restart")
    key = subs.add_parser("key")
    key.add_argument("button", choices=("confirm", "back", "next", "previous"))
    tap = subs.add_parser("tap")
    tap.add_argument("x", type=int)
    tap.add_argument("y", type=int)
    swipe = subs.add_parser("swipe")
    for coordinate in ("x", "y", "end_x", "end_y"):
        swipe.add_argument(coordinate, type=int)
    frame = subs.add_parser("frame")
    frame.add_argument("path", type=Path)
    monitor = subs.add_parser("monitor")
    monitor.add_argument("--seconds", type=float, default=30)
    sample = subs.add_parser("sample")
    sample.add_argument("--seconds", type=float, default=30)
    sample.add_argument("--interval", type=float, default=2)
    analyze = subs.add_parser("analyze")
    analyze.add_argument("path", type=Path)
    args = parser.parse_args()
    if args.action == "analyze":
        try:
            with args.path.open(encoding="utf-8") as source:
                samples = [entry for line in source if (entry := json.loads(line)).get("kind") == "stats"]
            if not samples:
                raise ValueError("trace contains no stats")
            report = {"samples": len(samples)}
            for name in ("ram_free", "ram_largest", "psram_free", "psram_largest", "cpu_mhz"):
                values = [sample[name] for sample in samples]
                report[name] = {"min": min(values), "max": max(values), "first": values[0], "last": values[-1]}
            report["cpu_busy_percent"] = [value for a, b in zip(samples, samples[1:])
                                          if (value := cpu_busy(a, b)) is not None]
            print(json.dumps(report))
            return 0
        except (OSError, ValueError, KeyError, json.JSONDecodeError) as exc:
            print(f"Picco diagnostics: {exc}", file=sys.stderr)
            return 1
    if not args.port:
        parser.error("--port is required for device commands")
    trace = args.trace.open("x", encoding="utf-8") if args.trace else None
    device = None
    try:
        device = Device(args.port, trace)
        if args.action in ("on", "off", "status"):
            result = device.request("D " + args.action.upper(), "status")
            if result not in (["0"], ["1"]):
                raise RuntimeError("Malformed status response")
            print(json.dumps({"enabled": result == ["1"]}))
        elif args.action == "key":
            device.request("D KEY " + args.button, "key")
            print(json.dumps({"accepted": True}))
        elif args.action in ("tap", "swipe"):
            coordinates = [args.x, args.y]
            if args.action == "swipe":
                coordinates.extend((args.end_x, args.end_y))
            device.request("D " + args.action.upper() + " " + " ".join(map(str, coordinates)), "touch")
            print(json.dumps({"accepted": True}))
        elif args.action == "stats":
            print(json.dumps(device.stats()))
        elif args.action == "state":
            fields = device.request("D STATE", "state")
            if len(fields) != 5:
                raise RuntimeError("Malformed state response")
            print(json.dumps(dict(zip(("activity", "orientation", "width", "height", "ready"), fields, strict=True))))
        elif args.action == "restart":
            device.request("D RESTART", "restarting")
            print(json.dumps({"restart_requested": True}))
        elif args.action == "frame":
            print(json.dumps(device.frame(args.path)))
        elif args.action == "monitor":
            deadline = time.monotonic() + args.seconds
            while time.monotonic() < deadline:
                try:
                    print(device.line(deadline), flush=True)
                except TimeoutError:
                    break
        elif args.action == "sample":
            if args.interval < 0.5 or args.seconds <= 0:
                parser.error("sample requires positive seconds and interval of at least 0.5s")
            deadline = time.monotonic() + args.seconds
            previous = None
            while time.monotonic() < deadline:
                started = time.monotonic()
                current = device.stats()
                current["cpu_busy_percent"] = cpu_busy(previous, current) if previous else None
                previous = current
                print(json.dumps(current), flush=True)
                time.sleep(max(0, min(deadline - time.monotonic(), args.interval - (time.monotonic() - started))))
    except (OSError, ValueError, RuntimeError, TimeoutError, serial.SerialException) as exc:
        print(f"Picco diagnostics: {exc}", file=sys.stderr)
        return 1
    finally:
        if device:
            device.close()
        if trace:
            trace.close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
