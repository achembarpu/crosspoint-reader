#!/usr/bin/env python3
"""Control and record Picco USB diagnostics. See docs/picco-diagnostics.md."""

from __future__ import annotations

import argparse
import json
import math
import statistics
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


def task_busy(previous: dict, current: dict) -> list[float | None] | None:
    elapsed = current["clock_us"] - previous["clock_us"]
    if not 0 < elapsed < 2**32:
        return None
    result = []
    for name in ("loop_runtime_us", "render_runtime_us"):
        delta = (current[name] - previous[name]) % 2**32
        result.append(round(100 * delta / elapsed, 2) if delta <= elapsed else None)
    return result


def analyze_trace(entries: list[dict]) -> dict:
    samples = [entry for entry in entries if entry.get("kind") == "stats"]
    turns = [entry for entry in entries if entry.get("kind") == "page_turn"]
    if not samples and not turns:
        raise ValueError("trace contains no stats or page turns")
    report = {}
    if samples:
        report["samples"] = len(samples)
        for name in ("ram_free", "ram_largest", "psram_free", "psram_largest", "cpu_mhz"):
            values = [sample[name] for sample in samples]
            report[name] = {"min": min(values), "max": max(values), "first": values[0], "last": values[-1]}
        report["cpu_busy_percent"] = [value for a, b in zip(samples, samples[1:])
                                      if (value := cpu_busy(a, b)) is not None]
    if turns:
        completed = [turn for turn in turns if turn["rendered"]]
        gaps = [entry for entry in entries if entry.get("kind") == "trace_gap"]
        summary = {"recorded": len(turns), "completed": len(completed), "not_completed": len(turns) - len(completed),
                   "coalesced_inputs_at_least": sum(turn["replaced_inputs"] for turn in turns),
                   "trace_records_lost_at_least": sum(gap.get("lost_at_least", 0) + ("lost_sequence" in gap)
                                                      for gap in gaps),
                   "sequence_resets": sum(entry.get("kind") == "trace_reset" for entry in entries)}
        for name in ("total_us", "input_to_accept_us", "accept_to_render_us", "render_us", "read_us", "read_bytes",
                     "reads", "seek_us", "seeks", "write_us", "write_bytes", "writes", "display_us",
                     "page_load_us", "page_loads", "page_draw_us", "page_draws", "font_prewarm_us", "font_prewarms"):
            if completed:
                values = sorted(turn[name] for turn in completed)
                summary[name] = {"min": values[0], "median": statistics.median(values),
                                 "p95": values[math.ceil(len(values) * 0.95) - 1], "max": values[-1]}
        report["page_turns"] = summary
    return report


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

    def cpu(self):
        values = self.request("D CPU", "cpu")
        if len(values) != 3:
            raise RuntimeError("Malformed CPU response")
        result = dict(zip(("clock_us", "loop_runtime_us", "render_runtime_us"), map(int, values), strict=True))
        self.record("task_cpu", **result)
        return result

    def heap_info(self):
        values = self.request("D HEAP INFO", "heap_info")
        names = ("active", "records", "capacity", "allocations", "frees", "overflow", "groups",
                 "omitted_bytes", "omitted_allocations", "internal_bytes")
        if len(values) != len(names):
            raise RuntimeError("Malformed heap profile summary")
        result = dict(zip(names, map(int, values), strict=True))
        if (any(value < 0 or value > 0xffffffff for value in result.values()) or
                result["active"] not in (0, 1) or result["overflow"] not in (0, 1) or
                result["groups"] > 512 or result["records"] > result["capacity"]):
            raise RuntimeError("Invalid heap profile summary")
        self.record("heap_info", **result)
        return result

    def heap_group(self, index: int):
        values = self.request(f"D HEAP GROUP {index}", "heap_group")
        if len(values) != 7 or int(values[0]) != index:
            raise RuntimeError("Malformed heap owner group")
        result = {"index": index, "bytes": int(values[1]), "allocations": int(values[2]),
                  "stack": [int(value, 16) for value in values[3:]]}
        if any(value < 0 or value > 0xffffffff for value in (result["bytes"], result["allocations"], *result["stack"])):
            raise RuntimeError("Invalid heap owner group")
        self.record("heap_group", **result)
        return result

    def page_turn_trace(self, sequence: int = 0, record: bool = True):
        values = self.request(f"D PERF GET {sequence}", "perf")
        if values == ["none"]:
            return None
        names = ("sequence", "input_time_us", "forward", "rendered", "input_to_accept_us", "accept_to_render_us", "render_us",
                 "read_us", "read_bytes", "reads", "seek_us", "seeks", "write_us", "write_bytes", "writes",
                 "display_us", "display_calls", "replaced_inputs", "page_load_us", "page_loads", "page_draw_us",
                 "page_draws", "font_prewarm_us", "font_prewarms")
        if len(values) != len(names):
            raise RuntimeError("Malformed page-turn trace")
        try:
            result = dict(zip(names, (int(value) for value in values), strict=True))
        except ValueError as exc:
            raise RuntimeError("Malformed page-turn trace") from exc
        if (result["sequence"] == 0 or result["forward"] not in (0, 1) or result["rendered"] not in (0, 1) or
                any(value < 0 or value > (0xFFFFFFFFFFFFFFFF if name == "input_time_us" else 0xFFFFFFFF)
                    for name, value in result.items())):
            raise RuntimeError("Malformed page-turn trace")
        result["total_us"] = result["input_to_accept_us"] + result["accept_to_render_us"] + result["render_us"]
        result["forward"] = bool(result["forward"])
        result["rendered"] = bool(result["rendered"])
        if record:
            self.record("page_turn", **result)
        return result

    def state(self):
        fields = self.request("D STATE", "state")
        if len(fields) != 5:
            raise RuntimeError("Malformed state response")
        return dict(zip(("activity", "orientation", "width", "height", "ready"), fields, strict=True))

    def render_status(self):
        values = self.request("D RENDER", "render")
        if len(values) != 3:
            raise RuntimeError("Malformed render response")
        sequence, ready, stack = (int(value) for value in values)
        if ready not in (0, 1):
            raise RuntimeError("Malformed render readiness")
        return {"sequence": sequence, "ready": bool(ready), "render_stack_low_water_bytes": stack}

    def measure_input(self, command: str, expected: str, timeout: float = 30, interval: float = 0.1,
                      until_activity: str | None = None, page_trace: bool = False):
        """Measure sampled heap and utilization through the next completed render."""
        if not math.isfinite(timeout) or not math.isfinite(interval) or timeout <= 0 or interval < 0.05:
            raise ValueError("measurement requires a finite positive timeout and interval of at least 0.05s")
        previous_trace = None
        if page_trace:
            if self.request("D PERF STATUS", "perf_status") != ["1"]:
                raise RuntimeError("Enable page-turn tracing before measuring")
            previous_trace = self.page_turn_trace(record=False)
        before = self.stats()
        initial_render = self.render_status()
        if not initial_render["ready"]:
            raise RuntimeError("Device is busy; wait for the screen to settle")
        try:
            acknowledgment = self.request(command, expected)
        except (TimeoutError, serial.SerialException) as exc:
            raise RuntimeError("Input acknowledgment failed; input may still have been applied") from exc
        if acknowledgment != ["accepted"]:
            raise RuntimeError("Malformed input acknowledgment; input may still have been applied")
        deadline = time.monotonic() + timeout
        fields = ("ram_free", "ram_largest", "psram_free", "psram_largest")
        sampled_minima = {name: before[name] for name in fields}
        sample_count = 1

        def sample():
            nonlocal sample_count
            current = self.stats()
            sample_count += 1
            for name in fields:
                sampled_minima[name] = min(sampled_minima[name], current[name])
            return current

        while time.monotonic() < deadline:
            sample()
            status = self.render_status()
            if status["sequence"] != initial_render["sequence"] and status["ready"]:
                if until_activity and self.state()["activity"] != until_activity:
                    time.sleep(min(interval, max(0, deadline - time.monotonic())))
                    continue
                after = sample()
                if after["clock_us"] <= before["clock_us"] or after["uptime_ms"] < before["uptime_ms"]:
                    raise RuntimeError("Device restarted during the measurement")
                report = {
                    "command": command, "before": before, "after": after,
                    "elapsed_ms": (after["clock_us"] - before["clock_us"]) / 1000,
                    "cpu_busy_percent": cpu_busy(before, after),
                    "render_sequence_before": initial_render["sequence"],
                    "render_sequence_after": status["sequence"],
                    "render_stack_low_water_bytes": status["render_stack_low_water_bytes"],
                    "samples": sample_count,
                    **{f"sampled_min_{name}": sampled_minima[name] for name in fields},
                }
                if page_trace:
                    try:
                        turn = self.page_turn_trace(record=False)
                        if (turn and (not previous_trace or turn["sequence"] != previous_trace["sequence"]) and
                                before["clock_us"] <= turn["input_time_us"] <= after["clock_us"]):
                            self.record("page_turn", **turn)
                            report["page_turn_trace"] = turn
                        else:
                            report["page_turn_trace"] = None
                    except (OSError, ValueError, RuntimeError, TimeoutError, serial.SerialException) as exc:
                        report["page_turn_trace_error"] = str(exc)
                self.record("measurement", **report)
                return report
            time.sleep(min(interval, max(0, deadline - time.monotonic())))
        raise TimeoutError("No completed render observed; input may still have been applied")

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


def measurement_command(kind: str, values: list[str]) -> tuple[str, str]:
    if kind == "key":
        if len(values) != 1 or values[0] not in ("confirm", "back", "next", "previous"):
            raise ValueError("measure key needs confirm, back, next or previous")
    else:
        count = 2 if kind == "tap" else 4
        if len(values) != count:
            raise ValueError(f"measure {kind} needs {count} coordinates")
        values = [str(int(value)) for value in values]
    return "D " + kind.upper() + " " + " ".join(values), "key" if kind == "key" else "touch"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", help="Explicit USB serial port")
    parser.add_argument("--trace", type=Path, help="Write sensitive serial output to this local JSONL file")
    subs = parser.add_subparsers(dest="action", required=True)
    for name in ("on", "off", "status", "stats", "state"):
        subs.add_parser(name)
    subs.add_parser("restart")
    perf = subs.add_parser("perf", help="Control and read the page-turn trace")
    perf.add_argument("operation", choices=("on", "off", "status", "clear", "get", "watch", "background"))
    perf.add_argument("--sequence", type=int, default=0, help="Trace sequence to read; zero is newest")
    perf.add_argument("--seconds", type=float, default=30, help="Watch duration")
    perf.add_argument("--interval", type=float, default=0.5, help="Watch polling interval")
    heap = subs.add_parser("heap", help="Capture and report live internal heap allocations")
    heap.add_argument("operation", choices=("start", "stop", "info", "report"))
    cpu = subs.add_parser("cpu", help="Sample loop and render task runtime")
    cpu.add_argument("--seconds", type=float, default=30)
    cpu.add_argument("--interval", type=float, default=2)
    measure = subs.add_parser("measure", help="Measure an input through the next completed render")
    measure.add_argument("kind", choices=("key", "tap", "swipe"))
    measure.add_argument("values", nargs="+")
    measure.add_argument("--timeout", type=float, default=30)
    measure.add_argument("--interval", type=float, default=0.1)
    measure.add_argument("--until-activity", help="Wait for this activity as well as a completed render")
    measure.add_argument("--repeat", type=int, default=1, help="Repeat the input up to 100 times on one connection")
    measure.add_argument("--page-trace", action="store_true", help="Include a matching page-turn trace when available")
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
                entries = [json.loads(line) for line in source]
            print(json.dumps(analyze_trace(entries)))
            return 0
        except (OSError, ValueError, KeyError, json.JSONDecodeError) as exc:
            print(f"Picco diagnostics: {exc}", file=sys.stderr)
            return 1
    if not args.port:
        parser.error("--port is required for device commands")
    if args.action == "cpu" and (not math.isfinite(args.seconds) or not math.isfinite(args.interval) or
                                 args.seconds <= 0 or args.interval < 0.5):
        parser.error("cpu requires finite positive seconds and interval of at least 0.5s")
    if args.action == "measure":
        try:
            command, expected = measurement_command(args.kind, args.values)
            if (not math.isfinite(args.timeout) or not math.isfinite(args.interval) or args.timeout <= 0 or
                    args.interval < 0.05 or not 1 <= args.repeat <= 100):
                raise ValueError("measurement needs finite positive timeout, interval >= 0.05s and repeat 1–100")
        except ValueError as exc:
            parser.error(str(exc))
    if args.action == "perf":
        if args.operation == "get" and not 0 <= args.sequence <= 0xFFFFFFFF:
            parser.error("sequence must be between 0 and 4294967295")
        if args.operation == "watch" and (not math.isfinite(args.seconds) or not math.isfinite(args.interval) or
                                           args.seconds <= 0 or args.interval < 0.1):
            parser.error("watch requires finite positive seconds and an interval of at least 0.1s")
    trace = args.trace.open("x", encoding="utf-8") if args.trace else None
    device = None
    try:
        device = Device(args.port, trace)
        if args.action in ("on", "off", "status"):
            result = device.request("D " + args.action.upper(), "status")
            if result not in (["0"], ["1"]):
                raise RuntimeError("Malformed status response")
            print(json.dumps({"enabled": result == ["1"]}))
        elif args.action == "perf":
            if args.operation in ("on", "off", "status"):
                result = device.request("D PERF " + args.operation.upper(), "perf_status")
                if result not in (["0"], ["1"]):
                    raise RuntimeError("Malformed page-turn tracing status")
                print(json.dumps({"enabled": result == ["1"]}))
            elif args.operation == "clear":
                if device.request("D PERF CLEAR", "perf_cleared"):
                    raise RuntimeError("Malformed trace-clear response")
                print(json.dumps({"cleared": True}))
            elif args.operation == "background":
                values = device.request("D PERF BACKGROUND", "perf_background")
                names = ("page_load_us", "page_loads", "page_draw_us", "page_draws", "font_prewarm_us", "font_prewarms")
                if len(values) != len(names):
                    raise RuntimeError("Malformed background phase response")
                stats = dict(zip(names, map(int, values), strict=True))
                device.record("background_phases", **stats)
                print(json.dumps(stats))
            elif args.operation == "get":
                print(json.dumps(device.page_turn_trace(args.sequence)))
            else:
                deadline = time.monotonic() + args.seconds
                previous = None
                while time.monotonic() < deadline:
                    newest = device.page_turn_trace(record=False)
                    if newest and newest["sequence"] != previous:
                        if previous is not None:
                            distance = (newest["sequence"] - previous) & 0xFFFFFFFF
                            if distance >= 0x80000000:
                                device.record("trace_reset")
                                print(json.dumps({"sequence_reset": True}), flush=True)
                            if 1 < distance < 0x80000000:
                                if distance > 16:
                                    device.record("trace_gap", lost_at_least=distance - 16)
                                    print(json.dumps({"lost_at_least": distance - 16}), flush=True)
                                for offset in range(min(distance - 1, 15), 0, -1):
                                    sequence = (newest["sequence"] - offset) & 0xFFFFFFFF
                                    if sequence:
                                        sample = device.page_turn_trace(sequence)
                                        if sample:
                                            print(json.dumps(sample), flush=True)
                                        else:
                                            device.record("trace_gap", lost_sequence=sequence)
                                            print(json.dumps({"lost_sequence": sequence}), flush=True)
                        device.record("page_turn", **newest)
                        print(json.dumps(newest), flush=True)
                        previous = newest["sequence"]
                    time.sleep(max(0, min(args.interval, deadline - time.monotonic())))
        elif args.action == "heap":
            if args.operation in ("start", "stop"):
                result = device.request("D HEAP " + args.operation.upper(), "heap_ok")
                expected = "started" if args.operation == "start" else "stopped"
                if result != [expected]:
                    raise RuntimeError("Malformed heap profile response")
                print(json.dumps({"status": expected}))
            else:
                info = device.heap_info()
                if args.operation == "report":
                    if info["active"]:
                        raise RuntimeError("Stop the heap profile before reading owner groups")
                    info["owners"] = [device.heap_group(i) for i in range(info["groups"])]
                print(json.dumps(info))
        elif args.action == "cpu":
            deadline = time.monotonic() + args.seconds
            previous = None
            while time.monotonic() < deadline:
                started = time.monotonic()
                current = device.cpu()
                current["task_busy_percent"] = task_busy(previous, current) if previous else None
                previous = current
                print(json.dumps(current), flush=True)
                time.sleep(max(0, min(deadline - time.monotonic(), args.interval - (time.monotonic() - started))))
        elif args.action == "measure":
            for _ in range(args.repeat):
                print(json.dumps(device.measure_input(command, expected, args.timeout, args.interval,
                                                      args.until_activity, args.page_trace)), flush=True)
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
            print(json.dumps(device.state()))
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
