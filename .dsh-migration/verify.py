#!/usr/bin/env python3
"""Read-back verification of the imported DSH sessions."""
import json
import sqlite3
from pathlib import Path

DB = Path(r"C:\Users\14844\.minimax\v2\sqlite\runtime-state.sqlite")
ROOT = Path(r"C:\Users\14844\.minimax\v2\sessions")

db = sqlite3.connect(DB)
db.row_factory = sqlite3.Row


def history(title):
    row = db.execute(
        "select session_id, history_relative_dir from local_runtime_sessions where title=?",
        (title,),
    ).fetchone()
    path = ROOT / row["history_relative_dir"] / "messages.jsonl"
    records = [json.loads(l) for l in path.read_text(encoding="utf-8").splitlines() if l.strip()]
    return row["session_id"], path, records


def show(title, needles):
    sid, path, records = history(title)
    print("=" * 78)
    print(title)
    print("  target:", sid)
    print("  history:", path)
    print("  canonical records:", len(records))
    print("  --- first ---")
    print("   ", records[0]["message"]["role"], "|", records[0]["message"]["content"][0]["text"][:170].replace("\n", " / "))
    print("  --- last ---")
    print("   ", records[-1]["message"]["role"], "|", records[-1]["message"]["content"][0]["text"][:200].replace("\n", " / "))
    for needle in needles:
        hit = next(
            (i for i, r in enumerate(records) if needle in r["message"]["content"][0]["text"]),
            None,
        )
        print("  --- needle %r -> %s" % (needle, hit))
        if hit is not None:
            print("     ", records[hit]["message"]["content"][0]["text"][:260].replace("\n", " / "))
    print()


show("[From DSH] 粒子云相对地形运动bug排查 (4)", ["历史压缩摘要", "历史工具记录"])
show("[From DSH] 浏览社区着色器粒子渲染代码 (2)", ["历史工具记录", "历史图片"])
show("[From DSH] 查找战锤3 mod技能", ["历史工具记录"])
show("[From DSH] AI是being还是existence", [])

print("=" * 78)
print("image placeholders total:")
total = 0
for row in db.execute("select title, history_relative_dir from local_runtime_sessions where title like '[From DSH]%'"):
    path = ROOT / row["history_relative_dir"] / "messages.jsonl"
    text = path.read_text(encoding="utf-8")
    n = text.count("DSH 历史图片")
    total += n
    if n:
        print("   %-46s %d" % (row["title"], n))
print("   total:", total)
