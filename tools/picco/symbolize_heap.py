#!/usr/bin/env python3
"""Resolve heap report stacks using the ELF from the exact firmware build."""

import argparse
import json
from pathlib import Path
import subprocess
import sys


def symbolize(report: dict, elf: Path, addr2line: Path) -> dict:
    owners = report.get("owners")
    if not isinstance(owners, list):
        raise ValueError("Expected a heap report with an owners array")
    addresses = sorted({address for owner in owners for address in owner["stack"] if address})
    symbols = {}
    if addresses:
        command = [str(addr2line), "-f", "-C", "-e", str(elf), *(hex(address) for address in addresses)]
        output = subprocess.run(command, check=True, text=True, capture_output=True).stdout.splitlines()
        if len(output) != 2 * len(addresses):
            raise ValueError("Unexpected addr2line output")
        symbols = {address: {"function": output[2*i], "location": output[2*i+1]}
                   for i, address in enumerate(addresses)}
    return {**report, "owners": [{**owner, "symbols": [symbols[address] for address in owner["stack"] if address]}
                                  for owner in owners]}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("report", type=Path)
    parser.add_argument("--elf", type=Path, required=True)
    parser.add_argument("--addr2line", type=Path, required=True)
    args = parser.parse_args()
    try:
        with args.report.open(encoding="utf-8") as source:
            report = json.load(source)
        print(json.dumps(symbolize(report, args.elf, args.addr2line)))
    except (OSError, ValueError, KeyError, subprocess.CalledProcessError) as exc:
        print(f"Heap report: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
