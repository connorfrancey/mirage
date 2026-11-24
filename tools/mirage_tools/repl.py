"""Terminal client for the Windows-only Mirage development pipe."""
from __future__ import annotations

import json
import sys
import time
from pathlib import Path

import click


def exchange(pid: int, code: str) -> dict:
    request = code.encode("utf-8")
    if not request or len(request) > 8192 or b"\0" in request:
        raise ValueError("Commands must contain 1–8192 bytes of Lua text")
    path = Path(rf"\\.\pipe\mirage-repl-{pid}")
    deadline = time.monotonic() + 1
    while True:
        try:
            pipe = path.open("r+b", buffering=0)
            break
        except OSError as exc:
            if getattr(exc, "winerror", None) != 231 or time.monotonic() >= deadline:
                raise OSError(f"Cannot reach Mirage PID {pid}. Open Console and enable Allow local REPL.") from exc
            time.sleep(0.05)
    with pipe:
        if pipe.write(request) != len(request):
            raise OSError("The REPL did not accept the complete command")
        reply = bytearray()
        while not reply.endswith(b"\n") and len(reply) < 262144:
            block = pipe.read(4096)
            if not block:
                raise OSError("The REPL closed without a complete response")
            reply.extend(block)
        if not reply.endswith(b"\n"):
            raise OSError("The REPL response exceeded its limit")
        pipe.write(b"\x01")
    result = json.loads(reply)
    if not isinstance(result, dict) or type(result.get("ok")) is not bool or any(
        not isinstance(result.get(key), str) for key in ("value", "error", "printed")
    ):
        raise ValueError("Invalid REPL response")
    return result


def _prompt():
    if not sys.stdin.isatty() or not sys.stdout.isatty():
        return input
    try:
        from prompt_toolkit import PromptSession
        from prompt_toolkit.completion import Completer, Completion
        from prompt_toolkit.history import InMemoryHistory
    except ImportError:
        return input

    class MirageCompleter(Completer):
        def get_completions(self, document, complete_event):
            from .modcheck import GLOBALS, _sdk_members

            prefix = document.text_before_cursor.split()[-1] if document.text_before_cursor.split() else ""
            names = ["mirage.world()", "mirage.pawn()", "mirage.controller()", "mirage.find(", ":revert", ":paste", ":quit"]
            for selector, class_name in GLOBALS.items():
                start = f"mirage.{selector}()."
                if prefix.startswith(start):
                    names.extend(start + member for member in sorted(_sdk_members().get(class_name, ())))
            for name in names:
                if name.startswith(prefix):
                    yield Completion(name, start_position=-len(prefix))

    return PromptSession(history=InMemoryHistory(), completer=MirageCompleter()).prompt


def run(pid: int | None, expression: str | None) -> int:
    from .devtest import game_pids

    if sys.platform != "win32":
        raise click.ClickException("The external REPL requires Windows named pipes")
    if pid is None:
        running = game_pids()
        if len(running) != 1:
            raise click.ClickException("Start Mirror’s Edge or specify its process with --pid")
        pid = running[0]

    def execute(code: str) -> int:
        result = exchange(pid, code)
        if result["printed"]:
            click.echo(result["printed"], nl=False)
        if result["value"]:
            click.echo(result["value"])
        if result["error"]:
            click.echo(result["error"], err=True)
        return 0 if result["ok"] else 1

    if expression is not None:
        try:
            return execute(expression)
        except (OSError, ValueError) as exc:
            raise click.ClickException(str(exc)) from exc

    prompt = _prompt()
    click.echo(f"Mirage REPL (PID {pid}) · :paste, :revert, :revert all, :quit")
    while True:
        try:
            code = prompt("mirage> ")
            if code.strip() in {":q", ":quit"}:
                return 0
            if code.strip() == ":paste":
                lines = []
                while (line := prompt("... ")) != ":end":
                    lines.append(line)
                code = "\n".join(lines)
            if code.strip():
                execute(code)
        except EOFError:
            return 0
        except KeyboardInterrupt:
            click.echo()
        except (OSError, ValueError) as exc:
            click.echo(str(exc), err=True)
