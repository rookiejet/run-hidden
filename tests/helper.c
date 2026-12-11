/*
 * helper - test helper console program for the run-hidden test suite.
 *
 * Exercises what the launched command experiences: argument round-trips,
 * stdout/stderr capture, stdin, the console window handed to it, and
 * detached grandchildren that outlive it.
 */

#ifndef _WIN32
#  error helper targets Windows
#endif

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#ifdef _MSC_VER
#  pragma comment(lib, "user32.lib")
#endif

/* Write a wide string to a handle as UTF-8. */
static void wout(HANDLE h, const wchar_t *s)
{
    char *buf;
    int n;
    DWORD wrote = 0;

    if (h == NULL || h == INVALID_HANDLE_VALUE || s == NULL) return;
    n = WideCharToMultiByte(CP_UTF8, 0, s, -1, NULL, 0, NULL, NULL);
    if (n <= 1) return;
    buf = (char *)malloc((size_t)n);
    if (buf == NULL) return;
    if (WideCharToMultiByte(CP_UTF8, 0, s, -1, buf, n, NULL, NULL) > 0)
        (void)WriteFile(h, buf, (DWORD)(n - 1), &wrote, NULL);
    free(buf);
}

static unsigned long to_ulong(const wchar_t *s)
{
    return wcstoul(s, NULL, 10);
}

static int cmd_fill(HANDLE out, unsigned long count)
{
    char chunk[1024];
    DWORD wrote = 0;

    memset(chunk, 'x', sizeof(chunk));
    while (count > 0) {
        DWORD n = (count > sizeof(chunk)) ? (DWORD)sizeof(chunk) : (DWORD)count;

        if (!WriteFile(out, chunk, n, &wrote, NULL) || wrote != n) return 1;
        count -= n;
    }
    return 0;
}

static int cmd_lines(HANDLE out, unsigned long count, unsigned long len)
{
    char *line;
    DWORD wrote = 0;

    if (len == 0 || len > 1000000UL) return 1;
    line = (char *)malloc(len);
    if (line == NULL) return 1;
    memset(line, 'x', len - 1);
    line[len - 1] = '\n';
    while (count-- > 0) {
        if (!WriteFile(out, line, (DWORD)len, &wrote, NULL) || wrote != (DWORD)len) {
            free(line);
            return 1;
        }
    }
    free(line);
    return 0;
}

static int cmd_cat(HANDLE in, HANDLE out)
{
    char buf[4096];
    DWORD got = 0, wrote = 0;

    for (;;) {
        if (!ReadFile(in, buf, (DWORD)sizeof(buf), &got, NULL) || got == 0)
            return 0;
        if (!WriteFile(out, buf, got, &wrote, NULL) || wrote != got)
            return 1;
    }
}

static int cmd_console(HANDLE out)
{
    wchar_t msg[128];
    HWND hwnd = GetConsoleWindow();
    int visible = (hwnd != NULL) && IsWindowVisible(hwnd);

    if (swprintf(msg, sizeof(msg) / sizeof(msg[0]),
                 L"hwnd=%p visible=%d cp=%u\n", (void *)hwnd, visible,
                 (unsigned)GetConsoleCP()) < 0)
        return 1;
    wout(out, msg);
    return 0;
}

static int cmd_hold_write(HANDLE out, const wchar_t *path, unsigned long ms)
{
    HANDLE f;
    DWORD wrote = 0;

    Sleep(ms);
    f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                    FILE_ATTRIBUTE_NORMAL, NULL);
    if (f != INVALID_HANDLE_VALUE) {
        (void)WriteFile(f, "ok", 2, &wrote, NULL);
        CloseHandle(f);
    }
    wout(out, L"late\n");
    return 0;
}

/* Spawn ourselves detached but with our std handles inherited, so the
 * grandchild keeps the output pipe open after this process is gone. */
static int cmd_spawn_detached(HANDLE out, const wchar_t *sentinel,
                              unsigned long ms)
{
    wchar_t self[1024];
    wchar_t cl[2048];
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;

    if (GetModuleFileNameW(NULL, self, (DWORD)(sizeof(self) / sizeof(self[0]))) == 0)
        return 1;
    if (swprintf(cl, sizeof(cl) / sizeof(cl[0]),
                 L"\"%ls\" hold-write \"%ls\" %lu", self, sentinel, ms) < 0)
        return 1;

    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    ZeroMemory(&pi, sizeof(pi));

    if (!CreateProcessW(NULL, cl, NULL, NULL, TRUE, DETACHED_PROCESS,
                        NULL, NULL, &si, &pi))
        return 1;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    wout(out, L"spawned\n");
    return 0;
}

int wmain(int argc, wchar_t **argv)  // NOLINT(misc-use-internal-linkage)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    HANDLE err = GetStdHandle(STD_ERROR_HANDLE);
    const wchar_t *cmd;

    if (argc < 2) {
        wout(err, L"helper: missing command\n");
        return 10;
    }
    cmd = argv[1];

    if (wcscmp(cmd, L"print") == 0) {
        int i;

        for (i = 2; i < argc; i++) {
            wout(out, argv[i]);
            wout(out, L"\n");
        }
        return 0;
    }
    if (wcscmp(cmd, L"err") == 0) {
        int i;

        for (i = 2; i < argc; i++) {
            wout(err, argv[i]);
            wout(err, (i + 1 < argc) ? L" " : L"\n");
        }
        return 0;
    }
    if (wcscmp(cmd, L"both") == 0) {
        wout(out, L"to-stdout\n");
        wout(err, L"to-stderr\n");
        return 0;
    }
    if (wcscmp(cmd, L"exit") == 0) {
        return (argc > 2) ? (int)to_ulong(argv[2]) : 0;
    }
    if (wcscmp(cmd, L"fill") == 0) {
        return cmd_fill(out, (argc > 2) ? to_ulong(argv[2]) : 0);
    }
    if (wcscmp(cmd, L"lines") == 0) {
        return cmd_lines(out, (argc > 2) ? to_ulong(argv[2]) : 0,
                         (argc > 3) ? to_ulong(argv[3]) : 0);
    }
    if (wcscmp(cmd, L"console") == 0) {
        return cmd_console(out);
    }
    if (wcscmp(cmd, L"cat") == 0) {
        return cmd_cat(GetStdHandle(STD_INPUT_HANDLE), out);
    }
    if (wcscmp(cmd, L"hold") == 0) {
        Sleep((argc > 2) ? to_ulong(argv[2]) : 0);
        wout(out, L"held\n");
        return 0;
    }
    if (wcscmp(cmd, L"hold-write") == 0 && argc > 3) {
        return cmd_hold_write(out, argv[2], to_ulong(argv[3]));
    }
    if (wcscmp(cmd, L"spawn-detached") == 0 && argc > 3) {
        return cmd_spawn_detached(out, argv[2], to_ulong(argv[3]));
    }

    wout(err, L"helper: unknown command\n");
    return 10;
}
