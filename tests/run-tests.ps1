#Requires -Version 5.1
# Test suite for run-hidden. Build first: mingw32-make all helper
# Run: powershell -NoProfile -File tests/run-tests.ps1

$ErrorActionPreference = 'Stop'

$here = $PSScriptRoot
$root = Split-Path -Parent $here
$rh = Join-Path $root 'run-hidden.exe'
$hp = Join-Path $here 'helper.exe'
$work = Join-Path $here 'out'

foreach ($p in $rh, $hp) {
    if (-not (Test-Path $p)) {
        Write-Host "missing $p - run 'mingw32-make all helper' first"
        exit 1
    }
}
if (Test-Path $work) { Remove-Item -Recurse -Force $work }
New-Item -ItemType Directory -Path $work | Out-Null

$script:pass = 0
$script:fail = 0

function Check([string]$name, [bool]$cond, [string]$detail = '') {
    if ($cond) { $script:pass++; Write-Host "PASS  $name" }
    else { $script:fail++; Write-Host "FAIL  $name  $detail" }
}

function Run-RH([string[]]$a) {
    # redirect to files so stderr text can be checked; relax the error
    # preference because Windows PowerShell promotes native stderr to
    # terminating errors under Stop
    $o = Join-Path $work '.rh-out.tmp'
    $e = Join-Path $work '.rh-err.tmp'
    Remove-Item $o, $e -ErrorAction SilentlyContinue
    $eap = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    & $rh @a 1> $o 2> $e
    $ErrorActionPreference = $eap
    $text = ''
    if (Test-Path $o) { $text += [IO.File]::ReadAllText($o) }
    if (Test-Path $e) { $text += [IO.File]::ReadAllText($e) }
    return @{ Exit = $LASTEXITCODE; Text = $text }
}

function Read-Log([string]$p) {
    return [IO.File]::ReadAllText($p, [Text.UTF8Encoding]::new($false))
}

function Write-Bytes([string]$p, [int]$count, [byte]$b) {
    $arr = [byte[]]::new($count)
    for ($i = 0; $i -lt $count; $i++) { $arr[$i] = $b }
    [IO.File]::WriteAllBytes($p, $arr)
}

# --- usage and information -------------------------------------------

$r = Run-RH @('--help')
Check 'help exits 0' ($r.Exit -eq 0) "exit=$($r.Exit)"
Check 'help shows usage' ($r.Text -match 'Usage: run-hidden')

$r = Run-RH @('--version')
Check 'version exits 0' ($r.Exit -eq 0) "exit=$($r.Exit)"
Check 'version shows number' ($r.Text -match 'run-hidden 1\.1\.0')

$r = Run-RH @()
Check 'no arguments exits 2' ($r.Exit -eq 2) "exit=$($r.Exit)"

$r = Run-RH @('--bogus', 'cmd')
Check 'unknown option exits 2' ($r.Exit -eq 2) "exit=$($r.Exit)"

$r = Run-RH @('-l')
Check 'missing option value exits 2' ($r.Exit -eq 2) "exit=$($r.Exit)"

$r = Run-RH @('-s', '10K')
Check '--log-size without --log exits 2' ($r.Exit -eq 2) "exit=$($r.Exit)"

$r = Run-RH @('-l', (Join-Path $work 'x.log'), '-k', '2', $hp, 'print', 'x')
Check '--log-keep without --log-size exits 2' ($r.Exit -eq 2) "exit=$($r.Exit)"

$r = Run-RH @('-s', '12q', '-l', (Join-Path $work 'x.log'), $hp, 'print', 'x')
Check 'invalid size exits 2' ($r.Exit -eq 2) "exit=$($r.Exit)"

$r = Run-RH @('no-such-app-xyz.exe')
Check 'missing program exits 3' ($r.Exit -eq 3) "exit=$($r.Exit)"

# --- running commands -------------------------------------------------

$r = Run-RH @($hp, 'exit', '42')
Check 'exit code is forwarded' ($r.Exit -eq 42) "exit=$($r.Exit)"

$r = Run-RH @('--', $hp, 'exit', '7')
Check 'exit code is forwarded after --' ($r.Exit -eq 7) "exit=$($r.Exit)"

$r = Run-RH @($hp, 'fill', '5000')
Check 'output without --log is discarded' ($r.Exit -eq 0) "exit=$($r.Exit) text=$($r.Text)"

$log = Join-Path $work 'capture.log'
$r = Run-RH @('-l', $log, $hp, 'both')
$t = Read-Log $log
Check 'log captures stdout' ($t -match 'to-stdout') "log=$t"
Check 'log captures stderr' ($t -match 'to-stderr') "log=$t"

# --- hidden console ---------------------------------------------------

$log = Join-Path $work 'console.log'
$r = Run-RH @('--log', $log, $hp, 'console')
$t = Read-Log $log
Check 'command runs with hidden console window' ($r.Exit -eq 0 -and $t -match 'visible=0') "exit=$($r.Exit) log=$t"

# --- argument round-trip ---------------------------------------------

$log = Join-Path $work 'args.log'
# unicode samples built from code points so this file stays pure ASCII
$uniLong = 'h' + [char]0xE9 + 'llo ' + [char]0x65E5 + [char]0x672C + [char]0x8A9E
$uniShort = 'h' + [char]0xE9 + 'llo'
$args = @('plain', '', 'with space', 'trail\', 'quote"inside', 'back\slash', $uniLong)
$rhArgs = @('-l', $log, '--', $hp, 'print') + $args
$r = Run-RH $rhArgs
# the same arguments run directly, for comparison: whatever the shell hands
# to run-hidden must reach the command unchanged (PowerShell 5.1 loses
# embedded quotes itself, so compare against the direct run, not a literal)
$d = Join-Path $work 'args-direct.txt'
$eap = $ErrorActionPreference
$ErrorActionPreference = 'Continue'
[Console]::OutputEncoding = [Text.Encoding]::UTF8
& $hp 'print' @args 1> $d 2> $null
$ErrorActionPreference = $eap
$direct = (([IO.File]::ReadAllText($d) -split "\r?\n") -join '|').TrimEnd('|')
$logged = (((Read-Log $log) -split "\n") -join '|').TrimEnd('|')
Check 'arguments round-trip verbatim' ($r.Exit -eq 0 -and $direct -eq $logged) "exit=$($r.Exit) direct=[$direct] logged=[$logged]"

# program path containing spaces
$spdir = Join-Path $work 'space dir'
New-Item -ItemType Directory -Path $spdir | Out-Null
Copy-Item $hp (Join-Path $spdir 'helper copy.exe')
$log = Join-Path $work 'space.log'
$r = Run-RH @('-l', $log, (Join-Path $spdir 'helper copy.exe'), 'print', 'ok')
Check 'program path with spaces works' ($r.Exit -eq 0 -and (Read-Log $log) -eq "ok`n") "exit=$($r.Exit) log=[$(Read-Log $log)]"

# --- logging and rotation --------------------------------------------

$log = Join-Path $work 'big.log'
$r = Run-RH @('-l', $log, $hp, 'fill', '200000')
Check 'unlimited log keeps everything' ($r.Exit -eq 0 -and (Get-Item $log).Length -eq 200000) "exit=$($r.Exit) len=$((Get-Item $log).Length)"

# 30 lines of 102 bytes = 3060 bytes; limit 1024 keeps 2 generations
$log = Join-Path $work 'rot.log'
Remove-Item "$log*" -ErrorAction SilentlyContinue
$r = Run-RH @('-l', $log, '-s', '1024', '-k', '2', $hp, 'lines', '30', '102')
$expected = -join (1..30 | ForEach-Object { ('x' * 101) + "`n" })
$all = (Read-Log "$log.2") + (Read-Log "$log.1") + (Read-Log $log)
Check 'rotation keeps limit per file' ((Get-Item $log).Length -eq 1012 -and (Get-Item "$log.1").Length -eq 1024 -and (Get-Item "$log.2").Length -eq 1024) "sizes=$((Get-Item $log).Length),$((Get-Item "$log.1").Length),$((Get-Item "$log.2").Length)"
Check 'rotation preserves all content in order' ($all -eq $expected) 'content mismatch'
Check 'rotation keeps at most --log-keep files' (-not (Test-Path "$log.3")) 'third generation exists'

# keep 0 discards rotated files
$log = Join-Path $work 'rot0.log'
Remove-Item "$log*" -ErrorAction SilentlyContinue
$r = Run-RH @('--log', $log, '--log-size', '1024', '--log-keep', '0', $hp, 'lines', '30', '102')
Check 'keep 0 discards rotated files' ((Get-Item $log).Length -eq 1012 -and -not (Test-Path "$log.1")) "len=$((Get-Item $log).Length)"

# default keep is 3
$log = Join-Path $work 'rot3.log'
Remove-Item "$log*" -ErrorAction SilentlyContinue
$r = Run-RH @('-l', $log, '-s', '1024', $hp, 'lines', '100', '102')
$ok = (Get-Item $log).Length -eq 984
foreach ($i in 1..3) { $ok = $ok -and (Test-Path "$log.$i") -and (Get-Item "$log.$i").Length -eq 1024 }
Check 'default keep is 3' ($ok -and -not (Test-Path "$log.4")) "len=$((Get-Item $log).Length)"

# rotation at startup when the file is already over the limit
$log = Join-Path $work 'start.log'
Remove-Item "$log*" -ErrorAction SilentlyContinue
Write-Bytes $log 2000 0x41
$r = Run-RH @('-l', $log, '-s', '1024', '-k', '2', $hp, 'print', 'ok')
Check 'rotates at startup over the limit' ($r.Exit -eq 0 -and (Get-Item $log).Length -eq 3 -and (Get-Item "$log.1").Length -eq 2000) "exit=$($r.Exit) len=$((Get-Item $log).Length)"

# unicode path
$udirName = 't' + [char]0xEB + 'st-' + [char]0x30ED + [char]0x30B0
$udir = Join-Path $work $udirName
New-Item -ItemType Directory -Path $udir | Out-Null
$log = Join-Path $udir 'app.log'
$r = Run-RH @('-l', $log, $hp, 'print', $uniShort)
Check 'unicode log path and arguments work' ($r.Exit -eq 0 -and (Read-Log $log) -eq "$uniShort`n") "exit=$($r.Exit)"

# --- stdin ------------------------------------------------------------

$log = Join-Path $work 'stdin.log'
$eap = $ErrorActionPreference
$ErrorActionPreference = 'Continue'
'hello' | & $rh '-l' $log $hp 'cat' 1> $null 2> $null
$ErrorActionPreference = $eap
Check 'stdin is inherited from a pipe' ($LASTEXITCODE -eq 0 -and (Read-Log $log) -match 'hello') "exit=$LASTEXITCODE log=[$(Read-Log $log)]"

# --- detach mode ------------------------------------------------------

$sentinel = Join-Path $work 'detach.done'
$sw = [Diagnostics.Stopwatch]::StartNew()
$r = Run-RH @('--detach', $hp, 'hold-write', $sentinel, '1500')
$sw.Stop()
Check 'detach exits without waiting' ($r.Exit -eq 0 -and $sw.ElapsedMilliseconds -lt 800) "exit=$($r.Exit) ms=$($sw.ElapsedMilliseconds)"
Check 'detached command keeps running' (-not (Test-Path $sentinel)) 'sentinel appeared too early'
Start-Sleep -Milliseconds 2200
Check 'detached command finished' (Test-Path $sentinel) 'sentinel missing'

$log = Join-Path $work 'detach.log'
$r = Run-RH @('-d', '-l', $log, $hp, 'fill', '100')
Start-Sleep -Milliseconds 800
$dlen = if (Test-Path $log) { (Get-Item $log).Length } else { -1 }
Check 'detach with --log writes the file' ($r.Exit -eq 0 -and $dlen -eq 100) "exit=$($r.Exit) len=$dlen"

# --- output drain -----------------------------------------------------

# the command exits at once but a detached grandchild keeps the output
# pipe open and writes to it later
$log = Join-Path $work 'drain.log'
$sentinel = Join-Path $work 'drain.done'
$sw = [Diagnostics.Stopwatch]::StartNew()
$r = Run-RH @('-l', $log, $hp, 'spawn-detached', $sentinel, '1200')
$sw.Stop()
Check 'grandchild output is collected' ($r.Exit -eq 0 -and (Read-Log $log) -match 'late') "exit=$($r.Exit) log=[$(Read-Log $log)]"
Check 'grandchild does not hold run-hidden hostage' ($sw.ElapsedMilliseconds -lt 6000) "ms=$($sw.ElapsedMilliseconds)"
Start-Sleep -Milliseconds 1000
Check 'grandchild ran to completion' (Test-Path $sentinel) 'sentinel missing'

# --- job object -------------------------------------------------------

# with --job the command dies when run-hidden is terminated
$p = Start-Process -FilePath $rh -ArgumentList '--job', $hp, 'hold', '30000' -PassThru -WindowStyle Hidden
Start-Sleep -Milliseconds 1200
Check 'job: command is running under run-hidden' ($null -ne (Get-Process -Name helper -ErrorAction SilentlyContinue)) 'helper not running'
Stop-Process -Id $p.Id -Force
$gone = $false
foreach ($i in 1..30) {
    Start-Sleep -Milliseconds 100
    if (-not (Get-Process -Name helper -ErrorAction SilentlyContinue)) { $gone = $true; break }
}
Check 'job: killing run-hidden terminates the command' $gone 'helper survived'

# without --job the command outlives run-hidden
$p = Start-Process -FilePath $rh -ArgumentList $hp, 'hold', '30000' -PassThru -WindowStyle Hidden
Start-Sleep -Milliseconds 1200
Stop-Process -Id $p.Id -Force
Start-Sleep -Milliseconds 1500
$alive = Get-Process -Name helper -ErrorAction SilentlyContinue
Check 'command survives without --job' ($null -ne $alive) 'helper died unexpectedly'
if ($alive) { Stop-Process -Id $alive.Id -Force }

$r = Run-RH @('--job', '--detach', $hp, 'exit', '0')
Check '--job with --detach exits 2' ($r.Exit -eq 2) "exit=$($r.Exit)"

# --- summary ----------------------------------------------------------

Write-Host ''
Write-Host "passed: $script:pass  failed: $script:fail"
if ($script:fail -gt 0) { exit 1 }
exit 0
