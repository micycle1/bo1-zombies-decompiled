<#
.SYNOPSIS
  Keep one headless game running and send it console commands, instead of starting the game for every check.

.DESCRIPTION
  start   launches the build through tools\headless.ps1 (private desktop, same safety checks) from a run folder of its own,
          so build\Release\BO1Zombies.exe can be rebuilt meanwhile. Returns when the map is up.
  send    runs console commands in order, waits until they are done, and prints the log lines they caused.
          Besides console commands: 'wait <ms>' and 'shot <name>' (jpeg from the back buffer; its path is printed).
          A command after 'devmap x' waits for the map, and one after 'bo1_menusweep x' waits for the sweep.
  status  is it running?
  stop    quits the game and prints the harness's result.
  The game quits by itself after -IdleSec without commands. C++ changes need stop, build, start.
  Exit codes: 0 done; 1 the game is not running, or ended during the commands (its crash report is printed); 2 timed out.

.EXAMPLE
  powershell -NoProfile -ExecutionPolicy Bypass -File tools\live.ps1 start
.EXAMPLE
  powershell -NoProfile -ExecutionPolicy Bypass -File tools\live.ps1 send "toggleMenu" "openmenu bo1_mod_options" "wait 500" "shot page"
#>
param(
    [Parameter(Mandatory = $true, Position = 0)][ValidateSet('start', 'send', 'status', 'stop')][string]$Action,
    [Parameter(Position = 1, ValueFromRemainingArguments = $true)][string[]]$Lines = @(),
    # start: the level to load ('frontend' = main menu)
    [string]$Map = 'zombie_pentagon',
    # start: more + commands for the exe, e.g. "+set developer 1"
    [string]$Extra = '',
    # start: quit after this long without commands
    [int]$IdleSec = 900,
    # the session's run folder; use another one for a second session
    [string]$RunDir = 'build\run\live',
    # send: give up waiting after this long. start: the same for the map load
    [int]$WaitSec = 90,
    # send: print at most the last this many log lines
    [int]$MaxLines = 60,
    # send: print every log line (default: the last -MaxLines, without the 'dvar set' lines)
    [switch]$Raw
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$H = [IO.Path]::GetFullPath($(if ([IO.Path]::IsPathRooted($RunDir)) { $RunDir } else { Join-Path $repo $RunDir })).TrimEnd('\')
$live = Join-Path $H 'main\live'
$report = Join-Path $live 'harness.txt'     # headless.ps1's output
$pidFile = Join-Path $live 'harness.pid'    # headless.ps1's process
$gameArg = [regex]::Match($Extra, '(?i)\+set\s+fs_game\s+"?([^\s"]+)')
$logDirFile = Join-Path $live 'logdir.txt'  # the log is under fs_game's folder

function Test-Running {
    if (-not (Test-Path $pidFile)) { return $false }
    $p = Get-Process -Id ([int](Get-Content $pidFile)) -ErrorAction SilentlyContinue
    return [bool]($p -and $p.ProcessName -eq 'powershell')
}
function Get-LogPath { Join-Path (Join-Path $H (Get-Content $logDirFile)) 'console_mp.log' }
# text the game appended to its log after byte $from (the game keeps the file open)
function Read-LogFrom([long]$from) {
    $log = Get-LogPath
    if (-not (Test-Path $log)) { return '' }
    $f = [IO.File]::Open($log, 'Open', 'Read', 'ReadWrite, Delete')
    try {
        [void]$f.Seek($from, 'Begin')
        return (New-Object IO.StreamReader($f, [Text.Encoding]::Default)).ReadToEnd()
    } finally { $f.Dispose() }
}
function Get-LogLength {
    $log = Get-LogPath
    if (-not (Test-Path $log)) { return 0 }
    $f = [IO.File]::Open($log, 'Open', 'Read', 'ReadWrite, Delete')
    try { return $f.Length } finally { $f.Dispose() }
}
function Show-Result {
    if (-not (Test-Path $report)) { return }
    $on = $false
    foreach ($l in Get-Content $report) {
        if ($l -match '^=== log') { $on = $false }
        if ($l -match '^(=== result|=== Application Error|REFUSED)') { $on = $true }
        if ($on -and $l) { $l }
    }
}
# runs one batch; returns the exit code, writes the log lines to the output through $script:out
function Invoke-Batch([string[]]$batch, [int]$sec) {
    $id = [guid]::NewGuid().ToString('N').Substring(0, 8)
    $from = Get-LogLength
    $tmp = Join-Path $live 'commands.tmp'
    [IO.File]::WriteAllText($tmp, "#$id`n" + ($batch -join "`n") + "`n", [Text.Encoding]::Default)
    Move-Item $tmp (Join-Path $live 'commands.txt') -Force
    $sw = [Diagnostics.Stopwatch]::StartNew()
    $code = 2
    while ($sw.Elapsed.TotalSeconds -lt $sec) {
        $alive = Test-Running     # before the read: a last line written just before the exit still counts
        $text = Read-LogFrom $from
        if ($text.Contains("bo1_live: done $id")) { $code = 0; break }
        if (-not $alive) { $code = 1; break }
        Start-Sleep -Milliseconds 50
    }
    $script:out = @()
    $on = $false
    foreach ($l in $text -split "`r?`n") {
        if ($l -eq "bo1_live: done $id") { break }
        if ($on -and $l -and ($Raw -or $l -notmatch '^\s+dvar set ')) { $script:out += $l }
        if ($l -eq "bo1_live: begin $id") { $on = $true }
    }
    $script:seconds = $sw.Elapsed.TotalSeconds
    return $code
}

switch ($Action) {
    'start' {
        if (Test-Running) { Write-Output "already running from $H (live.ps1 stop ends it)"; exit 0 }
        New-Item -ItemType Directory -Force $live | Out-Null
        Get-ChildItem $live -File | Remove-Item -Force
        Set-Content $logDirFile $(if ($gameArg.Success) { $gameArg.Groups[1].Value } else { 'main' })
        $log = Get-LogPath
        if (Test-Path $log) { Remove-Item $log -Force }     # logfile 2 appends
        $level = if ($Map -eq 'frontend') { '+map frontend' } else { "+devmap $Map" }
        $commands = "$Extra $level".Trim().Replace('"', '\"')
        $a = "-NoProfile -ExecutionPolicy Bypass -File `"$PSScriptRoot\headless.ps1`" -Zombies -Client -RunDir `"$H`" -LiveIdleSec $IdleSec -TimeoutSec 86400 -TailLines 0 -Commands `"$commands`""
        $p = Start-Process powershell -ArgumentList $a -WindowStyle Hidden -PassThru -RedirectStandardOutput $report -RedirectStandardError (Join-Path $live 'harness-err.txt')
        Set-Content $pidFile $p.Id
        $code = Invoke-Batch @() $WaitSec
        if ($code -eq 0) { Write-Output ("ready: {0} after {1:N0} s, run folder {2}" -f $Map, $seconds, $H) }
        elseif ($code -eq 1) { Write-Output 'the game ended while starting:'; Show-Result; Get-Content (Join-Path $live 'harness-err.txt') }
        else { Write-Output "not ready after $WaitSec s; still loading? 'live.ps1 send' waits for it, 'live.ps1 stop' ends it" }
        exit $code
    }
    'send' {
        if (-not (Test-Running)) { Write-Output "not running (live.ps1 start)"; Show-Result; exit 1 }
        if (-not $Lines.Count) { Write-Output 'nothing to send'; exit 0 }
        $code = Invoke-Batch $Lines $WaitSec
        if (-not $Raw -and $out.Count -gt $MaxLines) {
            Write-Output "... $($out.Count - $MaxLines) earlier lines left out (-Raw shows all): $(Get-LogPath)"
            $out = $out | Select-Object -Last $MaxLines
        }
        $out
        foreach ($l in $Lines) {
            if ($l -match '^shot (\S+)') {
                $shot = Join-Path $H "$(Get-Content $logDirFile)\screenshots\$($Matches[1]).jpg"
                Write-Output $(if (Test-Path $shot) { "screenshot: $shot" } else { "screenshot missing: $shot" })
            }
        }
        if ($code -eq 1) { Write-Output 'THE GAME ENDED:'; Show-Result }
        elseif ($code -eq 2) { Write-Output "TIMED OUT after $WaitSec s; the game is still running" }
        else { Write-Output ("done in {0:N1} s" -f $seconds) }
        exit $code
    }
    'status' {
        if (Test-Running) { Write-Output "running from $H"; exit 0 }
        Write-Output 'not running'; Show-Result; exit 1
    }
    'stop' {
        if (-not (Test-Running)) { Write-Output 'not running'; exit 0 }
        [void](Invoke-Batch @('quit') 30)
        $sw = [Diagnostics.Stopwatch]::StartNew()
        while ((Test-Running) -and $sw.Elapsed.TotalSeconds -lt 30) { Start-Sleep -Milliseconds 100 }
        if (Test-Running) {
            # hung: end this session's game (by its full path); the harness then reports and exits
            Write-Output 'the game did not quit; ending it'
            Get-Process BO1Zombies -ErrorAction SilentlyContinue | Where-Object { $_.Path -ieq (Join-Path $H 'BO1Zombies.exe') } | Stop-Process -Force
            Start-Sleep -Seconds 2
        }
        Show-Result
        exit 0
    }
}
