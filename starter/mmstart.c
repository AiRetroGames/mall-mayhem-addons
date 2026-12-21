/* Mall Mayhem.exe: the double-click starter in the download (Nick 2026-12-21, replaces "Mall Mayhem.cmd", which
   players' antivirus was removing). Runs python\pythonw.exe launcher.py from its own folder, with no console window.
   Built by tools/release_build.py (mingw-w64 gcc + windres). */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wchar.h>

static void say(const wchar_t *msg) { MessageBoxW(NULL, msg, L"DR: Mall Mayhem", MB_OK | MB_ICONWARNING); }

int WINAPI wWinMain(HINSTANCE h, HINSTANCE p, PWSTR a, int n) {
    (void)h; (void)p; (void)a; (void)n;
    wchar_t dir[MAX_PATH], pyw[MAX_PATH + 40], scr[MAX_PATH + 40], cmd[2 * MAX_PATH + 100];
    DWORD len = GetModuleFileNameW(NULL, dir, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) { say(L"Can't find my own folder. Move the Mall Mayhem folder to a shorter path, like Documents."); return 1; }
    wchar_t *slash = wcsrchr(dir, L'\\');
    if (slash) *slash = 0;
    swprintf(pyw, MAX_PATH + 40, L"%ls\\python\\pythonw.exe", dir);
    swprintf(scr, MAX_PATH + 40, L"%ls\\launcher.py", dir);
    if (GetFileAttributesW(pyw) == INVALID_FILE_ATTRIBUTES || GetFileAttributesW(scr) == INVALID_FILE_ATTRIBUTES) {
        say(L"Mall Mayhem's files aren't next to this program.\n\n"
            L"Unzip the whole download first: right-click the zip, choose \"Extract All...\", "
            L"then open the Mall Mayhem folder and double-click Mall Mayhem.exe there.\n\n"
            L"If it's already unzipped and this still shows, your antivirus may have removed some files: "
            L"restore them from its quarantine, or unzip the download again.");
        return 1;
    }
    swprintf(cmd, 2 * MAX_PATH + 100, L"\"%ls\" \"%ls\"", pyw, scr);
    STARTUPINFOW si; PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof si); si.cb = sizeof si; ZeroMemory(&pi, sizeof pi);
    if (!CreateProcessW(pyw, cmd, NULL, NULL, FALSE, 0, NULL, dir, &si, &pi)) {
        say(L"Windows wouldn't start Mall Mayhem's Python (python\\pythonw.exe).\n\n"
            L"Your antivirus may be blocking it: allow the Mall Mayhem folder, then try again.");
        return 1;
    }
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return 0;
}
