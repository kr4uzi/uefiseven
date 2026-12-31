/* Mirror an attached WinPE 3.1 console or its desktop on a GOP framebuffer.
 * Windows owns the console, keyboard and command execution. No input hooks.
 */
#include <windows.h>
#include <wmistr.h>
#include <string.h>
#include <stdlib.h>
#include <limits.h>
#include "FrameBuffer.h"

/* WinPE 3.1 exports these WMI calls from advapi32. MinGW lacks declarations. */
extern ULONG WINAPI WmiOpenBlock(GUID *, ULONG, PVOID *);
extern ULONG WINAPI WmiExecuteMethodW(PVOID, LPCWSTR, ULONG, ULONG, PVOID, PULONG, PVOID);
extern ULONG WINAPI WmiCloseBlock(PVOID);

/* Match the method block and ACPI _UID in Console.asl. */
static GUID display = {0x73b3a54e, 0x5973, 0x4647, {0xbc,0x0e,0x92,0x1f,0xeb,0x42,0x06,0xde}};
static const WCHAR instance[] = L"ACPI\\PNP0C14\\UEFI7_0";
enum { COLS = 80, ROWS = 32, BLOCK_BYTES = 4096 };
typedef struct {
    char magic[8];
    DWORD width, height, stride, format;
} Geometry;

typedef struct {
    Geometry mode;
    DWORD bytes;
    BYTE *image, *previous;
} Frame;

typedef struct {
    HDC dc;
    HBITMAP bitmap;
    uint32_t *pixels;
} Dib;

static BOOL make_dib(Dib *dib, int width, int height)
{
    BITMAPINFO bitmap = {0};
    bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bitmap.bmiHeader.biWidth = width;
    bitmap.bmiHeader.biHeight = -height; /* top down */
    bitmap.bmiHeader.biPlanes = 1;
    bitmap.bmiHeader.biBitCount = 32;
    dib->dc = CreateCompatibleDC(NULL);
    if (!dib->dc)
        return FALSE;
    void *pixels = NULL;
    dib->bitmap = CreateDIBSection(dib->dc, &bitmap, DIB_RGB_COLORS, &pixels, NULL, 0);
    dib->pixels = pixels;
    if (!dib->bitmap || !dib->pixels)
        return FALSE;
    HGDIOBJ previous = SelectObject(dib->dc, dib->bitmap);
    return previous && previous != HGDI_ERROR;
}

static void free_dib(Dib *dib)
{
    if (dib->dc) DeleteDC(dib->dc);
    if (dib->bitmap) DeleteObject(dib->bitmap);
}

static BOOL read_geometry(PVOID block, Frame *frame)
{
    static const char magic[8] = {'U','7','F','B','v','2',0,0};
    DWORD query = 0;
    ULONG length = sizeof(frame->mode);
    Geometry *m = &frame->mode;
    if (WmiExecuteMethodW(block, instance, 2, sizeof(query), &query, &length, m) != ERROR_SUCCESS ||
        length != sizeof(*m) || memcmp(m->magic, magic, sizeof(magic)) != 0 ||
        !m->width || !m->height || m->stride < m->width || m->stride > INT_MAX / 4 ||
        m->height > (DWORD)INT_MAX / (m->stride * 4) || m->format > 1)
        return FALSE;
    frame->bytes = m->stride * m->height * 4;
    frame->image = calloc(1, frame->bytes);
    frame->previous = malloc(frame->bytes);
    return frame->image && frame->previous;
}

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

static BOOL paint(HDC dc, uint32_t *pixels, const View *view, int advance,
                  int width, int height, int line, int left, int top)
{
    memset(pixels, 0, (size_t)width * height * sizeof(DWORD));
    for (int y = 0; y < ROWS; ++y) {
        WCHAR text[COLS];
        for (int x = 0; x < COLS; ++x) {
            WCHAR ch = view->cell[y][x].Char.UnicodeChar;
            text[x] = ch ? ch : L' ';
        }
        if (!TextOutW(dc, left, top + y * line, text, COLS))
            return FALSE;
    }
    /* Finish drawing into the DIB before accessing its memory directly. */
    if (!GdiFlush())
        return FALSE;
    if (view->x >= 0 && view->x < COLS && view->y >= 0 && view->y < ROWS) {
        int offset = (top + view->y * line + line - 2) * width + left + view->x * advance;
        for (int i = 0; i < advance; ++i)
            pixels[offset + i] = 0xAAAAAA;
    }
    return TRUE;
}

static BOOL write_block(PVOID block, ULONG method, DWORD offset, const BYTE *data, DWORD size)
{
    struct { DWORD offset; BYTE data[BLOCK_BYTES]; } packet;
    packet.offset = offset;
    memcpy(packet.data, data, size);
    DWORD result = 0;
    ULONG length = sizeof(result);
    return WmiExecuteMethodW(block, instance, method, sizeof(packet.offset) + size, &packet,
                             &length, &result) == ERROR_SUCCESS &&
           length == sizeof(result) && result == 0x7155;
}

static BOOL present(PVOID block, Frame *frame, const uint32_t *pixels, BOOL first)
{
    const Geometry *m = &frame->mode;
    // DIBs are tightly packed BGR32. Respect the physical GOP stride and
    // swap red/blue for RGB32 rather than changing the firmware mode.
    PackGopPixels((uint32_t *)frame->image, pixels, m->width, m->height, m->stride, m->format == 0);
    DWORD offset = 0;
    while (offset < frame->bytes) {
        DWORD remaining = frame->bytes - offset;
        DWORD size = remaining >= BLOCK_BYTES ? BLOCK_BYTES : 4;
        if (first || memcmp(frame->previous + offset, frame->image + offset, size)) {
            if (!write_block(block, size == BLOCK_BYTES ? 3 : 4, offset, frame->image + offset, size))
                return FALSE;
            memcpy(frame->previous + offset, frame->image + offset, size);
        }
        offset += size;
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

static void mirror_desktop(PVOID block, Dib *native, Frame *frame)
{
    int width = GetSystemMetrics(SM_CXSCREEN), height = GetSystemMetrics(SM_CYSCREEN);
    if (width <= 0 || height <= 0 || (UINT64)width * height * 4 > INT_MAX)
        return;
    int w = width, h = height;
    int fw = frame->mode.width, fh = frame->mode.height;
    // Preserve pixel size when possible. Fit smaller GOP modes while
    // preserving aspect ratio, rather than cutting off Windows controls.
    if (w > fw || h > fh) {
        if ((UINT64)fw * h <= (UINT64)fh * w) {
            h = (int)((UINT64)h * fw / w);
            w = fw;
        } else {
            w = (int)((UINT64)w * fh / h);
            h = fh;
        }
    }
    if (!w || !h)
        return;
    int left = (fw - w) / 2, top = (fh - h) / 2;
    Dib desktop = {0};
    if (!make_dib(&desktop, width, height)) {
        free_dib(&desktop);
        return;
    }
    memset(native->pixels, 0, (size_t)fw * fh * 4);
    if (w < width || h < height) {
        SetStretchBltMode(native->dc, HALFTONE);
        SetBrushOrgEx(native->dc, 0, 0, NULL);
    } else {
        SetStretchBltMode(native->dc, COLORONCOLOR);
    }
    BOOL first = TRUE;
    while (GetSystemMetrics(SM_CXSCREEN) == width && GetSystemMetrics(SM_CYSCREEN) == height) {
        if (!paint_desktop(desktop.dc, width, height))
            break;
        draw_cursor(desktop.dc);
        if (!StretchBlt(native->dc, left, top, w, h, desktop.dc, 0, 0, width, height, SRCCOPY) ||
            !GdiFlush() || !present(block, frame, native->pixels, first))
            break;
        first = FALSE;
        Sleep(100);
    }
    free_dib(&desktop);
}

static void mirror_console(PVOID block, Dib *native, Frame *frame)
{
    int width = frame->mode.width, height = frame->mode.height;
    int left = 8, top = 8;
    int cell = (width - 2 * left) / COLS, font_height = (height - 2 * top) / ROWS - 2;
    if (cell <= 0 || font_height <= 0)
        return;
    if (font_height > 19) font_height = 19;
    HFONT font = NULL;
    HGDIOBJ old_font = NULL;
    TEXTMETRICW tm;
    // GDI's actual line height may exceed the requested character height.
    // Try a smaller font until all 80x32 cells fit the selected GOP mode.
    for (; font_height > 0; --font_height) {
        font = CreateFontW(-font_height, cell < 10 ? cell : 0, 0, 0, FW_NORMAL, FALSE, FALSE,
                           FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                           ANTIALIASED_QUALITY, FIXED_PITCH | FF_MODERN, L"Lucida Console");
        if (!font)
            return;
        old_font = SelectObject(native->dc, font);
        if (old_font && old_font != HGDI_ERROR && GetTextMetricsW(native->dc, &tm) &&
            tm.tmAveCharWidth > 0 && tm.tmAveCharWidth <= cell &&
            tm.tmHeight + 2 <= (height - 2 * top) / ROWS)
            break;
        if (old_font && old_font != HGDI_ERROR) SelectObject(native->dc, old_font);
        DeleteObject(font);
        font = NULL;
    }
    if (!font)
        return;
    /* Only text mode needs the console of the cmd.exe that started us. */
    if (!AttachConsole(ATTACH_PARENT_PROCESS) && GetLastError() != ERROR_ACCESS_DENIED)
        goto done;
    SetConsoleCtrlHandler(NULL, TRUE); /* Leave Ctrl+C to the running command. */
    HANDLE console = CreateFileW(L"CONOUT$", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 NULL, OPEN_EXISTING, 0, NULL);
    if (console == INVALID_HANDLE_VALUE)
        goto done;
    SetTextColor(native->dc, RGB(230, 230, 230));
    SetBkColor(native->dc, RGB(0, 0, 0));
    View current, previous;
    BOOL first = TRUE;
    while (snapshot(console, &current)) {
        if (first || memcmp(&current, &previous, sizeof(current))) {
            if (!paint(native->dc, native->pixels, &current, tm.tmAveCharWidth,
                       width, height, tm.tmHeight + 2, left, top) ||
                !present(block, frame, native->pixels, first))
                break;
            previous = current;
            first = FALSE;
        }
        Sleep(100);
    }
    CloseHandle(console);
done:
    if (old_font && old_font != HGDI_ERROR) SelectObject(native->dc, old_font);
    DeleteObject(font);
}

int main(int argc, char **argv)
{
    BOOL desktop = argc == 2 && !strcmp(argv[1], "--desktop");
    if (argc != 1 && !desktop)
        return 2;
    PVOID block;
    if (WmiOpenBlock(&display, WMIGUID_EXECUTE, &block) != ERROR_SUCCESS)
        return 1;

    Frame frame = {0};
    Dib native = {0};
    if (read_geometry(block, &frame) && make_dib(&native, frame.mode.width, frame.mode.height)) {
        if (desktop)
            mirror_desktop(block, &native, &frame);
        else
            mirror_console(block, &native, &frame);
    }
    free_dib(&native);
    free(frame.image);
    free(frame.previous);
    WmiCloseBlock(block);
    return 1; /* Only returns if the console, GDI or the display device failed. */
}
