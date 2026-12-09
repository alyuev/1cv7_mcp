// notice.cpp - the user sees that the agent works (see notice.h). Three owned popup windows of one class:
// the badge (toolbar row, top right of the main window), the banner (under the toolbars, centred) and the exit
// card (middle of the main window, topmost). Drawn with GDI in WM_PAINT, the banner fades out with layered alpha.
// Source encoding: cp1251.
#include "StdAfx.h"
#include <math.h>
#include "notice.h"
#include "mcp_page.h"
#include "forms.h"
#include "chat.h"

bool McpBrokerChatReady();

#ifndef WS_EX_NOACTIVATE
#define WS_EX_NOACTIVATE 0x08000000L
#endif
#ifndef WS_EX_LAYERED
#define WS_EX_LAYERED 0x00080000
#endif
#ifndef LWA_ALPHA
#define LWA_ALPHA 0x00000002
#endif
#ifndef IDC_HAND
#define IDC_HAND MAKEINTRESOURCE(32649)
#endif

bool g_mcpBadge = true;
bool g_mcpBanner = true;
bool g_mcpBannerMenu = true;
bool g_mcpConfirmExit = true;

enum { NK_BADGE = 1, NK_BANNER = 2, NK_CARD = 3, NK_WELCOME = 4 };

typedef BOOL(WINAPI* NoticeLayeredFn)(HWND, COLORREF, BYTE, DWORD);
static NoticeLayeredFn Layered() {
    static NoticeLayeredFn fn =
        (NoticeLayeredFn)GetProcAddress(GetModuleHandleA("user32.dll"), "SetLayeredWindowAttributes");
    return fn;
}

static std::wstring W(const std::string& utf8) {
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, NULL, 0);
    if(n <= 1) return std::wstring();
    wchar_t* b = new wchar_t[n];
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, b, n);
    std::wstring r(b);
    delete[] b;
    return r;
}

static HWND g_badge = NULL, g_banner = NULL, g_card = NULL;
static bool g_busy = false;
static DWORD g_last = 0, g_bannerUntil = 0;
static int g_bannerAlpha = 0;
static std::wstring g_bannerText, g_badgeText = L"AI";
static UINT g_timer = 0;
static HFONT g_font = NULL, g_bold = NULL, g_small = NULL, g_menuFont = NULL;
static RECT g_badgeRc = {0, 0, 0, 0};  // the badge in the menu bar (screen); empty when it is elsewhere
static bool g_bannerInMenu = false;     // the banner is placed in the menu bar now
// the card
static std::wstring g_cTitle, g_cNote, g_cCount, g_cCancel;
static bool g_cHasBtn = false, g_cCancelled = false;
static RECT g_cBtn;

static const DWORD IDLE_HIDE_MS = 15 * 60 * 1000;  // the badge goes away after 15 min without the agent
static const DWORD BANNER_KEEP_MS = 2500;          // the banner stays after the action ended

static void Fonts() {
    if(g_font) return;
    g_font = CreateFontA(-15, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, 5, 0, "Tahoma");
    g_bold = CreateFontA(-17, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, 5, 0, "Tahoma");
    g_small = CreateFontA(-12, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, 5, 0, "Tahoma");
    g_menuFont = CreateFontA(-12, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, 5, 0, "Tahoma");
}

static HWND MainFrame() {
    CWnd* w = AfxGetMainWnd();
    return w ? w->m_hWnd : NULL;
}

// the work area of the main window (MDI client) in screen coordinates
static bool WorkRect(RECT& r) {
    HWND mf = MainFrame();
    if(!mf || !IsWindowVisible(mf) || IsIconic(mf)) return false;
    HWND mdi = FindWindowExA(mf, NULL, "MDIClient", NULL);
    if(mdi && IsWindowVisible(mdi))
        GetWindowRect(mdi, &r);
    else {
        GetClientRect(mf, &r);
        MapWindowPoints(mf, NULL, (POINT*)&r, 2);
    }
    return r.right - r.left > 120 && r.bottom - r.top > 80;
}

static int TextWidth(HFONT f, const std::wstring& s) {
    HDC dc = GetDC(NULL);
    HGDIOBJ of = SelectObject(dc, f);
    SIZE sz = {0, 0};
    GetTextExtentPoint32W(dc, s.c_str(), (int)s.size(), &sz);
    SelectObject(dc, of);
    ReleaseDC(NULL, dc);
    return sz.cx;
}

static void RoundBox(HDC dc, const RECT& r, COLORREF fill, COLORREF border, int pen, int radius) {
    HBRUSH b = CreateSolidBrush(fill);
    HPEN p = CreatePen(pen ? PS_SOLID : PS_NULL, pen ? pen : 1, border);
    HGDIOBJ ob = SelectObject(dc, b), op = SelectObject(dc, p);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, radius, radius);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(b);
    DeleteObject(p);
}

bool McpBadgeRect(RECT& r) {
    if(!g_badge || !IsWindowVisible(g_badge)) return false;
    return GetWindowRect(g_badge, &r) != 0;
}

static void PaintBadge(HDC dc, const RECT& rc) {
    // orange: a tool runs; violet: a request of the AI window is out; grey: idle
    RoundBox(dc, rc, g_busy ? RGB(232, 118, 20) : McpChatBusy() ? RGB(122, 63, 209) : RGB(140, 140, 140),
             RGB(255, 255, 255), 0, rc.bottom);
    HGDIOBJ of = SelectObject(dc, g_small);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    RECT t = rc;
    DrawTextW(dc, g_badgeText.c_str(), -1, &t, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(dc, of);
}

const char* McpTr(const char* ru, const char* en, const char* bg);

static std::wstring Wide1251(const char* s) {
    int n = MultiByteToWideChar(1251, 0, s, -1, NULL, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L' ');
    if(n > 1) MultiByteToWideChar(1251, 0, s, -1, &w[0], n);
    return w;
}

static void PaintBanner(HDC dc, const RECT& rc) {
    RoundBox(dc, rc, RGB(38, 38, 40), RGB(0, 0, 0), 0, g_bannerInMenu ? rc.bottom : 14);
    // dot: orange while a tool runs; while the agent works on a request of the AI window - a softly pulsing green;
    // green when it has ended
    int cy = (rc.bottom - rc.top) / 2;
    RECT d = {12, cy - 5, 22, cy + 5};
    if(g_bannerInMenu) SetRect(&d, 7, cy - 3, 13, cy + 3);
    COLORREF dot = RGB(90, 200, 100);
    if(g_busy)
        dot = RGB(255, 140, 30);
    else if(McpChatBusy()) {
        double k = (sin(GetTickCount() / 1600.0 * 6.2832) + 1) / 2;  // 0..1, period 1.6 s
        dot = RGB((int)(40 + 80 * k), (int)(90 + 150 * k), (int)(50 + 80 * k));
    }
    RoundBox(dc, d, dot, RGB(0, 0, 0), 0, 10);
    HGDIOBJ of = SelectObject(dc, g_bannerInMenu ? g_menuFont : g_font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    RECT t = {g_bannerInMenu ? 18 : 32, 0, rc.right - (g_bannerInMenu ? 9 : 14), rc.bottom};
    DrawTextW(dc, g_bannerText.c_str(), -1, &t, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(dc, of);
}

static void PaintCard(HDC dc, const RECT& rc) {
    RECT r = rc;
    RoundBox(dc, r, RGB(255, 250, 236), RGB(226, 120, 0), 3, 18);
    SetBkMode(dc, TRANSPARENT);
    HGDIOBJ of = SelectObject(dc, g_bold);
    SetTextColor(dc, RGB(40, 30, 0));
    RECT t = {22, 16, rc.right - 22, 40};
    DrawTextW(dc, g_cTitle.c_str(), -1, &t, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(dc, g_font);
    t.top = 46;
    t.bottom = 66;
    DrawTextW(dc, g_cNote.c_str(), -1, &t, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    SetTextColor(dc, RGB(170, 80, 0));
    t.top = rc.bottom - 42;
    t.bottom = rc.bottom - 18;
    t.right = g_cHasBtn ? g_cBtn.left - 10 : rc.right - 22;
    DrawTextW(dc, g_cCount.c_str(), -1, &t, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    if(g_cHasBtn) {
        RoundBox(dc, g_cBtn, RGB(255, 255, 255), RGB(150, 150, 150), 1, 8);
        SetTextColor(dc, RGB(30, 30, 30));
        RECT b = g_cBtn;
        DrawTextW(dc, g_cCancel.c_str(), -1, &b, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }
    SelectObject(dc, of);
}

static void PaintWelcome(HDC dc, const RECT& rc);

static LRESULT CALLBACK NoticeProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    int kind = (int)GetWindowLong(h, GWL_USERDATA);
    switch(msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        // through a memory bitmap: no flicker when the text changes
        HDC m = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
        HGDIOBJ ob = SelectObject(m, bmp);
        HBRUSH bg = CreateSolidBrush(kind == NK_CARD ? RGB(255, 250, 236) : kind == NK_WELCOME ? RGB(246, 250, 255) : RGB(38, 38, 40));
        FillRect(m, &rc, bg);
        DeleteObject(bg);
        if(kind == NK_BADGE) PaintBadge(m, rc);
        else if(kind == NK_BANNER) PaintBanner(m, rc);
        else if(kind == NK_WELCOME) PaintWelcome(m, rc);
        else PaintCard(m, rc);
        BitBlt(dc, 0, 0, rc.right, rc.bottom, m, 0, 0, SRCCOPY);
        SelectObject(m, ob);
        DeleteObject(bmp);
        DeleteDC(m);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_NCHITTEST:
        return kind == NK_BANNER ? HTTRANSPARENT : HTCLIENT;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_SETCURSOR:
        if(kind == NK_BADGE || kind == NK_CARD) {
            POINT p;
            GetCursorPos(&p);
            ScreenToClient(h, &p);
            bool hand = kind == NK_BADGE || (g_cHasBtn && PtInRect(&g_cBtn, p));
            SetCursor(LoadCursor(NULL, hand ? IDC_HAND : IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_RBUTTONUP:
        if(kind == NK_BADGE) McpApplyActionWindow(TRUE);  // what the agent did: the actions window
        return 0;
    case WM_LBUTTONUP: {
        POINT p = {(short)LOWORD(lp), (short)HIWORD(lp)};
        if(kind == NK_BADGE) {
            if(McpBrokerChatReady())
                McpChatToggle();  // the AI window: a request to the agent
            else
                McpApplyActionWindow(TRUE);  // what the agent did: the actions window
        }
        else if(kind == NK_CARD && g_cHasBtn && PtInRect(&g_cBtn, p))
            g_cCancelled = true;
        return 0;
    }
    }
    return DefWindowProc(h, msg, wp, lp);
}

static HWND Create(int kind) {
    static bool reg = false;
    if(!reg) {
        WNDCLASSA wc;
        memset(&wc, 0, sizeof(wc));
        wc.lpfnWndProc = NoticeProc;
        wc.hInstance = g_hInstDll;
        wc.lpszClassName = "1cmcpNotice";
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        RegisterClassA(&wc);
        reg = true;
    }
    Fonts();
    DWORD ex = WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | (kind == NK_CARD || kind == NK_WELCOME ? WS_EX_TOPMOST : 0) |
               (kind == NK_BANNER && Layered() ? WS_EX_LAYERED : 0);
    HWND h = CreateWindowExA(ex, "1cmcpNotice", "", WS_POPUP, 0, 0, 10, 10, MainFrame(), NULL, g_hInstDll, NULL);
    if(h) SetWindowLong(h, GWL_USERDATA, kind);
    return h;
}

// move/size a notice window; a new size gets a rounded region
static void Place(HWND h, int x, int y, int w, int hh, int radius) {
    RECT cur;
    GetWindowRect(h, &cur);
    bool sized = cur.right - cur.left != w || cur.bottom - cur.top != hh;
    SetWindowPos(h, NULL, x, y, w, hh, SWP_NOACTIVATE | SWP_NOZORDER | SWP_SHOWWINDOW);
    if(sized) SetWindowRgn(h, CreateRoundRectRgn(0, 0, w + 1, hh + 1, radius, radius), TRUE);
}

static void Hide(HWND h) {
    if(h && IsWindowVisible(h)) ShowWindow(h, SW_HIDE);
}

static void LayoutBadge(const RECT& wr) {
    if(!g_badge) g_badge = Create(NK_BADGE);
    if(!g_badge) return;
    int w = TextWidth(g_small, g_badgeText) + 18, hh = 18;
    if(w < 30) w = 30;
    HWND mf = MainFrame();
    RECT mr;
    GetWindowRect(mf, &mr);
    // the menu bar: right above the client area; its right end is free (menu items are on the left), but a maximized
    // form puts its min/restore/close buttons there
    POINT c = {0, 0};
    ClientToScreen(mf, &c);
    int mh = GetSystemMetrics(SM_CYMENU);
    if(GetMenu(mf) && c.y - mh >= mr.top) {
        int right = mr.right - GetSystemMetrics(SM_CXFRAME) - 6;
        HWND mdi = FindWindowExA(mf, NULL, "MDIClient", NULL);
        BOOL maxed = FALSE;
        if(mdi && SendMessage(mdi, WM_MDIGETACTIVE, 0, (LPARAM)&maxed) && maxed) right -= 3 * GetSystemMetrics(SM_CXMENUSIZE) + 6;
        if(hh > mh - 2) hh = mh - 2;
        Place(g_badge, right - w, c.y - mh + (mh - hh) / 2 - 1, w, hh, hh);
        SetRect(&g_badgeRc, right - w, c.y - mh + (mh - hh) / 2 - 1, right, c.y - mh + (mh - hh) / 2 - 1 + hh);
        return;
    }
    SetRectEmpty(&g_badgeRc);
    int y = wr.top - hh - 5;  // no menu bar: in the toolbar row, right of the buttons
    if(y < mr.top + 30) y = wr.top + 6;
    Place(g_badge, wr.right - w - 10, y, w, hh, hh);
}

// free room of the menu bar (screen): from the last menu item to the badge (or to the right end, as the badge does)
static bool MenuBarRoom(RECT& r) {
    HWND mf = MainFrame();
    HMENU menu = mf ? GetMenu(mf) : NULL;
    if(!menu) return false;
    RECT mr;
    GetWindowRect(mf, &mr);
    POINT c = {0, 0};
    ClientToScreen(mf, &c);
    int mh = GetSystemMetrics(SM_CYMENU);
    if(c.y - mh < mr.top) return false;
    int right = mr.right - GetSystemMetrics(SM_CXFRAME) - 6;
    HWND mdi = FindWindowExA(mf, NULL, "MDIClient", NULL);
    BOOL maxed = FALSE;
    if(mdi && SendMessage(mdi, WM_MDIGETACTIVE, 0, (LPARAM)&maxed) && maxed) right -= 3 * GetSystemMetrics(SM_CXMENUSIZE) + 6;
    if(g_badge && IsWindowVisible(g_badge) && !IsRectEmpty(&g_badgeRc)) right = g_badgeRc.left - 6;
    int left = mr.left + 10;
    for(int i = GetMenuItemCount(menu) - 1; i >= 0; i--) {
        RECT ir;
        if(GetMenuItemRect(mf, menu, i, &ir) && ir.right > ir.left) {
            left = ir.right + 12;
            break;
        }
    }
    SetRect(&r, left, c.y - mh, right, c.y);
    return right - left >= 140;  // too narrow: centred under the toolbars as before
}

static void LayoutBanner(const RECT& wr) {
    if(!g_banner) g_banner = Create(NK_BANNER);
    if(!g_banner) return;
    RECT mb;
    if(g_mcpBannerMenu && MenuBarRoom(mb)) {
        int mh = mb.bottom - mb.top, hh = mh - 2;
        if(hh > 18) hh = 18;
        int w = TextWidth(g_menuFont, g_bannerText) + 30;
        if(w > mb.right - mb.left) w = mb.right - mb.left;  // a long action is cut with ...
        if(!g_bannerInMenu) InvalidateRect(g_banner, NULL, TRUE);  // mode changed: repaint with the right font
        g_bannerInMenu = true;
        Place(g_banner, mb.right - w, mb.top + (mh - hh) / 2 - 1, w, hh, hh);
        return;
    }
    if(g_bannerInMenu) InvalidateRect(g_banner, NULL, TRUE);
    g_bannerInMenu = false;
    int ww = wr.right - wr.left;
    int w = TextWidth(g_font, g_bannerText) + 50;
    if(w < 320) w = 320;
    if(w > ww * 7 / 10) w = ww * 7 / 10;
    Place(g_banner, wr.left + (ww - w) / 2, wr.top + 8, w, 32, 14);
}

static VOID CALLBACK NoticeTimer(HWND, UINT, UINT, DWORD);

static void Tick(bool repaint) {
    DWORD now = GetTickCount();
    RECT wr;
    bool area = WorkRect(wr);
    bool badgeOn = area && g_mcpBadge && (g_busy || now - g_last < IDLE_HIDE_MS || McpBrokerChatReady());
    if(badgeOn) {
        LayoutBadge(wr);
        static bool chatWas = false;
        bool chatNow = McpChatBusy();
        if((repaint || chatNow != chatWas) && g_badge) RedrawWindow(g_badge, NULL, NULL, RDW_INVALIDATE | RDW_UPDATENOW);
        chatWas = chatNow;
    } else
        Hide(g_badge);
    bool chatBusy = McpChatBusy();  // the agent works on a request of the AI window: the banner stays, the dot pulses
    if(chatBusy && g_mcpBanner && area && g_bannerText.empty()) {
        g_bannerText = Wide1251(McpTr("Агент работает над запросом", "The agent is working on the request", "Агентът работи по заявката"));
        g_bannerAlpha = 235;
    }
    bool bannerOn = area && g_mcpBanner && !g_bannerText.empty() && (g_busy || chatBusy || g_bannerAlpha > 0);
    if(bannerOn) {
        int a = 235;
        if(!g_busy && !chatBusy && now > g_bannerUntil) a = g_bannerAlpha - 25;  // fade out
        if(a <= 0) {
            g_bannerAlpha = 0;
            g_bannerText.erase();
            Hide(g_banner);
        } else {
            g_bannerAlpha = a;
            LayoutBanner(wr);
            if(g_banner && Layered()) Layered()(g_banner, 0, (BYTE)a, LWA_ALPHA);
            if((repaint || chatBusy) && g_banner) RedrawWindow(g_banner, NULL, NULL, RDW_INVALIDATE | RDW_UPDATENOW);
        }
    } else
        Hide(g_banner);
    bool need = badgeOn || chatBusy || (g_banner && IsWindowVisible(g_banner));
    if(need && !g_timer) g_timer = SetTimer(NULL, 0, 100, NoticeTimer);
    if(!need && g_timer) {
        KillTimer(NULL, g_timer);
        g_timer = 0;
    }
}

static VOID CALLBACK NoticeTimer(HWND, UINT, UINT, DWORD) {
    Tick(false);
}

void McpNoticeBegin(const std::string& action, const std::string& badgeLabel) {
    g_busy = true;
    g_last = GetTickCount();
    if(!badgeLabel.empty()) g_badgeText = W(badgeLabel);
    if(!action.empty() && g_mcpBanner) {
        g_bannerText = W(action);
        g_bannerAlpha = 235;
    }
    Tick(true);  // drawn now: the main thread is busy until the tool ends
}

void McpNoticePoke() {
    Tick(false);
}

void McpNoticeEnd() {
    g_busy = false;
    g_last = GetTickCount();
    g_bannerUntil = g_last + BANNER_KEEP_MS;
    Tick(true);
}

bool McpAnimOk() {
    // Animate: 0 off, 1 on except in a remote (terminal) session - every frame goes the wire there, 2 on everywhere
    int a = GetPrivateProfileIntA("Chat", "Animate", 1, McpSettingsPath());
    if(a == 1 && GetSystemMetrics(0x1000 /* SM_REMOTESESSION */)) return false;
    return a != 0;
}

static LRESULT CALLBACK GhostProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if(msg == WM_ERASEBKGND) return 1;
    if(msg == WM_NCHITTEST) return HTTRANSPARENT;
    if(msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProc(h, msg, wp, lp);
}

static void GhostPaint(HWND g, int w, int hh, HBITMAP snap, int sw, int sh) {
    HDC dc = GetDC(g);
    if(snap) {
        HDC m = CreateCompatibleDC(dc);
        HGDIOBJ ob = SelectObject(m, snap);
        SetStretchBltMode(dc, HALFTONE);
        SetBrushOrgEx(dc, 0, 0, NULL);
        StretchBlt(dc, 0, 0, w, hh, m, 0, 0, sw, sh, SRCCOPY);
        SelectObject(m, ob);
        DeleteDC(m);
    } else {  // the outline of a window: white body, blue frame, a title strip
        RECT r = {0, 0, w, hh};
        HBRUSH b = CreateSolidBrush(RGB(255, 255, 255));
        FillRect(dc, &r, b);
        DeleteObject(b);
        RECT t = {0, 0, w, hh < 60 ? hh / 4 : 22};
        b = CreateSolidBrush(RGB(214, 228, 248));
        FillRect(dc, &t, b);
        DeleteObject(b);
        b = CreateSolidBrush(RGB(20, 90, 220));
        FrameRect(dc, &r, b);
        InflateRect(&r, -1, -1);
        FrameRect(dc, &r, b);
        DeleteObject(b);
    }
    ReleaseDC(g, dc);
}

void McpFly(const RECT& from, const RECT& to, int ms, HBITMAP snap, int sw, int sh, int style) {
    if(!McpAnimOk() || ms <= 0) return;
    static bool reg = false;
    if(!reg) {
        WNDCLASSA wc;
        memset(&wc, 0, sizeof(wc));
        wc.lpfnWndProc = GhostProc;
        wc.hInstance = g_hInstDll;
        wc.lpszClassName = "1cmcpGhost";
        RegisterClassA(&wc);
        reg = true;
    }
    bool spot = style == 1 && Layered();
    HWND g = CreateWindowExA(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST | (spot ? WS_EX_LAYERED : 0), "1cmcpGhost",
                             "", WS_POPUP, from.left, from.top, 1, 1, MainFrame(), NULL, g_hInstDll, NULL);
    if(!g) return;
    if(spot) Layered()(g, 0, 120, LWA_ALPHA);
    DWORD t0 = GetTickCount();
    for(;;) {
        int el = (int)(GetTickCount() - t0);
        double f = el >= ms ? 1.0 : (double)el / ms;
        f = f * f * (3 - 2 * f);  // smooth start and end
        int l = from.left + (int)((to.left - from.left) * f), t = from.top + (int)((to.top - from.top) * f);
        int r = from.right + (int)((to.right - from.right) * f), b = from.bottom + (int)((to.bottom - from.bottom) * f);
        int w = r - l < 4 ? 4 : r - l, hh = b - t < 4 ? 4 : b - t;
        SetWindowPos(g, HWND_TOPMOST, l, t, w, hh, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        if(style == 1) {
            HDC dc = GetDC(g);
            RECT rr = {0, 0, w, hh};
            HBRUSH b = CreateSolidBrush(RGB(255, 150, 0));
            FillRect(dc, &rr, b);
            DeleteObject(b);
            b = CreateSolidBrush(RGB(225, 30, 30));
            FrameRect(dc, &rr, b);
            DeleteObject(b);
            ReleaseDC(g, dc);
        } else
            GhostPaint(g, w, hh, snap, sw, sh);
        GdiFlush();
        if(el >= ms) break;
        Sleep(15);
    }
    DestroyWindow(g);
}

HBITMAP McpSnapScreen(const RECT& r) {
    int w = r.right - r.left, hh = r.bottom - r.top;
    if(w <= 0 || hh <= 0) return NULL;
    HDC sdc = GetDC(NULL);
    HDC m = CreateCompatibleDC(sdc);
    HBITMAP b = CreateCompatibleBitmap(sdc, w, hh);
    HGDIOBJ ob = SelectObject(m, b);
    BitBlt(m, 0, 0, w, hh, sdc, r.left, r.top, SRCCOPY);
    SelectObject(m, ob);
    DeleteDC(m);
    ReleaseDC(NULL, sdc);
    return b;
}

bool McpFlyFromBadge(const RECT& to) {
    static DWORD last = 0;
    RECT from;
    if(!McpAnimOk() || !McpBadgeRect(from)) return false;
    if(abs(from.left - to.left) < 8 && abs(from.top - to.top) < 8) return false;  // that is the badge itself
    RECT mr;  // the whole main window (or most of it): the eye needs no guide there
    HWND mf = MainFrame();
    if(mf && GetWindowRect(mf, &mr) && (to.right - to.left) * 2 > mr.right - mr.left && (to.bottom - to.top) * 2 > mr.bottom - mr.top)
        return false;
    if(last && GetTickCount() - last < 1500) return false;  // a series of highlights: only the first one flies
    last = GetTickCount();
    McpFly(from, to, 300, NULL, 0, 0, 1);
    return true;
}

// ---- the welcome card: shown in the middle, after the hold it flies into the badge
static HWND g_wel = NULL;
static std::wstring g_wTitle, g_wNote;
static UINT g_welTimer = 0;
static DWORD g_welT0 = 0;
static int g_welHold = 0, g_welX = 0, g_welY = 0;
static const int WEL_IN_MS = 700;  // fade in and rise

static void PaintWelcome(HDC dc, const RECT& rc) {
    RECT r = rc;
    RoundBox(dc, r, RGB(246, 250, 255), RGB(20, 90, 220), 3, 18);
    RECT ai = {22, (rc.bottom - 34) / 2, 22 + 52, (rc.bottom - 34) / 2 + 34};  // the badge, big
    RoundBox(dc, ai, RGB(95, 95, 100), RGB(95, 95, 100), 0, 34);
    SetBkMode(dc, TRANSPARENT);
    HGDIOBJ of = SelectObject(dc, g_bold);
    SetTextColor(dc, RGB(255, 255, 255));
    DrawTextW(dc, g_badgeText.c_str(), -1, &ai, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SetTextColor(dc, RGB(15, 50, 120));
    RECT t = {92, 26, rc.right - 22, 52};
    DrawTextW(dc, g_wTitle.c_str(), -1, &t, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(dc, g_font);
    SetTextColor(dc, RGB(40, 40, 50));
    t.top = 58;
    t.bottom = rc.bottom - 16;
    DrawTextW(dc, g_wNote.c_str(), -1, &t, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
    SelectObject(dc, of);
}

static VOID CALLBACK WelTimer(HWND, UINT, UINT, DWORD) {
    if(!g_wel) return;
    int el = (int)(GetTickCount() - g_welT0);
    if(el <= WEL_IN_MS + 40 && McpAnimOk() && Layered()) {
        double f = el >= WEL_IN_MS ? 1.0 : (double)el / WEL_IN_MS;
        f = 1 - (1 - f) * (1 - f) * (1 - f);  // fast start, soft end
        Layered()(g_wel, 0, (BYTE)(255 * f), LWA_ALPHA);
        SetWindowPos(g_wel, HWND_TOPMOST, g_welX, g_welY + (int)(24 * (1 - f)), 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
        return;
    }
    if(el < g_welHold) return;
    KillTimer(NULL, g_welTimer);
    g_welTimer = 0;
    RECT from, to;
    GetWindowRect(g_wel, &from);
    int w = from.right - from.left, hh = from.bottom - from.top;
    HBITMAP snap = NULL;
    if(McpAnimOk()) {  // a picture of the card for the flight
        HDC sdc = GetDC(NULL);
        HDC m = CreateCompatibleDC(sdc);
        snap = CreateCompatibleBitmap(sdc, w, hh);
        HGDIOBJ ob = SelectObject(m, snap);
        RECT rc = {0, 0, w, hh};
        HBRUSH bg = CreateSolidBrush(RGB(246, 250, 255));
        FillRect(m, &rc, bg);
        DeleteObject(bg);
        PaintWelcome(m, rc);
        SelectObject(m, ob);
        DeleteDC(m);
        ReleaseDC(NULL, sdc);
    }
    Hide(g_wel);
    if(!McpBadgeRect(to)) {  // no badge (yet): the top right corner of the main window
        HWND mf = MainFrame();
        RECT mr;
        GetWindowRect(mf, &mr);
        SetRect(&to, mr.right - 60, mr.top + 4, mr.right - 30, mr.top + 22);
    }
    if(snap) {
        McpFly(from, to, 550, snap, w, hh);
        DeleteObject(snap);
    }
}

int McpNoticeWelcome(const std::string& title, const std::string& note, int holdMs) {
    HWND mf = MainFrame();
    RECT wr;
    if(!mf) return 0;
    if(!WorkRect(wr)) GetWindowRect(mf, &wr);
    Fonts();
    if(!g_wel) g_wel = Create(NK_WELCOME);
    if(!g_wel) return 0;
    g_wTitle = W(title);
    g_wNote = W(note);
    int w = TextWidth(g_bold, g_wTitle) + 120;
    if(w < 460) w = 460;
    if(w > wr.right - wr.left - 40) w = wr.right - wr.left - 40;
    int hh = 120;
    int x = wr.left + (wr.right - wr.left - w) / 2, y = wr.top + (wr.bottom - wr.top - hh) / 2;
    bool fade = McpAnimOk() && Layered();
    if(fade) {
        SetWindowLong(g_wel, GWL_EXSTYLE, GetWindowLong(g_wel, GWL_EXSTYLE) | WS_EX_LAYERED);
        Layered()(g_wel, 0, 0, LWA_ALPHA);
    }
    g_welX = x;
    g_welY = y;
    Place(g_wel, x, fade ? y + 24 : y, w, hh, 18);
    SetWindowPos(g_wel, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    RedrawWindow(g_wel, NULL, NULL, RDW_INVALIDATE | RDW_UPDATENOW);
    g_welT0 = GetTickCount();
    g_welHold = holdMs;
    if(g_welTimer) KillTimer(NULL, g_welTimer);
    g_welTimer = SetTimer(NULL, 0, 15, WelTimer);
    return holdMs + (McpAnimOk() ? 600 : 100);
}

bool McpNoticeConfirmExit(const McpExitTexts& t) {
    HWND mf = MainFrame();
    RECT wr;
    if(!mf) return true;
    if(!WorkRect(wr)) GetWindowRect(mf, &wr);
    Fonts();
    if(!g_card) g_card = Create(NK_CARD);
    if(!g_card) return true;
    g_cTitle = W(t.title);
    g_cNote = W(t.note);
    g_cCancel = W(t.cancel);
    g_cHasBtn = g_mcpConfirmExit;
    g_cCancelled = false;
    // wide enough for the title and the agent's note (no "..." cut), but not wider than the work area
    int w = TextWidth(g_bold, g_cTitle) + 50;
    int wn = TextWidth(g_font, g_cNote) + 50;
    if(wn > w) w = wn;
    if(w < 420) w = 420;
    if(w > wr.right - wr.left - 40) w = wr.right - wr.left - 40;
    int hh = 132;
    g_cBtn.right = w - 22;
    g_cBtn.left = g_cBtn.right - (TextWidth(g_font, g_cCancel) + 36);
    g_cBtn.bottom = hh - 16;
    g_cBtn.top = g_cBtn.bottom - 30;
    int x = wr.left + (wr.right - wr.left - w) / 2, y = wr.top + (wr.bottom - wr.top - hh) / 2;
    RECT badge;
    if(McpAnimOk() && McpBadgeRect(badge)) {  // the card comes out of the badge
        g_cCount = g_mcpConfirmExit ? std::wstring() : W(t.closing);
        HDC sdc = GetDC(NULL);
        HDC m = CreateCompatibleDC(sdc);
        HBITMAP snap = CreateCompatibleBitmap(sdc, w, hh);
        HGDIOBJ ob = SelectObject(m, snap);
        RECT rc = {0, 0, w, hh};
        HBRUSH bg = CreateSolidBrush(RGB(255, 250, 236));
        FillRect(m, &rc, bg);
        DeleteObject(bg);
        PaintCard(m, rc);
        SelectObject(m, ob);
        DeleteDC(m);
        ReleaseDC(NULL, sdc);
        RECT to = {x, y, x + w, y + hh};
        McpFly(badge, to, 350, snap, w, hh);
        DeleteObject(snap);
    }
    Place(g_card, x, y, w, hh, 18);
    SetWindowPos(g_card, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    bool front = GetForegroundWindow() == mf;
    int total = g_mcpConfirmExit ? 5000 : 1500, shown = -1;
    DWORD t0 = GetTickCount();
    for(;;) {
        int el = (int)(GetTickCount() - t0);
        if(g_cCancelled || el >= total) break;
        int left = (total - el + 999) / 1000;
        if(left != shown) {
            shown = left;
            if(g_mcpConfirmExit) {
                char buf[256];
                std::string f = t.countFmt;
                _snprintf(buf, sizeof(buf) - 1, f.c_str(), left);
                buf[sizeof(buf) - 1] = 0;
                g_cCount = W(buf);
            } else
                g_cCount = W(t.closing);
            RedrawWindow(g_card, NULL, NULL, RDW_INVALIDATE | RDW_UPDATENOW);
            if(!front) FlashWindow(mf, TRUE);  // 1C behind other windows: its taskbar button blinks
        }
        // only the card's own messages (paint, mouse) - no 1C message, no other task meanwhile
        MSG m;
        while(PeekMessageA(&m, g_card, 0, 0, PM_REMOVE)) {
            TranslateMessage(&m);
            DispatchMessageA(&m);
        }
        Sleep(30);
    }
    bool go = !g_cCancelled;
    if(go) {  // the last words stay on screen until 1C closes
        g_cHasBtn = false;
        g_cCount = W(t.closing);
        RedrawWindow(g_card, NULL, NULL, RDW_INVALIDATE | RDW_UPDATENOW);
    } else
        Hide(g_card);
    if(!front) FlashWindow(mf, FALSE);
    return go;
}

void McpNoticeExitDone() {
    Hide(g_card);
}

void McpNoticeStop() {
    g_busy = false;
    g_bannerText.erase();
    g_bannerAlpha = 0;
    g_last = 0;
    Hide(g_badge);
    Hide(g_banner);
    Hide(g_card);
    Hide(g_wel);
    if(g_timer) {
        KillTimer(NULL, g_timer);
        g_timer = 0;
    }
}
