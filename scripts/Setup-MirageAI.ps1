
#Requires -Version 5.1
<#
.SYNOPSIS
    Configure a local AI development environment for Mirage.

.EXAMPLE
    .\Setup-MirageAI.ps1 -ProjectPath "C:\Projects\mirage"

.EXAMPLE
    .\Setup-MirageAI.ps1 -ProjectPath "C:\Projects\mirage" -SkipPull

.NOTES
    Target: Windows 11, AMD RX 9070 XT, 32 GB RAM
    Runtime: Ollama with experimental Vulkan support
    Model: qwen2.5-coder:14b
#>

param(
    [Parameter(Mandatory = $true)]
    [string]$ProjectPath,

    [string]$BaseModel = "qwen2.5-coder:14b",

    [string]$AgentName = "mirage-dev",

    [ValidateRange(4096, 131072)]
    [int]$ContextSize = 16384,

    [switch]$SkipPull,

    [switch]$SkipModelCreate
)

$ErrorActionPreference = "Stop"

function Write-Step {
    param([string]$Message)
    Write-Host "`n[Mirage AI] $Message" -ForegroundColor Cyan
}

function Write-Ok {
    param([string]$Message)
    Write-Host "[OK] $Message" -ForegroundColor Green
}

function Write-Warn {
    param([string]$Message)
    Write-Host "[WARN] $Message" -ForegroundColor Yellow
}

function Assert-Command {
    param([string]$Name)

    $cmd = Get-Command $Name -ErrorAction SilentlyContinue

    if (-not $cmd) {
        throw "Required command not found: $Name"
    }

    Write-Ok "$Name found"
}

function New-FileIfMissing {
    param(
        [string]$Path,
        [string]$Content
    )

    if (-not (Test-Path -LiteralPath $Path)) {
        [System.IO.File]::WriteAllText(
                $Path,
                $Content,
                [System.Text.UTF8Encoding]::new($false)
        )
        Write-Ok "Created $Path"
    }
    else {
        Write-Warn "Preserving existing file: $Path"
    }
}

# ---------------------------------------------------------
# 1. Validate environment
# ---------------------------------------------------------

Write-Step "Checking development environment"

Assert-Command "ollama"
Assert-Command "git"
Assert-Command "cmake"

foreach ($tool in @("ninja", "python", "uv", "cl")) {
    if (Get-Command $tool -ErrorAction SilentlyContinue) {
        Write-Ok "$tool available"
    }
    else {
        Write-Warn "$tool not found in PATH"
    }
}

$ProjectPath = [System.IO.Path]::GetFullPath($ProjectPath)

if (-not (Test-Path -LiteralPath $ProjectPath -PathType Container)) {
    throw "Project directory does not exist: $ProjectPath"
}

if (-not (Test-Path -LiteralPath (Join-Path $ProjectPath ".git"))) {
    Write-Warn "No .git directory found. Confirm this is the Mirage repository."
}

# ---------------------------------------------------------
# 2. Configure Ollama
# ---------------------------------------------------------

Write-Step "Configuring Ollama environment"

$settings = @{
    OLLAMA_VULKAN            = "1"
    OLLAMA_FLASH_ATTENTION   = "1"
    OLLAMA_KV_CACHE_TYPE     = "q8_0"
    OLLAMA_NUM_PARALLEL      = "1"
    OLLAMA_MAX_LOADED_MODELS = "1"
    OLLAMA_CONTEXT_LENGTH    = "$ContextSize"
}

foreach ($entry in $settings.GetEnumerator()) {
    [Environment]::SetEnvironmentVariable(
            $entry.Key,
            $entry.Value,
            "User"
    )

    [Environment]::SetEnvironmentVariable(
            $entry.Key,
            $entry.Value,
            "Process"
    )

    Write-Ok "$($entry.Key)=$($entry.Value)"
}

Write-Warn "Restart Ollama after setup to apply persistent settings."
Write-Warn "Vulkan acceleration is experimental; verify actual GPU usage."

# ---------------------------------------------------------
# 3. Create agent configuration
# ---------------------------------------------------------

Write-Step "Creating Mirage agent configuration"

$AIPath = Join-Path $ProjectPath ".ai"
$ConfigPath = Join-Path $AIPath "config"

New-Item -ItemType Directory -Force -Path $ConfigPath |
        Out-Null

$ModelfilePath = Join-Path $ConfigPath "Modelfile"

$Modelfile = @"
FROM $BaseModel

PARAMETER temperature 0.1
PARAMETER top_p 0.9
PARAMETER num_ctx $ContextSize
PARAMETER num_predict 4096

SYSTEM """
You are Mirage's local C++ development agent.

PROJECT:
Mirage is a Windows x86 Unreal Engine 3 mod loader
for Mirror's Edge (2008).

RELEASE TARGET:
v0.1.0-alpha.1

CORE RULES:
- Read AGENTS.md before modifying source.
- Read .ai/handoff.md and .ai/tasks.md.
- Inspect git status before editing.
- Work on one atomic task at a time.
- Prefer minimal, targeted patches.
- Preserve existing architecture and APIs.
- Never invent UE3 offsets, symbols, or ABI details.
- Never fabricate test results.
- Verify modifications with builds and tests.
- Record progress after each task.
- Never discard unrelated user changes.
- Never publish or push without authorization.

TECHNICAL PRIORITIES:
1. Loader stability and safe initialization.
2. 32-bit virtual address-space management.
3. Hook and resource lifecycle correctness.
4. Mod discovery and dependency resolution.
5. TOML manifest validation.
6. .miragemod package parsing and LZ4.
7. Lua scripting and Unreal Engine integration.
8. ImGui and DirectX 9 diagnostics.
9. CMake, CPM.cmake, and x86 builds.
10. Alpha release preparation.

CONTEXT MANAGEMENT:
- Read only relevant source files.
- Avoid unnecessary repository-wide dumps.
- Save checkpoints after every atomic task.
- Resume from persistent state after interruption.
- Keep handoff files concise and accurate.

Always prioritize correctness, stability,
and recoverability over feature expansion.
"""
"@

New-FileIfMissing $ModelfilePath $Modelfile

# ---------------------------------------------------------
# 4. Initialize persistent agent memory
# ---------------------------------------------------------

Write-Step "Initializing persistent project memory"

New-FileIfMissing (Join-Path $AIPath "state.md") @"
# Mirage AI State

Release: v0.1.0-alpha.1
Status: NOT READY
Last verified checkpoint: None

## Current Milestone
Initial repository audit

## Completed Milestones
None

## Validation
Not yet executed
"@

New-FileIfMissing (Join-Path $AIPath "tasks.md") @"
# Mirage Alpha Tasks

Statuses: PENDING, IN_PROGRESS, BLOCKED, COMPLETED, FAILED

## TASK-001 — Repository Audit
Priority: P0
Status: PENDING

Goal:
Inspect the repository, identify modules and release blockers.

Acceptance:
- Architecture identified
- Build targets identified
- Critical issues documented
- Follow-up tasks created

Validation:
Review findings against actual source files.
"@

New-FileIfMissing (Join-Path $AIPath "decisions.md") @"
# Mirage Engineering Decisions

Record significant architectural decisions here.

For each decision include:
- Date
- Decision
- Rationale
- Alternatives considered
- Affected modules
"@

New-FileIfMissing (Join-Path $AIPath "issues.md") @"
# Mirage Known Issues

Severity:
- P0: Release blocker
- P1: Critical
- P2: Important
- P3: Optional

No issues audited yet.
"@

New-FileIfMissing (Join-Path $AIPath "handoff.md") @"
# Mirage Agent Handoff

Release: v0.1.0-alpha.1

## Current Task
ID: TASK-001
Status: PENDING
Goal: Initial repository audit

## Completed
None

## Files Modified
Agent configuration and tracking files only.

## Validation
Not yet executed.

## Blockers
None recorded.

## Next Action
1. Read AGENTS.md.
2. Inspect git status.
3. Inspect repository structure.
4. Identify loader modules and build targets.
5. Create prioritized atomic release tasks.
"@

# ---------------------------------------------------------
# 5. Create AGENTS.md
# ---------------------------------------------------------

Write-Step "Creating agent instructions"

$AgentsPath = Join-Path $ProjectPath "AGENTS.md"

$AgentsContent = @'
# Mirage AI Development Instructions

This repository contains Mirage, a C++ Unreal Engine 3
mod loader for Mirror's Edge (2008).

## Mandatory Startup

Before editing source code:

1. Read `.ai/state.md`.
2. Read `.ai/handoff.md`.
3. Read `.ai/tasks.md`.
4. Inspect `git status` and relevant diffs.
5. Reconcile interrupted work.
6. Resume the highest-priority unblocked task.

## Development Rules

- Work on one atomic task at a time.
- Inspect relevant source before editing.
- Avoid unrelated refactors.
- Preserve public APIs where possible.
- Never invent game offsets or ABI details.
- Run appropriate builds and tests.
- Record real validation results.
- Never overwrite unrelated user changes.
- Never push or publish without permission.

## Checkpoint Protocol

After every completed task:

1. Verify the implementation.
2. Record tests and results.
3. Update `.ai/tasks.md`.
4. Update `.ai/state.md`.
5. Update `.ai/handoff.md`.
6. Record blockers and decisions.

Do not mark unverified tasks completed.

## Context Recovery

If interrupted, inspect the working tree before resuming.

Never assume the previous agent finished an in-progress task.

Do not restart completed work without a concrete reason.

## Release Target

v0.1.0-alpha.1

Prioritize:
- Stable x86 loader initialization
- Memory and virtual address-space management
- Safe hooks and cleanup
- Reliable mod loading
- Package and manifest validation
- Testing and release documentation
'@

New-FileIfMissing $AgentsPath $AgentsContent

# ---------------------------------------------------------
# 6. Download model
# ---------------------------------------------------------

if (-not $SkipPull) {
    Write-Step "Downloading model: $BaseModel"

    & ollama pull $BaseModel

    if ($LASTEXITCODE -ne 0) {
        throw "Model download failed."
    }
}

# ---------------------------------------------------------
# 7. Create custom model
# ---------------------------------------------------------

if (-not $SkipModelCreate) {
    Write-Step "Creating custom agent: $AgentName"

    & ollama create $AgentName -f $ModelfilePath

    if ($LASTEXITCODE -ne 0) {
        throw "Custom model creation failed."
    }
}

# ---------------------------------------------------------
# 8. Create launcher
# ---------------------------------------------------------

Write-Step "Creating agent launcher"

$LauncherPath = Join-Path $AIPath "Start-MirageAI.ps1"

$Launcher = @'
param(
    [string]$AgentName = "mirage-dev"
)

$ErrorActionPreference = "Stop"

$ProjectRoot = Split-Path -Parent $PSScriptRoot
Set-Location $ProjectRoot

Write-Host "Mirage Local AI" -ForegroundColor Cyan
Write-Host "Project: $ProjectRoot"
Write-Host "Agent: $AgentName"

Write-Host ""
Write-Host "Checking Ollama..." -ForegroundColor Cyan

& ollama ps

Write-Host ""
Write-Host "Starting model..." -ForegroundColor Cyan

& ollama run $AgentName
'@

New-FileIfMissing $LauncherPath $Launcher

# ---------------------------------------------------------
# 9. Final report
# ---------------------------------------------------------

Write-Step "Setup complete"

Write-Host ""
Write-Host "Project: $ProjectPath"
Write-Host "Agent: $AgentName"
Write-Host "Base model: $BaseModel"
Write-Host "Context: $ContextSize"
Write-Host "Configuration: $ModelfilePath"
Write-Host "Memory directory: $AIPath"

Write-Host ""
Write-Host "Next steps:" -ForegroundColor Yellow
Write-Host "1. Restart Ollama to apply GPU settings."
Write-Host "2. Run: ollama ps"
Write-Host "3. Start the agent with:"
Write-Host "   & '$LauncherPath'"

Write-Host ""
Write-Warn "The Ollama CLI is a chat interface, not an autonomous coding agent."
Write-Warn "Use OpenCode, Aider, or another tool-enabled agent for file edits and builds."
Write-Warn "Confirm GPU acceleration before increasing context size."
