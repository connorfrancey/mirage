
# Configure Mirage's compilation database using x86 MSVC.

$BuildDir = Join-Path $ProjectRoot "build\ai-index"

$VsWhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"

if (-not (Test-Path $VsWhere)) {
    throw "Visual Studio vswhere.exe was not found."
}

$VSPath = & $VsWhere -latest -products * `
    -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
    -property installationPath

if (-not $VSPath) {
    throw "Visual Studio C++ build tools were not found."
}

$VcVars = Join-Path $VSPath "VC\Auxiliary\Build\vcvarsall.bat"

if (-not (Test-Path $VcVars)) {
    throw "vcvarsall.bat was not found."
}

# Import the x86 MSVC environment into PowerShell.
$EnvironmentLines = & cmd.exe /c "`"$VcVars`" x86 >nul && set"

if ($LASTEXITCODE -ne 0) {
    throw "Failed to initialize the x86 MSVC environment."
}

foreach ($line in $EnvironmentLines) {
    if ($line -match '^([^=]+)=(.*)$') {
        [Environment]::SetEnvironmentVariable(
                $Matches[1],
                $Matches[2],
                "Process"
        )
    }
}

# Verify that the selected compiler targets x86.
$CompilerPath = (Get-Command cl.exe -ErrorAction Stop).Source

if ($CompilerPath -notmatch '\\bin\\Host[^\\]+\\x86\\cl\.exe$') {
    throw "Expected an x86-targeting MSVC compiler, got: $CompilerPath"
}

# Never reuse a build directory configured for another generator.
$CachePath = Join-Path $BuildDir "CMakeCache.txt"

if (Test-Path $CachePath) {
    throw @"
The indexing build directory already contains a CMake cache.

Inspect or remove this dedicated indexing directory before retrying:
$BuildDir

Do not remove Mirage's main build directory.
"@
}

cmake -S $ProjectRoot -B $BuildDir `
    -G Ninja `
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON

if ($LASTEXITCODE -ne 0) {
    throw "Mirage x86 CMake configuration failed."
}

$CompileCommands = Join-Path $BuildDir "compile_commands.json"

if (-not (Test-Path $CompileCommands)) {
    throw "CMake did not generate compile_commands.json."
}

Write-Host "Mirage x86 compilation database generated successfully."
