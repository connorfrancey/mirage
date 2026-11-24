#Requires -Version 5.1
[CmdletBinding()]
param(
    [Parameter(Mandatory=$true)][string]$ProjectPath,
    [string]$BaseModel = 'qwen2.5-coder:14b',
    [string]$AgentModel = 'mirage-dev',
    [ValidateRange(4096,65536)][int]$ContextSize = 16384,
    [switch]$SkipInstall,
    [switch]$SkipPull,
    [switch]$SkipModelCreate,
    [switch]$Launch
)
$ErrorActionPreference = 'Stop'
function Info([string]$s) { Write-Host "[Mirage] $s" -ForegroundColor Cyan }
function Warn([string]$s) { Write-Warning $s }
function Require([string]$cmd) { if (-not (Get-Command $cmd -ErrorAction SilentlyContinue)) { throw "Missing command: $cmd" } }
function Write-New([string]$path,[string]$content) {
    if (Test-Path -LiteralPath $path) { Info "Preserved existing: $path"; return }
    $parent = Split-Path -Parent $path
    if (-not (Test-Path -LiteralPath $parent)) { New-Item -ItemType Directory -Path $parent -Force | Out-Null }
    $utf8 = New-Object System.Text.UTF8Encoding($false)
    [System.IO.File]::WriteAllText($path,$content,$utf8)
    Info "Created: $path"
}
Require git
Require ollama
$ProjectPath = (Resolve-Path -LiteralPath $ProjectPath).Path
if (-not (Test-Path -LiteralPath (Join-Path $ProjectPath '.git'))) { throw "Not a Git checkout: $ProjectPath" }
$ai = Join-Path $ProjectPath '.ai'
$oc = Join-Path $ProjectPath '.opencode'
New-Item -ItemType Directory -Force -Path $ai,$oc | Out-Null
Info 'Checking optional development tools'
foreach ($cmd in @('cmake','ninja','clangd','rg','cl','node','npm','opencode')) {
    if (Get-Command $cmd -ErrorAction SilentlyContinue) { Info "Found $cmd" } else { Warn "$cmd not found (cl.exe may require Developer PowerShell)" }
}
if (-not (Get-Command opencode -ErrorAction SilentlyContinue) -and -not $SkipInstall) {
    Require npm
    Info 'Installing OpenCode with npm'
    & npm install -g opencode-ai
    if ($LASTEXITCODE -ne 0) { throw 'OpenCode npm installation failed' }
}
if (-not $SkipPull) {
    Info "Pulling $BaseModel"
    & ollama pull $BaseModel
    if ($LASTEXITCODE -ne 0) { throw 'Ollama pull failed' }
}
$modelfile = Join-Path $ai 'Modelfile'
$modelfileText = @"
FROM $BaseModel
PARAMETER temperature 0.1
PARAMETER top_p 0.9
PARAMETER num_ctx $ContextSize
PARAMETER num_predict 4096
SYSTEM """
You are the Mirage Windows x86 C++ development assistant. Use tools to inspect before editing.
Read AGENTS.md and .ai/handoff.md. Work on one small verified task at a time.
Never invent Unreal Engine offsets, symbols, calling conventions, or test results.
Preserve unrelated changes. Checkpoint task state before context exhaustion.
Never push, publish, reset, or delete user changes without explicit approval.
"""
"@
Write-New $modelfile $modelfileText
if (-not $SkipModelCreate) {
    Info "Creating Ollama model $AgentModel"
    & ollama create $AgentModel -f $modelfile
    if ($LASTEXITCODE -ne 0) { throw 'Ollama model creation failed' }
}
# Project-local configuration, preserving existing files. Current OpenCode V2 schema.
$config = [ordered]@{
    '$schema' = 'https://opencode.ai/config.json'
    model = "ollama/$AgentModel"
    default_agent = 'mirage'
    provider = [ordered]@{
        ollama = [ordered]@{
            npm = '@ai-sdk/openai-compatible'
            name = 'Local Ollama'
            options = @{ baseURL = 'http://127.0.0.1:11434/v1' }
            models = [ordered]@{
                $AgentModel = [ordered]@{
                    name = 'Mirage Local C++ Agent'
                    limit = @{ context = $ContextSize; output = 4096 }
                }
            }
        }
    }
    instructions = @('AGENTS.md')
    compaction = @{ auto = $true; prune = $true }
    permissions = @(
        @{ action = '*'; resource = '*'; effect = 'ask' },
        @{ action = 'read'; resource = '*'; effect = 'allow' },
        @{ action = 'glob'; resource = '*'; effect = 'allow' },
        @{ action = 'grep'; resource = '*'; effect = 'allow' },
        @{ action = 'edit'; resource = '*'; effect = 'ask' },
        @{ action = 'shell'; resource = 'git status*'; effect = 'allow' },
        @{ action = 'shell'; resource = 'git diff*'; effect = 'allow' },
        @{ action = 'shell'; resource = 'git log*'; effect = 'allow' },
        @{ action = 'shell'; resource = 'git push*'; effect = 'deny' },
        @{ action = 'shell'; resource = 'git reset*'; effect = 'deny' },
        @{ action = 'shell'; resource = 'git clean*'; effect = 'deny' },
        @{ action = 'shell'; resource = 'git checkout --*'; effect = 'deny' },
        @{ action = 'shell'; resource = 'git restore*'; effect = 'deny' },
        @{ action = 'shell'; resource = 'git commit*'; effect = 'ask' }
    )
}
Write-New (Join-Path $ProjectPath 'opencode.json') ($config | ConvertTo-Json -Depth 20)
Write-New (Join-Path $oc 'agents/mirage.md') @'
---
description: Incremental Mirage alpha release engineer with checkpoint discipline
mode: primary
---
You are responsible for preparing Mirage v0.1.0-alpha.1, a Windows x86 UE3 mod loader.
Start by reading AGENTS.md, .ai/state.md, .ai/tasks.md, and .ai/handoff.md.
Inspect git status and diff. Never trust task records without reconciling actual files.
Choose one unblocked task. Inspect only relevant source, define acceptance criteria,
make the smallest correct patch, run available validation, and record results.
Focus on loader lifecycle, 32-bit virtual memory, safe hooks, mod loading,
TOML manifests, .miragemod/LZ4, Lua, DX9/ImGui, and reproducible x86 builds.
When runtime verification is unavailable, label it NOT TESTED.
Before stopping, update handoff with exact next action, modified files, and test commands.
Do not push, release, discard changes, or claim tests passed without evidence.
'@
Write-New (Join-Path $oc 'agents/reviewer.md') @'
---
description: Read-only C++ x86 ABI, memory safety, and regression reviewer
mode: subagent
permissions:
  - action: edit
    resource: "*"
    effect: deny
  - action: shell
    resource: "*"
    effect: deny
---
Review the specified Mirage changes for x86 ABI correctness, ownership, memory safety,
thread safety, loader lock issues, bounds checks, and missing tests.
Return findings by severity with source locations. Do not modify files.
'@
Write-New (Join-Path $ProjectPath 'AGENTS.md') @'
# Mirage local AI development instructions
Release target: v0.1.0-alpha.1. Target: Windows x86, Mirror's Edge (2008), UE3.

## Every session
1. Read `.ai/state.md`, `.ai/tasks.md`, `.ai/handoff.md`.
2. Inspect `git status --short` and `git diff`.
3. Reconcile incomplete work against actual source; never overwrite user changes.
4. Select ONE unblocked atomic task, inspect relevant source, and define validation.
5. Implement minimal changes, run real tests/builds, record exact commands/results.
6. Update task status and handoff BEFORE moving to another task.

## Safety
- Never invent UE3 addresses, signatures, ABI details, or test results.
- Avoid substantial work inside DllMain; respect Windows loader lock.
- Prefer memory safety and stable 32-bit address-space behavior to new features.
- No push, release publication, destructive Git commands, or unauthorized commits.
- If interrupted, leave IN_PROGRESS and exact recovery steps.
- A checkpoint is not "verified" without recorded validation.
- Avoid reading entire source trees into the context; use targeted symbol search.
'@
Write-New (Join-Path $ai 'state.md') @'
# Mirage alpha state
Release: v0.1.0-alpha.1
Status: NOT READY
Last verified checkpoint: none
Current milestone: repository audit
'@
Write-New (Join-Path $ai 'tasks.md') @'
# Tasks
Statuses: PENDING, IN_PROGRESS, BLOCKED, COMPLETED, FAILED

## TASK-001 — Repository audit
Priority: P0
Status: PENDING
Acceptance: document actual modules, build targets, blockers, and next atomic tasks.
Validation: verify findings against source and Git state.
'@
Write-New (Join-Path $ai 'handoff.md') @'
# Mirage handoff
Release: v0.1.0-alpha.1
Current task: TASK-001 (PENDING)
Last verified checkpoint: none
Modified files: initial AI configuration only
Tests: not run
Next: inspect Git state, discover actual build targets, audit core loader, update tasks.
'@
Write-New (Join-Path $ai 'decisions.md') "# Engineering decisions`nRecord date, decision, evidence, alternatives, and affected modules.`n"
Write-New (Join-Path $ai 'issues.md') "# Release issues`nClassify P0-P3; include evidence and reproduction steps.`n"
Write-New (Join-Path $ai 'test-results.md') "# Test results`nRecord exact commands, exit codes, and environments. Never infer success.`n"
Write-New (Join-Path $ai 'Start-Mirage.ps1') @'
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
Set-Location -LiteralPath $root
if (-not (Get-Command opencode -ErrorAction SilentlyContinue)) { throw 'OpenCode is not installed' }
try { $null = Invoke-RestMethod -Uri 'http://127.0.0.1:11434/api/tags' -TimeoutSec 3 }
catch { throw 'Ollama is not reachable. Start Ollama first.' }
& opencode
'@
Write-New (Join-Path $ai 'Check-Mirage.ps1') @'
$ErrorActionPreference = 'Continue'
$root = Split-Path -Parent $PSScriptRoot
Set-Location -LiteralPath $root
Write-Host '--- Git status ---'
git status --short
Write-Host '--- Ollama GPU placement ---'
ollama ps
Write-Host '--- Toolchain ---'
foreach ($name in @('opencode','ollama','cmake','ninja','clangd','rg','cl')) {
  $cmd = Get-Command $name -ErrorAction SilentlyContinue
  if ($cmd) { Write-Host "$name : $($cmd.Source)" } else { Write-Host "$name : unavailable" }
}
Write-Host '--- Existing CMake presets ---'
if (Test-Path 'CMakePresets.json') { cmake --list-presets }
'@
Info 'Setup files created (existing files were preserved).'
Info 'Ollama acceleration settings are not changed by this script.'
Info 'For AMD Vulkan, set OLLAMA_VULKAN=1 on the Ollama SERVER process, then restart it.'
Info 'Run .ai/Check-Mirage.ps1 and inspect ollama ps before using the agent.'
Info 'OpenCode config uses the current V2 schema; check opencode --version if your installation differs.'
if ($Launch) {
    Require opencode
    Push-Location $ProjectPath
    try { & opencode } finally { Pop-Location }
}

# ---------------------------------------------------------
# 10. clangd navigation and Mirage repository index
# ---------------------------------------------------------
Info 'Configuring clangd and repository indexing'
$indexDir = Join-Path $ai 'index'
New-Item -ItemType Directory -Force -Path $indexDir | Out-Null
Write-New (Join-Path $ProjectPath '.clangd') @'
CompileFlags:
  CompilationDatabase: build/ai-index
Index:
  Background: Build
Diagnostics:
  UnusedIncludes: Strict
'@
Write-New (Join-Path $ai 'Index-Mirage.py') @'
"""Local, dependency-free Mirage C++ code index. Does not modify project sources."""
import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys
from datetime import datetime, timezone

EXCLUDED = {'.git', '.ai', '.opencode', '.cache', '.venv', 'node_modules', '_deps', 'CMakeFiles', 'third_party', 'vendor'}
EXTENSIONS = {'.h', '.hh', '.hpp', '.hxx', '.c', '.cc', '.cpp', '.cxx', '.inl', '.ixx'}
DECL = re.compile(r'^\s*(?:template\s*<[^;{}]*>\s*)?(?:class|struct|enum(?:\s+class)?|namespace)\s+([A-Za-z_]\w*)')
FUNCTION = re.compile(r'^\s*(?:[\w:<>*&~]+\s+){1,5}([A-Za-z_]\w*)\s*\([^;{}]*\)\s*(?:const\s*)?(?:noexcept\s*)?(?:\{|;)?\s*$')
INCLUDE = re.compile(r'^\s*#\s*include\s*[<"]([^>"]+)[>"]')

def main():
    p = argparse.ArgumentParser()
    p.add_argument('--root', required=True)
    p.add_argument('--query', default=None, help='Search indexed symbols and paths')
    p.add_argument('--limit', type=int, default=40)
    args = p.parse_args()
    root = Path(args.root).resolve()
    dest = root / '.ai' / 'index'
    dest.mkdir(parents=True, exist_ok=True)
    output = dest / 'symbols.jsonl'
    summary = dest / 'summary.json'
    if args.query is not None:
        if not output.exists():
            sys.exit('No index yet. Run without --query first.')
        needle = args.query.casefold()
        count = 0
        for line in output.open(encoding='utf-8'):
            item = json.loads(line)
            if needle in item['name'].casefold() or needle in item['file'].casefold():
                print(f"{item['file']}:{item['line']} [{item['kind']}] {item['name']}")
                count += 1
                if count >= args.limit:
                    break
        return
    files = 0
    symbols = 0
    includes = 0
    temp = dest / 'symbols.jsonl.tmp'
    with temp.open('w', encoding='utf-8', newline='\n') as out:
        for folder, dirs, names in os.walk(root):
            dirs[:] = sorted(d for d in dirs if d not in EXCLUDED and not d.startswith('build'))
            for name in sorted(names):
                path = Path(folder) / name
                if path.suffix.lower() not in EXTENSIONS:
                    continue
                rel = path.relative_to(root).as_posix()
                try:
                    with path.open(encoding='utf-8', errors='replace') as source:
                        files += 1
                        for line_number, line in enumerate(source, 1):
                            match = DECL.match(line)
                            kind = 'declaration'
                            if not match:
                                match = FUNCTION.match(line)
                                kind = 'function'
                            if not match:
                                match = INCLUDE.match(line)
                                kind = 'include'
                            if match:
                                record = {'name': match.group(1), 'kind': kind, 'file': rel, 'line': line_number}
                                out.write(json.dumps(record, ensure_ascii=False) + '\n')
                                symbols += 1
                                includes += kind == 'include'
                except OSError as exc:
                    print(f'Warning: {rel}: {exc}', file=sys.stderr)
    temp.replace(output)
    data = {'generated_utc': datetime.now(timezone.utc).isoformat(), 'files': files, 'entries': symbols,
            'includes': includes, 'note': 'Heuristic discovery index; use clangd for authoritative C++ symbol resolution.'}
    summary.write_text(json.dumps(data, indent=2), encoding='utf-8')
    print(json.dumps(data, indent=2))
    print(f'Index: {output}')

if __name__ == '__main__':
    main()
'@
Write-New (Join-Path $ai 'Build-CodeIndex.ps1') @'
[CmdletBinding()]
param(
    [string]$BuildDir = 'build/ai-index',
    [switch]$SkipConfigure,
    [switch]$SkipSymbols
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
Set-Location -LiteralPath $root
if (-not (Get-Command python -ErrorAction SilentlyContinue)) { throw 'Python is required for the lightweight symbol index.' }
if (-not $SkipSymbols) {
    & python (Join-Path $PSScriptRoot 'Index-Mirage.py') --root $root
    if ($LASTEXITCODE -ne 0) { throw 'Symbol indexing failed.' }
}
if ($SkipConfigure) { return }
if (-not (Get-Command cmake -ErrorAction SilentlyContinue)) { Write-Warning 'CMake not found; skipping compilation database.'; return }
if (-not (Get-Command ninja -ErrorAction SilentlyContinue)) { Write-Warning 'Ninja not found; skipping compilation database.'; return }
$resolvedBuild = Join-Path $root $BuildDir
Write-Host 'Configuring CMake compilation database (no source files changed)...'
# CMake generates compile_commands.json for Ninja and Makefiles generators.
# MSVC requires a developer environment; if unavailable, the index still works.
& cmake -S $root -B $resolvedBuild -G Ninja -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
if ($LASTEXITCODE -ne 0) {
    Write-Warning 'CMake configure failed. The lightweight symbol index remains available.'
    Write-Warning 'On Windows with MSVC, retry from an x86 Native Tools Developer PowerShell.'
    return
}
$db = Join-Path $resolvedBuild 'compile_commands.json'
if (Test-Path -LiteralPath $db) { Write-Host "clangd compilation database: $db" }
else { Write-Warning 'CMake did not produce compile_commands.json.' }
'@
Write-New (Join-Path $ai 'Find-Symbol.ps1') @'
param([Parameter(Mandatory=$true)][string]$Query, [int]$Limit=40)
$root = Split-Path -Parent $PSScriptRoot
& python (Join-Path $PSScriptRoot 'Index-Mirage.py') --root $root --query $Query --limit $Limit
'@
Write-New (Join-Path $ai 'clangd-guide.md') @'
# clangd and Mirage code navigation

## First run
1. Install clangd (LLVM) and ripgrep if missing. Check with `clangd --version` and `rg --version`.
2. Run `.ai/Build-CodeIndex.ps1 -SkipConfigure` to create a lightweight searchable index without building.
3. For accurate C++ navigation, open an **x86 Native Tools Developer PowerShell** (if using MSVC) and run `.ai/Build-CodeIndex.ps1`.
4. The compilation database is at `build/ai-index/compile_commands.json` when CMake configuration succeeds.
5. clangd uses `.clangd` to find this database. Re-run indexing after build configuration or source changes.

## Navigation
- `.ai/Find-Symbol.ps1 -Query VirtualAlloc` searches the local heuristic index.
- `rg -n 'VirtualAlloc|VirtualFree' src include` performs exact source search (adjust directories).
- `clangd --check=path/to/file.cpp --compile-commands-dir=build/ai-index` validates clangd's compile flags and diagnostics.
- OpenCode's LSP integration uses clangd for references, definitions, and diagnostics when available.

The JSONL index is an approximate symbol inventory, not a full C++ parser. It does not resolve overloaded functions, macros, or complex templates. Use clangd for semantic navigation.
'@
# Add navigation guidance to the agent without overwriting user-edited files.
Write-New (Join-Path $oc 'agents/navigator.md') @'
---
description: Read-only Mirage C++ symbol and dependency navigator
mode: subagent
permission:
  edit: deny
---
Find exact C++ definitions and references using clangd/LSP, ripgrep, and the
.ai/index/symbols.jsonl discovery index. Read .ai/clangd-guide.md first.
Return file paths, line numbers, and concise dependency relationships.
Treat regex-derived index entries as hints; verify actual declarations in source.
Do not edit source or claim inferred symbols are compiler-verified.
'@
Info 'clangd navigation setup written. Run .ai/Build-CodeIndex.ps1 to generate the index.'
