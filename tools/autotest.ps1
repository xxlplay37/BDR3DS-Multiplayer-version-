# Scripted test run (dev builds): the game plays tools/tests/<name>.txt (or -Script text) itself, on game time,
# and saves its own screenshots. Nothing is typed into Azahar, so it works with the window in the background
# and is not disturbed by anyone using the PC. See src/platform/autotest.h for the commands.
#
#   pwsh -File tools/autotest.ps1 -Script "wait 1`nshot title" -Out build/at
#   pwsh -File tools/autotest.ps1 -Test intro -Out build/at
#
# Shots land in -Out as <name>.png (top screen over the bottom one). Only the Azahar started here is closed.
param(
    [string] $Test,
    [string] $Script,
    [string] $Out = "build/at",
    [string] $Rom = "br3ds.3dsx",
    [int] $Timeout = 180,
    [string] $Azahar = "$env:LOCALAPPDATA\Programs\azahar\azahar-windows-msvc-2127.1.1\azahar.exe"
)
$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot
if ($Test) { $Script = Get-Content -Raw (Join-Path $PSScriptRoot "tests\$Test.txt") }
if (-not $Script) { Write-Error "give -Test or -Script"; exit 1 }

$sd = Join-Path $env:APPDATA "Azahar\sdmc\br3ds"
New-Item -ItemType Directory -Force (Join-Path $sd "shots") | Out-Null
Remove-Item -Force -ErrorAction SilentlyContinue (Join-Path $sd "done.txt"), (Join-Path $sd "shots\*.bin")
Set-Content -NoNewline -Encoding ascii (Join-Path $sd "test.txt") ($Script -replace "`r", "")

$romPath = (Resolve-Path (Join-Path $root $Rom)).Path
$p = Start-Process $Azahar -ArgumentList "`"$romPath`"" -PassThru -WindowStyle Minimized
$t0 = Get-Date
try {
    while (-not (Test-Path (Join-Path $sd "done.txt"))) {
        if ($p.HasExited) { Write-Error "Azahar exited early"; break }
        if (((Get-Date) - $t0).TotalSeconds -gt $Timeout) { "timeout after $Timeout s"; break }
        Start-Sleep -Milliseconds 250
    }
    Start-Sleep -Milliseconds 300   # the last shot's file
} finally {
    # the script must never run again on a normal start
    Remove-Item -Force -ErrorAction SilentlyContinue (Join-Path $sd "test.txt")
    if (-not $p.HasExited) { Stop-Process -Id $p.Id -ErrorAction SilentlyContinue }
}
"ran in {0:N1} s" -f ((Get-Date) - $t0).TotalSeconds
& (Join-Path $root "tools\.venv\Scripts\python.exe") -I (Join-Path $PSScriptRoot "at_shots.py") (Join-Path $sd "shots") (Join-Path $root $Out)
