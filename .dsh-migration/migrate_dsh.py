#!/usr/bin/env python3
"""Run the official agent-session migration tool with the DSH source adapter.

The official plugin ships six readers (ZCode, Codex, Claude Code, OpenCode, Pi
Agent, OMP) and no DSH reader, so DeepSeek Harness sessions cannot be migrated
by the stock tool. This wrapper loads the untouched official scripts and
registers one additional read-only adapter; plan/apply therefore keep using the
official locking, online backup, batching, failure isolation and readback logic.

Usage:
    python migrate_dsh.py scan  --source dsh
    python migrate_dsh.py plan  --source dsh --all --report <report.json> \\
        --target-data-dir <dataDir> --agent <agentName>
    python migrate_dsh.py apply --source dsh --all --report <report.json> \\
        --target-data-dir <dataDir> --agent <agentName>
"""

import importlib.util
import sys
from pathlib import Path

DATA_DIR = Path(r"C:\Users\14844\.minimax")
PLUGIN_CACHE = DATA_DIR / "v2" / "plugin-cache" / "official"


def plugin_scripts():
    """Locate the newest official migration scripts shipped by the plugin cache."""
    candidates = sorted(
        PLUGIN_CACHE.glob("*/scripts/migrate.py"), key=lambda p: p.stat().st_mtime
    )
    for path in reversed(candidates):
        if path.with_name("migration_job.py").is_file():
            return path.parent
    raise SystemExit("Official migration scripts not found under " + str(PLUGIN_CACHE))


SCRIPTS = plugin_scripts()
sys.path.insert(0, str(SCRIPTS))
import migrate  # noqa: E402

spec = importlib.util.spec_from_file_location(
    "dsh_source", Path(__file__).with_name("dsh_source.py")
)
module = importlib.util.module_from_spec(spec)
sys.modules["migrate"] = migrate
spec.loader.exec_module(module)

migrate.SOURCE_ADAPTERS["dsh"] = "dsh_source.py"
migrate.ADAPTERS["dsh"] = module.ADAPTER

if __name__ == "__main__":
    sys.exit(migrate.main())
