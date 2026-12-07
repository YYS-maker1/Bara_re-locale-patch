/* JPShim.dll - per-process Japanese (CP932) locale emulation for 32-bit games.
 *
 * Injected into the game process before its main thread runs. It patches the
 * main module's import table so that:
 *   - CP_ACP / CP_OEMCP / CP_THREAD_ACP behave as 932
 *   - the default LCID behaves as 0x0411 (ja-JP)
 *   - all ANSI file/path/text APIs are routed through their W counterparts
 *
 * Paths are decoded as CP932 first (Japanese game data). If the call fails,
 * the same bytes are retried as CP936 (the real system code page) so that
 * folders such as C:\Users\x\OneDrive\文档 keep working.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <malloc.h>
#include <string.h>
#include <wchar.h>

#define JP_CP    932
#define SYS_CP   936
#define JP_LCID  0x0411u
#define PCH_CAP  2048

/* ------------------------------------------------------------------ */
/* conversion helpers                                                  */
/* ------------------------------------------------------------------ */

/* Wide variants: a[] = CP932 reading, b[] = CP936 reading.
   returns 0 = undecodable, 1 = only one available (a is valid), 2 = both. */
static int Conv2(LPCSTR s, WCHAR* a, WCHAR* b, int cap)
{
    if (!s) return 0;
    int okA = MultiByteToWideChar(JP_CP, 0, s, -1, a, cap) > 0;
    int okB = MultiByteToWideChar(SYS_CP, 0, s, -1, b, cap) > 0;
    if (okA) return okB ? 2 : 1;
    if (okB) { lstrcpynW(a, b, cap); return 1; }
    return 0;
}

static WCHAR* ToW(LPCSTR s, WCHAR* buf, int cap)
{
    if (!s || cap < 1) return NULL;
    if (MultiByteToWideChar(JP_CP, 0, s, -1, buf, cap) < 1) return NULL;
    return buf;
}

#define TO_W(s) ToW((s), (WCHAR*)_alloca(((s) ? strlen(s) + 1 : 1) * sizeof(WCHAR)), \
                        ((s) ? (int)strlen(s) + 1 : 1))

/* ---- optional call tracing (set JPSHIM_TRACE=1 in the environment) ---- */
static BOOL g_trace = FALSE;
static CRITICAL_SECTION g_traceCS;
static BOOL g_traceCSInit = FALSE;

static void TLog(const WCHAR* api, const WCHAR* path, const WCHAR* extra)
{
    if (!g_trace || !g_traceCSInit) return;

    WCHAR line[900];
    WCHAR p[560];
    lstrcpynW(p, path ? path : L"(null)", 560);
    lstrcpynW(line, api, 32);
    lstrcatW(line, L" | ");
    lstrcatW(line, p);
    lstrcatW(line, L" | ");
    lstrcatW(line, extra ? extra : L"");

    WCHAR file[MAX_PATH];
    DWORD n = GetTempPathW(MAX_PATH, file);
    if (n == 0 || n > MAX_PATH - 24) return;
    lstrcatW(file, L"JPShim_trace.log");

    EnterCriticalSection(&g_traceCS);
    HANDLE h = CreateFileW(file, FILE_APPEND_DATA,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        LARGE_INTEGER size;
        size.QuadPart = 0;
        if (GetFileSizeEx(h, &size) && size.QuadPart < (8LL * 1024 * 1024)) {
            DWORD written = 0;
            WriteFile(h, line, (DWORD)lstrlenW(line) * sizeof(WCHAR), &written, NULL);
            WriteFile(h, L"\r\n", 2 * sizeof(WCHAR), &written, NULL);
        }
        CloseHandle(h);
    }
    LeaveCriticalSection(&g_traceCS);
}

static void LogLine(const WCHAR* text)
{
    WCHAR path[MAX_PATH];
    DWORD n = GetTempPathW(MAX_PATH, path);
    if (n == 0 || n > MAX_PATH - 20) return;
    lstrcatW(path, L"JPShim.log");
    HANDLE h = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(h, text, (DWORD)lstrlenW(text) * sizeof(WCHAR), &written, NULL);
    WriteFile(h, L"\r\n", 2 * sizeof(WCHAR), &written, NULL);
    CloseHandle(h);
}

/* ------------------------------------------------------------------ */
/* locale value hooks                                                  */
/* ------------------------------------------------------------------ */

static UINT WINAPI h_GetACP(void)   { return JP_CP; }
static UINT WINAPI h_GetOEMCP(void) { return JP_CP; }

static LCID WINAPI h_GetUserDefaultLCID(void)   { return JP_LCID; }
static LCID WINAPI h_GetSystemDefaultLCID(void) { return JP_LCID; }

static BOOL WINAPI h_IsValidLocale(LCID lcid, DWORD flags)
{
    if ((lcid & 0x3FF) == (JP_LCID & 0x3FF)) return TRUE;
    return IsValidLocale(lcid, flags);
}

static int WINAPI h_MultiByteToWideChar(UINT cp, DWORD flags, LPCCH src, int cb,
                                        LPWSTR dst, int cch)
{
    if (cp == CP_ACP || cp == CP_OEMCP || cp == CP_THREAD_ACP) cp = JP_CP;
    return MultiByteToWideChar(cp, flags, src, cb, dst, cch);
}

static int WINAPI h_WideCharToMultiByte(UINT cp, DWORD flags, LPCWSTR src, int cch,
                                        LPSTR dst, int cb, LPCCH def, LPBOOL used)
{
    if (cp == CP_ACP || cp == CP_OEMCP || cp == CP_THREAD_ACP) cp = JP_CP;
    return WideCharToMultiByte(cp, flags, src, cch, dst, cb, def, used);
}

/* ------------------------------------------------------------------ */
/* helpers for the A -> W redirects                                    */
/* ------------------------------------------------------------------ */

#define CONV_INVALID_ERR() SetLastError(ERROR_NO_UNICODE_TRANSLATION)

/* retry predicate: only try the fallback when the first attempt failed */
static BOOL RetryWith(WCHAR* a, WCHAR* b, int variants)
{
    if (variants < 2) return FALSE;
    if (lstrcmpW(a, b) == 0) return FALSE;
    return TRUE;
}

static void FillFindDataA(WIN32_FIND_DATAA* fd, const WIN32_FIND_DATAW* wd)
{
    fd->dwFileAttributes = wd->dwFileAttributes;
    fd->ftCreationTime   = wd->ftCreationTime;
    fd->ftLastAccessTime = wd->ftLastAccessTime;
    fd->ftLastWriteTime  = wd->ftLastWriteTime;
    fd->nFileSizeHigh    = wd->nFileSizeHigh;
    fd->nFileSizeLow     = wd->nFileSizeLow;
    fd->dwReserved0      = wd->dwReserved0;
    fd->dwReserved1      = wd->dwReserved1;
    if (WideCharToMultiByte(JP_CP, 0, wd->cFileName, -1, fd->cFileName, MAX_PATH, NULL, NULL) < 1)
        fd->cFileName[0] = 0;
    if (WideCharToMultiByte(JP_CP, 0, wd->cAlternateFileName, -1, fd->cAlternateFileName, 14, NULL, NULL) < 1)
        fd->cAlternateFileName[0] = 0;
}

/* ------------------------------------------------------------------ */
/* file / path hooks                                                   */
/* ------------------------------------------------------------------ */

static HANDLE WINAPI h_CreateFileA(LPCSTR name, DWORD access, DWORD share,
                                   LPSECURITY_ATTRIBUTES sa, DWORD disp,
                                   DWORD flags, HANDLE tmpl)
{
    WCHAR a[PCH_CAP], b[PCH_CAP];
    int v = Conv2(name, a, b, PCH_CAP);
    if (!v) { CONV_INVALID_ERR(); return INVALID_HANDLE_VALUE; }

    HANDLE h = CreateFileW(a, access, share, sa, disp, flags, tmpl);
    if (h == INVALID_HANDLE_VALUE && RetryWith(a, b, v)) {
        DWORD firstErr = GetLastError();
        HANDLE h2 = CreateFileW(b, access, share, sa, disp, flags, tmpl);
        DWORD e2 = GetLastError();
        if (g_trace) {
            WCHAR extra[160];
            wsprintfW(extra, L"disp=%lu ret=%p err=%lu (retry936)", disp,
                      (void*)h2, e2);
            TLog(L"CreateFileA", b, extra);
        }
        if (h2 != INVALID_HANDLE_VALUE) return h2;
        SetLastError(e2 == ERROR_FILE_NOT_FOUND ? firstErr : e2);
        return h2;
    }

    DWORD e = GetLastError();
    if (g_trace) {
        WCHAR extra[160];
        wsprintfW(extra, L"disp=%lu ret=%p err=%lu v=%d", disp, (void*)h, e, v);
        TLog(L"CreateFileA", a, extra);
    }
    SetLastError(e);
    return h;
}

static HANDLE WINAPI h_FindFirstFileA(LPCSTR name, LPWIN32_FIND_DATAA fd)
{
    WCHAR a[PCH_CAP], b[PCH_CAP];
    WIN32_FIND_DATAW wd;
    int v = Conv2(name, a, b, PCH_CAP);
    if (!v) { CONV_INVALID_ERR(); return INVALID_HANDLE_VALUE; }

    HANDLE h = FindFirstFileW(a, &wd);
    if (h == INVALID_HANDLE_VALUE && RetryWith(a, b, v))
        h = FindFirstFileW(b, &wd);

    DWORD e = GetLastError();
    if (g_trace) {
        WCHAR extra[160];
        wsprintfW(extra, L"ret=%p err=%lu v=%d", (void*)h, e, v);
        TLog(L"FindFirstFileA", a, extra);
    }
    SetLastError(e);

    if (h == INVALID_HANDLE_VALUE) return h;
    if (fd) FillFindDataA(fd, &wd);
    return h;
}

static BOOL WINAPI h_FindNextFileA(HANDLE h, LPWIN32_FIND_DATAA fd)
{
    WIN32_FIND_DATAW wd;
    if (!FindNextFileW(h, &wd)) return FALSE;
    if (fd) FillFindDataA(fd, &wd);
    return TRUE;
}

static DWORD WINAPI h_GetFileAttributesA(LPCSTR name)
{
    WCHAR a[PCH_CAP], b[PCH_CAP];
    int v = Conv2(name, a, b, PCH_CAP);
    if (!v) { CONV_INVALID_ERR(); return INVALID_FILE_ATTRIBUTES; }

    DWORD r = GetFileAttributesW(a);
    if (r == INVALID_FILE_ATTRIBUTES && RetryWith(a, b, v))
        r = GetFileAttributesW(b);

    DWORD e = GetLastError();
    if (g_trace) {
        WCHAR extra[160];
        wsprintfW(extra, L"ret=0x%08lX err=%lu v=%d", r, e, v);
        TLog(L"GetFileAttributesA", a, extra);
    }
    SetLastError(e);
    return r;
}

static BOOL WINAPI h_SetFileAttributesA(LPCSTR name, DWORD attr)
{
    WCHAR a[PCH_CAP], b[PCH_CAP];
    int v = Conv2(name, a, b, PCH_CAP);
    if (!v) { CONV_INVALID_ERR(); return FALSE; }

    BOOL ok = SetFileAttributesW(a, attr);
    if (!ok && RetryWith(a, b, v)) ok = SetFileAttributesW(b, attr);
    return ok;
}

static BOOL WINAPI h_CreateDirectoryA(LPCSTR name, LPSECURITY_ATTRIBUTES sa)
{
    WCHAR a[PCH_CAP], b[PCH_CAP];
    int v = Conv2(name, a, b, PCH_CAP);
    if (!v) { CONV_INVALID_ERR(); return FALSE; }

    BOOL ok = CreateDirectoryW(a, sa);
    if (!ok && RetryWith(a, b, v)) ok = CreateDirectoryW(b, sa);

    DWORD e = GetLastError();
    if (g_trace) {
        WCHAR extra[160];
        wsprintfW(extra, L"ret=%d err=%lu v=%d", ok, e, v);
        TLog(L"CreateDirectoryA", a, extra);
    }
    SetLastError(e);
    return ok;
}

static BOOL WINAPI h_RemoveDirectoryA(LPCSTR name)
{
    WCHAR a[PCH_CAP], b[PCH_CAP];
    int v = Conv2(name, a, b, PCH_CAP);
    if (!v) { CONV_INVALID_ERR(); return FALSE; }

    BOOL ok = RemoveDirectoryW(a);
    if (!ok && RetryWith(a, b, v)) ok = RemoveDirectoryW(b);
    return ok;
}

static BOOL WINAPI h_DeleteFileA(LPCSTR name)
{
    WCHAR a[PCH_CAP], b[PCH_CAP];
    int v = Conv2(name, a, b, PCH_CAP);
    if (!v) { CONV_INVALID_ERR(); return FALSE; }

    BOOL ok = DeleteFileW(a);
    if (!ok && RetryWith(a, b, v)) ok = DeleteFileW(b);
    return ok;
}

static BOOL WINAPI h_CopyFileA(LPCSTR from, LPCSTR to, BOOL failIfExists)
{
    WCHAR fa[PCH_CAP], fb[PCH_CAP], ta[PCH_CAP], tb[PCH_CAP];
    int vf = Conv2(from, fa, fb, PCH_CAP);
    int vt = Conv2(to, ta, tb, PCH_CAP);
    if (!vf || !vt) { CONV_INVALID_ERR(); return FALSE; }

    BOOL ok = CopyFileW(fa, ta, failIfExists);
    if (!ok && vf > 1 && vt > 1)
        ok = CopyFileW(fb, tb, failIfExists);

    DWORD e = GetLastError();
    if (g_trace) {
        WCHAR extra[160];
        wsprintfW(extra, L"ret=%d err=%lu vf=%d vt=%d", ok, e, vf, vt);
        TLog(L"CopyFileA", fa, extra);
        TLog(L"  ->to", ta, L"");
    }
    SetLastError(e);
    return ok;
}

static BOOL WINAPI h_MoveFileA(LPCSTR from, LPCSTR to)
{
    WCHAR fa[PCH_CAP], fb[PCH_CAP], ta[PCH_CAP], tb[PCH_CAP];
    int vf = Conv2(from, fa, fb, PCH_CAP);
    int vt = Conv2(to, ta, tb, PCH_CAP);
    if (!vf || !vt) { CONV_INVALID_ERR(); return FALSE; }

    BOOL ok = MoveFileW(fa, ta);
    if (!ok && vf > 1 && vt > 1) ok = MoveFileW(fb, tb);
    return ok;
}

static BOOL WINAPI h_SetCurrentDirectoryA(LPCSTR dir)
{
    WCHAR a[PCH_CAP], b[PCH_CAP];
    int v = Conv2(dir, a, b, PCH_CAP);
    if (!v) { CONV_INVALID_ERR(); return FALSE; }

    BOOL ok = SetCurrentDirectoryW(a);
    if (!ok && RetryWith(a, b, v)) ok = SetCurrentDirectoryW(b);
    return ok;
}

static DWORD WINAPI h_GetCurrentDirectoryA(DWORD len, LPSTR buf)
{
    WCHAR w[MAX_PATH * 2];
    DWORD r = GetCurrentDirectoryW(MAX_PATH * 2, w);
    if (r == 0 || r > MAX_PATH * 2) return 0;
    if (!buf || len == 0) return r;

    int need = WideCharToMultiByte(JP_CP, 0, w, -1, NULL, 0, NULL, NULL);
    if (need < 1) return 0;
    if ((DWORD)need > len) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return (DWORD)need; }
    WideCharToMultiByte(JP_CP, 0, w, -1, buf, (int)len, NULL, NULL);
    return (DWORD)(need - 1);
}

static DWORD WINAPI h_GetModuleFileNameA(HMODULE mod, LPSTR buf, DWORD len)
{
    WCHAR w[MAX_PATH * 2];
    DWORD r = GetModuleFileNameW(mod, w, MAX_PATH * 2);
    if (r == 0) return 0;
    if (!buf || len == 0) return r;

    int need = WideCharToMultiByte(JP_CP, 0, w, -1, NULL, 0, NULL, NULL);
    if (need < 1) return 0;
    if ((DWORD)need > len) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
    WideCharToMultiByte(JP_CP, 0, w, -1, buf, (int)len, NULL, NULL);
    return (DWORD)(need - 1);
}

static HMODULE WINAPI h_LoadLibraryA(LPCSTR name)
{
    WCHAR a[PCH_CAP], b[PCH_CAP];
    int v = Conv2(name, a, b, PCH_CAP);
    if (!v) { CONV_INVALID_ERR(); return NULL; }

    HMODULE m = LoadLibraryW(a);
    if (!m && RetryWith(a, b, v)) m = LoadLibraryW(b);
    return m;
}

/* ------------------------------------------------------------------ */
/* text / UI hooks                                                     */
/* ------------------------------------------------------------------ */

static int WINAPI h_MessageBoxA(HWND owner, LPCSTR text, LPCSTR caption, UINT type)
{
    WCHAR* wt = TO_W(text);
    WCHAR* wc = TO_W(caption);
    return MessageBoxW(owner, wt, wc, type);
}

static BOOL WINAPI h_SetWindowTextA(HWND hwnd, LPCSTR text)
{
    WCHAR* w = TO_W(text);
    return SetWindowTextW(hwnd, w);
}

static HWND WINAPI h_CreateWindowExA(DWORD exStyle, LPCSTR cls, LPCSTR name,
                                     DWORD style, int x, int y, int w, int h,
                                     HWND parent, HMENU menu, HINSTANCE inst,
                                     LPVOID param)
{
    /* keep the ANSI class registration intact, then fix up the caption */
    HWND hwnd = CreateWindowExA(exStyle, cls, name, style, x, y, w, h,
                                parent, menu, inst, param);
    if (hwnd && name) {
        WCHAR* wn = TO_W(name);
        if (wn) SetWindowTextW(hwnd, wn);
    }
    return hwnd;
}

static BOOL WINAPI h_TextOutA(HDC dc, int x, int y, LPCSTR text, int cb)
{
    if (!text) return FALSE;
    int n = (cb < 0) ? (int)strlen(text) : cb;
    if (n <= 0) return TextOutW(dc, x, y, L"", 0);
    WCHAR* w = (WCHAR*)_alloca((size_t)(n + 1) * sizeof(WCHAR));
    int wn = MultiByteToWideChar(JP_CP, 0, text, n, w, n + 1);
    if (wn < 1) return FALSE;
    return TextOutW(dc, x, y, w, wn);
}

static HFONT WINAPI h_CreateFontA(int height, int width, int esc, int orient,
                                  int weight, DWORD italic, DWORD underline,
                                  DWORD strike, DWORD charset, DWORD outPrec,
                                  DWORD clipPrec, DWORD quality, DWORD pitch,
                                  LPCSTR face)
{
    WCHAR wface[LF_FACESIZE];
    wface[0] = 0;
    if (face && !ToW(face, wface, LF_FACESIZE)) wface[0] = 0;

    if (charset == ANSI_CHARSET || charset == DEFAULT_CHARSET || charset == 0)
        charset = SHIFTJIS_CHARSET;

    return CreateFontW(height, width, esc, orient, weight, italic, underline,
                       strike, charset, outPrec, clipPrec, quality, pitch,
                       face ? wface : NULL);
}

/* ------------------------------------------------------------------ */
/* W-variant hooks                                                     */
/*                                                                     */
/* These matter because the game reads the shell folder (Documents) as  */
/* ANSI bytes, then widens them with MultiByteToWideChar(CP_ACP), which */
/* we force to CP932. A folder like ...\OneDrive\文档 therefore arrives  */
/* as CP932 mojibake ("ﾎﾄｵｵ"). AltPathW reverses that: encode the wide   */
/* text back to CP932 bytes (= the original ANSI bytes) and decode them */
/* with the real system code page, giving the path that really exists.  */
/* ------------------------------------------------------------------ */

static int AltPathW(const WCHAR* w, WCHAR* alt, int cap)
{
    if (!w || !w[0]) return 0;
    int need = WideCharToMultiByte(JP_CP, WC_NO_BEST_FIT_CHARS, w, -1,
                                   NULL, 0, NULL, NULL);
    if (need <= 0 || need > 3000) return 0;

    char* bytes = (char*)_alloca((size_t)need);
    if (WideCharToMultiByte(JP_CP, WC_NO_BEST_FIT_CHARS, w, -1,
                            bytes, need, NULL, NULL) <= 0)
        return 0;
    if (MultiByteToWideChar(SYS_CP, 0, bytes, -1, alt, cap) <= 0)
        return 0;
    return lstrcmpW(w, alt) != 0;
}

static HANDLE WINAPI h_CreateFileW(LPCWSTR name, DWORD access, DWORD share,
                                   LPSECURITY_ATTRIBUTES sa, DWORD disp,
                                   DWORD flags, HANDLE tmpl)
{
    HANDLE h = CreateFileW(name, access, share, sa, disp, flags, tmpl);
    if (h != INVALID_HANDLE_VALUE) return h;

    DWORD e = GetLastError();
    WCHAR alt[PCH_CAP];
    if (AltPathW(name, alt, PCH_CAP)) {
        HANDLE h2 = CreateFileW(alt, access, share, sa, disp, flags, tmpl);
        DWORD e2 = GetLastError();
        if (g_trace) {
            WCHAR extra[160];
            wsprintfW(extra, L"disp=%lu ret=%p err=%lu (alt936)", disp,
                      (void*)h2, e2);
            TLog(L"CreateFileW", alt, extra);
        }
        if (h2 != INVALID_HANDLE_VALUE) return h2;
        SetLastError(e2 == ERROR_FILE_NOT_FOUND ? e : e2);
        return h2;
    }

    if (g_trace) {
        WCHAR extra[160];
        wsprintfW(extra, L"disp=%lu ret=%p err=%lu", disp, (void*)h, e);
        TLog(L"CreateFileW", name, extra);
    }
    SetLastError(e);
    return h;
}

static HANDLE WINAPI h_FindFirstFileW(LPCWSTR name, LPWIN32_FIND_DATAW wd)
{
    HANDLE h = FindFirstFileW(name, wd);
    if (h != INVALID_HANDLE_VALUE) return h;

    DWORD e = GetLastError();
    WCHAR alt[PCH_CAP];
    if (AltPathW(name, alt, PCH_CAP)) {
        HANDLE h2 = FindFirstFileW(alt, wd);
        DWORD e2 = GetLastError();
        if (g_trace) {
            WCHAR extra[160];
            wsprintfW(extra, L"ret=%p err=%lu (alt936)", (void*)h2, e2);
            TLog(L"FindFirstFileW", alt, extra);
        }
        if (h2 != INVALID_HANDLE_VALUE) return h2;
        SetLastError(e2 == ERROR_FILE_NOT_FOUND ? e : e2);
        return h2;
    }

    if (g_trace) {
        WCHAR extra[160];
        wsprintfW(extra, L"ret=%p err=%lu", (void*)h, e);
        TLog(L"FindFirstFileW", name, extra);
    }
    SetLastError(e);
    return h;
}

static DWORD WINAPI h_GetFileAttributesW(LPCWSTR name)
{
    DWORD r = GetFileAttributesW(name);
    if (r != INVALID_FILE_ATTRIBUTES) return r;

    DWORD e = GetLastError();
    WCHAR alt[PCH_CAP];
    if (AltPathW(name, alt, PCH_CAP)) {
        DWORD r2 = GetFileAttributesW(alt);
        if (r2 != INVALID_FILE_ATTRIBUTES) return r2;
    }
    SetLastError(e);
    return INVALID_FILE_ATTRIBUTES;
}

static BOOL WINAPI h_CreateDirectoryW(LPCWSTR name, LPSECURITY_ATTRIBUTES sa)
{
    BOOL ok = CreateDirectoryW(name, sa);
    if (ok) return ok;

    DWORD e = GetLastError();
    WCHAR alt[PCH_CAP];
    if (AltPathW(name, alt, PCH_CAP)) {
        BOOL ok2 = CreateDirectoryW(alt, sa);
        DWORD e2 = GetLastError();
        if (g_trace) {
            WCHAR extra[160];
            wsprintfW(extra, L"ret=%d err=%lu (alt936)", ok2, e2);
            TLog(L"CreateDirectoryW", alt, extra);
        }
        if (ok2) return ok2;
        SetLastError(e2 == ERROR_FILE_NOT_FOUND ? e : e2);
        return ok2;
    }
    SetLastError(e);
    return ok;
}

static BOOL WINAPI h_DeleteFileW(LPCWSTR name)
{
    BOOL ok = DeleteFileW(name);
    if (ok) return ok;

    DWORD e = GetLastError();
    WCHAR alt[PCH_CAP];
    if (AltPathW(name, alt, PCH_CAP)) {
        BOOL ok2 = DeleteFileW(alt);
        DWORD e2 = GetLastError();
        if (ok2) return ok2;
        SetLastError(e2 == ERROR_FILE_NOT_FOUND ? e : e2);
        return ok2;
    }
    SetLastError(e);
    return ok;
}

static BOOL WINAPI h_CopyFileW(LPCWSTR from, LPCWSTR to, BOOL failIfExists)
{
    BOOL ok = CopyFileW(from, to, failIfExists);
    if (ok) return ok;

    DWORD e = GetLastError();
    WCHAR fa[PCH_CAP], ta[PCH_CAP];
    int a = AltPathW(from, fa, PCH_CAP);
    int b = AltPathW(to, ta, PCH_CAP);
    if (g_trace) {
        WCHAR extra[160];
        wsprintfW(extra, L"ret=%d err=%lu", ok, e);
        TLog(L"CopyFileW", from, extra);
        TLog(L"  ->to", to, L"");
    }
    if (a || b) {
        BOOL ok2 = CopyFileW(a ? fa : from, b ? ta : to, failIfExists);
        if (ok2) return ok2;
    }
    SetLastError(e);
    return ok;
}

static BOOL WINAPI h_MoveFileW(LPCWSTR from, LPCWSTR to)
{
    BOOL ok = MoveFileW(from, to);
    if (ok) return ok;

    DWORD e = GetLastError();
    WCHAR fa[PCH_CAP], ta[PCH_CAP];
    int a = AltPathW(from, fa, PCH_CAP);
    int b = AltPathW(to, ta, PCH_CAP);
    if (g_trace) {
        WCHAR extra[160];
        wsprintfW(extra, L"ret=%d err=%lu", ok, e);
        TLog(L"MoveFileW", from, extra);
        TLog(L"  ->to", to, L"");
    }
    if (a || b) {
        BOOL ok2 = MoveFileW(a ? fa : from, b ? ta : to);
        if (ok2) return ok2;
    }
    SetLastError(e);
    return ok;
}

/* ------------------------------------------------------------------ */
/* import table patching                                               */
/* ------------------------------------------------------------------ */

typedef struct { const char* name; void* fn; } HOOKENT;

static const HOOKENT g_hooks[] = {
    { "GetACP",               (void*)h_GetACP },
    { "GetOEMCP",             (void*)h_GetOEMCP },
    { "GetUserDefaultLCID",   (void*)h_GetUserDefaultLCID },
    { "GetSystemDefaultLCID", (void*)h_GetSystemDefaultLCID },
    { "IsValidLocale",        (void*)h_IsValidLocale },
    { "MultiByteToWideChar",  (void*)h_MultiByteToWideChar },
    { "WideCharToMultiByte",  (void*)h_WideCharToMultiByte },
    { "CreateFileA",          (void*)h_CreateFileA },
    { "CreateFileW",          (void*)h_CreateFileW },
    { "FindFirstFileA",       (void*)h_FindFirstFileA },
    { "FindFirstFileW",       (void*)h_FindFirstFileW },
    { "CopyFileW",            (void*)h_CopyFileW },
    { "MoveFileW",            (void*)h_MoveFileW },
    { "GetFileAttributesW",   (void*)h_GetFileAttributesW },
    { "CreateDirectoryW",     (void*)h_CreateDirectoryW },
    { "DeleteFileW",          (void*)h_DeleteFileW },
    { "FindFirstFileA",       (void*)h_FindFirstFileA },
    { "FindNextFileA",        (void*)h_FindNextFileA },
    { "GetFileAttributesA",   (void*)h_GetFileAttributesA },
    { "SetFileAttributesA",   (void*)h_SetFileAttributesA },
    { "CreateDirectoryA",     (void*)h_CreateDirectoryA },
    { "RemoveDirectoryA",     (void*)h_RemoveDirectoryA },
    { "DeleteFileA",          (void*)h_DeleteFileA },
    { "CopyFileA",            (void*)h_CopyFileA },
    { "MoveFileA",            (void*)h_MoveFileA },
    { "SetCurrentDirectoryA", (void*)h_SetCurrentDirectoryA },
    { "GetCurrentDirectoryA", (void*)h_GetCurrentDirectoryA },
    { "GetModuleFileNameA",   (void*)h_GetModuleFileNameA },
    { "LoadLibraryA",         (void*)h_LoadLibraryA },
    { "MessageBoxA",          (void*)h_MessageBoxA },
    { "SetWindowTextA",       (void*)h_SetWindowTextA },
    { "CreateWindowExA",      (void*)h_CreateWindowExA },
    { "TextOutA",             (void*)h_TextOutA },
    { "CreateFontA",          (void*)h_CreateFontA },
};

static int PatchModule(HMODULE mod)
{
    int count = 0;
    BYTE* base = (BYTE*)mod;
    if (!base || base[0] != 'M' || base[1] != 'Z') return 0;

    IMAGE_DOS_HEADER* dos = (IMAGE_DOS_HEADER*)base;
    IMAGE_NT_HEADERS32* nt = (IMAGE_NT_HEADERS32*)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;
    if (nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC) return 0;

    IMAGE_DATA_DIRECTORY* dir =
        &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (dir->VirtualAddress == 0 || dir->Size == 0) return 0;

    IMAGE_IMPORT_DESCRIPTOR* imp =
        (IMAGE_IMPORT_DESCRIPTOR*)(base + dir->VirtualAddress);

    for (; imp->Name; imp++) {
        if (!imp->FirstThunk || !imp->OriginalFirstThunk) continue;
        IMAGE_THUNK_DATA32* oft = (IMAGE_THUNK_DATA32*)(base + imp->OriginalFirstThunk);
        IMAGE_THUNK_DATA32* ft  = (IMAGE_THUNK_DATA32*)(base + imp->FirstThunk);

        for (; oft->u1.AddressOfData; oft++, ft++) {
            if (oft->u1.Ordinal & IMAGE_ORDINAL_FLAG32) continue;
            IMAGE_IMPORT_BY_NAME* ibn =
                (IMAGE_IMPORT_BY_NAME*)(base + oft->u1.AddressOfData);

            for (size_t i = 0; i < sizeof(g_hooks) / sizeof(g_hooks[0]); i++) {
                if (lstrcmpiA((LPCSTR)ibn->Name, g_hooks[i].name) != 0) continue;
                DWORD oldProt = 0;
                if (VirtualProtect(&ft->u1.Function, sizeof(void*),
                                   PAGE_READWRITE, &oldProt)) {
                    ft->u1.Function = (DWORD)(DWORD_PTR)g_hooks[i].fn;
                    VirtualProtect(&ft->u1.Function, sizeof(void*), oldProt, &oldProt);
                    count++;
                }
                break;
            }
        }
    }
    return count;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);

        WCHAR envbuf[8];
        if (GetEnvironmentVariableW(L"JPSHIM_TRACE", envbuf, 8) > 0 &&
            envbuf[0] != L'0') {
            InitializeCriticalSection(&g_traceCS);
            g_traceCSInit = TRUE;
            g_trace = TRUE;

            WCHAR tf[MAX_PATH];
            if (GetTempPathW(MAX_PATH, tf) > 0) {
                lstrcatW(tf, L"JPShim_trace.log");
                DeleteFileW(tf);
            }
        }

        int n = PatchModule(GetModuleHandleW(NULL));
        WCHAR msg[160];
        wsprintfW(msg, L"pid=%lu hooks=%d trace=%d", GetCurrentProcessId(), n,
                  (int)g_trace);
        LogLine(msg);
    }
    return TRUE;
}
