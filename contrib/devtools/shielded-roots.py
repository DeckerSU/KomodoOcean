#!/usr/bin/env python3
"""Find the last Sprout and Sapling root changes on the last recorded chain."""

import argparse
import mmap
import re
from collections import namedtuple
from datetime import datetime, timezone


HEADER = b"height,block_time,block_hash,prev_hash,sprout_root,sapling_root"
ROW = re.compile(rb"[0-9]+,[0-9]+(?:,[0-9a-f]{64}){4}")
Block = namedtuple("Block", "height time hash roots")


def active_chain(log):
    """Follow parent hashes backwards, skipping rows from disconnected forks."""
    if log.readline().rstrip(b"\r\n") != HEADER:
        raise ValueError("Unexpected CSV header")
    start = log.tell()
    end = len(log)
    if end == start or log[end - 1:] != b"\n":
        raise ValueError("Missing or incomplete final row")

    parent = None
    while end > start:
        pos = log.rfind(b"\n", 0, end - 1) + 1
        line = log[pos:end - 1].rstrip(b"\r")
        end = pos
        if not ROW.fullmatch(line):
            raise ValueError(f"Malformed row at byte {pos}")
        height, timestamp, block, prev, sprout, sapling = line.split(b",")
        height = int(height)
        if parent is not None and (height, block) != parent:
            continue
        yield Block(height, int(timestamp), block.decode(), (sprout, sapling))
        if height == 0:
            if prev != b"0" * 64:
                raise ValueError("Invalid genesis parent")
            return
        parent = height - 1, prev
    raise ValueError(f"Missing ancestor at height {parent[0]} ({parent[1].decode()})")


def summarize(log):
    chain = active_chain(log)
    tip = child = next(chain)
    last = [None, None]
    for row in chain:
        for i in range(2):
            if last[i] is None and child.roots[i] != row.roots[i]:
                last[i] = child
        child = row

    print(f"Verified parent links from height {tip.height} ({tip.hash}) to genesis")
    for i, name in enumerate(("Sprout", "Sapling")):
        print(f"{name} root: {tip.roots[i].decode()}")
        if last[i] is None:
            print("  Unchanged since genesis")
        else:
            height, timestamp, block, _ = last[i]
            date = datetime.fromtimestamp(timestamp, timezone.utc).isoformat()
            print(f"  Last change at height {height} ({date}), block {block}")
            print(f"  Unchanged for the following {tip.height - height} blocks")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("csv", help="shielded-roots.csv recorded from genesis")
    args = parser.parse_args()
    try:
        with open(args.csv, "rb") as source, mmap.mmap(source.fileno(), 0, access=mmap.ACCESS_READ) as log:
            summarize(log)
    except (OSError, ValueError) as error:
        parser.error(str(error))
