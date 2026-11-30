// chat.cpp - the AI window: the 1C user types a request, it goes to the broker, an AI agent that listens
// (tool wait_request of the broker) takes it, works in this base and answers here (reply_request).
// Main thread only, except OnBrokerChat / AskThread (they only post messages). Source encoding: CP1251.
#include "StdAfx.h"
#include "chat.h"
#include "notice.h"
#include "textconv.h"
#include "json.h"
#include "mcp_broker.h"
#include <process.h>

extern HINSTANCE g_hInstDll;
#ifndef HWND_MESSAGE
#define HWND_MESSAGE ((HWND)-3)
#endif

#ifndef IDC_HAND
#define IDC_HAND MAKEINTRESOURCE(32649)
#endif

// from 1cmcp.cpp
bool McpBrokerChatReady();
CString McpBrokerBaseTitle();
CString McpUserName1C();
bool McpBrokerAskBlocking(const std::string& textUtf8, const std::string& userUtf8, std::string& resp, std::string& err);

enum { WM_CHAT_IN = WM_APP + 71, WM_CHAT_ASKED = WM_APP + 72 };
enum { ID_HIST = 101, ID_INPUT = 102, ID_SEND = 103, ID_STATE = 104 };

static HWND g_rcv = NULL, g_win = NULL, g_hist = NULL, g_input = NULL, g_send = NULL, g_state = NULL;
static HFONT g_font = NULL;
static WNDPROC g_inputProc = NULL;
static bool g_waiting = false;  // a request is out, no "done" yet

static HWND MainFrame() {
    CWnd* w = AfxGetMainWnd();
    return w ? w->m_hWnd : NULL;
}

static void Append(const CString& who, const CString& text) {
    if(!g_hist) return;
    CString t = text;
    t.Replace("\r\n", "\n");
    t.Replace("\n", "\r\n");
    CString line;
    if(GetWindowTextLength(g_hist) > 0) line = who.IsEmpty() ? "\r\n" : "\r\n\r\n";
    if(!who.IsEmpty()) line += who + ": ";
    line += t;
    int n = GetWindowTextLength(g_hist);
    if(n > 60000) {  // keep the history short
        SendMessage(g_hist, EM_SETSEL, 0, 20000);
        SendMessage(g_hist, EM_REPLACESEL, FALSE, (LPARAM) "");
        n = GetWindowTextLength(g_hist);
    }
    SendMessage(g_hist, EM_SETSEL, n, n);
    SendMessage(g_hist, EM_REPLACESEL, FALSE, (LPARAM)(LPCSTR)line);
    SendMessage(g_hist, EM_SCROLLCARET, 0, 0);
}

static void SetState(const CString& s) {
    if(g_state) SetWindowTextA(g_state, s);
}

static void Layout() {
    if(!g_win) return;
    RECT rc;
    GetClientRect(g_win, &rc);
    int w = rc.right, h = rc.bottom, m = 8, inH = 54, bw = 92, st = 18;
    MoveWindow(g_hist, m, m, w - 2 * m, h - inH - st - 4 * m, TRUE);
    MoveWindow(g_state, m, h - inH - st - 2 * m, w - 2 * m, st, TRUE);
    MoveWindow(g_input, m, h - inH - m, w - bw - 3 * m, inH, TRUE);
    MoveWindow(g_send, w - bw - m, h - inH - m, bw, inH, TRUE);
}

struct AskJob {
    std::string text, user;
};

static unsigned __stdcall AskThread(void* p) {
    AskJob* j = (AskJob*)p;
    std::string resp, err;
    bool ok = McpBrokerAskBlocking(j->text, j->user, resp, err);
    std::string* out = new std::string(ok ? resp : "!" + err);
    if(!g_rcv || !PostMessage(g_rcv, WM_CHAT_ASKED, 0, (LPARAM)out)) delete out;
    delete j;
    return 0;
}

static void Send() {
    char buf[4100];
    GetWindowTextA(g_input, buf, sizeof(buf));
    CString t = buf;
    t.TrimLeft();
    t.TrimRight();
    if(t.IsEmpty()) return;
    if(!McpBrokerChatReady()) {
        Append("", "Нет связи с MCP-брокером (Сервис > Параметры > MCP). Запрос не отправлен.");
        return;
    }
    Append("Вы", t);
    SetWindowTextA(g_input, "");
    SetState("Отправляю...");
    g_waiting = true;
    AskJob* j = new AskJob;
    j->text = Cp1251ToUtf8((LPCSTR)t);
    j->user = Cp1251ToUtf8((LPCSTR)McpUserName1C());
    unsigned tid;
    HANDLE h = (HANDLE)_beginthreadex(NULL, 0, AskThread, j, 0, &tid);
    if(h) CloseHandle(h);
    else delete j;
}

static LRESULT CALLBACK InputProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if(msg == WM_KEYDOWN && wp == VK_RETURN && !(GetKeyState(VK_SHIFT) & 0x8000)) {
        Send();
        return 0;
    }
    if(msg == WM_CHAR && (wp == '\r' || wp == '\n') && !(GetKeyState(VK_SHIFT) & 0x8000)) return 0;
    if(msg == WM_KEYDOWN && wp == VK_ESCAPE) {
        ShowWindow(g_win, SW_HIDE);
        return 0;
    }
    if(msg == WM_GETDLGCODE) return CallWindowProc(g_inputProc, h, msg, wp, lp) | DLGC_WANTALLKEYS;
    return CallWindowProc(g_inputProc, h, msg, wp, lp);
}

static LRESULT CALLBACK ChatProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch(msg) {
    case WM_SIZE:
        Layout();
        return 0;
    case WM_GETMINMAXINFO: {
        MINMAXINFO* mm = (MINMAXINFO*)lp;
        mm->ptMinTrackSize.x = 320;
        mm->ptMinTrackSize.y = 220;
        return 0;
    }
    case WM_COMMAND:
        if(LOWORD(wp) == ID_SEND) {
            Send();
            SetFocus(g_input);
        }
        return 0;
    case WM_ACTIVATE:
        if(LOWORD(wp) != WA_INACTIVE && g_input) SetFocus(g_input);
        return 0;
    case WM_CTLCOLORSTATIC:
        if((HWND)lp == g_hist) {  // read-only edit: white like a chat, not grey
            SetTextColor((HDC)wp, RGB(20, 20, 20));
            SetBkColor((HDC)wp, RGB(255, 255, 255));
            return (LRESULT)GetStockObject(WHITE_BRUSH);
        }
        if((HWND)lp == g_state) {
            SetTextColor((HDC)wp, RGB(110, 110, 110));
            SetBkColor((HDC)wp, GetSysColor(COLOR_BTNFACE));
            return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);
        }
        break;
    case WM_CLOSE:
        ShowWindow(h, SW_HIDE);  // keep the history
        return 0;
    }
    return DefWindowProc(h, msg, wp, lp);
}

static LRESULT CALLBACK RcvProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if(msg == WM_CHAT_ASKED) {
        std::string* s = (std::string*)lp;
        if(!s->empty() && (*s)[0] == '!') {
            Append("", CString("Не удалось отправить запрос: ") + Utf8ToCp1251(s->substr(1)).c_str());
            SetState("");
            g_waiting = false;
        } else {
            JVal v;
            std::string e;
            JVal::parse(*s, v, e);
            const JVal& l = v.get("listeners");
            if(l.isArr() && l.size() > 0)
                SetState("Запрос отправлен, агент слушает - сейчас возьмёт.");
            else {
                SetState("Запрос ждёт агента.");
                Append("", "Сейчас ни один ИИ-агент не слушает запросы этой базы. Запрос подождёт до часа. Попросите в "
                           "Claude: «слушай запросы из 1С» (инструмент wait_request сервера 1c).");
            }
        }
        delete s;
        return 0;
    }
    if(msg == WM_CHAT_IN) {
        std::string* s = (std::string*)lp;
        JVal v;
        std::string e;
        if(JVal::parse(*s, v, e)) {
            std::string kind = v.get("kind").asStr();
            CString text = Utf8ToCp1251(v.get("text").asStr()).c_str();
            McpChatShow();
            if(kind == "taken")
                SetState(text + "...");
            else {
                Append("AI", text);
                if(kind == "done") {
                    g_waiting = false;
                    SetState("Готово.");
                    FlashWindow(g_win, TRUE);
                } else
                    SetState("Агент работает...");
            }
        }
        delete s;
        return 0;
    }
    return DefWindowProc(h, msg, wp, lp);
}

// poll thread of the broker
static void OnBrokerChat(const std::string& json) {
    std::string* s = new std::string(json);
    if(!g_rcv || !PostMessage(g_rcv, WM_CHAT_IN, 0, (LPARAM)s)) delete s;
}

static VOID CALLBACK PokeTimer(HWND, UINT, UINT, DWORD) {
    McpNoticePoke();
}

void McpChatInit() {
    if(g_rcv) return;
    WNDCLASSA wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = RcvProc;
    wc.hInstance = g_hInstDll;
    wc.lpszClassName = "1cmcpChatRcv";
    RegisterClassA(&wc);
    g_rcv = CreateWindowA("1cmcpChatRcv", "", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, g_hInstDll, NULL);
    McpBroker::SetChatHandler(OnBrokerChat);
    SetTimer(NULL, 0, 2000, PokeTimer);
}

static void Create() {
    WNDCLASSA wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = ChatProc;
    wc.hInstance = g_hInstDll;
    wc.lpszClassName = "1cmcpChat";
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    RegisterClassA(&wc);
    if(!g_font) g_font = CreateFontA(-13, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, 5, 0, "Tahoma");
    CString title = "AI - " + McpBrokerBaseTitle();
    g_win = CreateWindowExA(WS_EX_TOOLWINDOW, "1cmcpChat", title,
                            WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_CLIPCHILDREN, 0, 0, 440, 360,
                            MainFrame(), NULL, g_hInstDll, NULL);
    if(!g_win) return;
    g_hist = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", "",
                             WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL, 0, 0, 10,
                             10, g_win, (HMENU)ID_HIST, g_hInstDll, NULL);
    g_state = CreateWindowA("STATIC", "", WS_CHILD | WS_VISIBLE | SS_LEFTNOWORDWRAP | SS_ENDELLIPSIS, 0, 0, 10, 10, g_win,
                            (HMENU)ID_STATE, g_hInstDll, NULL);
    g_input = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", "",
                              WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL, 0, 0, 10,
                              10, g_win, (HMENU)ID_INPUT, g_hInstDll, NULL);
    g_send = CreateWindowA("BUTTON", "Отправить", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 10, 10,
                           g_win, (HMENU)ID_SEND, g_hInstDll, NULL);
    SendMessage(g_hist, WM_SETFONT, (WPARAM)g_font, 0);
    SendMessage(g_state, WM_SETFONT, (WPARAM)g_font, 0);
    SendMessage(g_input, WM_SETFONT, (WPARAM)g_font, 0);
    SendMessage(g_send, WM_SETFONT, (WPARAM)g_font, 0);
    g_inputProc = (WNDPROC)SetWindowLong(g_input, GWL_WNDPROC, (LONG)InputProc);
    Append("", "Напишите, что сделать в этой базе, и нажмите Enter (Shift+Enter - новая строка). Запрос выполнит "
               "ИИ-агент, который слушает запросы (в Claude: «слушай запросы из 1С»).");
    Layout();
}

void McpChatShow() {
    if(!g_win) Create();
    if(!g_win) return;
    if(!IsWindowVisible(g_win)) {
        // top right of the main window, under the menu bar
        RECT mf, w;
        GetWindowRect(MainFrame(), &mf);
        GetWindowRect(g_win, &w);
        int ww = w.right - w.left;
        SetWindowPos(g_win, NULL, mf.right - ww - 24, mf.top + 80, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
        ShowWindow(g_win, SW_SHOW);
    }
}

void McpChatToggle() {
    if(g_win && IsWindowVisible(g_win) && GetForegroundWindow() == g_win)
        ShowWindow(g_win, SW_HIDE);
    else {
        McpChatShow();
        SetForegroundWindow(g_win);
        SetFocus(g_input);
    }
}

bool McpChatBusy() {
    return g_waiting;
}
