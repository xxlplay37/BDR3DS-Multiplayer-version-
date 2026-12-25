# Launch a .3dsx/.cia/.app in Azahar, wait, capture the Azahar window, optionally send keys, close.
# Usage: pwsh tools/azahar_shot.ps1 -Rom hm3ds.3dsx -Out docs/evidence/x.png [-Seconds 8] [-Keys "m"] [-Keep]
#
# Capture uses PrintWindow, so it records Azahar even if another window is in front.
# Keys are sent ONLY after verifying Azahar is the foreground window; otherwise they are
# skipped (never typed into some other app). Azahar default map: START = M, A = A, B = S.
# '{x,y,ms}' presses the stylus (left mouse) on the bottom screen at 3DS coordinates x,y (320x240)
# for ms milliseconds; only while Azahar is the foreground window.
param(
    [Parameter(Mandatory)] [string] $Rom,
    [Parameter(Mandatory)] [string] $Out,
    [int] $Seconds = 8,
    [switch] $Keep,
    [string] $Keys,
    [string] $OutAfter,
    [string] $Azahar = "$env:LOCALAPPDATA\Programs\azahar\azahar-windows-msvc-2127.1.1\azahar.exe"
)
Add-Type -AssemblyName System.Drawing
Add-Type @"
using System; using System.Runtime.InteropServices;
public class AzWin {
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out R r);
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
  [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int cmd);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr hdc, uint flags);
  [DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint flags, UIntPtr extra);
  [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] public static extern void mouse_event(uint flags, int dx, int dy, uint data, UIntPtr extra);
  [StructLayout(LayoutKind.Sequential)] public struct R { public int L, T, Ri, B; }
}
"@ -ErrorAction SilentlyContinue
[AzWin]::SetProcessDPIAware() | Out-Null

function Get-Shot($hwnd, $path) {
    $r = New-Object AzWin+R
    [AzWin]::GetWindowRect($hwnd, [ref]$r) | Out-Null
    $bmp = New-Object System.Drawing.Bitmap ($r.Ri - $r.L), ($r.B - $r.T)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $hdc = $g.GetHdc()
    $ok = [AzWin]::PrintWindow($hwnd, $hdc, 2)   # PW_RENDERFULLCONTENT
    $g.ReleaseHdc($hdc)
    New-Item -ItemType Directory -Force (Split-Path $path) | Out-Null
    $bmp.Save($path)
    return $ok
}

# Where the bottom screen sits in the window (window-relative pixels): found from a capture, since the
# layout scales with the window. Azahar's default layout: the top screen (400x240) over the bottom
# (320x240), scaled to fit between the menu bar and the status bar, centred horizontally. The menu bar
# and status bar are grey; the emulation area's letterbox is pure black.
function Get-BottomRect($hwnd) {
    $tmp = Join-Path $env:TEMP "azahar_layout.png"
    Get-Shot $hwnd $tmp | Out-Null
    $bmp = New-Object System.Drawing.Bitmap $tmp
    $W = $bmp.Width; $H = $bmp.Height
    $isBlack = { param($x, $y) $c = $bmp.GetPixel($x, $y); ($c.R + $c.G + $c.B) -lt 6 }
    $top = -1
    for ($y = 40; $y -lt $H / 2; $y++) { if (& $isBlack 15 $y) { $top = $y; break } }
    # from the bottom: the border rows, the status bar (grey), then the emulation area (black)
    $bot = -1; $seenGrey = $false
    for ($y = $H - 1; $y -gt $H / 2; $y--) {
        $b = & $isBlack 30 $y
        if (-not $b) { $seenGrey = $true } elseif ($seenGrey) { $bot = $y + 1; break }
    }
    $bmp.Dispose()
    if ($top -lt 0 -or $bot -lt 0) { return $null }
    $scale = [Math]::Min(($bot - $top) / 480.0, $W / 400.0)
    $x0 = $W / 2.0 - 160 * $scale
    $y0 = $top + (($bot - $top) - 480 * $scale) / 2.0 + 240 * $scale
    return @($x0, $y0, $scale)
}

# Before every input: Azahar must still be in front, or the input would go to another window. Brings it back
# quietly (no minimise), and skips the input if that fails.
$script:skipped = 0
function Ensure-Front($hwnd) {
    if ([AzWin]::GetForegroundWindow() -eq $hwnd) { return $true }
    [AzWin]::SetForegroundWindow($hwnd) | Out-Null
    Start-Sleep -Milliseconds 200
    if ([AzWin]::GetForegroundWindow() -eq $hwnd) { return $true }
    $script:skipped++
    return $false
}

function Focus-Window($hwnd) {
    # Try a plain SetForegroundWindow first; fall back to minimise + restore. (No ALT trick:
    # ALT would open Azahar's menu bar and swallow the next keypress.)
    [AzWin]::SetForegroundWindow($hwnd) | Out-Null
    Start-Sleep -Milliseconds 300
    if ([AzWin]::GetForegroundWindow() -ne $hwnd) {
        [AzWin]::ShowWindow($hwnd, 6) | Out-Null       # SW_MINIMIZE
        Start-Sleep -Milliseconds 300
        [AzWin]::ShowWindow($hwnd, 9) | Out-Null       # SW_RESTORE
        [AzWin]::SetForegroundWindow($hwnd) | Out-Null
    }
    Start-Sleep -Milliseconds 500
    return ([AzWin]::GetForegroundWindow() -eq $hwnd)
}

Get-Process azahar -ErrorAction SilentlyContinue | Stop-Process
$romPath = (Resolve-Path $Rom).Path
$p = Start-Process $Azahar -ArgumentList "`"$romPath`"" -PassThru
Start-Sleep -Seconds $Seconds
$p.Refresh()
if ($p.HasExited) { Write-Error "Azahar exited early (code $($p.ExitCode))"; exit 1 }
$hwnd = $p.MainWindowHandle
$ok = Get-Shot $hwnd $Out
"title: $($p.MainWindowTitle)  saved: $Out  (PrintWindow ok: $ok)"

if ($Keys) {
    if (Focus-Window $hwnd) {
        # Hold each key ~200 ms: the emulated HID samples once per frame, so a SendKeys tap can be missed.
        # '.' waits one second; '#' saves an extra shot (<OutAfter>_<n>.png) at that point.
        # '(ab)' holds the keys inside together (chord).
        $shotN = 0
        $bottomRect = $null
        $chord = $null
        $touch = $null
        foreach ($ch in $Keys.ToUpper().ToCharArray()) {
            if ($ch -eq '{') { $touch = ""; continue }
            if ($ch -eq '}') {
                $v = $touch.Split(',') | ForEach-Object { [int]$_ }
                $touch = $null
                if (-not (Ensure-Front $hwnd)) { "touch skipped: Azahar not in front"; continue }
                $r = New-Object AzWin+R
                [AzWin]::GetWindowRect($hwnd, [ref]$r) | Out-Null
                $W = $r.Ri - $r.L; $H = $r.B - $r.T
                if (-not $bottomRect) { $bottomRect = Get-BottomRect $hwnd }
                if ($bottomRect) {
                    $sx = [int]($r.L + $bottomRect[0] + $v[0] * $bottomRect[2])
                    $sy = [int]($r.T + $bottomRect[1] + $v[1] * $bottomRect[2])
                } else {
                    # fallback, the default window: x 33.6..66.4 %, y 52.7..93.7 %
                    $sx = [int]($r.L + (0.336 + $v[0] / 320.0 * 0.328) * $W)
                    $sy = [int]($r.T + (0.527 + $v[1] / 240.0 * 0.410) * $H)
                }
                [AzWin]::SetCursorPos($sx, $sy) | Out-Null
                Start-Sleep -Milliseconds 60
                [AzWin]::mouse_event(0x0002, 0, 0, 0, [UIntPtr]::Zero)   # left down
                Start-Sleep -Milliseconds $v[2]
                [AzWin]::mouse_event(0x0004, 0, 0, 0, [UIntPtr]::Zero)   # left up
                Start-Sleep -Milliseconds 200
                continue
            }
            if ($null -ne $touch) { $touch += $ch; continue }
            if ($ch -eq '(') { $chord = @(); continue }
            if ($ch -eq ')') {
                if (-not (Ensure-Front $hwnd)) { "chord skipped: Azahar not in front"; $chord = $null; continue }
                foreach ($c in $chord) { [AzWin]::keybd_event([byte][char]$c, 0, 0, [UIntPtr]::Zero); Start-Sleep -Milliseconds 30 }
                Start-Sleep -Milliseconds 250
                foreach ($c in $chord) { [AzWin]::keybd_event([byte][char]$c, 0, 2, [UIntPtr]::Zero) }
                Start-Sleep -Milliseconds 200
                $chord = $null
                continue
            }
            if ($null -ne $chord) { $chord += $ch; continue }
            if ($ch -eq '.') { Start-Sleep -Seconds 1; continue }
            if ($ch -eq '#') {
                $shotN++
                if ($OutAfter) { $pth = [IO.Path]::ChangeExtension($OutAfter, $null).TrimEnd('.') + "_$shotN.png"; $null = Get-Shot $hwnd $pth; "shot $shotN -> $pth" }
                continue
            }
            $vk = [byte][char]$ch
            if (-not (Ensure-Front $hwnd)) { "key '$ch' skipped: Azahar not in front"; continue }
            [AzWin]::keybd_event($vk, 0, 0, [UIntPtr]::Zero)
            Start-Sleep -Milliseconds 200
            [AzWin]::keybd_event($vk, 0, 2, [UIntPtr]::Zero)
            Start-Sleep -Milliseconds 200
        }
        Start-Sleep -Seconds 3
        $p.Refresh()
        "title after keys '$Keys': $($p.MainWindowTitle)"
        if ($OutAfter) { $ok2 = Get-Shot $hwnd $OutAfter; "after-keys shot: $OutAfter (ok: $ok2, inputs skipped: $script:skipped)" }
    } else {
        "keys NOT sent: could not bring Azahar to the foreground"
    }
}
if (-not $Keep) { Stop-Process -Id $p.Id -ErrorAction SilentlyContinue }
