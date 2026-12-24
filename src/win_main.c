/* ============================================================================
   ascii-video - a terminal video player.

   Every frame is decoded by Media Foundation (the codecs already installed in
   Windows) and redrawn in the console out of latin letters and digits, one
   colour per character, at the source frame rate.

   One .exe, no bundled codecs, no DLLs, no installer.

     ascii-video.exe <file>
     drag & drop a video onto the exe
     run with no arguments to get a file picker
     ascii-video.exe --demo      (procedural, no file needed)

   keys: space pause | <- -> seek 10s | up/down seek 1min | r restart | q quit
         c colours | f flicker | + - density | h hide the overlay
   ============================================================================ */
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#define INITGUID

#include <windows.h>
#include <propidl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mmsystem.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "ascii_core.h"

/* mfapi.h only offers these as C++ inlines */
static HRESULT mf_get_size(IMFAttributes *a, REFGUID key, UINT32 *w, UINT32 *h) {
    UINT64 v = 0;
    HRESULT hr = IMFAttributes_GetUINT64(a, key, &v);
    if (SUCCEEDED(hr)) { if (w) *w = (UINT32)(v >> 32); if (h) *h = (UINT32)(v & 0xFFFFFFFFu); }
    return hr;
}
static HRESULT mf_get_ratio(IMFAttributes *a, REFGUID key, UINT32 *n, UINT32 *d) {
    UINT64 v = 0;
    HRESULT hr = IMFAttributes_GetUINT64(a, key, &v);
    if (SUCCEEDED(hr)) { if (n) *n = (UINT32)(v >> 32); if (d) *d = (UINT32)(v & 0xFFFFFFFFu); }
    return hr;
}
static GUID g_guid_null = {0, 0, 0, {0, 0, 0, 0, 0, 0, 0, 0}};

/* ------------------------------------------------------------------ state */

static HANDLE g_out;
static int g_cw = 9, g_ch = 17;           /* console cell size in pixels */
static CONSOLE_FONT_INFOEX g_font0;       /* to put things back on exit */
static int g_have_font0 = 0;
static COORD g_buf0;
static int g_have_buf0 = 0;

typedef struct {
    IMFSourceReader *reader;
    UINT32 vw, vh;
    double fps;
    LONGLONG duration;   /* 100 ns, 0 = unknown */
    wchar_t name[MAX_PATH];
    int ok;
    int demo;            /* no file: procedural plasma */
    unsigned demo_frame;
} video_t;

typedef struct {
    int quit, paused, ended;
    int show_hud;
    ULONGLONG hud_until;
    int mode, flicker;
    double density;
    ULONGLONG wall0, paused_acc;
    ULONGLONG paused_at;
    LONGLONG base_ts, last_ts;
    int resync;
    int dirty;           /* re-render without decoding (resize, pause, mode) */
} player_t;

static player_t P;

/* ------------------------------------------------------------- console i/o */

static void write_raw(const char *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        DWORD chunk = (DWORD)((len - off) > 60000 ? 60000 : (len - off));
        DWORD written = 0;
        if (!WriteConsoleA(g_out, buf + off, chunk, &written, NULL) || written == 0) return;
        off += written;
    }
}

static char *put_uint(char *p, unsigned v) {
    char tmp[12];
    int n = 0;
    do { tmp[n++] = (char)('0' + (v % 10)); v /= 10; } while (v);
    while (n) *p++ = tmp[--n];
    return p;
}

/* A full-width bar with an opaque background: used for the overlay, so text
   stays readable on top of the picture. */
static void hud_bar(ascii_ctx *c, int row, const char *txt, int r, int g, int b) {
    char buf[1200];
    char *p = buf;
    *p++ = '\x1b'; *p++ = '[';
    p = put_uint(p, (unsigned)row); *p++ = ';'; *p++ = '1'; *p++ = 'H';
    *p++ = '\x1b'; *p++ = '['; *p++ = '4'; *p++ = '8'; *p++ = ';'; *p++ = '2';
    *p++ = ';'; *p++ = '4'; *p++ = ';'; *p++ = '8'; *p++ = ';'; *p++ = '6'; *p++ = 'm';
    *p++ = '\x1b'; *p++ = '['; *p++ = '3'; *p++ = '8'; *p++ = ';'; *p++ = '2'; *p++ = ';';
    p = put_uint(p, (unsigned)ascii_clamp255(r)); *p++ = ';';
    p = put_uint(p, (unsigned)ascii_clamp255(g)); *p++ = ';';
    p = put_uint(p, (unsigned)ascii_clamp255(b)); *p++ = 'm';

    int w = c->cols;
    int n = (int)strlen(txt);
    if (n > w) n = w;
    if (n > 1000) n = 1000;
    memcpy(p, txt, (size_t)n);
    p += n;
    for (int i = n; i < w && i < 1000; i++) *p++ = ' ';
    *p++ = '\x1b'; *p++ = '['; *p++ = '0'; *p++ = 'm';
    write_raw(buf, (size_t)(p - buf));
}

static void print_error(const char *msg) {
    char buf[1024];
    snprintf(buf, sizeof(buf), "\x1b[0m\r\n  \x1b[38;2;255;110;110m[!]\x1b[0m %s\r\n", msg);
    write_raw(buf, strlen(buf));
}

/* ------------------------------------------------------------ console setup */

static int visible_grid(int *cols, int *rows, int *top);

static void set_console_font(int h) {
    CONSOLE_FONT_INFOEX cf;
    memset(&cf, 0, sizeof(cf));
    cf.cbSize = sizeof(cf);
    cf.dwFontSize.X = 0;
    cf.dwFontSize.Y = (SHORT)h;
    cf.FontWeight = 400;
    wcscpy(cf.FaceName, L"Consolas");
    if (!SetCurrentConsoleFontEx(g_out, FALSE, &cf)) {
        wcscpy(cf.FaceName, L"Lucida Console");
        SetCurrentConsoleFontEx(g_out, FALSE, &cf);
    }
}

static void measure_cell(void) {
    CONSOLE_FONT_INFOEX cf;
    memset(&cf, 0, sizeof(cf));
    cf.cbSize = sizeof(cf);
    if (GetCurrentConsoleFontEx(g_out, FALSE, &cf)) {
        if (cf.dwFontSize.X > 0) g_cw = cf.dwFontSize.X;
        if (cf.dwFontSize.Y > 0) g_ch = cf.dwFontSize.Y;
    }
    if (g_cw < 4) g_cw = 9;
    if (g_ch < 6) g_ch = 17;
}

/* Windows Terminal / ConPTY: the real window belongs to the terminal, so we
   must not touch fonts or the screen buffer - just fill whatever we are given. */
static int in_windows_terminal(void) {
    if (GetEnvironmentVariableW(L"WT_SESSION", NULL, 0) > 0) return 1;
    if (GetEnvironmentVariableW(L"ConEmuANSI", NULL, 0) > 0) return 1;
    return GetConsoleWindow() == NULL;
}

static void setup_console(int *cols, int *rows) {
    HWND console = GetConsoleWindow();
    RECT wa;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    int workW = wa.right - wa.left, workH = wa.bottom - wa.top;
    if (workW <= 200 || workH <= 200) { workW = 1920; workH = 1040; wa.left = wa.top = 0; }

    if (in_windows_terminal()) {
        int c = 160, r = 45, top = 1;
        if (!visible_grid(&c, &r, &top)) { c = 160; r = 45; }
        measure_cell();
        *cols = c;
        *rows = r;
        return;
    }

    memset(&g_font0, 0, sizeof(g_font0));
    g_font0.cbSize = sizeof(g_font0);
    if (GetCurrentConsoleFontEx(g_out, FALSE, &g_font0)) g_have_font0 = 1;

    /* aim for ~58 text rows on any screen */
    int fontH = (int)(workH / 58.0);
    if (fontH < 9) fontH = 9;
    if (fontH > 26) fontH = 26;

    SetConsoleTitleW(L"ascii-video");
    set_console_font(fontH);
    measure_cell();

    if (console) {
        LONG style = GetWindowLongW(console, GWL_STYLE);
        SetWindowLongW(console, GWL_STYLE, style & ~(WS_MAXIMIZEBOX | WS_SIZEBOX));
        SetWindowPos(console, HWND_TOP, wa.left, wa.top, workW, workH,
                     SWP_SHOWWINDOW | SWP_FRAMECHANGED);
    }

    int c = 160, r = 45;
    RECT cr;
    GetClientRect(console, &cr);
    int pxW = cr.right - cr.left, pxH = cr.bottom - cr.top;
    if (pxW < 200 || pxH < 200) { pxW = workW - 24; pxH = workH - 64; }
    c = pxW / g_cw;
    r = pxH / g_ch;
    if (c < 40) c = 40;
    if (r < 12) r = 12;
    if (c > 400) c = 400;
    if (r > 200) r = 200;

    CONSOLE_SCREEN_BUFFER_INFO bi;
    if (GetConsoleScreenBufferInfo(g_out, &bi)) { g_buf0 = bi.dwSize; g_have_buf0 = 1; }

    /* no scrollbars: the buffer is exactly the visible window.
       Shrink the window first, otherwise Windows refuses a smaller buffer. */
    SMALL_RECT tiny = {0, 0, 0, 0};
    SetConsoleWindowInfo(g_out, TRUE, &tiny);
    COORD buf = {(SHORT)c, (SHORT)r};
    SetConsoleScreenBufferSize(g_out, buf);
    SMALL_RECT win = {0, 0, (SHORT)(c - 1), (SHORT)(r - 1)};
    SetConsoleWindowInfo(g_out, TRUE, &win);

    CONSOLE_CURSOR_INFO ci;
    if (GetConsoleCursorInfo(g_out, &ci)) { ci.bVisible = FALSE; SetConsoleCursorInfo(g_out, &ci); }

    *cols = c;
    *rows = r;
}

static void restore_console(void) {
    write_raw("\x1b[0m\x1b[2J\x1b[H", 11);
    CONSOLE_CURSOR_INFO ci;
    if (GetConsoleCursorInfo(g_out, &ci)) { ci.bVisible = TRUE; SetConsoleCursorInfo(g_out, &ci); }
    if (g_have_buf0) SetConsoleScreenBufferSize(g_out, g_buf0);
    if (g_have_font0) SetCurrentConsoleFontEx(g_out, FALSE, &g_font0);
}

static int visible_grid(int *cols, int *rows, int *top) {
    CONSOLE_SCREEN_BUFFER_INFO bi;
    if (!GetConsoleScreenBufferInfo(g_out, &bi)) return 0;
    int c = bi.srWindow.Right - bi.srWindow.Left + 1;
    int r = bi.srWindow.Bottom - bi.srWindow.Top + 1;
    if (c < 20 || r < 6) return 0;
    *cols = c; *rows = r; *top = bi.srWindow.Top + 1;
    return 1;
}

/* Fit the picture into the window without stretching it: text cells are taller
   than they are wide, so the grid is picked from the source aspect ratio. */
static void compute_grid(const video_t *v, int avail_cols, int avail_rows, int top,
                         int *out_cols, int *out_rows, int *row0, int *col0) {
    double srcA = (v->vh ? (double)v->vw / (double)v->vh : 16.0 / 9.0);
    double cellA = (double)g_cw / (double)g_ch;   /* ~0.53 */
    int rows = (int)(avail_rows * P.density + 0.5);
    if (rows < 8) rows = 8;
    if (rows > avail_rows) rows = avail_rows;
    int cols = (int)(rows * srcA / cellA + 0.5);
    int maxc = (int)(avail_cols * P.density + 0.5);
    if (maxc < 20) maxc = 20;
    if (cols > maxc) {
        cols = maxc;
        rows = (int)(cols * cellA / srcA + 0.5);
        if (rows < 6) rows = 6;
        if (rows > avail_rows) rows = avail_rows;
    }
    /* a console cannot push much more than this at 30 fps */
    while ((double)cols * (double)rows > 24000.0 && rows > 16) {
        rows = (int)(rows * 0.92);
        cols = (int)(rows * srcA / cellA + 0.5);
        if (cols > maxc) cols = maxc;
    }
    if (cols < 16) cols = 16;
    *out_cols = cols;
    *out_rows = rows;
    *col0 = 1 + (avail_cols - cols) / 2;
    *row0 = top + (avail_rows - rows) / 2;
}

/* --------------------------------------------------------------- decoding */

static void video_close(video_t *v) {
    if (v->reader) { IMFSourceReader_Release(v->reader); v->reader = NULL; }
    v->ok = 0;
}

static int video_open(video_t *v, const wchar_t *path) {
    memset(v, 0, sizeof(*v));
    wcsncpy(v->name, path, MAX_PATH - 1);

    IMFAttributes *attrs = NULL;
    if (FAILED(MFCreateAttributes(&attrs, 2))) return 0;
    IMFAttributes_SetUINT32(attrs, &MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    IMFAttributes_SetUINT32(attrs, &MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE);

    HRESULT hr = MFCreateSourceReaderFromURL(path, attrs, &v->reader);
    IMFAttributes_Release(attrs);
    if (FAILED(hr) || !v->reader) { v->reader = NULL; return 0; }

    IMFSourceReader_SetStreamSelection(v->reader, MF_SOURCE_READER_ALL_STREAMS, FALSE);
    hr = IMFSourceReader_SetStreamSelection(v->reader, MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE);
    if (FAILED(hr)) { video_close(v); return 0; }

    /* Decode to RGB32. Ask Media Foundation to scale big frames down first:
       copying 4K frames every 33 ms costs more than the whole renderer. */
    UINT32 nw = 0, nh = 0;
    IMFMediaType *native = NULL;
    if (SUCCEEDED(IMFSourceReader_GetNativeMediaType(v->reader, MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &native)) && native) {
        mf_get_size((IMFAttributes *)native, &MF_MT_FRAME_SIZE, &nw, &nh);
        IMFMediaType_Release(native);
    }
    UINT32 want_w = nw, want_h = nh;
    if (nw > 960) {
        want_w = 960;
        want_h = nh ? (UINT32)((UINT64)nh * 960 / nw) : 540;
        want_h &= ~1u;
    }

    IMFMediaType *mt = NULL;
    MFCreateMediaType(&mt);
    IMFMediaType_SetGUID(mt, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
    IMFMediaType_SetGUID(mt, &MF_MT_SUBTYPE, &MFVideoFormat_RGB32);
    if (want_w && want_h)
        IMFAttributes_SetUINT64(mt, &MF_MT_FRAME_SIZE, ((UINT64)want_w << 32) | want_h);
    hr = IMFSourceReader_SetCurrentMediaType(v->reader, MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, mt);
    if (FAILED(hr)) { /* scaling refused: take the native size */
        IMFMediaType *mt2 = NULL;
        MFCreateMediaType(&mt2);
        IMFMediaType_SetGUID(mt2, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
        IMFMediaType_SetGUID(mt2, &MF_MT_SUBTYPE, &MFVideoFormat_RGB32);
        hr = IMFSourceReader_SetCurrentMediaType(v->reader, MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, mt2);
        IMFMediaType_Release(mt2);
    }
    IMFMediaType_Release(mt);
    if (FAILED(hr)) { video_close(v); return 0; }

    IMFMediaType *cur = NULL;
    if (SUCCEEDED(IMFSourceReader_GetCurrentMediaType(v->reader, MF_SOURCE_READER_FIRST_VIDEO_STREAM, &cur)) && cur) {
        mf_get_size((IMFAttributes *)cur, &MF_MT_FRAME_SIZE, &v->vw, &v->vh);
        UINT32 fn = 30, fd = 1;
        if (SUCCEEDED(mf_get_ratio((IMFAttributes *)cur, &MF_MT_FRAME_RATE, &fn, &fd)) && fd)
            v->fps = (double)fn / (double)fd;
        IMFMediaType_Release(cur);
    }
    if (v->fps < 1.0 || v->fps > 240.0) v->fps = 30.0;
    if (!v->vw || !v->vh) { video_close(v); return 0; }

    PROPVARIANT pv;
    PropVariantInit(&pv);
    if (SUCCEEDED(IMFSourceReader_GetPresentationAttribute(v->reader, MF_SOURCE_READER_MEDIASOURCE,
                                                           &MF_PD_DURATION, &pv))) {
        if (pv.vt == VT_UI8) v->duration = (LONGLONG)pv.uhVal.QuadPart;
        else if (pv.vt == VT_I8) v->duration = pv.hVal.QuadPart;
    }
    PropVariantClear(&pv);

    v->ok = 1;
    return 1;
}

/* 1 = frame, 0 = end of stream, -1 = error */
static int video_read(video_t *v, unsigned char *frame, LONGLONG *ts_out) {
    for (;;) {
        DWORD flags = 0, streamIndex = 0;
        LONGLONG ts = 0;
        IMFSample *sample = NULL;
        HRESULT hr = IMFSourceReader_ReadSample(v->reader, MF_SOURCE_READER_FIRST_VIDEO_STREAM,
                                                0, &streamIndex, &flags, &ts, &sample);
        if (FAILED(hr)) { if (sample) IMFSample_Release(sample); return -1; }
        if (flags & MF_SOURCE_READERF_ERROR) {
            if (sample) IMFSample_Release(sample);
            return -1;
        }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
            if (sample) IMFSample_Release(sample);
            return 0;
        }
        if (flags & MF_SOURCE_READERF_STREAMTICK) {
            if (sample) IMFSample_Release(sample);
            continue;
        }
        if (!sample) continue;

        IMFMediaBuffer *buf = NULL;
        if (SUCCEEDED(IMFSample_ConvertToContiguousBuffer(sample, &buf)) && buf) {
            BYTE *data = NULL;
            DWORD maxlen = 0, curlen = 0;
            if (SUCCEEDED(IMFMediaBuffer_Lock(buf, &data, &maxlen, &curlen)) && data) {
                int stride = v->vh ? (int)(curlen / v->vh) : (int)v->vw * 4;
                if (stride < (int)v->vw * 4) stride = (int)v->vw * 4;
                for (UINT32 y = 0; y < v->vh; y++) {
                    const unsigned char *src = data + (size_t)y * stride;
                    unsigned char *dst = frame + (size_t)y * v->vw * 3;
                    for (UINT32 x = 0; x < v->vw; x++) {
                        dst[x * 3 + 0] = src[x * 4 + 2]; /* RGB32 is BGRX */
                        dst[x * 3 + 1] = src[x * 4 + 1];
                        dst[x * 3 + 2] = src[x * 4 + 0];
                    }
                }
                IMFMediaBuffer_Unlock(buf);
            }
            IMFMediaBuffer_Release(buf);
        }
        IMFSample_Release(sample);
        *ts_out = ts;
        return 1;
    }
}

static void video_seek(video_t *v, LONGLONG hns) {
    if (!v->reader) return;
    if (hns < 0) hns = 0;
    if (v->duration && hns > v->duration - 100000LL) hns = v->duration - 100000LL;
    IMFSourceReader_Flush(v->reader, MF_SOURCE_READER_FIRST_VIDEO_STREAM);
    PROPVARIANT pv;
    PropVariantInit(&pv);
    pv.vt = VT_I8;
    pv.hVal.QuadPart = hns;
    IMFSourceReader_SetCurrentPosition(v->reader, &g_guid_null, &pv);
    PropVariantClear(&pv);
    if (v->demo) v->demo_frame = (unsigned)(hns / 333333);
}

/* Procedural stand-in so the player is usable (and testable) without a file. */
static void demo_frame(video_t *v, unsigned char *frame, LONGLONG *ts) {
    const UINT32 w = v->vw, h = v->vh;
    double t = (double)v->demo_frame * 0.033;
    v->demo_frame++;
    for (UINT32 y = 0; y < h; y++) {
        double fy = (double)y / h;
        for (UINT32 x = 0; x < w; x++) {
            double fx = (double)x / w;
            double d = sin(fx * 9.0 + t * 1.7) + sin(fy * 7.0 - t * 1.1) +
                       sin((fx + fy) * 5.0 + t * 2.3) + sin(sqrt((fx - 0.5) * (fx - 0.5) + (fy - 0.5) * (fy - 0.5)) * 22.0 - t * 3.0);
            double r = 0.5 + 0.5 * sin(d * 1.1);
            double g = 0.5 + 0.5 * sin(d * 1.4 + 2.1);
            double b = 0.5 + 0.5 * sin(d * 0.9 + 4.2);
            double band = 0.35 + 0.65 * pow(fabs(sin(fy * 26.0 + t * 2.0)), 0.4);
            unsigned char *p = frame + ((size_t)y * w + x) * 3;
            p[0] = (unsigned char)(r * band * 255);
            p[1] = (unsigned char)(g * band * 255);
            p[2] = (unsigned char)(b * band * 255);
        }
    }
    *ts = (LONGLONG)v->demo_frame * 333333LL;
}

/* ---------------------------------------------------------------- helpers */

static void ms_to_hms(LONGLONG ms, char *out, size_t n) {
    if (ms < 0) ms = 0;
    long total = (long)(ms / 1000);
    long h = total / 3600, m = (total % 3600) / 60, s = total % 60;
    if (h > 0) snprintf(out, n, "%ld:%02ld:%02ld", h, m, s);
    else snprintf(out, n, "%02ld:%02ld", m, s);
}

static void touch_hud(void) {
    P.show_hud = 1;
    P.hud_until = GetTickCount64() + 2600;
    P.dirty = 1;
}

/* ------------------------------------------------------------------ input */

static void handle_key(video_t *v, WORD vk) {
    switch (vk) {
    case 'Q': case VK_ESCAPE:
        P.quit = 1;
        break;
    case VK_SPACE:
        P.paused = !P.paused;
        if (P.paused) P.paused_at = GetTickCount64();
        else if (P.paused_at) { P.paused_acc += GetTickCount64() - P.paused_at; P.paused_at = 0; }
        touch_hud();
        break;
    case 'H':
        P.show_hud = !P.show_hud;
        P.hud_until = GetTickCount64() + 2600;
        P.dirty = 1;
        break;
    case 'C':
        P.mode = (P.mode + 1) % 6;
        touch_hud();
        break;
    case 'F': {
        static const int levels[] = {0, 20, 45, 75, 100};
        static int li = 2;
        li = (li + 1) % 5;
        P.flicker = levels[li];
        touch_hud();
        break;
    }
    case VK_OEM_PLUS: case VK_ADD:
        P.density += 0.06;
        if (P.density > 1.0) P.density = 1.0;
        touch_hud();
        break;
    case VK_OEM_MINUS: case VK_SUBTRACT:
        P.density -= 0.06;
        if (P.density < 0.45) P.density = 0.45;
        touch_hud();
        break;
    case VK_LEFT: case VK_RIGHT: case VK_UP: case VK_DOWN: case 'R': {
        LONGLONG step = (vk == VK_LEFT || vk == VK_RIGHT) ? 10LL * 10000000LL : 60LL * 10000000LL;
        LONGLONG target = P.last_ts;
        if (vk == 'R') target = 0;
        else if (vk == VK_LEFT || vk == VK_DOWN) target -= step;
        else target += step;
        video_seek(v, target);
        P.resync = 1;
        P.ended = 0;
        touch_hud();
        break;
    }
    default: break;
    }
}

static void poll_input(video_t *v) {
    INPUT_RECORD ir;
    DWORD n = 0;
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    while (PeekConsoleInputW(in, &ir, 1, &n) && n > 0) {
        if (!ReadConsoleInputW(in, &ir, 1, &n) || n == 0) return;
        if (ir.EventType != KEY_EVENT) continue;
        if (!ir.Event.KeyEvent.bKeyDown) continue;
        handle_key(v, ir.Event.KeyEvent.wVirtualKeyCode);
        if (P.quit) return;
    }
}

/* ------------------------------------------------------------------- main */

static const wchar_t *pick_file(void) {
    static wchar_t path[MAX_PATH * 4];
    OPENFILENAMEW ofn;
    memset(&ofn, 0, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = GetConsoleWindow();
    ofn.lpstrFilter = L"Video\0*.mp4;*.mkv;*.avi;*.mov;*.webm;*.m4v;*.wmv;*.mpg;*.mpeg;*.ts;*.m2ts;*.flv\0"
                      L"All files\0*.*\0";
    ofn.lpstrFile = path;
    ofn.nMaxFile = MAX_PATH * 4;
    ofn.lpstrTitle = L"ascii-video - pick a video";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn)) return path;
    return NULL;
}

int main(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);

    /* 1 ms timer resolution: without it Sleep(1) can sleep a whole 15.6 ms
       tick and the picture starts to stutter */
    timeBeginPeriod(1);

    DWORD mode = 0;
    if (!GetConsoleMode(g_out, &mode) ||
        !SetConsoleMode(g_out, mode | ENABLE_PROCESSED_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING)) {
        const char *m = "ascii-video needs a console with ANSI support (Windows 10/11, or Windows Terminal).\r\n";
        write_raw(m, strlen(m));
        Sleep(5000);
        return 1;
    }
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    DWORD imode = 0;
    if (GetConsoleMode(in, &imode))
        SetConsoleMode(in, (imode & ~(ENABLE_QUICK_EDIT_MODE | ENABLE_MOUSE_INPUT)) | ENABLE_EXTENDED_FLAGS);

    const wchar_t *path = NULL;
    int demo = 0;
    {
        int argc = 0;
        LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        for (int i = 1; argv && i < argc; i++) {
            if (!wcscmp(argv[i], L"--demo") || !wcscmp(argv[i], L"-d")) { demo = 1; continue; }
            if (!wcscmp(argv[i], L"--help") || !wcscmp(argv[i], L"-h")) {
                const char *ht =
                    "\x1b[0m\r\n  ascii-video [file | --demo]\r\n\r\n"
                    "  drag a video onto ascii-video.exe, or start it with no arguments\r\n"
                    "  to pick a file. Everything is drawn with letters and digits.\r\n\r\n"
                    "  space  pause          <- ->  seek 10 s\r\n"
                    "  up/dn  seek 1 min     r      restart\r\n"
                    "  c      colour mode    f      flicker\r\n"
                    "  + -    image size     h      hide overlay\r\n"
                    "  q      quit\r\n";
                write_raw(ht, strlen(ht));
                return 0;
            }
            if (argv[i][0] != L'-' && !path) path = argv[i];
        }
    }

    int cols = 160, rows = 45;
    setup_console(&cols, &rows);

    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_FULL))) {
        print_error("Media Foundation will not start. On Windows 'N' editions install the Media Feature Pack.");
        Sleep(6000);
        restore_console();
        return 1;
    }

    if (!demo && !path) path = pick_file();
    if (!demo && !path) { restore_console(); return 0; }

    video_t v;
    memset(&v, 0, sizeof(v));
    if (demo) {
        v.vw = 480; v.vh = 270; v.fps = 30.0; v.ok = 1; v.demo = 1;
        v.duration = 0;
        wcscpy(v.name, L"-- demo --");
    } else {
        char msg[1024];
        snprintf(msg, sizeof(msg), "\x1b[0m\r\n  \x1b[38;2;120;255;170m>\x1b[0m opening %ls ...\r\n", path);
        write_raw(msg, strlen(msg));
        if (!video_open(&v, path)) {
            print_error("could not open this file (unknown format or missing codec)");
            Sleep(5000);
            MFShutdown();
            CoUninitialize();
            restore_console();
            return 1;
        }
    }

    size_t frame_bytes = (size_t)v.vw * v.vh * 3;
    unsigned char *frame = (unsigned char *)malloc(frame_bytes);
    if (!frame) { print_error("out of memory"); restore_console(); return 1; }
    memset(frame, 0, frame_bytes);

    ascii_ctx ctx;
    ascii_init(&ctx, cols, rows);
    P.density = 0.92;
    P.mode = 0;
    P.flicker = ctx.flicker;
    P.base_ts = -1;
    P.show_hud = 1;
    P.hud_until = GetTickCount64() + 4500;
    P.dirty = 1;

    unsigned seed = 0x1234567u;
    unsigned frame_no = 0;
    double frame_dur_ms = 1000.0 / v.fps;
    write_raw("\x1b[2J", 4);

    int have_frame = 0;
    LONGLONG last_rendered_ts = 0;
    /* the console can be the bottleneck on big grids: watch how long a frame
       takes and thin the image out if we cannot keep up */
    double cost_ms = 0.0;
    ULONGLONG cost_since = GetTickCount64();

    while (!P.quit) {
        poll_input(&v);
        if (P.quit) break;

        int ac = cols, ar = rows, top = 1;
        if (!visible_grid(&ac, &ar, &top)) { Sleep(20); continue; }

        int gc, gr, row0, col0;
        compute_grid(&v, ac, ar, top, &gc, &gr, &row0, &col0);
        if (gc != ctx.cols || gr != ctx.rows) {
            ascii_resize(&ctx, gc, gr);
            P.dirty = 1;
        }
        ctx.mode = P.mode;
        ctx.flicker = P.flicker;

        /* ---- decode / pace ---- */
        if (!P.paused && !P.ended) {
            LONGLONG ts = 0;
            int got = v.demo ? (demo_frame(&v, frame, &ts), 1) : video_read(&v, frame, &ts);
            if (got < 0) { print_error("decode error"); break; }
            if (got == 0) {
                P.ended = 1;
                P.dirty = 1;
            } else {
                ULONGLONG now = GetTickCount64();
                if (P.resync || P.base_ts < 0) {
                    P.resync = 0;
                    P.base_ts = ts;
                    P.wall0 = now;
                    P.paused_acc = 0;
                }
                double media_ms = (double)(ts - P.base_ts) / 10000.0;
                double wall_ms = (double)(now - P.wall0) - (double)P.paused_acc;
                if (media_ms > wall_ms) {
                    ULONGLONG until = now + (ULONGLONG)(media_ms - wall_ms);
                    while (GetTickCount64() < until) {
                        poll_input(&v);
                        if (P.quit || P.paused) break;
                        ULONGLONG left = until - GetTickCount64();
                        Sleep(left > 3 ? (DWORD)(left - 2) : 0);
                        if (left <= 3) break;
                    }
                    if (P.paused) { have_frame = 0; continue; }
                } else if (media_ms < wall_ms - frame_dur_ms * 2.5) {
                    P.last_ts = ts;
                    continue; /* late: drop this frame, take the next one */
                }
                P.last_ts = ts;
                have_frame = 1;
                last_rendered_ts = ts;
            }
        }

        /* ---- draw ---- */
        if (have_frame && (!P.paused || P.dirty)) {
            ULONGLONG t0 = GetTickCount64();
            size_t len = ascii_frame(&ctx, frame, (int)v.vw, (int)v.vh, (int)v.vw * 3,
                                     row0, col0, frame_no++, &seed);
            write_raw(ctx.out, len);
            cost_ms = cost_ms * 0.90 + (double)(GetTickCount64() - t0) * 0.10;
            P.dirty = 0;
            if (GetTickCount64() - cost_since > 2500) {
                cost_since = GetTickCount64();
                if (cost_ms > frame_dur_ms * 1.45 && P.density > 0.5) {
                    P.density -= 0.07;
                    if (P.density < 0.5) P.density = 0.5;
                    touch_hud();
                } else if (cost_ms < frame_dur_ms * 0.45 && P.density < 0.92) {
                    P.density += 0.05;
                    if (P.density > 0.92) P.density = 0.92;
                }
            }
        }

        if (P.show_hud && GetTickCount64() < P.hud_until) {
            char t[32], d[32], line[512];
            static const char *mode_name[6] = {"truecolour", "256 colours", "green", "amber", "ice", "mono"};
            ms_to_hms(last_rendered_ts / 10000, t, sizeof(t));
            if (v.duration) ms_to_hms(v.duration / 10000, d, sizeof(d));
            else strcpy(d, "--:--");
            snprintf(line, sizeof(line), " ascii-video  %s  %.0ffps  %s / %s  %s  flicker %d  %dx%d ",
                     v.demo ? "demo" : "video", v.fps, t, d, mode_name[P.mode % 6], P.flicker, ctx.cols, ctx.rows);
            hud_bar(&ctx, row0, line, 150, 255, 200);
            hud_bar(&ctx, row0 + ctx.rows - 1,
                    " space pause  <- -> 10s  up/down 1min  c colour  f flicker  +/- size  h hide  q quit ",
                    110, 210, 160);
        }
        if (P.paused) {
            char line[256];
            ms_to_hms(last_rendered_ts / 10000, line, sizeof(line));
            hud_bar(&ctx, row0 + ctx.rows / 2, " PAUSED - press space to continue ", 255, 225, 140);
        }
        if (P.ended) {
            hud_bar(&ctx, row0 + ctx.rows / 2, " END - press r to replay, q to quit ", 255, 140, 140);
        }

        if (P.paused || P.ended) Sleep(25);
    }

    video_close(&v);
    ascii_free(&ctx);
    free(frame);
    MFShutdown();
    CoUninitialize();
    restore_console();
    timeEndPeriod(1);
    return 0;
}
