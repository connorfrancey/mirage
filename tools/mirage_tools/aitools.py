"""`mirage ai ...`: the AI-assisted workflow in ai/ (agents in worktrees, local model, fine-tune data) as subcommands.

    uv run mirage ai task SLUG "task text" --agent claude --review codex
    uv run mirage ai local "prompt" -          ask the local model (stdin appended by the trailing -)
    uv run mirage ai dataset                   build fine-tuning data from the repo
    uv run mirage ai eval --model NAME ...     compare models on held-out fill-in-the-middle samples
    uv run mirage ai gate                      the Claude Code Stop-hook gate (see ai/templates/)

Each subcommand hands its arguments, untouched, to the matching script in ai/, so `mirage ai task -h` shows that
script's own help and the scripts keep working standalone.
"""
from __future__ import annotations

import subprocess
import sys

import click
from rich.console import Console

from .toolchain import ROOT

AI = ROOT / "ai"
SCRIPTS = {
    "task": ("task.py", "Run one task with an agent in an isolated worktree, gate it on `mirage test`, cross-review it."),
    "local": ("local.py", "Ask the local model (Ollama). Add a trailing - to append stdin to the prompt."),
    "dataset": ("finetune/build_dataset.py", "Build fine-tuning data (commits, mods, fill-in-the-middle) from the repo."),
    "eval": ("finetune/eval_fim.py", "Compare Ollama models on held-out fill-in-the-middle samples."),
    "gate": ("hooks/stop_gate.py", "Claude Code Stop hook: with changes in the tree, `mirage test` must pass."),
}
PASSTHROUGH = {"ignore_unknown_options": True, "allow_extra_args": True, "help_option_names": []}


def register(cli: click.Group, console: Console) -> None:
    @cli.group("ai")
    def ai() -> None:
        """AI-assisted development: agents in worktrees, local model, fine-tuning data (scripts in ai/)."""

    def make(name: str, script: str, doc: str) -> None:
        @ai.command(name, help=doc, context_settings=PASSTHROUGH, add_help_option=False)
        @click.argument("args", nargs=-1, type=click.UNPROCESSED)
        def run(args: tuple[str, ...]) -> None:
            path = AI / script
            if not path.is_file():
                raise click.ClickException(f"{path} not found: is the ai/ folder in the repository?")
            sys.exit(subprocess.call([sys.executable, str(path), *args], cwd=ROOT))

    for name, (script, doc) in SCRIPTS.items():
        make(name, script, doc)
