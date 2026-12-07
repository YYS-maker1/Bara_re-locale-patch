/* JPTest.exe - verifies the shim takes effect, including the
 * "Documents folder contains non-CP932 characters" case. */
#include <windows.h>
#include <shlobj.h>
#include <stdio.h>
#include <string.h>

static void HexLine(FILE* f, const char* label, const char* s)
{
    fprintf(f, "%s = ", label);
    for (const unsigned char* p = (const unsigned char*)s; *p; p++)
        fprintf(f, "%02X ", *p);
    fprintf(f, "\n");
}

int main(void)
{
    FILE* f = fopen("_jp_test_result.txt", "w");
    if (!f) return 2;

    fprintf(f, "GetACP      = %u\n", GetACP());
    fprintf(f, "GetOEMCP    = %u\n", GetOEMCP());
    fprintf(f, "UserLCID    = 0x%04X\n", GetUserDefaultLCID());

    /* ---- 1. Japanese resource file, CP932 name ---------------------- */
    static const unsigned char sjis[] =
        { 0x83, 0x58, 0x83, 0x5E, 0x81, 0x5B, 0x83, 0x67, 0x30, 0x31, 0x00 };
    char path[128];
    sprintf(path, "dwq\\bg\\bg%s.dwq", (const char*)sjis);

    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL,
                           OPEN_EXISTING, 0, NULL);
    fprintf(f, "[1] CreateFileA(sjis res) = %p err=%lu\n", (void*)h, GetLastError());
    if (h != INVALID_HANDLE_VALUE) {
        char buf[9] = {0};
        DWORD rd = 0;
        ReadFile(h, buf, 8, &rd, NULL);
        fprintf(f, "    read %lu bytes head='%s'\n", rd, buf);
        CloseHandle(h);
    }

    char pat[128];
    sprintf(pat, "dwq\\bg\\bg%s*.dwq", (const char*)sjis);
    WIN32_FIND_DATAA fd;
    HANDLE fh = FindFirstFileA(pat, &fd);
    fprintf(f, "[2] FindFirstFileA = %s\n", fh == INVALID_HANDLE_VALUE ? "FAILED" : "OK");
    if (fh != INVALID_HANDLE_VALUE) FindClose(fh);

    /* ---- 2. Documents folder (may contain chinese chars) ------------ */
    LPITEMIDLIST pidl = NULL;
    char docs[MAX_PATH] = {0};
    if (SUCCEEDED(SHGetSpecialFolderLocation(NULL, CSIDL_PERSONAL, &pidl)) && pidl) {
        SHGetPathFromIDListA(pidl, docs);
        CoTaskMemFree(pidl);
    }
    HexLine(f, "[3] Documents(ansi)", docs);

    char dir[MAX_PATH * 2];
    sprintf(dir, "%s\\jpemu_probe", docs);
    BOOL mk = CreateDirectoryA(dir, NULL);
    fprintf(f, "[4] CreateDirectoryA(err=%lu) = %d\n", GetLastError(), mk);

    char file[MAX_PATH * 2];
    sprintf(file, "%s\\probe.txt", dir);
    HANDLE h2 = CreateFileA(file, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    fprintf(f, "[5] CreateFileA(docs,CREATE_ALWAYS) = %p err=%lu\n",
            (void*)h2, GetLastError());
    if (h2 != INVALID_HANDLE_VALUE) {
        DWORD wr = 0;
        WriteFile(h2, "ok", 2, &wr, NULL);
        CloseHandle(h2);
    }

    char back[MAX_PATH * 2];
    sprintf(back, "%s\\probe.txt", dir);
    HANDLE h3 = CreateFileA(back, GENERIC_READ, FILE_SHARE_READ, NULL,
                            OPEN_EXISTING, 0, NULL);
    fprintf(f, "[6] CreateFileA(docs,OPEN_EXISTING) = %p err=%lu\n",
            (void*)h3, GetLastError());
    if (h3 != INVALID_HANDLE_VALUE) CloseHandle(h3);

    fprintf(f, "    attrs(probe dir) = 0x%08lX\n", GetFileAttributesA(dir));

    fclose(f);
    return 0;
}
