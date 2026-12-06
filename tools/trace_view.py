#!/usr/bin/env python3
"""在宿主终端筛选并跟踪一次 Cairn 启动的结构化事件。"""

import argparse
from collections import deque
from pathlib import Path
import time

from trace_dump import EVENT_NAMES, FRAME_BYTES, FRAME_MAGIC, decode_record, event_name


DEFAULT_EVENTS = (1, 3, 4)
ACTIVE_EVENTS = {EVENT_NAMES[eid].lower(): eid for eid in (1, 2, 3, 4)}


def read_frames(source, follow):
    pending = b""
    while True:
        block = source.read(64 * 1024)
        if not block:
            yield None  # 已读到当前文件末尾，先显示回看窗口。
            if not follow:
                return
            time.sleep(0.15)
            continue

        data = pending + block
        offset = 0
        while (start := data.find(FRAME_MAGIC, offset)) >= 0:
            end = start + FRAME_BYTES
            if end > len(data):
                pending = data[start:]
                break
            yield decode_record(data, start + len(FRAME_MAGIC))
            offset = end
        else:
            # 帧头可能分两次写入，最多保留一个不完整的魔数。
            pending = data[max(offset, len(data) - len(FRAME_MAGIC) + 1):]


def format_event(record):
    eid, a, b, ticks = record
    match event_name(eid):
        case "Boot":
            fields = f"stage={a} trace_export={'ready' if b else 'unavailable'}"
        case "Switch":
            fields = f"pid={a} tid={b}"
        case "Fault":
            fields = f"scause=0x{a:x} stval_low32=0x{b:x}"
        case "Panic":
            fields = f"scause_low32=0x{a:x} trace_seq_low32={b}"
        case _:
            fields = f"a=0x{a:x} b=0x{b:x}"
    return f"{ticks:>10}  {event_name(eid):<7}  {fields}"


def view(source, events, limit, follow):
    recent = deque(maxlen=limit)
    print(f"{'tick32':>10}  {'event':<7}  details", flush=True)
    for record in read_frames(source, follow):
        if record is None:
            if recent is not None:
                for previous in recent:
                    print(format_event(previous), flush=True)
                recent = None
        elif events is None or record[0] in events:
            if recent is None:
                print(format_event(record), flush=True)
            else:
                recent.append(record)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("stream", type=Path, help="本次 QEMU 启动写入的 trace.out")
    selected = parser.add_mutually_exclusive_group()
    selected.add_argument("--event", action="append", type=str.lower, choices=ACTIVE_EVENTS,
                          help="选择事件类型，可重复使用。默认选择 boot、fault、panic")
    selected.add_argument("--all", action="store_true", help="显示全部事件类型")
    parser.add_argument("--limit", type=int, default=12, help="初始回看条数，0 表示略过历史")
    parser.add_argument("--follow", action="store_true", help="继续跟踪同一次启动的新事件")
    args = parser.parse_args()
    if args.limit < 0:
        parser.error("--limit 必须大于或等于 0")

    events = DEFAULT_EVENTS
    if args.event:
        events = tuple(ACTIVE_EVENTS[name] for name in args.event)
    if args.all:
        events = None
    try:
        with args.stream.open("rb") as source:
            view(source, events, args.limit, args.follow)
    except KeyboardInterrupt:
        return 0
    except OSError as error:
        parser.exit(1, f"调试视图：{error}\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
