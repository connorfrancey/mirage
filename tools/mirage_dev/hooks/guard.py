#!/usr/bin/env python3
"""Claude Code PreToolUse hook. Reads the tool call as JSON on stdin; exit 2 blocks it and
sends stderr back to the model. It turns CLAUDE.md's prose rules into hard stops.

Bypass for a deliberate, human-supervised session:  set MIRAGE_DEV_ALLOW=1
Codex has no equivalent hook, so verify.py re-checks the same rules on the finished diff.
"""
import json
import os
import re
import sys
from pathlib import Path

BASH_RULES = [
    (r"(^|[\s;&|(])cmake(\.exe)?\s+(.*\s)?--build\b",
     "Never run a bare `cmake --build`. Use `uv run mirage build` or `uv run mirage errors`."),
    (r"\bgit\s+push\b",
     "Pushing is only done when the user asks. Leave the commit local and report it."),
    (r"\bgit\s+(reset\s+--hard|clean\s+-[a-z]*f|checkout\s+--\s|restore\s+--source|branch\s+-D)\b",
     "Destructive git operation. Ask the user first."),
    (r"\bgit\s+.*--force(-with-lease)?\b|\bgit\s+.*\s-f\b",
     "Force operations need the user's explicit approval."),
    (r"\b(rm\s+-[a-z]*r|rmdir\s+/s|Remove-Item\b.*-Recurse|del\s+/s)",
     "Recursive deletes need the user's approval. Say what you want removed and why."),
    (r"\bmirage\s+(game-test|install-game)\b",
     "Real-game runs go through the game lane: `tools\\mirage-dev.cmd lane test` "
     "(lease, model eviction, snapshot, announcement)."),
    (r"\bmirage\s+package\b|\bmirage_installer\b",
     "Packaging/installer work is T3 and human-driven."),
]

# Generated or protected locations: nobody edits these by hand.
PROTECTED_PREFIXES = ("sdk/", ".git/")


def block(msg: str):
    print(f"[mirage-dev guard] {msg}", file=sys.stderr)
    sys.exit(2)


def main():
    if os.environ.get("MIRAGE_DEV_ALLOW") == "1":
        sys.exit(0)
    try:
        call = json.load(sys.stdin)
    except json.JSONDecodeError:
        sys.exit(0)  # don't wedge the session on a malformed payload

    tool = call.get("tool_name", "")
    args = call.get("tool_input", {}) or {}

    if tool == "Bash":
        cmd = args.get("command", "")
        for pattern, why in BASH_RULES:
            if re.search(pattern, cmd, re.I):
                # `uv run mirage build/errors` mentions neither pattern; the lane's own
                # subprocess call doesn't pass through this hook.
                block(why)

    elif tool in ("Edit", "Write", "MultiEdit", "NotebookEdit"):
        raw = args.get("file_path") or args.get("notebook_path") or ""
        if raw:
            proj = Path(os.environ.get("CLAUDE_PROJECT_DIR") or os.getcwd()).resolve()
            target = Path(raw)
            target = (target if target.is_absolute() else proj / target).resolve()
            try:
                rel = target.relative_to(proj).as_posix()
            except ValueError:
                sys.exit(0)  # Outside the project (scratch files): none of the project's protected paths
            low = rel.lower()
            if low.startswith(PROTECTED_PREFIXES):
                block(f"`{rel}` is generated/protected. SDK changes go through `uv run mirage sdk` "
                      "(tools/sdkgen); never edit by hand.")
    sys.exit(0)


if __name__ == "__main__":
    main()
