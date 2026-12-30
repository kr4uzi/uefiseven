/* Mirror an attached WinPE 3.1 console or its desktop on a QEMU framebuffer.
 * Windows owns the console, keyboard and command execution. No input hooks.
 */
#include <windows.h>
#include <wmistr.h>
#include <string.h>

/* WinPE 3.1 exports these WMI calls from advapi32. MinGW lacks declarations. */
extern ULONG WINAPI WmiOpenBlock(GUID *, ULONG, PVOID *);
extern ULONG WINAPI WmiExecuteMethodW(PVOID, LPCWSTR, ULONG, ULONG, PVOID, PULONG, PVOID);
extern ULONG WINAPI WmiCloseBlock(PVOID);

/* Match the method block and ACPI _UID in Console.asl. */
static GUID display = {0x73b3a54e, 0x5973, 0x4647, {0xbc,0x0e,0x92,0x1f,0xeb,0x42,0x06,0xde}};
static const WCHAR instance[] = L"ACPI\\PNP0C14\\UEFI7_0";
enum { WIDTH = 1024, HEIGHT = 768, COLS = 80, ROWS = 32, LINE = 22, LEFT = 32, TOP = 20 };

typedef struct {
    CHAR_INFO cell[ROWS][COLS];
    int x, y;
} View;

static BOOL snapshot(HANDLE console, View *view)
{
    CONSOLE_SCREEN_BUFFER_INFO info;
    CONSOLE_CURSOR_INFO cursor;
    COORD size = {COLS, ROWS}, zero = {0, 0};
    if (!GetConsoleScreenBufferInfo(console, &info) || !GetConsoleCursorInfo(console, &cursor))
        return FALSE;
    SMALL_RECT box = info.srWindow;
    memset(view, 0, sizeof(*view));
    if (!ReadConsoleOutputW(console, &view->cell[0][0], size, zero, &box))
        return FALSE;
    view->x = cursor.bVisible ? info.dwCursorPosition.X - box.Left : -1;
    view->y = info.dwCursorPosition.Y - box.Top;
    return TRUE;
}

static BOOL paint(HDC dc, DWORD *pixels, const View *view, int advance)
{
    memset(pixels, 0, WIDTH * HEIGHT * sizeof(DWORD));
    for (int y = 0; y < ROWS; ++y) {
        WCHAR line[COLS];
        for (int x = 0; x < COLS; ++x) {
            WCHAR ch = view->cell[y][x].Char.UnicodeChar;
            line[x] = ch ? ch : L' ';
        }
        if (!TextOutW(dc, LEFT, TOP + y * LINE, line, COLS))
            return FALSE;
    }
    /* Finish drawing into the DIB before accessing its memory directly. */
    if (!GdiFlush())
        return FALSE;
    if (view->x >= 0 && view->x < COLS && view->y >= 0 && view->y < ROWS) {
        int offset = (TOP + view->y * LINE + LINE - 2) * WIDTH + LEFT + view->x * advance;
        for (int i = 0; i < advance; ++i)
            pixels[offset + i] = 0xAAAAAA;
    }
    return TRUE;
}

static BOOL present(PVOID block, const DWORD *pixels, BOOL first)
{
    static DWORD previous[HEIGHT][WIDTH];
    struct { DWORD y, bgr[WIDTH]; } row;
    for (DWORD y = 0; y < HEIGHT; ++y) {
        const DWORD *src = pixels + y * WIDTH;
        if (!first && !memcmp(previous[y], src, sizeof(row.bgr)))
            continue;

        row.y = y;
        memcpy(row.bgr, src, sizeof(row.bgr));
        DWORD result = 0;
        ULONG length = sizeof(result);
        ULONG status = WmiExecuteMethodW(block, instance, 1, sizeof(row), &row, &length, &result);
        if (status != ERROR_SUCCESS || length != sizeof(result) || result != 0x7155)
            return FALSE;
        memcpy(previous[y], src, sizeof(row.bgr));
    }
    return TRUE;
}

/* On this PE display a screen BitBlt reports success but returns almost no
 * pixels. Let applications draw into our DIB in back-to-front window order. */
typedef struct {
    HWND items[128];
    unsigned count;
} Windows;

static BOOL CALLBACK collect_window(HWND window, LPARAM param)
{
    Windows *windows = (Windows *)param;
    if (IsWindowVisible(window) && !IsIconic(window)) {
        if (windows->count == sizeof(windows->items) / sizeof(windows->items[0]))
            return FALSE;
        windows->items[windows->count++] = window;
    }
    return TRUE;
}

static BOOL paint_desktop(HDC dc, int width, int height)
{
    RECT bounds = {0, 0, width, height};
    Windows windows = {0};
    if (!FillRect(dc, &bounds, GetSysColorBrush(COLOR_DESKTOP)))
        return FALSE;
    /* PE may have no wallpaper, in which case the system color remains. */
    PaintDesktop(dc);
    EnumWindows(collect_window, (LPARAM)&windows);
    while (windows.count) {
        HWND window = windows.items[--windows.count];
        RECT rect, visible;
        if (!GetWindowRect(window, &rect) || !IntersectRect(&visible, &bounds, &rect))
            continue;
        int state = SaveDC(dc);
        if (!state)
            return FALSE;
        /* PrintWindow is synchronous. Skip a window already failing to pump
         * messages and cover its rectangle if the repaint request fails. */
        BOOL painted = SendMessageTimeoutW(window, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 150, NULL) &&
                       IntersectClipRect(dc, visible.left, visible.top, visible.right, visible.bottom) != ERROR &&
                       OffsetViewportOrgEx(dc, rect.left, rect.top, NULL) && PrintWindow(window, dc, 0);
        if (!RestoreDC(dc, state))
            return FALSE;
        if (!painted)
            FillRect(dc, &visible, GetSysColorBrush(COLOR_WINDOW));
    }
    return TRUE;
}

static void draw_cursor(HDC dc)
{
    CURSORINFO cursor = {0};
    ICONINFO icon;
    cursor.cbSize = sizeof(cursor);
    if (!GetCursorInfo(&cursor) || cursor.flags != CURSOR_SHOWING ||
        !GetIconInfo(cursor.hCursor, &icon))
        return;
    DrawIconEx(dc, cursor.ptScreenPos.x - (int)icon.xHotspot,
               cursor.ptScreenPos.y - (int)icon.yHotspot,
               cursor.hCursor, 0, 0, 0, NULL, DI_NORMAL);
    if (icon.hbmMask) DeleteObject(icon.hbmMask);
    if (icon.hbmColor) DeleteObject(icon.hbmColor);
}

static void mirror_desktop(PVOID block, HDC dc, DWORD *pixels)
{
    int width = GetSystemMetrics(SM_CXSCREEN), height = GetSystemMetrics(SM_CYSCREEN);
    if (width <= 0 || width > WIDTH || height <= 0 || height > HEIGHT)
        return;
    int left = (WIDTH - width) / 2, top = (HEIGHT - height) / 2;
    memset(pixels, 0, WIDTH * HEIGHT * sizeof(DWORD));
    if (!SetViewportOrgEx(dc, left, top, NULL) || IntersectClipRect(dc, 0, 0, width, height) == ERROR)
        return;
    BOOL first = TRUE;
    while (GetSystemMetrics(SM_CXSCREEN) == width && GetSystemMetrics(SM_CYSCREEN) == height) {
        if (!paint_desktop(dc, width, height))
            break;
        draw_cursor(dc);
        if (!GdiFlush() || !present(block, pixels, first))
            break;
        first = FALSE;
        Sleep(100);
    }
}

static void mirror_console(PVOID block, HDC dc, DWORD *pixels)
{
    TEXTMETRICW tm;
    if (!GetTextMetricsW(dc, &tm) || tm.tmAveCharWidth <= 0 ||
        tm.tmAveCharWidth > (WIDTH - LEFT) / COLS || tm.tmHeight > LINE - 2)
        return;
    /* Only text mode needs the console of the cmd.exe that started us. */
    if (!AttachConsole(ATTACH_PARENT_PROCESS) && GetLastError() != ERROR_ACCESS_DENIED)
        return; /* ERROR_ACCESS_DENIED means we are already attached. */
    SetConsoleCtrlHandler(NULL, TRUE); /* Leave Ctrl+C to the running command. */
    HANDLE console = CreateFileW(L"CONOUT$", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 NULL, OPEN_EXISTING, 0, NULL);
    if (console == INVALID_HANDLE_VALUE)
        return;
    SetTextColor(dc, RGB(230, 230, 230));
    SetBkColor(dc, RGB(0, 0, 0));
    View current, previous;
    BOOL first = TRUE;
    while (snapshot(console, &current)) {
        if (first || memcmp(&current, &previous, sizeof(current))) {
            if (!paint(dc, pixels, &current, tm.tmAveCharWidth) || !present(block, pixels, first))
                break;
            previous = current;
            first = FALSE;
        }
        Sleep(100);
    }
    CloseHandle(console);
}

int main(int argc, char **argv)
{
    BOOL desktop = argc == 2 && !strcmp(argv[1], "--desktop");
    if (argc != 1 && !desktop)
        return 2;
    PVOID block;
    if (WmiOpenBlock(&display, WMIGUID_EXECUTE, &block) != ERROR_SUCCESS)
        return 1;

    BITMAPINFO bitmap = {0};
    bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bitmap.bmiHeader.biWidth = WIDTH;
    bitmap.bmiHeader.biHeight = -HEIGHT; /* top down */
    bitmap.bmiHeader.biPlanes = 1;
    bitmap.bmiHeader.biBitCount = 32;
    HDC dc = CreateCompatibleDC(NULL);
    void *pixels = NULL;
    HBITMAP dib = CreateDIBSection(dc, &bitmap, DIB_RGB_COLORS, &pixels, NULL, 0);
    HFONT font = NULL;
    if (dc && dib && pixels && SelectObject(dc, dib)) {
        if (desktop) {
            mirror_desktop(block, dc, pixels);
        } else {
            font = CreateFontW(-19, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                               OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                               FIXED_PITCH | FF_MODERN, L"Lucida Console");
            if (font && SelectObject(dc, font))
                mirror_console(block, dc, pixels);
        }
    }
    if (dc) DeleteDC(dc);
    if (font) DeleteObject(font);
    if (dib) DeleteObject(dib);
    WmiCloseBlock(block);
    return 1; /* Only returns if the console, GDI or the display device failed. */
}
