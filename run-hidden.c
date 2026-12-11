/*
 * run-hidden - run a Windows console program with a hidden console window.
 *
 * The command's stdout and stderr can be appended to a log file with
 * size-based rotation, and the command's exit code is forwarded to the
 * caller. Nothing beyond kernel32 and the C runtime is used.
 *
 * Build (LLVM-MinGW):  clang -std=c11 -Os -static -s run-hidden.c
 * Build (MSVC):        cl /O2 /MT run-hidden.c
 */

#ifndef _WIN32
#  error run-hidden targets Windows
#endif

#ifndef _WIN32_WINNT
#  define _WIN32_WINNT 0x0601  // NOLINT(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp)
#endif

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#define RH_VERSION        L"1.1.0"
#define RH_KEEP_DEFAULT   3u
#define RH_PUMP_BUF       32768u
#define RH_POLL_MS        20u
#define RH_DRAIN_GRACE_MS 2000u
#define RH_ROTATE_TRIES   3u

#define RH_EXIT_USAGE     2
#define RH_EXIT_INTERNAL  3

typedef struct {
    const wchar_t    *log;     /* borrowed from argv */
    unsigned long long limit;  /* rotate at this size, 0 = never */
    unsigned           keep;   /* rotated generations to keep */
    int                have_limit;
    int                have_keep;
    int                detach;
    int                job;
} options;

typedef struct {
    wchar_t          *path;    /* owned */
    HANDLE            h;
    unsigned long long size;   /* bytes written to the current file */
    unsigned long long limit;
    unsigned          keep;
    int               failed;  /* sticky: logging is broken, output dropped */
} logctx;

/* ------------------------------------------------------------------ */
/* text and error output */

/*
 * The console std handles of a private console we freed. Touching a handle
 * of a destroyed console - even a type query - gets the process terminated
 * with STATUS_CONTROL_C_EXIT, so after the drop these values must never be
 * passed to an API again.
 */
static int   console_dropped = 0;
static HANDLE freed_std[3];

static int is_freed_console_handle(HANDLE h)
{
    return console_dropped &&
        (h == freed_std[0] || h == freed_std[1] || h == freed_std[2]);
}

static void write_text(HANDLE h, const wchar_t *s)
{
    char *buf;
    int n;
    DWORD wrote = 0;

    if (h == NULL || h == INVALID_HANDLE_VALUE || s == NULL) return;
    if (is_freed_console_handle(h)) return;
    n = WideCharToMultiByte(CP_UTF8, 0, s, -1, NULL, 0, NULL, NULL);
    if (n <= 1) return;
    buf = (char *)malloc((size_t)n);
    if (buf == NULL) return;
    if (WideCharToMultiByte(CP_UTF8, 0, s, -1, buf, n, NULL, NULL) > 0)
        (void)WriteFile(h, buf, (DWORD)(n - 1), &wrote, NULL);
    free(buf);
}

static void errorf(const wchar_t *fmt, ...)
{
    wchar_t buf[1024];
    va_list ap;

    va_start(ap, fmt);
    if (vswprintf(buf, sizeof(buf) / sizeof(buf[0]), fmt, ap) < 0)
        buf[(sizeof(buf) / sizeof(buf[0])) - 1] = L'\0';
    va_end(ap);
    write_text(GetStdHandle(STD_ERROR_HANDLE), buf);
}

static void win32_error(const wchar_t *what)
{
    wchar_t sys[256];
    DWORD e = GetLastError();
    DWORD n;
    size_t len;

    n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS |
                           FORMAT_MESSAGE_MAX_WIDTH_MASK,
                       NULL, e, 0, sys, (DWORD)(sizeof(sys) / sizeof(sys[0])), NULL);
    if (n == 0) {
        errorf(L"run-hidden: %ls (win32 error %lu)\n", what, (unsigned long)e);
        return;
    }
    len = wcslen(sys);
    while (len > 0 && (sys[len - 1] == L' ' || sys[len - 1] == L'\r' ||
                       sys[len - 1] == L'\n' || sys[len - 1] == L'\t'))
        sys[--len] = L'\0';
    errorf(L"run-hidden: %ls: %ls (win32 error %lu)\n", what, sys, (unsigned long)e);
}

static void usage(HANDLE out)
{
    static const wchar_t *const lines[] = {
        L"Usage: run-hidden [options] [--] <command> [args...]\n",
        L"\n",
        L"Run <command> as a console program without a console window and wait\n",
        L"for it; run-hidden exits with the command's exit code. Everything\n",
        L"after the first non-option argument (or after --) is the command's\n",
        L"command line and is passed to it verbatim.\n",
        L"\n",
        L"Options:\n",
        L"  -l, --log <file>       append the command's stdout and stderr to\n",
        L"                         <file>\n",
        L"  -s, --log-size <size>  rotate <file> once it reaches <size> bytes;\n",
        L"                         the size takes an optional K, M or G suffix\n",
        L"                         (1024 based). 0 (the default) never rotates\n",
        L"  -k, --log-keep <n>     keep the newest n rotated files as <file>.1\n",
        L"                         up to <file>.n (default 3); 0 discards them\n",
        L"  -d, --detach           do not wait: exit as soon as <command> has\n",
        L"                         been started. Its output then goes straight\n",
        L"                         to <file>, so rotation applies at startup only\n",
        L"  -j, --job              tie the command's lifetime to run-hidden's:\n",
        L"                         terminate the command and everything it\n",
        L"                         started when run-hidden exits or is killed\n",
        L"                         (for example by Task Scheduler). Not with\n",
        L"                         --detach\n",
        L"  -h, --help             show this help\n",
        L"  -V, --version          show version\n",
        L"\n",
        L"The command's standard input is inherited when it is a pipe or a file\n",
        L"and reads NUL otherwise. Without --log the output is discarded. A log\n",
        L"write or rotation failure is reported on standard error, the command\n",
        L"keeps running with its output discarded, and run-hidden exits with\n",
        L"code 3. Usage errors exit with code 2.\n",
        NULL,
    };
    int i;

    for (i = 0; lines[i] != NULL; i++) write_text(out, lines[i]);
}

/* ------------------------------------------------------------------ */
/* allocation helpers */

static void *xmalloc(size_t n)
{
    void *p = malloc(n);

    if (p == NULL) {
        errorf(L"run-hidden: out of memory\n");
        ExitProcess(RH_EXIT_INTERNAL);
    }
    return p;
}

static void *xrealloc(void *p, size_t n)
{
    void *q = realloc(p, n);

    if (q == NULL) {
        errorf(L"run-hidden: out of memory\n");
        ExitProcess(RH_EXIT_INTERNAL);
    }
    return q;
}

static wchar_t *xwcsdup(const wchar_t *s)
{
    size_t n = wcslen(s) + 1;
    wchar_t *p = (wchar_t *)xmalloc(n * sizeof(wchar_t));

    memcpy(p, s, n * sizeof(wchar_t));
    return p;
}

/* ------------------------------------------------------------------ */
/* command line handling */

/*
 * Split a command line into arguments using the CommandLineToArgvW quoting
 * rules: spaces and tabs separate arguments outside double quotes, a double
 * quote toggles quoting, and backslashes are literal unless they precede a
 * double quote (2n backslashes + quote gives n backslashes and a quote
 * delimiter, 2n+1 gives n backslashes and a literal quote).
 *
 * *argv_out receives a NULL-terminated array of strings; *ends_out receives
 * for every argument the offset in cmd just past its last consumed
 * character. Free the result with free_cmdline() and free().
 */
static int split_cmdline(const wchar_t *cmd, wchar_t ***argv_out, size_t **ends_out)
{
    wchar_t **argv = NULL;
    size_t *ends = NULL;
    int argc = 0, cap = 0;
    const wchar_t *p = cmd;

    while (*p != L'\0') {
        wchar_t *buf, *o;
        int in_quotes = 0;

        while (*p == L' ' || *p == L'\t') p++;
        if (*p == L'\0') break;

        /* room for this argument and the NULL terminator */
        if (argc + 2 > cap) {
            cap = (cap == 0) ? 8 : cap * 2;
            argv = (wchar_t **)xrealloc((void *)argv, (size_t)cap * sizeof(*argv));
            ends = (size_t *)xrealloc(ends, (size_t)cap * sizeof(*ends));
        }

        buf = (wchar_t *)xmalloc((wcslen(p) + 1) * sizeof(wchar_t));
        o = buf;
        while (*p != L'\0' && (in_quotes || (*p != L' ' && *p != L'\t'))) {
            if (*p == L'\\') {
                size_t n = 0, k;

                while (p[n] == L'\\') n++;
                p += n;
                if (*p == L'"') {
                    for (k = 0; k < n / 2; k++) *o++ = L'\\';
                    if ((n & 1U) != 0) {
                        *o++ = L'"';   /* odd: the quote is literal */
                        p++;
                    }
                    continue;          /* even: leave the quote for below */
                }
                for (k = 0; k < n; k++) *o++ = L'\\';
                continue;
            }
            if (*p == L'"') {
                if (in_quotes && p[1] == L'"') {
                    *o++ = L'"';       /* "" inside quotes is a literal quote */
                    p += 2;
                } else {
                    in_quotes = !in_quotes;
                    p++;
                }
                continue;
            }
            *o++ = *p++;
        }
        *o = L'\0';
        ends[argc] = (size_t)(p - cmd);
        argv[argc++] = buf;
    }

    if (argv == NULL) {
        argv = (wchar_t **)xmalloc(sizeof(*argv));
        ends = (size_t *)xmalloc(sizeof(*ends));
    }
    argv[argc] = NULL;
    *argv_out = argv;
    *ends_out = ends;
    return argc;
}

static void free_cmdline(wchar_t **argv)
{
    wchar_t **p;

    if (argv == NULL) return;
    for (p = argv; *p != NULL; p++) free(*p);
    free((void *)argv);
}

/* ------------------------------------------------------------------ */
/* value parsing */

static int parse_size(const wchar_t *s, unsigned long long *out)
{
    unsigned long long v = 0, mult = 1;
    const wchar_t *p = s;
    int any = 0;

    while (*p >= L'0' && *p <= L'9') {
        unsigned digit = (unsigned)(*p - L'0');

        if (v > (0xFFFFFFFFFFFFFFFFULL - digit) / 10ULL) return 0;
        v = (v * 10ULL) + digit;
        p++;
        any = 1;
    }
    if (!any) return 0;
    if (*p != L'\0') {
        switch (*p++) {
        case L'k': case L'K': mult = 1024ULL; break;
        case L'm': case L'M': mult = 1024ULL * 1024ULL; break;
        case L'g': case L'G': mult = 1024ULL * 1024ULL * 1024ULL; break;
        default: return 0;
        }
        if (*p != L'\0') return 0;
        if (v > 0xFFFFFFFFFFFFFFFFULL / mult) return 0;
        v *= mult;
    }
    *out = v;
    return 1;
}

static int parse_uint(const wchar_t *s, unsigned *out)
{
    unsigned long long v = 0;
    const wchar_t *p = s;
    int any = 0;

    while (*p >= L'0' && *p <= L'9') {
        unsigned digit = (unsigned)(*p - L'0');

        if (v > (0xFFFFFFFFFFFFFFFFULL - digit) / 10ULL) return 0;
        v = (v * 10ULL) + digit;
        p++;
        any = 1;
    }
    if (!any || *p != L'\0' || v > 0xFFFFFFFFULL) return 0;
    *out = (unsigned)v;
    return 1;
}

/* ------------------------------------------------------------------ */
/* log file with size-based rotation */

/* Build "<path>.<n>" in a fresh allocation. */
static wchar_t *gen_path(const wchar_t *path, unsigned n)
{
    size_t len = wcslen(path);
    wchar_t *out = (wchar_t *)xmalloc((len + 16) * sizeof(wchar_t));
    wchar_t *o = out + len;
    unsigned digits[10];
    int nd = 0;

    memcpy(out, path, len * sizeof(wchar_t));
    *o++ = L'.';
    if (n == 0) {
        digits[nd++] = 0;
    } else {
        while (n > 0) {
            digits[nd++] = n % 10;
            n /= 10;
        }
    }
    while (nd > 0) *o++ = (wchar_t)(L'0' + digits[--nd]);
    *o = L'\0';
    return out;
}

/*
 * Shift <path> to <path>.1, <path>.1 to <path>.2 and so on, keeping at most
 * <keep> generations, then reopen <path> empty. With keep == 0 the old file
 * is simply discarded.
 */
static int log_rotate(logctx *lf)
{
    unsigned i;

    if (lf->h != INVALID_HANDLE_VALUE) {
        CloseHandle(lf->h);
        lf->h = INVALID_HANDLE_VALUE;
    }

    if (lf->keep == 0) {
        (void)DeleteFileW(lf->path);
    } else {
        for (i = lf->keep; i >= 1; i--) {
            wchar_t *src = (i == 1) ? lf->path : gen_path(lf->path, i - 1);
            wchar_t *dst = gen_path(lf->path, i);
            unsigned attempt;
            int ok = 1;

            if (GetFileAttributesW(src) != INVALID_FILE_ATTRIBUTES) {
                ok = 0;
                for (attempt = 0; attempt < RH_ROTATE_TRIES; attempt++) {
                    if (MoveFileExW(src, dst, MOVEFILE_REPLACE_EXISTING)) {
                        ok = 1;
                        break;
                    }
                    Sleep(25);   /* give a log reader a moment to let go */
                }
            }
            if (src != lf->path) free(src);
            free(dst);
            if (!ok) return 0;
        }
    }

    lf->h = CreateFileW(lf->path, GENERIC_WRITE,
                        FILE_SHARE_READ | FILE_SHARE_DELETE, NULL,
                        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (lf->h == INVALID_HANDLE_VALUE) return 0;
    lf->size = 0;
    return 1;
}

static int log_open(logctx *lf)
{
    LARGE_INTEGER zero;

    lf->h = CreateFileW(lf->path, GENERIC_WRITE,
                        FILE_SHARE_READ | FILE_SHARE_DELETE, NULL,
                        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (lf->h == INVALID_HANDLE_VALUE) return 0;

    {
        LARGE_INTEGER sz;

        if (!GetFileSizeEx(lf->h, &sz)) return 0;
        lf->size = (unsigned long long)sz.QuadPart;
    }

    if (lf->limit != 0 && lf->size >= lf->limit) return log_rotate(lf);

    zero.QuadPart = 0;
    return SetFilePointerEx(lf->h, zero, NULL, FILE_END) ? 1 : 0;
}

static void log_close(logctx *lf)
{
    if (lf->h != INVALID_HANDLE_VALUE) {
        CloseHandle(lf->h);
        lf->h = INVALID_HANDLE_VALUE;
    }
    free(lf->path);
    lf->path = NULL;
}

/*
 * Append data to the log, rotating first when the current file is full so
 * that no file ever grows past the limit (an individual write larger than
 * the limit is split across rotations).
 */
static int log_write(logctx *lf, const BYTE *data, DWORD len)
{
    while (len > 0) {
        DWORD chunk = len;
        DWORD wrote = 0;

        if (lf->limit != 0) {
            unsigned long long room =
                (lf->size < lf->limit) ? (lf->limit - lf->size) : 0;

            if (room == 0) {
                if (!log_rotate(lf)) return 0;
                room = lf->limit;
            }
            if ((unsigned long long)chunk > room) chunk = (DWORD)room;
        }
        if (!WriteFile(lf->h, data, chunk, &wrote, NULL) || wrote != chunk)
            return 0;
        lf->size += chunk;
        data += chunk;
        len -= chunk;
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* child process setup */

static HANDLE open_nul(DWORD access)
{
    SECURITY_ATTRIBUTES sa;

    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = TRUE;
    return CreateFileW(L"NUL", access, FILE_SHARE_READ | FILE_SHARE_WRITE,
                       &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
}

/*
 * What the command reads: inherit our standard input when it is a pipe or a
 * file so pipelines keep working, otherwise give it NUL so it never waits
 * for input it cannot see.
 */
static HANDLE child_stdin(void)
{
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE dup = INVALID_HANDLE_VALUE;

    if (in != NULL && in != INVALID_HANDLE_VALUE && !is_freed_console_handle(in)) {
        DWORD type = GetFileType(in);

        if ((type == FILE_TYPE_PIPE || type == FILE_TYPE_DISK) &&
            DuplicateHandle(GetCurrentProcess(), in, GetCurrentProcess(),
                            &dup, 0, TRUE, DUPLICATE_SAME_ACCESS))
            return dup;
    }
    return open_nul(GENERIC_READ);
}

/*
 * A job object with kill-on-close: when the last run-hidden handle to the
 * job goes away - normal exit, termination or crash - the operating system
 * terminates every process in the job.
 */
static HANDLE create_job(void)
{
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION info;
    HANDLE job = CreateJobObjectW(NULL, NULL);

    if (job == NULL) {
        win32_error(L"cannot create job object");
        return NULL;
    }
    ZeroMemory(&info, sizeof(info));
    info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation,
                                &info, sizeof(info))) {
        win32_error(L"cannot configure job object");
        CloseHandle(job);
        return NULL;
    }
    return job;
}

static int spawn_child(wchar_t *cmdline, HANDLE in_h, HANDLE out_h,
                       HANDLE err_h, HANDLE job, PROCESS_INFORMATION *pi)
{
    STARTUPINFOEXW si;
    SIZE_T attr_size = 0;
    HANDLE list[3];
    DWORD n = 0, i, flags;
    int ok;

    ZeroMemory(&si, sizeof(si));
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = in_h;
    si.StartupInfo.hStdOutput = out_h;
    si.StartupInfo.hStdError = err_h;

    /* Inherit exactly the standard handles and nothing else: without this
     * every inheritable handle run-hidden holds (its own redirected output,
     * for instance) would leak into the command and keep the caller's
     * pipes open for as long as the command lives. */
    list[n++] = in_h;
    list[n++] = out_h;
    if (err_h != out_h && err_h != in_h) list[n++] = err_h;

    (void)InitializeProcThreadAttributeList(NULL, 1, 0, &attr_size);
    si.lpAttributeList = (LPPROC_THREAD_ATTRIBUTE_LIST)xmalloc(attr_size);
    ok = InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &attr_size);
    if (ok)
        ok = UpdateProcThreadAttribute(si.lpAttributeList, 0,
                                       PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                       (void *)list, n * sizeof(HANDLE), NULL,
                                       NULL);
    if (!ok) {
        win32_error(L"cannot restrict handle inheritance");
        DeleteProcThreadAttributeList(si.lpAttributeList);
        free(si.lpAttributeList);
        return 0;
    }

    for (i = 0; i < n; i++) {
        if (list[i] == NULL || list[i] == INVALID_HANDLE_VALUE ||
            !SetHandleInformation(list[i], HANDLE_FLAG_INHERIT,
                                  HANDLE_FLAG_INHERIT)) {
            errorf(L"run-hidden: cannot make a standard handle inheritable\n");
            DeleteProcThreadAttributeList(si.lpAttributeList);
            free(si.lpAttributeList);
            return 0;
        }
    }

    flags = CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT;
    if (job != NULL) flags |= CREATE_SUSPENDED;

    ok = CreateProcessW(NULL, cmdline, NULL, NULL, TRUE, flags,
                        NULL, NULL, &si.StartupInfo, pi);
    DeleteProcThreadAttributeList(si.lpAttributeList);
    free(si.lpAttributeList);
    if (!ok) {
        win32_error(L"cannot start command");
        return 0;
    }
    if (job != NULL) {
        /* Assign while the command is still suspended so that no part of
         * it can start outside the job, then let it run. */
        if (!AssignProcessToJobObject(job, pi->hProcess)) {
            win32_error(L"cannot assign command to job object");
            (void)TerminateProcess(pi->hProcess, RH_EXIT_INTERNAL);
            CloseHandle(pi->hThread);
            CloseHandle(pi->hProcess);
            pi->hThread = NULL;
            pi->hProcess = NULL;
            return 0;
        }
        (void)ResumeThread(pi->hThread);
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* output pump */

/*
 * Copy the command's output into the log until the output pipe closes.
 * After the command itself has exited, keep draining until the pipe is
 * closed or nothing arrives for RH_DRAIN_GRACE_MS, so a command that
 * detaches background children with inherited handles cannot hold
 * run-hidden hostage.
 *
 * Returns the exit code to use.
 */
static int pump_output(HANDLE rd, HANDLE proc, logctx *lf)
{
    static BYTE buf[RH_PUMP_BUF];
    ULONGLONG last_data = GetTickCount64();
    int child_done = 0;
    int failed = 0;
    DWORD code = 0;

    for (;;) {
        DWORD avail = 0, got = 0, want;

        if (!PeekNamedPipe(rd, NULL, 0, NULL, &avail, NULL))
            break;   /* every writer closed the pipe */
        if (avail > 0) {
            want = (avail > (DWORD)sizeof(buf)) ? (DWORD)sizeof(buf) : avail;
            if (!ReadFile(rd, buf, want, &got, NULL) || got == 0) {
                failed = 1;
                win32_error(L"cannot read command output");
                break;
            }
            if (!lf->failed && !log_write(lf, buf, got)) {
                lf->failed = 1;
                win32_error(L"cannot write log file");
            }
            last_data = GetTickCount64();
            continue;
        }
        if (child_done) {
            if (GetTickCount64() - last_data >= RH_DRAIN_GRACE_MS) break;
            Sleep(RH_POLL_MS);
            continue;
        }
        if (WaitForSingleObject(proc, RH_POLL_MS) == WAIT_OBJECT_0) {
            child_done = 1;
            last_data = GetTickCount64();
        }
    }

    if (!GetExitCodeProcess(proc, &code)) code = (DWORD)RH_EXIT_INTERNAL;
    return (lf->failed || failed) ? RH_EXIT_INTERNAL : (int)code;
}

/* ------------------------------------------------------------------ */
/* main */

/*
 * Detach from a console window that exists only for run-hidden (launched by
 * double-clicking, a hidden script host or the task scheduler): nobody
 * needs to see it, and the earlier it goes the less of it is ever visible.
 * When the console is shared with the invoking shell it is kept so
 * diagnostics stay visible.
 */
static void drop_private_console(void)
{
    DWORD list[1];

    if (GetConsoleProcessList(list, 1) != 1) return;
    freed_std[0] = GetStdHandle(STD_INPUT_HANDLE);
    freed_std[1] = GetStdHandle(STD_OUTPUT_HANDLE);
    freed_std[2] = GetStdHandle(STD_ERROR_HANDLE);
    (void)FreeConsole();
    console_dropped = 1;
}

static int rh_main(void)
{
    const wchar_t *raw;
    wchar_t **argv = NULL;
    size_t *ends = NULL;
    wchar_t *cmdline = NULL;
    options opt;
    logctx lf;
    PROCESS_INFORMATION pi;
    HANDLE rd = INVALID_HANDLE_VALUE, wr = INVALID_HANDLE_VALUE;
    HANDLE in_h = INVALID_HANDLE_VALUE, nul_h = INVALID_HANDLE_VALUE;
    HANDLE job = NULL;
    int argc, i, cmd_index, rc = RH_EXIT_INTERNAL;
    DWORD code = 0;

    ZeroMemory(&opt, sizeof(opt));
    ZeroMemory(&lf, sizeof(lf));
    ZeroMemory(&pi, sizeof(pi));
    lf.h = INVALID_HANDLE_VALUE;
    opt.keep = RH_KEEP_DEFAULT;

    /* First thing: the window of a console made just for us is pure
     * overhead, and it can only be dismissed once the process runs. */
    drop_private_console();

    raw = GetCommandLineW();
    if (raw == NULL) raw = L"";
    argc = split_cmdline(raw, &argv, &ends);

    for (i = 1; i < argc; i++) {
        const wchar_t *a = argv[i];

        if (a[0] != L'-' || a[1] == L'\0') break;   /* the command starts here */
        if (wcscmp(a, L"--") == 0) {
            i++;
            break;
        }
        if (wcscmp(a, L"-h") == 0 || wcscmp(a, L"--help") == 0) {
            usage(GetStdHandle(STD_OUTPUT_HANDLE));
            rc = 0;
            goto done;
        }
        if (wcscmp(a, L"-V") == 0 || wcscmp(a, L"--version") == 0) {
            write_text(GetStdHandle(STD_OUTPUT_HANDLE), L"run-hidden " RH_VERSION L"\n");
            rc = 0;
            goto done;
        }
        if (wcscmp(a, L"-d") == 0 || wcscmp(a, L"--detach") == 0) {
            opt.detach = 1;
            continue;
        }
        if (wcscmp(a, L"-j") == 0 || wcscmp(a, L"--job") == 0) {
            opt.job = 1;
            continue;
        }
        if (wcscmp(a, L"-l") == 0 || wcscmp(a, L"--log") == 0) {
            if (i + 1 >= argc) {
                errorf(L"run-hidden: option '%ls' needs a file name\n", a);
                goto usage_fail;
            }
            opt.log = argv[++i];
            continue;
        }
        if (wcscmp(a, L"-s") == 0 || wcscmp(a, L"--log-size") == 0) {
            if (i + 1 >= argc) {
                errorf(L"run-hidden: option '%ls' needs a size\n", a);
                goto usage_fail;
            }
            if (!parse_size(argv[++i], &opt.limit)) {
                errorf(L"run-hidden: invalid size '%ls'\n", argv[i]);
                goto usage_fail;
            }
            opt.have_limit = 1;
            continue;
        }
        if (wcscmp(a, L"-k") == 0 || wcscmp(a, L"--log-keep") == 0) {
            if (i + 1 >= argc) {
                errorf(L"run-hidden: option '%ls' needs a count\n", a);
                goto usage_fail;
            }
            if (!parse_uint(argv[++i], &opt.keep)) {
                errorf(L"run-hidden: invalid count '%ls'\n", argv[i]);
                goto usage_fail;
            }
            opt.have_keep = 1;
            continue;
        }
        errorf(L"run-hidden: unknown option '%ls'\n", a);
        goto usage_fail;
    }

    if (opt.have_limit && opt.log == NULL) {
        errorf(L"run-hidden: --log-size requires --log\n");
        goto usage_fail;
    }
    if (opt.have_keep && !opt.have_limit) {
        errorf(L"run-hidden: --log-keep requires --log-size\n");
        goto usage_fail;
    }
    if (opt.job && opt.detach) {
        errorf(L"run-hidden: --job cannot be used with --detach\n");
        goto usage_fail;
    }
    cmd_index = i;
    if (cmd_index >= argc) {
        errorf(L"run-hidden: no command given\n");
        goto usage_fail;
    }

    /* The command is passed on verbatim so it sees exactly the command
     * line its caller produced. */
    {
        const wchar_t *tail = raw + ends[cmd_index - 1];

        while (*tail == L' ' || *tail == L'\t') tail++;
        cmdline = xwcsdup(tail);
    }

    if (opt.log != NULL) {
        lf.path = xwcsdup(opt.log);
        lf.limit = opt.limit;
        lf.keep = opt.keep;
        if (!log_open(&lf)) {
            win32_error(L"cannot open log file");
            goto done;
        }
    }

    in_h = child_stdin();

    if (opt.log == NULL) {
        nul_h = open_nul(GENERIC_WRITE);
        if (nul_h == INVALID_HANDLE_VALUE) {
            win32_error(L"cannot open NUL");
            goto done;
        }
    } else if (opt.detach) {
        if (!SetHandleInformation(lf.h, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT)) {
            win32_error(L"cannot make the log handle inheritable");
            goto done;
        }
    } else {
        if (!CreatePipe(&rd, &wr, NULL, RH_PUMP_BUF)) {
            win32_error(L"cannot create output pipe");
            goto done;
        }
        if (!SetHandleInformation(wr, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT)) {
            win32_error(L"cannot make the output pipe inheritable");
            goto done;
        }
    }

    if (opt.job) {
        job = create_job();
        if (job == NULL) goto done;
    }

    {
        HANDLE out_h, err_h;

        if (opt.log == NULL) {
            out_h = err_h = nul_h;
        } else if (opt.detach) {
            out_h = err_h = lf.h;
        } else {
            out_h = err_h = wr;
        }
        if (!spawn_child(cmdline, in_h, out_h, err_h, job, &pi)) goto done;
    }

    /* the child owns its copies of the inherited handles now */
    if (in_h != INVALID_HANDLE_VALUE) {
        CloseHandle(in_h);
        in_h = INVALID_HANDLE_VALUE;
    }
    if (wr != INVALID_HANDLE_VALUE) {
        CloseHandle(wr);
        wr = INVALID_HANDLE_VALUE;
    }
    if (nul_h != INVALID_HANDLE_VALUE) {
        CloseHandle(nul_h);
        nul_h = INVALID_HANDLE_VALUE;
    }

    if (opt.detach) {
        rc = 0;
    } else if (opt.log == NULL) {
        (void)WaitForSingleObject(pi.hProcess, INFINITE);
        if (!GetExitCodeProcess(pi.hProcess, &code))
            code = (DWORD)RH_EXIT_INTERNAL;
        rc = (int)code;
    } else {
        rc = pump_output(rd, pi.hProcess, &lf);
    }

done:
    if (wr != INVALID_HANDLE_VALUE) CloseHandle(wr);
    if (rd != INVALID_HANDLE_VALUE) CloseHandle(rd);
    if (in_h != INVALID_HANDLE_VALUE) CloseHandle(in_h);
    if (nul_h != INVALID_HANDLE_VALUE) CloseHandle(nul_h);
    if (pi.hThread != NULL) CloseHandle(pi.hThread);
    if (pi.hProcess != NULL) CloseHandle(pi.hProcess);
    log_close(&lf);
    free(cmdline);
    free(ends);
    free_cmdline(argv);
    if (job != NULL) CloseHandle(job);   /* kills whatever is left in it */
    return rc;

usage_fail:
    errorf(L"Try 'run-hidden --help' for more information.\n");
    rc = RH_EXIT_USAGE;
    goto done;
}

int main(void)
{
    return rh_main();
}
