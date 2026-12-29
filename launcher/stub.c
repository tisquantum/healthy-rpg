/* HealthyRPG-Launcher.exe of the release: runs the launcher (launcher/start.py) with the folder's own Python.

   python\python.exe -m launcher <the arguments given to this program>, with this exe's folder as the first import
   path (python\python314._pth). The working directory stays the caller's, so relative file arguments work.

   Without arguments it opens the window and is done. With arguments (--prepare, --play, --selftest) it hands its own
   output handles on, waits and returns the exit code, which is what RecompLauncher reads. No console window appears
   either way. The child belongs to a job object that ends with this process: cancelling the setup by ending this
   program must not leave a compiler running. */
#include <windows.h>
#include <wchar.h>

#define PATH_CHARS 4096
#define COMMAND_CHARS 32767

static int fail(void)
{
    MessageBoxW(NULL, L"A file of the launcher is missing. Unpack the whole release into a folder and start it from "
                      L"there.", L"Healthy RPG Adventure", MB_OK | MB_ICONERROR);
    return 1;
}

/* The command line after the program name, which is quoted or ends at the first space. */
static const wchar_t *arguments(void)
{
    const wchar_t *p = GetCommandLineW();
    if (*p == L'"') {
        for (p++; *p && *p != L'"'; p++) {}
        if (*p) p++;
    } else {
        while (*p && *p != L' ' && *p != L'\t') p++;
    }
    while (*p == L' ' || *p == L'\t') p++;
    return p;
}

int WINAPI WinMain(HINSTANCE instance, HINSTANCE previous, LPSTR command_line, int show)
{
    static wchar_t folder[PATH_CHARS], python[PATH_CHARS], command[COMMAND_CHARS];
    DWORD n = GetModuleFileNameW(NULL, folder, PATH_CHARS), code = 1;
    const wchar_t *args = arguments();
    STARTUPINFOW si = { sizeof si };
    PROCESS_INFORMATION pi;
    (void)instance; (void)previous; (void)command_line; (void)show;
    if (n == 0 || n >= PATH_CHARS) return fail();
    while (n > 0 && folder[n - 1] != L'\\') n--;
    folder[n > 0 ? n - 1 : 0] = 0;
    if (swprintf(python, PATH_CHARS, L"%ls\\python\\python.exe", folder) < 0 ||
        GetFileAttributesW(python) == INVALID_FILE_ATTRIBUTES) return fail();
    if (swprintf(command, COMMAND_CHARS, L"\"%ls\" -m launcher %ls", python, args) < 0) return fail();
    if (!*args) {
        if (!CreateProcessW(python, command, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) return fail();
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return 0;
    }
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    HANDLE all[] = { si.hStdInput, si.hStdOutput, si.hStdError };
    for (int i = 0; i < 3; i++)
        if (all[i] && all[i] != INVALID_HANDLE_VALUE) SetHandleInformation(all[i], HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    HANDLE job = CreateJobObjectW(NULL, NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit = { .BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE };
    if (job) SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limit, sizeof limit);
    if (!CreateProcessW(python, command, NULL, NULL, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED, NULL, NULL, &si, &pi))
        return fail();
    if (job) AssignProcessToJobObject(job, pi.hProcess);
    AllowSetForegroundWindow(pi.dwProcessId);   /* the game it starts may come to the front */
    ResumeThread(pi.hThread);
    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return (int)code;
}
