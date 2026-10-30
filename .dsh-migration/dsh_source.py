"""Read-only DSH (DeepSeek Harness) V4 session adapter.

DSH stores every session as
    <DSH_HOME>/sessions/<encoded-workspace>/session-<uuid>/session.v4.jsonl.zstd
which is a zstd-compressed JSONL event log (format version 4). This reader
decodes plain text only: image payloads stay referenced, never copied.

Mapping rules
-------------
* ``user/message`` with ``source.kind == "user"`` is a real human input. Every
  other user record (runtime context, skill catalog, time context, agent
  instructions, background-job notices, approval-policy changes, compaction
  checkpoints) is host-injected and never enters the model context.
* ``assistant/message`` carries ``reasoning``/``text``/``tool-call`` blocks.
  Tool output is folded into the matching call's state from ``tool/result``;
  the tool record is display-only evidence and is never re-executed.
* ``system/message`` and ``developer/message`` are host prompts and are dropped.
* ``agent/inbox/spliced`` repeats the user message that follows it, so only
  ``user/message`` records are read.
* A compaction replaces the model context of everything before it with the
  plaintext ``compaction/summary``; earlier turns stay visible for display.
"""

import json
import os
import shutil
import subprocess
from pathlib import Path, PureWindowsPath

from migrate import MigrationError, compact, digest, is_link

SESSION_FILE = "session.v4.jsonl.zstd"
FORMAT_VERSION = 4
HEADER_TYPE = "session"
REAL_USER_SOURCE = "user"


def source_path(value=None):
    root = (
        Path(value or os.environ.get("DSH_HOME") or Path.home() / ".dsh")
        .expanduser()
        .absolute()
    )
    if is_link(root) or not root.is_dir():
        raise MigrationError("DSH source must be an existing non-linked directory")
    sessions = root / "sessions"
    if sessions.is_dir():
        root = sessions
    if is_link(root):
        raise MigrationError("Linked DSH sessions directory")
    return root.resolve()


def _decode(path):
    data = None
    try:
        import zstandard
    except ImportError:
        zstandard = None
    if zstandard is not None:
        with open(path, "rb") as handle:
            data = zstandard.ZstdDecompressor().stream_reader(handle).read()
    else:
        try:
            from compression import zstd as stdlib_zstd
        except ImportError:
            stdlib_zstd = None
        if stdlib_zstd is not None:
            data = stdlib_zstd.decompress(Path(path).read_bytes())
        else:
            exe = shutil.which("zstd")
            if not exe:
                raise MigrationError(
                    "No zstd decoder available; install the 'zstandard' package "
                    "or put a zstd executable on PATH"
                )
            proc = subprocess.run([exe, "-dcq", str(path)], capture_output=True)
            if proc.returncode != 0:
                raise MigrationError(
                    "zstd failed on "
                    + str(path)
                    + ": "
                    + proc.stderr.decode("utf-8", "replace")[:200]
                )
            data = proc.stdout
    try:
        return data.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise MigrationError("DSH session is not valid UTF-8: " + str(path)) from exc


def millis(value):
    if isinstance(value, bool) or not isinstance(value, int):
        raise MigrationError("Invalid DSH timestamp")
    return value


def read(path):
    rows = []
    for number, line in enumerate(_decode(path).splitlines(), 1):
        if not line.strip():
            continue
        try:
            record = json.loads(line)
        except ValueError as exc:
            raise MigrationError(
                "Malformed JSON at " + str(path) + ":" + str(number)
            ) from exc
        if not isinstance(record, dict):
            raise MigrationError(
                "Unexpected DSH record at " + str(path) + ":" + str(number)
            )
        rows.append(record)
    if (
        not rows
        or rows[0].get("type") != HEADER_TYPE
        or rows[0].get("version") != FORMAT_VERSION
    ):
        raise MigrationError("Unsupported DSH session format; V4 required")
    header = rows[0]
    if not isinstance(header.get("id"), str) or not header["id"]:
        raise MigrationError("DSH session lacks identity")
    if not isinstance(header.get("cwd"), str) or not header["cwd"]:
        raise MigrationError("DSH session lacks workspace")
    millis(header.get("createdAt"))
    return header, rows[1:]


def _session_files(root):
    for dirpath, dirnames, filenames in os.walk(root, followlinks=False):
        here = Path(dirpath)
        dirnames[:] = [d for d in sorted(dirnames) if not is_link(here / d)]
        for name in sorted(filenames):
            if name != SESSION_FILE:
                continue
            path = here / name
            if is_link(path) or not path.is_file():
                continue
            yield path


def _title_of(rows):
    return next(
        (
            (r.get("data") or {}).get("title")
            for r in reversed(rows)
            if r.get("type") == "session/title" and (r.get("data") or {}).get("title")
        ),
        None,
    )


def inventory(root):
    root = source_path(root)
    paths, info, errors, size = {}, {}, [], 0
    for path in _session_files(root):
        sid = None
        try:
            header, rows = read(path)
            sid = header["id"]
            if sid in paths:
                raise MigrationError("Ambiguous DSH session ID: " + sid)
            paths[sid] = path
            times = [
                millis(r["time"])
                for r in rows
                if isinstance(r.get("time"), int) and not isinstance(r.get("time"), bool)
            ]
            info[sid] = {
                "id": sid,
                "title": _title_of(rows),
                "workspace": header["cwd"],
                "updatedAt": max([millis(header["createdAt"])] + times),
                "archived": False,
            }
            size += path.stat().st_size
        except (MigrationError, OSError, ValueError, TypeError) as exc:
            errors.append({"sourceId": sid, "path": str(path), "error": str(exc)})
    return {
        "source": root,
        "ids": sorted(paths),
        "paths": paths,
        "info": info,
        "errors": errors,
        "bytes": size,
    }


def _blocks(value):
    if isinstance(value, str):
        return [{"type": "text", "text": value}]
    if not isinstance(value, list) or any(not isinstance(p, dict) for p in value):
        raise MigrationError("Invalid DSH content blocks")
    return value


def _plain_text(blocks, warnings, label):
    out = []
    for block in blocks:
        kind = block.get("type")
        if kind == "text":
            text = block.get("text")
            if not isinstance(text, str):
                raise MigrationError("Invalid DSH text block")
            out.append(text)
        elif kind == "image":
            warnings.append("Attachment reference retained; bytes not copied: DSH image")
            out.append("[DSH 历史图片；图片内容未迁入]")
        else:
            warnings.append(
                "Unsupported DSH content block retained as reference: " + str(kind)
            )
            out.append("[DSH 历史" + label + "；该内容块未迁入]")
    return "\n".join(out)


def _tool_output(message, warnings):
    parts = []
    for block in _blocks(message.get("content")):
        kind = block.get("type")
        if kind == "text":
            text = block.get("text")
            parts.append(text if isinstance(text, str) else "")
        elif kind == "image":
            warnings.append(
                "Attachment reference retained; bytes not copied: DSH tool image"
            )
            parts.append("[DSH 历史图片；图片内容未迁入]")
        else:
            parts.append("[DSH 历史工具输出块未迁入：" + str(kind) + "]")
    return "\n".join(p for p in parts if p)


def _arguments(raw):
    if isinstance(raw, dict):
        return raw
    if isinstance(raw, str):
        try:
            value = json.loads(raw)
        except ValueError:
            return {"arguments": raw}
        return value if isinstance(value, (dict, list)) else {"arguments": value}
    return {"arguments": raw}


def normalize(header, rows):
    warnings, messages, display_ids, active_ids = [], [], [], []
    injected, seen = {}, set()

    pruned, summary_record, boundary = set(), None, None
    for record in rows:
        kind = record.get("type")
        if kind == "compaction/prune":
            for seq in (record.get("data") or {}).get("shadowedSeqs") or []:
                if isinstance(seq, int) and not isinstance(seq, bool):
                    pruned.add(seq)
        elif kind == "compaction/summary":
            summary_record = record
        elif kind == "compaction/end":
            boundary = record.get("seq")

    # A pruned tool result is re-logged later inside the kept region. The shadowed
    # copy must not win, and a re-log is not a second logical result.
    results, replayed = {}, set()
    for record in rows:
        if record.get("type") != "tool/result":
            continue
        message = (record.get("data") or {}).get("message") or {}
        call_id = message.get("toolCallId")
        if not isinstance(call_id, str) or not call_id:
            raise MigrationError("DSH tool result lacks call ID")
        seq = record.get("seq")
        shadowed = isinstance(seq, int) and not isinstance(seq, bool) and seq in pruned
        current = results.get(call_id)
        if current is None:
            results[call_id] = (message, shadowed)
            continue
        replayed.add(call_id)
        if current[1] and not shadowed:
            results[call_id] = (message, shadowed)

    def active_for(seq):
        if seq in pruned:
            return False
        return boundary is None or seq > boundary

    def identity(natural, seq):
        candidate = natural
        if candidate in seen:
            candidate = natural + "#" + str(seq)
        if candidate in seen:
            raise MigrationError("Duplicate DSH message identity: " + natural)
        seen.add(candidate)
        return candidate

    def emit(uid, created, data, parts, display, active):
        messages.append(
            {
                "id": uid,
                "createdAtMs": created,
                "data": data,
                "parts": [
                    {"id": uid + ":" + str(i), "data": p} for i, p in enumerate(parts)
                ],
            }
        )
        if display:
            display_ids.append(uid)
        if active:
            active_ids.append(uid)

    first_user_text = None
    for record in rows:
        kind = record.get("type")
        seq = record.get("seq")
        if not isinstance(seq, int) or isinstance(seq, bool):
            continue
        stamp = record.get("time")
        created = millis(stamp) if isinstance(stamp, int) else millis(header["createdAt"])

        if kind == "user/message":
            data = record.get("data") or {}
            source = (data.get("source") or {}).get("kind")
            if source != REAL_USER_SOURCE:
                injected[str(source)] = injected.get(str(source), 0) + 1
                continue
            text = _plain_text(_blocks(data.get("content")), warnings, "用户消息")
            if not text.strip():
                continue
            if first_user_text is None:
                first_user_text = text.strip().splitlines()[0][:120]
            uid = identity(str(data.get("id") or ("user-" + str(seq))), seq)
            emit(
                uid,
                created,
                {"role": "user", "semantics": {"origin": "real_user"}},
                [{"type": "text", "text": text}],
                True,
                active_for(seq),
            )
        elif kind == "assistant/message":
            data = record.get("data") or {}
            message = data.get("message") or {}
            if message.get("role") != "assistant":
                continue
            parts = []
            for block in _blocks(message.get("content")):
                btype = block.get("type")
                if btype == "text":
                    text = block.get("text")
                    if not isinstance(text, str):
                        raise MigrationError("Invalid DSH assistant text block")
                    if text:
                        parts.append({"type": "text", "text": text})
                elif btype == "reasoning":
                    text = block.get("text")
                    if isinstance(text, str) and text:
                        parts.append({"type": "reasoning", "text": text})
                elif btype == "tool-call":
                    call_id = block.get("id")
                    if not isinstance(call_id, str) or not call_id:
                        raise MigrationError("DSH tool call lacks ID")
                    state = {
                        "status": "pending",
                        "input": _arguments(block.get("arguments")),
                    }
                    result = results.get(call_id)
                    if result is None:
                        warnings.append(
                            "DSH unfinished historical tool call: " + call_id
                        )
                    else:
                        payload = result[0]
                        state["status"] = (
                            "error" if payload.get("isError") else "completed"
                        )
                        state["output"] = _tool_output(payload, warnings)
                    parts.append(
                        {
                            "type": "tool",
                            "tool": str(block.get("name") or "tool"),
                            "callID": call_id,
                            "state": state,
                        }
                    )
                else:
                    warnings.append(
                        "Unsupported DSH assistant block retained as reference: "
                        + str(btype)
                    )
            if not parts:
                continue
            uid = identity(str(message.get("id") or ("assistant-" + str(seq))), seq)
            emit(uid, created, {"role": "assistant"}, parts, True, active_for(seq))
        elif kind == "compaction/summary":
            data = record.get("data") or {}
            text = _plain_text(_blocks(data.get("summary")), warnings, "压缩摘要")
            if not text.strip():
                raise MigrationError("DSH compaction summary is empty")
            uid = identity("compaction-" + str(seq), seq)
            emit(
                uid,
                created,
                {"role": "user", "semantics": {"kind": "compact_summary"}},
                [{"type": "text", "text": "[DSH 历史压缩摘要]\n" + text}],
                True,
                record is summary_record,
            )
        elif kind in ("system/message", "developer/message"):
            injected[kind] = injected.get(kind, 0) + 1
        elif kind == "agent/inbox/spliced":
            continue

    if not messages:
        raise MigrationError("DSH session has no readable messages")
    if not active_ids:
        raise MigrationError("DSH session has no readable active history")

    if injected:
        warnings.append(
            "DSH host-injected records skipped: "
            + ", ".join(
                str(k) + "=" + str(injected[k]) for k in sorted(injected)
            )
        )
    if replayed:
        warnings.append(
            "DSH re-logged "
            + str(len(replayed))
            + " pruned tool results; the kept copy was used"
        )
    if boundary is not None:
        kept = sum(1 for m in messages if m["id"] in active_ids)
        warnings.append(
            "DSH compaction replaced the model context of earlier turns; "
            + str(len(messages) - kept)
            + " earlier messages remain display-only"
        )
    parent = header.get("parentSession")
    if isinstance(parent, str) and parent:
        warnings.append(
            "DSH seeded session inherits earlier context from parent session: " + parent
        )

    title = _title_of(rows) or first_user_text or header["id"]
    times = [
        millis(r["time"])
        for r in rows
        if isinstance(r.get("time"), int) and not isinstance(r.get("time"), bool)
    ]
    item = {
        "session": {
            "id": header["id"],
            "title": title,
            "directory": header["cwd"],
            "time_created": millis(header["createdAt"]),
            "time_updated": max([millis(header["createdAt"])] + times),
        },
        "desktop": {"title": title, "archived": False},
        "messages": messages,
        "histories": {"display": display_ids, "active": active_ids},
        "warnings": sorted(set(warnings)),
    }
    item["fingerprint"] = digest(item)
    return item


def load_inventory(data, ids, context_dir=None):
    if context_dir:
        raise MigrationError("Context bundles are only supported for Codex")
    errors = {e.get("sourceId"): e["error"] for e in data["errors"]}
    result = []
    for sid in sorted(ids):
        if sid in errors:
            raise MigrationError(errors[sid])
        if sid not in data["paths"]:
            raise MigrationError("Unknown DSH session ID: " + sid)
        path = data["paths"][sid]
        if is_link(data["source"]) or is_link(path.parent):
            raise MigrationError("Linked DSH session directory")
        header, rows = read(path)
        if header["id"] != sid:
            raise MigrationError("DSH session identity changed")
        result.append(normalize(header, rows))
    return result


def load_source(root, ids=None):
    data = inventory(root)
    return load_inventory(data, data["ids"] if ids is None else ids)


def overview(root, ids=None):
    data = inventory(root)
    selected = set(data["ids"] if ids is None else ids)
    return [
        {
            **r,
            "workspaceExists": Path(r["workspace"]).is_dir()
            and (os.name == "nt" or not PureWindowsPath(r["workspace"]).drive),
        }
        for sid, r in data["info"].items()
        if sid in selected
    ]


def select_histories(item):
    return item["messages"], item["messages"]


ADAPTER = {
    "prepare_context": None,
    "display_user_text": None,
    "load_source": load_source,
    "inventory": inventory,
    "load_inventory": load_inventory,
    "select_histories": select_histories,
    "source_path": source_path,
    "overview": overview,
    "repairable": False,
    "label": "DSH",
    "marker": "dsh-migration.json",
    "archive": "dsh-source.json",
    "id_prefix": "msg-dsh-",
    "turn_prefix": "dsh-",
    "provider": "dsh-history",
    "display_kind": "dsh_history_archive",
}
