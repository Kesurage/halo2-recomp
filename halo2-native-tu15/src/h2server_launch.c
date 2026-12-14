/* h2server.exe - the dedicated server: the tray, or this terminal with -cli (2026-12-08, tray default 2026-12-14).
 *
 * The game exe is a Windows (GUI) program in the player build: started from cmd or PowerShell with -cli it would
 * share the terminal with the shell, which goes straight back to its prompt and reads the same keys. This console
 * program is what the shell waits for: it starts halo2_recomp.exe -cli beside it, which takes this terminal
 * (H2_CLI_PARENT=1: AttachConsole to us), and returns its exit status when the server stops.
 *
 *   h2server              the server in the tray, like the Start menu's Halo 2 Recomp Server (user, 2026-12-14:
 *                         "it should only launch in command mode when launched with the --cli trigger", then "change that back to -cli")
 *   h2server -cli         the server in this terminal
 *   h2server <args>       passed on
 *
 * The same as the Linux server's program: plain "h2server" opens the tray and "h2server -cli" the terminal. Started
 * from Explorer, Windows gives this console program a window of its own: it is hidden at once for the tray start. */
#include <windows.h>
#include <stdio.h>
#include <wchar.h>

int wmain(int argc, wchar_t **argv)
{
    wchar_t exe[MAX_PATH], *sl, cmd[4096];
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    DWORD code = 1;
    int i;

    if (!GetModuleFileNameW(NULL, exe, MAX_PATH)) return 1;
    if ((sl = wcsrchr(exe, L'\\')) != NULL) sl[1] = 0;
    wcsncat(exe, L"halo2_recomp.exe", MAX_PATH - wcslen(exe) - 1);
    if (GetFileAttributesW(exe) == INVALID_FILE_ATTRIBUTES) {
        fwprintf(stderr, L"h2server: %ls not found (h2server.exe goes in the game's folder).\n", exe);
        return 1;
    }
    {   /* no -cli: the tray (halo2_recomp.exe -server, a GUI program of its own); this program ends at once */
        int cli = 0;
        for (i = 1; i < argc; i++)
            if (!_wcsicmp(argv[i], L"-cli")) cli = 1;
        if (!cli) {
            DWORD procs[2];
            HWND cw = GetConsoleWindow();
            /* the only process on this console: Windows made it for us (Explorer, a shortcut), so hide it */
            if (cw && GetConsoleProcessList(procs, 2) <= 1) ShowWindow(cw, SW_HIDE);
            SetEnvironmentVariableW(L"H2_CLI_PARENT", NULL);   /* the tray's own restart, not h2server's */
            swprintf(cmd, 4096, L"\"%ls\" -server", exe);
            for (i = 1; i < argc; i++) {
                /* other spellings would make the game take a terminal it has none of here */
                if (!_wcsicmp(argv[i], L"-server") || !_wcsicmp(argv[i], L"--cli") || !_wcsicmp(argv[i], L"/cli")) continue;
                wcsncat(cmd, L" \"", 4096 - wcslen(cmd) - 1);
                wcsncat(cmd, argv[i], 4096 - wcslen(cmd) - 1);
                wcsncat(cmd, L"\"", 4096 - wcslen(cmd) - 1);
            }
            memset(&si, 0, sizeof si);
            si.cb = sizeof si;
            if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, DETACHED_PROCESS, NULL, NULL, &si, &pi)) {
                fwprintf(stderr, L"h2server: cannot start %ls (error %lu)\n", exe, GetLastError());
                return 1;
            }
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            return 0;
        }
    }
    swprintf(cmd, 4096, L"\"%ls\" -server -cli", exe);   /* -server: <install>\\server, not the game's data */
    for (i = 1; i < argc; i++) {
        if (!_wcsicmp(argv[i], L"-cli") || !_wcsicmp(argv[i], L"--cli") || !_wcsicmp(argv[i], L"/cli") ||
            !_wcsicmp(argv[i], L"-server")) continue;
        wcsncat(cmd, L" \"", 4096 - wcslen(cmd) - 1);
        wcsncat(cmd, argv[i], 4096 - wcslen(cmd) - 1);
        wcsncat(cmd, L"\"", 4096 - wcslen(cmd) - 1);
    }
    SetEnvironmentVariableW(L"H2_CLI_PARENT", L"1");
    SetConsoleCtrlHandler(NULL, TRUE);     /* Ctrl+C is the server's to handle (it stops cleanly); we wait */
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;     /* the terminal (or a pipe) as its stdin/stdout, GUI build too */
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    /* Restart (the web page's button, the console's "restart"): the server leaves serverestart.flag and ends;
     * start it again here, in this terminal (h2_server_ui.inc ui_restart) */
    {
        wchar_t flag[MAX_PATH];
        wcsncpy(flag, exe, MAX_PATH - 1);
        flag[MAX_PATH - 1] = 0;
        if ((sl = wcsrchr(flag, L'\\')) != NULL) sl[1] = 0;
        wcsncat(flag, L"server\\restart.flag", MAX_PATH - wcslen(flag) - 1);
        DeleteFileW(flag);
        for (;;) {
            if (!CreateProcessW(exe, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) {
                fwprintf(stderr, L"h2server: cannot start %ls (error %lu)\n", exe, GetLastError());
                return 1;
            }
            CloseHandle(pi.hThread);
            WaitForSingleObject(pi.hProcess, INFINITE);
            GetExitCodeProcess(pi.hProcess, &code);
            CloseHandle(pi.hProcess);
            if (!DeleteFileW(flag)) break;     /* no flag: it stopped for good */
            fwprintf(stdout, L"h2server: starting the server again\n");
            fflush(stdout);
        }
    }
    return (int)code;
}
