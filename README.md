# run-hidden

Run a Windows console program with a hidden console window. The program's
stdout and stderr can be appended to a log file with size-based rotation,
and its exit code is forwarded to the caller.

One C file, no dependencies beyond kernel32 and the C runtime, no threads,
and a single 32 KiB buffer (committed on demand) for output capture.

    Usage: run-hidden [options] [--] <command> [args...]

## Options

    -l, --log <file>       append the command's stdout and stderr to <file>
    -s, --log-size <size>  rotate <file> once it reaches <size> bytes; the
                           size takes an optional K, M or G suffix
                           (1024 based). 0 (the default) never rotates
    -k, --log-keep <n>     keep the newest n rotated files as <file>.1 up to
                           <file>.n (default 3); 0 discards them
    -d, --detach           do not wait: exit as soon as <command> has been
                           started. Its output then goes straight to <file>,
                           so rotation applies at startup only
    -j, --job              tie the command's lifetime to run-hidden's:
                           terminate the command and everything it started
                           when run-hidden exits or is killed (for example
                           by Task Scheduler). Not with --detach
    -h, --help             show this help
    -V, --version          show version

Everything after the first non-option argument (or after `--`) is the
command line of the program to run and is passed to it verbatim, so the
command sees exactly the arguments its caller produced. A program path
containing spaces works when quoted as usual. No quoting or escaping is
ever applied or rewritten by run-hidden.

## Behavior

- The command is created with `CREATE_NO_WINDOW`: console programs run on
  a console that never shows a window. GUI programs are unaffected.
- run-hidden waits for the command (and for any output its descendants
  still write), then exits with the command's exit code.
- With `--log`, stdout and stderr are merged into the log in the order the
  command writes them. Without `--log`, the output is discarded.
- The command's standard input is inherited when it is a pipe or a file
  (so pipelines work), and reads NUL otherwise.
- Only the three standard handles are inherited by the command, never
  run-hidden's own redirected handles, so the caller's pipes close when
  run-hidden exits.
- When a console window was created only for run-hidden itself (double
  click, hidden script host, task scheduler), it is dropped as soon as
  run-hidden starts, before anything else runs. With an invoking console
  it is kept for diagnostics.
- With `-j`/`--job`, the command and every process it started live only as
  long as run-hidden: they run in a Windows job object with kill-on-close,
  so terminating run-hidden (a Task Scheduler stop, a kill, a crash)
  terminates them, and nothing survives run-hidden's own exit. If the host
  forbids job assignment (a pre-Windows-8 process already inside a job),
  run-hidden reports the problem and exits 3 rather than running unbound.
- After the command exits, output is drained until the pipe closes. A
  descendant that outlives the command and keeps the output open cannot
  hold run-hidden hostage: if nothing arrives for 2 seconds, run-hidden
  exits.

## Log rotation

Rotation is by size and counted in whole files. Writes are split at the
rotation boundary, so no log file ever grows past `--log-size`. When the
current file is full it becomes `<file>.1`, the old `<file>.1` becomes
`<file>.2`, and so on; at most `--log-keep` generations are kept and older
ones are discarded. A log that already exceeds the size is rotated before
the command starts. In `--detach` mode the command writes to the file
directly and rotation applies at startup only.

If the log cannot be written or rotated, run-hidden reports the problem on
standard error, keeps the command running with its output discarded, and
exits with code 3.

## Exit codes

    command's exit code   success
    2                     usage error (bad or missing options)
    3                     run-hidden error: command could not be started,
                          or the log could not be written or rotated

## Examples

    run-hidden --log C:\logs\backup.log --log-size 10M --log-keep 5 ^
        robocopy.exe C:\data \\nas\backup /MIR

    echo hi | run-hidden -l pipe.log findstr.exe hi

    run-hidden --detach updater.exe /quiet

    run-hidden --job --log C:\logs\updater.log updater.exe /quiet

## Building

LLVM-MinGW (clang + lld):

    mingw32-make            build run-hidden.exe
    mingw32-make helper     build the test helper
    mingw32-make check      build and run the test suite
    mingw32-make analyze    clang --analyze + clang-tidy
    mingw32-make clean

or directly:

    clang -std=c11 -Os -static -s run-hidden.c

MSVC (also via build-msvc.cmd, which locates vcvars64.bat itself):

    cl /O2 /MT /std:c11 run-hidden.c

The resulting binary depends only on Windows system DLLs. The default
build uses the static C runtime (`-static` / `/MT`).

## Static analysis

    mingw32-make analyze

runs the clang static analyzer and clang-tidy with the checks configured
in .clang-tidy. Both are clean on the shipped sources.

## Tests

    mingw32-make check

builds `run-hidden.exe` and `tests/helper.exe` and runs
`tests/run-tests.ps1` (Windows PowerShell 5.1 or later, no modules
required). The suite covers exit codes, usage errors, output capture,
argument round-trips, hidden-console behavior, stdin handling, rotation
counts and boundaries, startup rotation, detach mode, output draining when
a detached grandchild outlives the command, and job-object lifetime tying
(killing run-hidden terminates the command). The helper program exercises
what a launched command experiences; it is not installed.

## Requirements

Windows Vista or later. No runtime dependencies beyond the OS and the C
runtime of the toolchain used to build it.

## License

CC0 1.0 Universal. To the extent possible under law, all copyright and
related rights to this work have been waived worldwide; see LICENSE for
the full dedication, which includes a public license fallback should any
part of the waiver be held invalid.
