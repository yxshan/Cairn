#!/usr/bin/env python3
"""验证宿主调试视图的筛选、回看和流尾分帧。"""

from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import Mock, patch


TOOLS = Path(__file__).resolve().parents[2] / "tools"
sys.path.insert(0, str(TOOLS))
from trace_view import FRAME_MAGIC, read_frames


def frame(eid, a, b, ticks):
    return FRAME_MAGIC + struct.pack("<4I", eid, a, b, ticks)


class TraceViewTests(unittest.TestCase):
    def test_follow_retains_partial_magic_and_record_at_eof(self):
        boot = frame(1, 1, 1, 42)
        switch = frame(2, 7, 3, 43)
        source = Mock()
        source.read.side_effect = [boot[:2], b"", boot[2:10], b"", boot[10:] + switch, b""]
        with patch("trace_view.time.sleep"):
            stream = read_frames(source, follow=True)
            self.assertIsNone(next(stream))
            self.assertIsNone(next(stream))
            self.assertEqual(next(stream), (1, 1, 1, 42))
            self.assertEqual(next(stream), (2, 7, 3, 43))
            self.assertIsNone(next(stream))

    def test_filter_applies_before_limit_and_partial_tail_is_ignored(self):
        trace = (frame(1, 1, 1, 42) + frame(3, 15, 0x123, 43) + frame(4, 2, 8, 44)
                 + b"PANIC scause=0x2\n" + frame(2, 9, 6, 45) + FRAME_MAGIC + b"\x04")
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "trace.out"
            path.write_bytes(trace)
            cli = [sys.executable, str(TOOLS / "trace_view.py"), str(path)]
            summary = subprocess.check_output(cli + ["--limit", "1"], text=True).splitlines()
            self.assertEqual(summary[1:], ["        44  Panic    scause_low32=0x2 trace_seq_low32=8"])
            selection = subprocess.check_output(cli + ["--event", "SWITCH", "--event", "fault"],
                                                text=True).splitlines()
            self.assertEqual(selection[1:], ["        43  Fault    scause=0xf stval_low32=0x123",
                                             "        45  Switch   pid=9 tid=6"])
            self.assertEqual(path.read_bytes(), trace)


if __name__ == "__main__":
    unittest.main()
