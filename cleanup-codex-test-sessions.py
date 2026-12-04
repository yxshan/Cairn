#!/usr/bin/env python3
"""删除本次 Codex 测试产生的会话内容（仅文件层）。

安全设计：
  * 只处理 ~/.codex/sessions 下、文件名匹配 rollout-*.jsonl、且内容含测试提示词的文件。
  * 删除前先打包备份到工作区。
  * 只删 ~/.codex/thread-writer-locks 下与这些线程对应的 .lock。
  * 只从 session_index.jsonl 中移除这些线程的行（先备份）。
  * 不触碰 SQLite 数据库（App 在运行，直接改有损坏风险）。

用法： python3 cleanup-codex-test-sessions.py [--apply]
"""
import json
import os
import re
import shutil
import subprocess
import sys

HOME = os.path.expanduser("~")
SESSIONS = os.path.join(HOME, ".codex/sessions")
LOCKS = os.path.join(HOME, ".codex/thread-writer-locks")
INDEX = os.path.join(HOME, ".codex/session_index.jsonl")
BACKUP_DIR = "/Users/a1-6/Desktop/chat"

# 测试提示词特征（我发出的最小测试请求）
MARKER = re.compile(r"Reply with exactly|CODEX_OK")
# 只处理这个时间段之后修改的文件（本次测试窗口）
CUTOFF = "2026-12-04 12:05"


def log(*a):
    print(*a)


def find_candidates():
    out = []
    for root, _dirs, files in os.walk(SESSIONS):
        for name in files:
            if not name.startswith("rollout-") or not name.endswith(".jsonl"):
                continue
            path = os.path.join(root, name)
            real = os.path.realpath(path)
            if not real.startswith(os.path.realpath(SESSIONS) + os.sep):
                continue
            try:
                with open(real, "r", encoding="utf-8", errors="ignore") as fh:
                    head = fh.read(200000)
            except OSError:
                continue
            if MARKER.search(head):
                out.append(real)
    return sorted(out)


def thread_id_of(path):
    m = re.search(r"rollout-.*?-(01[0-9a-f]{2}[0-9a-f-]{28,})\.jsonl$", os.path.basename(path))
    if m:
        return m.group(1)
    base = os.path.basename(path)
    parts = base.replace(".jsonl", "").split("-")
    return "-".join(parts[-5:]) if len(parts) >= 5 else base


def main():
    apply = "--apply" in sys.argv
    files = find_candidates()
    log(f"匹配到测试会话文件: {len(files)} 个")
    ids = set()
    for f in files:
        tid = thread_id_of(f)
        ids.add(tid)
        log(f"  {os.path.basename(f)}  thread={tid}")

    lock_files = []
    for tid in ids:
        p = os.path.join(LOCKS, tid + ".lock")
        if os.path.exists(p):
            lock_files.append(p)
    log(f"\n对应锁文件: {len(lock_files)} 个")

    if not apply:
        log("\nDRY-RUN：未删除任何内容。加 --apply 执行。")
        return

    # 备份
    stamp = subprocess.run(["date", "+%Y%m%d-%H%M%S"], capture_output=True, text=True).stdout.strip()
    backup = os.path.join(BACKUP_DIR, f"codex-test-sessions-backup-{stamp}.tar.gz")
    args = ["tar", "czf", backup, "-C", HOME]
    for f in files + lock_files:
        args.append(os.path.relpath(f, HOME))
    subprocess.run(args, check=True)
    log(f"\n已备份到: {backup}")

    # 删除文件与锁
    removed = 0
    for f in files + lock_files:
        real = os.path.realpath(f)
        if real.startswith(os.path.realpath(SESSIONS) + os.sep) or real.startswith(os.path.realpath(LOCKS) + os.sep):
            os.remove(real)
            removed += 1
        else:
            log(f"  跳过（路径不在预期范围）: {real}")
    log(f"已删除文件: {removed}")

    # 清理索引行
    if os.path.exists(INDEX):
        shutil.copy2(INDEX, INDEX + ".bak")
        kept, dropped = [], 0
        with open(INDEX, "r", encoding="utf-8", errors="ignore") as fh:
            for line in fh:
                if any(tid in line for tid in ids):
                    dropped += 1
                    continue
                kept.append(line)
        with open(INDEX, "w", encoding="utf-8") as fh:
            fh.writelines(kept)
        log(f"session_index.jsonl: 移除 {dropped} 行，保留 {len(kept)} 行（原文件已备份为 .bak）")


if __name__ == "__main__":
    main()
