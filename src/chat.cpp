// chat.cpp - the AI window: the 1C user types a request, it goes to the broker, an AI agent that listens
// (tool wait_request of the broker) takes it, works in this base and answers here (reply_request).
// Main thread only, except OnBrokerChat / AskThread (they only post messages). Source encoding: CP1251.
#include "StdAfx.h"
#include "chat.h"
#include "mcp_page.h"
#include "notice.h"
#include "textconv.h"
#include "json.h"
#include "mcp_broker.h"
#include "forms.h"
#include "msgwin.h"
#include "resource.h"
#include <process.h>
#include <richedit.h>
#include <commctrl.h>
#include <vector>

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
bool McpLinkToId(const CString& target, CString& id);
bool McpOpenObjectId(const CString& id);
bool McpOpenTableFile(const CString& path, const CString& title);
bool McpBrokerAskBlocking(const std::string& textUtf8, const std::string& userUtf8, std::string& resp, std::string& err,
                          const std::string& stopId, const std::string& screenJson);
std::string McpScreenBrief();  // what the user sees now (JSON, UTF-8): sent with the question

enum { WM_CHAT_IN = WM_APP + 71, WM_CHAT_ASKED = WM_APP + 72 };
enum { ID_HIST = 101, ID_INPUT = 102, ID_SEND = 103, ID_STATE = 104, ID_DLG = 105, ID_NEW = 106 };

static HWND g_rcv = NULL, g_win = NULL, g_hist = NULL, g_input = NULL, g_send = NULL, g_state = NULL, g_dlg = NULL, g_new = NULL;
CString McpSettingsPath();
static bool Docked();
static HFONT g_font = NULL;
static WNDPROC g_inputProc = NULL, g_histProc = NULL;
static bool g_waiting = false;  // a request is out, no "done" yet

#ifndef EM_SETTEXTEX  // RichEdit 3.0, not in the VC6 headers
#define EM_SETTEXTEX (WM_USER + 97)
typedef struct _settextex {
    DWORD flags;
    UINT codepage;
} SETTEXTEX;
#endif

struct ChatLink {
    LONG from, to;
    CString id;
};
static std::vector<ChatLink> g_links;  // character ranges of the history that open 1C objects
static bool LinkRect(const CString& id, RECT& r);  // client rectangle of a link of the history

static HWND MainFrame() {
    CWnd* w = AfxGetMainWnd();
    return w ? w->m_hWnd : NULL;
}

static LONG HistEnd() {  // the end of the text in selection positions (exact also after tables and emoji)
    CHARRANGE keep, all = {0, -1};
    SendMessage(g_hist, EM_EXGETSEL, 0, (LPARAM)&keep);
    SendMessage(g_hist, EM_EXSETSEL, 0, (LPARAM)&all);
    CHARRANGE r;
    SendMessage(g_hist, EM_EXGETSEL, 0, (LPARAM)&r);
    SendMessage(g_hist, EM_EXSETSEL, 0, (LPARAM)&keep);
    return r.cpMax;
}

// add a piece at the end: plain, bold (who) or a link
static void FormatRange(LONG a, LONG b, int style, const CString& id) {
    CHARRANGE fr = {a, b};
    SendMessage(g_hist, EM_EXSETSEL, 0, (LPARAM)&fr);
    // style: 0 text, 1 who (bold violet), 2 link, 3 bold, 4 `code` (a grey plate, Consolas), 5 emoji link (Segoe UI Emoji)
    CHARFORMAT2W cf;
    memset(&cf, 0, sizeof(cf));
    cf.cbSize = sizeof(cf);
    cf.dwMask = CFM_LINK | CFM_BOLD | CFM_COLOR | CFM_UNDERLINE | CFM_FACE | CFM_BACKCOLOR | CFM_SIZE;
    cf.dwEffects = style == 2 ? (CFE_LINK | CFE_UNDERLINE) : (style == 1 || style == 3) ? CFE_BOLD : 0;
    if(style == 8) cf.dwEffects |= CFE_BOLD;
    if(style != 4 && style != 7 && style != 8) cf.dwEffects |= CFE_AUTOBACKCOLOR;  // 7/8: the user's question on a blue plate
    cf.crTextColor = style == 2 ? RGB(0, 90, 200) : style == 1 ? RGB(90, 50, 160) : style == 4 ? RGB(150, 30, 60) : RGB(20, 20, 20);
    cf.crBackColor = style >= 7 ? RGB(219, 234, 254) : RGB(236, 236, 240);
    if(style == 8) cf.crTextColor = RGB(30, 80, 170);
    if(style == 12) {  // a choice offered by the agent
        cf.crTextColor = RGB(20, 90, 50);
    }
    cf.yHeight = style == 13 ? 80 : style == 4 ? 180 : (style == 5 || style == 6 || style == 10 || style == 11) ? 260 : style == 9 ? 180 : 195;
    if(style == 5) cf.crTextColor = RGB(46, 150, 80);
    if(style == 6) cf.crTextColor = RGB(205, 70, 60);
    if(style == 10) cf.crTextColor = RGB(70, 90, 140);
    if(style == 9) {
        cf.crTextColor = RGB(70, 90, 140);
        cf.dwEffects |= CFE_UNDERLINE;
    }
    lstrcpyW(cf.szFaceName, style == 4 ? L"Consolas" : (style == 5 || style == 6 || style == 10) ? L"Segoe UI Symbol" : L"Tahoma");
    SendMessageW(g_hist, EM_SETCHARFORMAT, SCF_SELECTION, (LPARAM)&cf);
    CHARRANGE end = {b, b};
    SendMessage(g_hist, EM_EXSETSEL, 0, (LPARAM)&end);
    if(style == 2 || style == 5 || style == 6 || style == 9 || style == 10 || style == 11 || style == 12) {
        ChatLink l;
        l.from = a;
        l.to = b;
        l.id = id;
        g_links.push_back(l);
    }
}

static void Put(const CString& s, int style, const CString& id = CString()) {
    if(s.IsEmpty()) return;
    LONG a = HistEnd();
    CHARRANGE cr = {a, a};
    SendMessage(g_hist, EM_EXSETSEL, 0, (LPARAM)&cr);
    SendMessage(g_hist, EM_EXGETSEL, 0, (LPARAM)&cr);  // where the caret really is (the end after a table is clamped)
    a = cr.cpMin;
    SETTEXTEX st;
    st.flags = 2 | 4;  // ST_SELECTION | ST_KEEPUNDO
    st.codepage = CP_UTF8;  // the history keeps UTF-8: emoji
    SendMessageW(g_hist, EM_SETTEXTEX, (WPARAM)&st, (LPARAM)(LPCSTR)s);
    SendMessage(g_hist, EM_EXGETSEL, 0, (LPARAM)&cr);  // the caret stays right after the inserted text
    LONG b = cr.cpMax;
    FormatRange(a, b, style, id);
}

struct AskBox;
static void ShiftAskBoxes(LONG at, LONG n);

static LONG PutAt(LONG a, const CString& s, int style, const CString& id = CString()) {
    CHARRANGE cr = {a, a};
    SendMessage(g_hist, EM_EXSETSEL, 0, (LPARAM)&cr);
    SETTEXTEX st;
    st.flags = 2 | 4;
    st.codepage = CP_UTF8;
    SendMessageW(g_hist, EM_SETTEXTEX, (WPARAM)&st, (LPARAM)(LPCSTR)s);
    SendMessage(g_hist, EM_EXGETSEL, 0, (LPARAM)&cr);
    LONG b = cr.cpMax, n = b - a;
    for(size_t i = 0; i < g_links.size(); i++)
        if(g_links[i].from >= a) {
            g_links[i].from += n;
            g_links[i].to += n;
        }
    ShiftAskBoxes(a, n);
    FormatRange(a, b, style, id);
    return b;
}

static void PutPlain(const CString& s);

// text with links [presentation](ID) - ID is O/<kind>/<code>, B/<kind>/<code> or the internal string {"B",...}
static void PutText(const CString& text) {
    CString t = text;
    int pos = 0;
    while(pos < t.GetLength()) {
        int lb = t.Find('[', pos);
        int rb = lb >= 0 ? t.Find("](", lb) : -1;
        // the closing ')' of the target: nested () as in B/72/(ACC)21718, nothing counts inside quotes {"B",...}
        int cl = -1;
        if(rb >= 0) {
            int depth = 0;
            bool q = false;
            for(int i = rb + 2; i < t.GetLength() && t[i] != '\n'; i++) {
                char ch = t[i];
                if(ch == '"') q = !q;
                if(q) continue;
                if(ch == '(') depth++;
                else if(ch == ')') {
                    if(depth == 0) {
                        cl = i;
                        break;
                    }
                    depth--;
                }
            }
        }
        if(lb < 0 || rb < 0 || cl < 0) break;
        CString label = t.Mid(lb + 1, rb - lb - 1), target = t.Mid(rb + 2, cl - rb - 2), id;
        if(label.Find('[') >= 0 || !McpLinkToId(CString(Utf8ToCp1251((LPCSTR)target).c_str()), id)) {  // not a link: keep the text as is
            PutPlain(t.Mid(pos, rb + 2 - pos));
            pos = rb + 2;
            continue;
        }
        PutPlain(t.Mid(pos, lb - pos));
        Put(label, 2, id);
        pos = cl + 1;
    }
    PutPlain(t.Mid(pos));
}

// plain text with **bold** pieces
static void PutBold(const CString& s);

static void PutPlain(const CString& s) {  // `code` -> a plate
    int pos = 0;
    while(pos < s.GetLength()) {
        int a = s.Find('`', pos);
        int b = a >= 0 ? s.Find('`', a + 1) : -1;
        if(a < 0 || b < 0 || b == a + 1 || s.Mid(a + 1, b - a - 1).Find('\n') >= 0) break;
        PutBold(s.Mid(pos, a - pos));
        Put(" " + s.Mid(a + 1, b - a - 1) + " ", 4);
        pos = b + 1;
    }
    PutBold(s.Mid(pos));
}

static void PutBold(const CString& s) {
    int pos = 0;
    while(pos < s.GetLength()) {
        int a = s.Find("**", pos);
        int b = a >= 0 ? s.Find("**", a + 2) : -1;
        if(a < 0 || b < 0 || b == a + 2 || s.Mid(a + 2, b - a - 2).Find('\n') >= 0) break;
        Put(s.Mid(pos, a - pos), 0);
        Put(s.Mid(a + 2, b - a - 2), 3);
        pos = b + 2;
    }
    Put(s.Mid(pos), 0);
}

// ---- markdown tables: | a | b | + |---|---| + rows -> a real table of the RichEdit (RTF)
static bool MdIsRow(const CString& ln) {
    CString t = ln;
    t.TrimLeft();
    t.TrimRight();
    return t.GetLength() >= 2 && t[0] == '|';
}

static bool MdIsSep(const CString& ln) {
    if(!MdIsRow(ln)) return false;
    for(int i = 0; i < ln.GetLength(); i++)
        if(strchr("|-: \t", ln[i]) == NULL) return false;
    return ln.Find('-') >= 0;
}

static void MdCells(const CString& ln, std::vector<CString>& out, std::vector<CString>* ids = NULL) {
    CString t = ln;
    t.TrimLeft();
    t.TrimRight();
    if(t.GetLength() && t[0] == '|') t = t.Mid(1);
    if(t.GetLength() && t[t.GetLength() - 1] == '|') t = t.Left(t.GetLength() - 1);
    out.clear();
    if(ids) ids->clear();
    int pos = 0;
    for(;;) {
        int p = t.Find('|', pos);
        CString c = p < 0 ? t.Mid(pos) : t.Mid(pos, p - pos);
        c.TrimLeft();
        c.TrimRight();
        c.Replace("**", "");
        c.Replace("`", "");
        // a link [label](id) in a cell: the label only
        int lb = c.Find('['), rb = lb >= 0 ? c.Find("](", lb) : -1, cl = rb >= 0 ? c.ReverseFind(')') : -1;
        CString lid;
        if(lb >= 0 && rb > lb && cl > rb) {
            CString target = c.Mid(rb + 2, cl - rb - 2);
            if(!McpLinkToId(CString(Utf8ToCp1251((LPCSTR)target).c_str()), lid)) lid.Empty();
            c = c.Left(lb) + c.Mid(lb + 1, rb - lb - 1) + c.Mid(cl + 1);
        }
        out.push_back(c);
        if(ids) ids->push_back(lid);
        if(p < 0) break;
        pos = p + 1;
    }
}

static bool MdIsNum(const CString& c) {
    int digits = 0;
    for(int i = 0; i < c.GetLength(); i++) {
        unsigned char ch = (unsigned char)c[i];
        if(ch >= '0' && ch <= '9') digits++;
        else if(!strchr(" .,-+%\xA0", ch)) return false;
    }
    return digits > 0;
}

// UTF-8 text -> RTF (\uN? for everything outside ASCII, surrogate pairs for emoji)
static CString RtfEsc(const CString& s) {
    CString r;
    int n = MultiByteToWideChar(CP_UTF8, 0, s, s.GetLength(), NULL, 0);
    std::vector<WCHAR> w(n + 1);
    if(n) MultiByteToWideChar(CP_UTF8, 0, s, s.GetLength(), &w[0], n);
    for(int i = 0; i < n; i++) {
        WCHAR ch = w[i];
        if(ch == '\\' || ch == '{' || ch == '}') {
            r += '\\';
            r += (char)ch;
        } else if(ch >= 128) {
            CString h;
            h.Format("\\u%d?", (int)(short)ch);
            r += h;
        } else if(ch >= 32) r += (char)ch;
    }
    return r;
}

static int U8Len(const CString& s) {  // characters of a UTF-8 string
    int n = 0;
    for(int i = 0; i < s.GetLength(); i++)
        if(((unsigned char)s[i] & 0xC0) != 0x80) n++;
    return n;
}

static void PutTable(const std::vector<CString>& lines) {
    std::vector<std::vector<CString> > rows, rowIds;
    size_t nc = 0, i, k;
    for(i = 0; i < lines.size(); i++) {
        if(i == 1) continue;  // |---|
        std::vector<CString> c, cid;
        MdCells(lines[i], c, &cid);
        rowIds.push_back(cid);
        if(c.size() > nc) nc = c.size();
        rows.push_back(c);
    }
    if(!nc) return;
    std::vector<int> w(nc, 3);
    for(i = 0; i < rows.size(); i++)
        for(k = 0; k < rows[i].size(); k++)
            if(U8Len(rows[i][k]) > w[k]) w[k] = U8Len(rows[i][k]);
    CString rtf = "{\\rtf1\\ansi\\ansicpg1251\\deff0{\\fonttbl{\\f0\\fswiss\\fcharset204 Tahoma;}}\\fs18 ";
    for(i = 0; i < rows.size(); i++) {
        rtf += "\\trowd\\trgaph70\\trleft0";
        // a row with a cross (U+2718, U+274C) is a failed one: pale pink, like the header is grey;
        // a row with a warning sign (U+26A0) is right but not quite (e.g. more steps than asked): pale yellow
        bool bad = false, warn = false;
        for(k = 0; i > 0 && k < rows[i].size(); k++) {
            if(rows[i][k].Find("\xE2\x9C\x98") >= 0 || rows[i][k].Find("\xE2\x9D\x8C") >= 0) bad = true;
            if(rows[i][k].Find("\xE2\x9A\xA0") >= 0) warn = true;
        }
        int x = 0;
        for(k = 0; k < nc; k++) {
            x += 140 + (w[k] > 50 ? 50 : w[k]) * 105;
            CString cx;
            cx.Format("\\clbrdrt\\brdrs\\brdrw10\\clbrdrl\\brdrs\\brdrw10\\clbrdrb\\brdrs\\brdrw10\\clbrdrr\\brdrs\\brdrw10%s\\cellx%d",
                      i == 0 ? "\\clshdng10000\\clcfpat2\\clcbpat2" : bad ? "\\clshdng10000\\clcfpat3\\clcbpat3"
                      : warn ? "\\clshdng10000\\clcfpat4\\clcbpat4" : "", x);
            rtf += cx;
        }
        for(k = 0; k < nc; k++) {
            CString c = k < rows[i].size() ? rows[i][k] : CString();
            rtf += "\\pard\\intbl";
            rtf += i == 0 ? "\\b " : (MdIsNum(c) ? "\\qr " : " ");
            rtf += RtfEsc(c);
            rtf += i == 0 ? "\\b0\\cell" : "\\cell";
        }
        rtf += "\\row";
    }
    rtf += "\\pard}";
    // colour 2 of the header: a colour table
    rtf.Replace("{\\fonttbl{\\f0\\fswiss\\fcharset204 Tahoma;}}",
                "{\\fonttbl{\\f0\\fswiss\\fcharset204 Tahoma;}}{\\colortbl;\\red20\\green20\\blue20;\\red232\\green232\\blue240;\\red255\\green222\\blue228;\\red255\\green243\\blue196;}");
    LONG a = HistEnd();
    CHARRANGE cr = {a, a};
    SendMessage(g_hist, EM_EXSETSEL, 0, (LPARAM)&cr);
    SETTEXTEX st;
    st.flags = 2 | 4;  // ST_SELECTION | ST_KEEPUNDO
    st.codepage = CP_UTF8;
    if(!SendMessageW(g_hist, EM_SETTEXTEX, (WPARAM)&st, (LPARAM)(LPCSTR)rtf)) {
        // an old RichEdit: the table as text
        for(i = 0; i < lines.size(); i++) Put(lines[i] + "\r\n", 0);
        return;
    }
    // links of the cells: found in the inserted table in order and made links
    LONG from = a, end = HistEnd();
    for(i = 0; i < rows.size(); i++)
        for(k = 0; k < rows[i].size() && k < rowIds[i].size(); k++) {
            if(rowIds[i][k].IsEmpty() || rows[i][k].IsEmpty()) continue;
            int n = MultiByteToWideChar(CP_UTF8, 0, rows[i][k], -1, NULL, 0);
            std::vector<WCHAR> w(n + 1);
            MultiByteToWideChar(CP_UTF8, 0, rows[i][k], -1, &w[0], n);
            FINDTEXTEXW ft;
            ft.chrg.cpMin = from;
            ft.chrg.cpMax = end;
            ft.lpstrText = &w[0];
            LONG at = (LONG)SendMessageW(g_hist, EM_FINDTEXTEXW, FR_DOWN, (LPARAM)&ft);
            if(at < 0) continue;
            CHARRANGE lr = {ft.chrgText.cpMin, ft.chrgText.cpMax};
            SendMessage(g_hist, EM_EXSETSEL, 0, (LPARAM)&lr);
            CHARFORMAT2W cf;
            memset(&cf, 0, sizeof(cf));
            cf.cbSize = sizeof(cf);
            cf.dwMask = CFM_LINK | CFM_UNDERLINE | CFM_COLOR;
            cf.dwEffects = CFE_LINK | CFE_UNDERLINE;
            cf.crTextColor = RGB(0, 90, 200);
            SendMessageW(g_hist, EM_SETCHARFORMAT, SCF_SELECTION, (LPARAM)&cf);
            ChatLink l;
            l.from = lr.cpMin;
            l.to = lr.cpMax;
            l.id = rowIds[i][k];
            g_links.push_back(l);
            from = lr.cpMax;
        }
    CHARRANGE e = {end, end};
    SendMessage(g_hist, EM_EXSETSEL, 0, (LPARAM)&e);
}

// a reply: text pieces (links, **bold**) and markdown tables
static void PutRich(const CString& text) {
    std::vector<CString> lines;
    int pos = 0;
    for(;;) {
        int p = text.Find("\r\n", pos);
        lines.push_back(p < 0 ? text.Mid(pos) : text.Mid(pos, p - pos));
        if(p < 0) break;
        pos = p + 2;
    }
    CString buf;
    size_t i = 0;
    while(i < lines.size()) {
        if(i + 1 < lines.size() && MdIsRow(lines[i]) && MdIsSep(lines[i + 1])) {
            if(!buf.IsEmpty()) PutText(buf);
            buf.Empty();
            std::vector<CString> tb;
            tb.push_back(lines[i]);
            tb.push_back(lines[i + 1]);
            i += 2;
            while(i < lines.size() && MdIsRow(lines[i])) tb.push_back(lines[i++]);
            PutTable(tb);
            continue;
        }
        CString ln = lines[i];
        CString lt = ln;
        lt.TrimLeft();
        if(lt.GetLength() > 1 && lt[0] == '#') {  // # heading -> bold line
            lt.TrimLeft("#");
            lt.TrimLeft();
            ln = "**" + lt + "**";
        } else if(lt.GetLength() > 2 && (lt[0] == '-' || lt[0] == '*') && lt[1] == ' ')
            ln = ln.Left(ln.GetLength() - lt.GetLength()) + "\xE2\x80\xA2 " + lt.Mid(2);  // list item (UTF-8 bullet)
        buf += ln;
        if(i + 1 < lines.size()) buf += "\r\n";
        i++;
    }
    if(!buf.IsEmpty()) PutText(buf);
}

struct AskBox;
static void ClearAskBoxes();
// agentU (UTF-8): who answered - a tooltip on the word "AI" of the header
static void AppendU(const CString& who, const CString& text, const CString& agentU = CString()) {
    if(!g_hist) return;
    CString t = text;
    t.Replace("\r\n", "\n");
    t.Replace("\n", "\r\n");
    if(HistEnd() > 60000) {  // keep the history short
        SetWindowTextA(g_hist, "");
        g_links.clear();
        ClearAskBoxes();
    }
    if(GetWindowTextLength(g_hist) > 0) Put("\r\n\r\n", 0);  // every message is a separate paragraph
    if(!who.IsEmpty() && !agentU.IsEmpty()) {
        LONG e = HistEnd();
        CHARRANGE cr = {e, e};  // where Put really inserts (the end is clamped like there)
        SendMessage(g_hist, EM_EXSETSEL, 0, (LPARAM)&cr);
        SendMessage(g_hist, EM_EXGETSEL, 0, (LPARAM)&cr);
        ChatLink l;
        l.from = cr.cpMin;
        l.to = l.from + U8Len(who);  // the whole header "AI, 11:43, за 13 с": two letters were too small to find
        l.id = "#agent:" + agentU;
        g_links.push_back(l);
    }
    if(!who.IsEmpty()) Put(who + ": ", 1);
    PutRich(t);
    SendMessage(g_hist, WM_VSCROLL, SB_BOTTOM, 0);
}

// the user's question: "You, 15:06" and the text on a light blue plate, so the eye finds the questions when scrolling
struct AskBox { LONG from, to; };
static std::vector<AskBox> g_askBoxes;  // the user's questions in the history: drawn as rounded plates
static DWORD g_askTick = 0;             // when the last question was sent (for "answered in ...")
#define ASK_FILL RGB(219, 234, 254)
#define ASK_LINE RGB(150, 185, 235)

// draws a question: header and text are UTF-8 (also used when a saved dialog is shown again)
static void DrawAsk(const CString& headU, const CString& textU) {
    if(!g_hist) return;
    CString t = textU;
    t.Replace("\r\n", "\n");
    t.Replace("\n", "\r\n");
    if(HistEnd() > 60000) {
        SetWindowTextA(g_hist, "");
        g_links.clear();
        g_askBoxes.clear();
    }
    if(GetWindowTextLength(g_hist) > 0) Put("\r\n\r\n", 0);
    AskBox box;
    box.from = HistEnd();
    Put(headU, 8);
    Put("\r\n", 0);
    Put(" " + t + " ", 7);
    box.to = HistEnd();
    g_askBoxes.push_back(box);
    InvalidateRect(g_hist, NULL, FALSE);
    SendMessage(g_hist, WM_VSCROLL, SB_BOTTOM, 0);
}

// ---- saved dialogs: Users\<user>\AI\<YYYY-MM-DD_HHMMSS>.jsonl, one JSON line per message, own dialogs only ----
static CString g_dlgFile;                 // the file of the dialog shown now (empty: a new dialog, nothing saved yet)
static std::vector<CString> g_dlgFiles;   // files behind the items of the list (item 0 = "new dialog")
static CString g_welcome;
#define DIALOG_KEEP_DAYS 30

static CString DialogDir() {
    CString p = McpSettingsPath();
    int k = p.ReverseFind('\\');
    if(k < 0) return CString();
    CString d = p.Left(k + 1) + "AI\\";
    CreateDirectoryA(d, NULL);
    return d;
}

static std::string JsonEsc(const char* s) {
    std::string r;
    for(; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if(c == '"' || c == '\\') { r += '\\'; r += (char)c; }
        else if(c == '\n') r += "\\n";
        else if(c == '\r') r += "\\r";
        else if(c == '\t') r += "\\t";
        else if(c < 0x20) { char b[8]; sprintf(b, "\\u%04x", c); r += b; }
        else r += (char)c;
    }
    return r;
}

static void RefillDialogs();

static const CString g_noStr;  // VC6 can't parse two "= CString()" defaults in one declaration

static void SaveRec(const char* kind, const CString& headU, const CString& textU, const CString& id = g_noStr,
                    const CString& agentU = g_noStr) {
    bool fresh = g_dlgFile.IsEmpty();
    if(fresh) {
        CString d = DialogDir();
        if(d.IsEmpty()) return;
        SYSTEMTIME st;
        GetLocalTime(&st);
        g_dlgFile.Format("%s%04d-%02d-%02d_%02d%02d%02d.jsonl", (LPCSTR)d, st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    }
    FILE* f = fopen(g_dlgFile, "ab");
    if(!f) return;
    std::string ln = std::string("{\"k\":\"") + kind + "\",\"h\":\"" + JsonEsc(headU) + "\",\"t\":\"" + JsonEsc(textU) +
                     "\",\"id\":\"" + JsonEsc(id) + "\"" + (agentU.IsEmpty() ? std::string() : ",\"a\":\"" + JsonEsc(agentU) + "\"") + "}\n";
    fwrite(ln.data(), 1, ln.size(), f);
    fclose(f);
    if(fresh) RefillDialogs();
}

static void DeleteOldDialogs() {
    CString d = DialogDir();
    if(d.IsEmpty()) return;
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    ULONGLONG lim = ((ULONGLONG)now.dwHighDateTime << 32 | now.dwLowDateTime) - (ULONGLONG)DIALOG_KEEP_DAYS * 864000000000;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(d + "*.jsonl", &fd);
    if(h == INVALID_HANDLE_VALUE) return;
    do {
        ULONGLONG t = (ULONGLONG)fd.ftLastWriteTime.dwHighDateTime << 32 | fd.ftLastWriteTime.dwLowDateTime;
        if(t < lim) {
            DeleteFileA(d + fd.cFileName);
            CString sub = d + CString(fd.cFileName).Left(lstrlenA(fd.cFileName) - 6) + "\\";
            WIN32_FIND_DATAA af;
            HANDLE ah = FindFirstFileA(sub + "*", &af);
            if(ah != INVALID_HANDLE_VALUE) {
                do
                    if(!(af.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) DeleteFileA(sub + af.cFileName);
                while(FindNextFileA(ah, &af));
                FindClose(ah);
            }
            RemoveDirectoryA(sub);
        }
    } while(FindNextFileA(h, &fd));
    FindClose(h);
}

// "03.12 17:03 - the first question", or "03.12 17:03 - <title>" when the dialog has a "title" record (written by
// the test runner after the first answer: the dialog list shows the test; the record is never sent to the model)
static CString DialogTitle(const CString& path, const CString& name) {
    CString t;
    if(name.GetLength() >= 15) t = name.Mid(8, 2) + "." + name.Mid(5, 2) + " " + name.Mid(11, 2) + ":" + name.Mid(13, 2);
    FILE* f = fopen(path, "rb");
    if(f) {
        char buf[8192];
        CString first, named;
        while(fgets(buf, sizeof(buf), f)) {
            JVal v;
            std::string e;
            if(!JVal::parse(buf, v, e)) continue;
            std::string k = v.get("k").asStr();
            if((k == "ask" && first.IsEmpty()) || k == "title") {
                CString q = Utf8ToCp1251(v.get("t").asStr()).c_str();
                q.Replace("\r", " ");
                q.Replace("\n", " ");
                if(q.GetLength() > 60) q = q.Left(57) + "...";
                (k == "title" ? named : first) = q;
            }
        }
        fclose(f);
        if(!named.IsEmpty() || !first.IsEmpty()) t += " - " + (named.IsEmpty() ? first : named);
    }
    return t;
}

static void RefillDialogs() {
    if(!g_dlg) return;
    SendMessage(g_dlg, CB_RESETCONTENT, 0, 0);
    g_dlgFiles.clear();
    SendMessageA(g_dlg, CB_ADDSTRING, 0, (LPARAM)McpTr("Новый диалог", "New dialog", "Нов диалог"));
    g_dlgFiles.push_back(CString());
    CString d = DialogDir();
    std::vector<CString> names;
    WIN32_FIND_DATAA fd;
    HANDLE h = d.IsEmpty() ? INVALID_HANDLE_VALUE : FindFirstFileA(d + "*.jsonl", &fd);
    if(h != INVALID_HANDLE_VALUE) {
        do names.push_back(fd.cFileName);
        while(FindNextFileA(h, &fd));
        FindClose(h);
    }
    for(size_t a = 0; a < names.size(); a++)  // newest first (the names are timestamps)
        for(size_t b = a + 1; b < names.size(); b++)
            if(names[b] > names[a]) { CString x = names[a]; names[a] = names[b]; names[b] = x; }
    int sel = 0;
    for(size_t k = 0; k < names.size(); k++) {
        CString p = d + names[k];
        SendMessageA(g_dlg, CB_ADDSTRING, 0, (LPARAM)(LPCSTR)DialogTitle(p, names[k]));
        g_dlgFiles.push_back(p);
        if(!p.CompareNoCase(g_dlgFile)) sel = (int)g_dlgFiles.size() - 1;
    }
    SendMessage(g_dlg, CB_SETCURSEL, sel, 0);
}

static void AppendU(const CString& who, const CString& text, const CString& agentU);
static void PutRating(const CString& askId);
static void DisableChoices(const CString& askU);
static void PutChoices(const CString& ctxU, const std::vector<CString>& ch);
static void InsertAttachment(const CString& askId, const CString& titleU, const CString& file);

static void ClearHistory() {
    SetWindowTextA(g_hist, "");
    g_links.clear();
    g_askBoxes.clear();
}

static void NewDialog() {
    g_dlgFile.Empty();
    ClearHistory();
    AppendU("", CString(Cp1251ToUtf8((LPCSTR)g_welcome).c_str()));
    RefillDialogs();
}

static void OpenDialog(const CString& path) {
    ClearHistory();
    g_dlgFile = path;
    {  // "Dialog of 03.12.2026 17:29" on top (also keeps the first plate off the edge)
        CString n = path.Mid(path.ReverseFind('\\') + 1), h;
        if(n.GetLength() >= 15)
            h.Format("%s %s.%s.%s %s:%s", McpTr("Диалог от", "Dialog of", "Диалог от"), (LPCSTR)n.Mid(8, 2), (LPCSTR)n.Mid(5, 2),
                     (LPCSTR)n.Left(4), (LPCSTR)n.Mid(11, 2), (LPCSTR)n.Mid(13, 2));
        AppendU("", CString(Cp1251ToUtf8((LPCSTR)h).c_str()));
    }
    FILE* f = fopen(path, "rb");
    if(!f) return;
    std::string all;
    char buf[4096];
    size_t n;
    while((n = fread(buf, 1, sizeof(buf), f)) > 0) all.append(buf, n);
    fclose(f);
    size_t p = 0;
    std::vector<CString> pend;  // choices of the next answer record
    while(p < all.size()) {
        size_t e = all.find('\n', p);
        if(e == std::string::npos) e = all.size();
        JVal v;
        std::string err;
        if(JVal::parse(all.substr(p, e - p), v, err)) {
            std::string k = v.get("k").asStr();
            CString h = v.get("h").asStr().c_str(), t = v.get("t").asStr().c_str();
            if(k == "title") {
                // the dialog's name in the list only (DialogTitle)
            } else if(k == "ch") {
                pend.clear();
                CString rest = t;
                while(!rest.IsEmpty()) {
                    int nl = rest.Find('\n');
                    CString one = nl < 0 ? rest : rest.Left(nl);
                    if(!one.IsEmpty()) pend.push_back(one);
                    rest = nl < 0 ? CString() : rest.Mid(nl + 1);
                }
            } else if(k == "ask") {
                DisableChoices(t);
                DrawAsk(h, t);
            }
            else if(k == "att") InsertAttachment(v.get("id").asStr().c_str(), h, CString(Utf8ToCp1251(v.get("t").asStr()).c_str()));
            else {
                AppendU(h, t, CString(v.get("a").asStr().c_str()));
                PutChoices(t, pend);
                pend.clear();
                if(k == "done") PutRating(v.get("id").asStr().c_str());
            }
        }
        p = e + 1;
    }
    SendMessage(g_hist, WM_VSCROLL, SB_BOTTOM, 0);
}

static void AppendAsk(const CString& text) {  // the user's question (cp1251): "You, 15:06" on a blue plate, saved
    SYSTEMTIME st;
    GetLocalTime(&st);
    CString who;
    who.Format(" %s, %02d:%02d ", McpTr("Вы", "You", "Вие"), st.wHour, st.wMinute);
    CString headU = Cp1251ToUtf8((LPCSTR)who).c_str(), textU = Cp1251ToUtf8((LPCSTR)text).c_str();
    DisableChoices(textU);
    DrawAsk(headU, textU);
    g_askTick = GetTickCount();
    SaveRec("ask", headU, textU);
}

static void ClearAskBoxes() { g_askBoxes.clear(); }
static void ShiftAskBoxes(LONG at, LONG n) {
    for(size_t i = 0; i < g_askBoxes.size(); i++)
        if(g_askBoxes[i].from >= at) {
            g_askBoxes[i].from += n;
            g_askBoxes[i].to += n;
        }
}

static void Append(const CString& who, const CString& text) {  // texts of the window itself (cp1251)
    AppendU(CString(Cp1251ToUtf8((LPCSTR)who).c_str()), CString(Cp1251ToUtf8((LPCSTR)text).c_str()));
}

static CString g_stateText;
static DWORD g_workSince = 0;
static UINT g_animTimer = 0;
static CString g_askId;  // the request in work (for Stop)

static void ShowState() {
    if(!g_state) return;
    CString s = g_stateText;
    if(g_waiting && g_workSince) {  // "The agent is working... 1:05" with running dots
        DWORD sec = (GetTickCount() - g_workSince) / 1000;
        static const char* dots[] = {"   ", ".  ", ".. ", "..."};
        s.TrimRight(".");
        CString t;
        t.Format("%s%s  %d:%02d", (LPCSTR)s, dots[(GetTickCount() / 400) % 4], sec / 60, sec % 60);
        s = t;
    }
    SetWindowTextA(g_state, s);
}

static VOID CALLBACK AnimTimer(HWND, UINT, UINT, DWORD) {
    ShowState();
}

static void SetState(const CString& s) {
    g_stateText = s;
    ShowState();
}

static void SetWaiting(bool on) {
    g_waiting = on;
    if(on && !g_workSince) g_workSince = GetTickCount();
    if(!on) g_workSince = 0;
    if(on && !g_animTimer) g_animTimer = SetTimer(NULL, 0, 400, AnimTimer);
    if(!on && g_animTimer) {
        KillTimer(NULL, g_animTimer);
        g_animTimer = 0;
    }
    if(g_send) SetWindowTextA(g_send, on ? McpTr("Стоп", "Stop", "Стоп") : McpTr("Отправить", "Send", "Изпрати"));
    if(!on) g_askId.Empty();
}

static void Layout() {
    if(!g_win) return;
    RECT rc;
    GetClientRect(g_win, &rc);
    int w = rc.right, h = rc.bottom, m = Docked() ? 6 : 8, inH = 54, bw = 92, st = 18, top = 24;
    MoveWindow(g_dlg, m, m, w - bw - 3 * m, 300, TRUE);
    MoveWindow(g_new, w - bw - m, m - 1, bw, top, TRUE);
    MoveWindow(g_hist, m, top + 2 * m, w - 2 * m, h - inH - st - 5 * m - top, TRUE);
    MoveWindow(g_state, m, h - inH - st - 2 * m, w - 2 * m, st, TRUE);
    MoveWindow(g_input, m, h - inH - m, w - bw - 3 * m, inH, TRUE);
    MoveWindow(g_send, w - bw - m, h - inH - m, bw, inH, TRUE);
    // the gaps between the controls keep old pixels (the status line, frames) after a resize: repaint everything
    RedrawWindow(g_win, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
}

struct AskJob {
    std::string text, user, screen;
};

static unsigned __stdcall AskThread(void* p) {
    AskJob* j = (AskJob*)p;
    std::string resp, err;
    bool ok = McpBrokerAskBlocking(j->text, j->user, resp, err, std::string(), j->screen);
    std::string* out = new std::string(ok ? resp : "!" + err);
    if(!g_rcv || !PostMessage(g_rcv, WM_CHAT_ASKED, 0, (LPARAM)out)) delete out;
    delete j;
    return 0;
}

static unsigned __stdcall StopThread(void* p) {
    std::string* id = (std::string*)p;
    std::string resp, err;
    McpBrokerAskBlocking(std::string(), std::string(), resp, err, *id, std::string());
    delete id;
    return 0;
}

static unsigned __stdcall RateThread(void* p) {
    std::string* id = (std::string*)p;
    std::string resp, err;
    McpBrokerAskBlocking(std::string(), Cp1251ToUtf8((LPCSTR)McpUserName1C()), resp, err, *id, std::string());
    delete id;
    return 0;
}

// emoji (thumbs, paperclip) are drawn by Segoe UI Symbol since Windows 8. The Windows version cannot be asked:
// 1C may run in a compatibility mode that reports Windows 7 even to RtlGetVersion. The font Segoe UI Emoji exists
// from Windows 8.1 on, so it tells whether the emoji are there.
static int CALLBACK EmojiFontProc(const LOGFONTA*, const TEXTMETRICA*, DWORD, LPARAM lp) {
    *(int*)lp = 1;
    return 0;
}
static bool HasEmoji() {
    static int has = -1;
    if(has < 0) {
        has = 0;
        LOGFONTA lf;
        memset(&lf, 0, sizeof(lf));
        lf.lfCharSet = DEFAULT_CHARSET;
        lstrcpyA(lf.lfFaceName, "Segoe UI Emoji");
        HDC dc = GetDC(NULL);
        EnumFontFamiliesExA(dc, &lf, (FONTENUMPROCA)EmojiFontProc, (LPARAM)&has, 0);
        ReleaseDC(NULL, dc);
    }
    return has != 0;
}

#define ICON_PH "\xC2\xA0\xC2\xA0\xC2\xA0\xC2\xA0"  // four no-break spaces: room for a 16 px icon

static void PutRating(const CString& askId) {  // thumbs up / down under the answer (UTF-8 emoji)
    if(askId.IsEmpty() || !g_hist) return;
    Put(CString("\r\n") + Cp1251ToUtf8(McpTr("Ответ полезен?  ", "Was it helpful?  ", "Полезен ли е отговорът?  ")).c_str(), 0);
    // icons drawn over placeholders (PaintIcons): the same picture on every Windows, also without emoji fonts
    Put(ICON_PH, 11, "#rate:up:" + askId);
    Put("  ", 0);
    Put(ICON_PH, 11, "#rate:down:" + askId);
    Put("      ", 0);
    Put(ICON_PH, 11, "#att:" + askId);  // paperclip: attach an open table to this answer
    SendMessage(g_hist, WM_VSCROLL, SB_BOTTOM, 0);
}

static bool OnRateLink(const CString& id) {  // true: it was a rating link
    if(id.Left(6) != "#rate:") return false;
    CString rest = id.Mid(6);  // up:<ask> / down:<ask>
    int c = rest.Find(':');
    CString ask = c > 0 ? rest.Mid(c + 1) : CString();
    for(size_t i = 0; i < g_links.size(); i++)  // one rating per answer: both stop working, the other one turns grey
        if(g_links[i].id.Find(":" + ask) > 0 && g_links[i].id.Left(6) == "#rate:")
            g_links[i].id = (g_links[i].id == id ? "#done:" : "#gray:") + g_links[i].id.Mid(6);
    InvalidateRect(g_hist, NULL, FALSE);
    unsigned tid;
    HANDLE h = (HANDLE)_beginthreadex(NULL, 0, RateThread, new std::string("rate:" + std::string((LPCSTR)rest)), 0, &tid);
    if(h) CloseHandle(h);
    Append("", rest.Left(3) == "up:" ? McpTr("Спасибо! Агент запомнит, что так - правильно.", "Thanks! The agent will remember this way.",
                                             "Благодаря! Агентът ще запомни, че така е правилно.")
                                     : McpTr("Спасибо, учтём: этот ответ отмечен как неудачный.", "Thanks, noted: the answer is marked as wrong.",
                                             "Благодаря, отбелязано: отговорът е маркиран като неуспешен."));
    return true;
}

static CString AttachDir() {  // <dialog>\ next to <dialog>.jsonl
    if(g_dlgFile.IsEmpty()) return CString();
    CString d = g_dlgFile.Left(g_dlgFile.GetLength() - 6) + "\\";
    CreateDirectoryA(d, NULL);
    return d;
}

// the link "[clip] title" under the answer askId (after its earlier attachments); file is relative to AttachDir
static void InsertAttachment(const CString& askId, const CString& titleU, const CString& file) {
    LONG pos = -1;
    for(size_t i = 0; i < g_links.size(); i++) {
        const CString& id = g_links[i].id;
        if(id == "#att:" + askId || id.Left(6 + askId.GetLength() + 1) == "#open:" + askId + "|")
            if(g_links[i].to > pos) pos = g_links[i].to;
    }
    if(pos < 0) return;
    LONG ln = (LONG)SendMessage(g_hist, EM_EXLINEFROMCHAR, 0, pos);
    LONG nx = (LONG)SendMessage(g_hist, EM_LINEINDEX, ln + 1, 0);
    if(nx > pos) pos = nx - 1;  // the end of that line (before its line break)
    if(pos > HistEnd()) pos = HistEnd();
    pos = PutAt(pos, "\r\n    ", 0);
    pos = PutAt(pos, ICON_PH, 11, "#icon:clip");
    pos = PutAt(pos, " ", 0);
    PutAt(pos, titleU, 2, "#open:" + askId + "|" + file);
    LONG e = HistEnd();
    CHARRANGE ce = {e, e};
    SendMessage(g_hist, EM_EXSETSEL, 0, (LPARAM)&ce);
    InvalidateRect(g_hist, NULL, FALSE);
}

static void SaveRec(const char* kind, const CString& headU, const CString& textU, const CString& id, const CString& agentU);

static void PopupNote(const char* text) {
    HMENU m = CreatePopupMenu();
    AppendMenuA(m, MF_STRING | MF_GRAYED, 1, text);
    POINT pt;
    GetCursorPos(&pt);
    TrackPopupMenu(m, TPM_RETURNCMD | TPM_NONOTIFY, pt.x, pt.y, 0, g_win, NULL);
    DestroyMenu(m);
}

static void AttachMenu(const CString& askId) {
    std::vector<McpForm> v;
    McpSheetForms(v);
    if(v.empty()) {
        PopupNote(McpTr("Нет открытых таблиц. Откройте отчёт (таблицу) и нажмите скрепку ещё раз.",
                         "No open tables. Open a report (table) and press the paperclip again.",
                         "Няма отворени таблици. Отворете справка (таблица) и натиснете кламера отново."));
        return;
    }
    HMENU m = CreatePopupMenu();
    AppendMenuA(m, MF_STRING | MF_GRAYED, 0, McpTr("Прикрепить к ответу таблицу:", "Attach a table to the answer:", "Прикачи към отговора таблица:"));
    AppendMenuA(m, MF_SEPARATOR, 0, NULL);
    for(size_t i = 0; i < v.size() && i < 30; i++) {
        CString t = v[i].title;
        t.TrimRight();
        if(t.Right(1) == "*") t = t.Left(t.GetLength() - 1);
        t.TrimRight();
        v[i].title = t;
        t.Replace("&", "&&");
        AppendMenuA(m, MF_STRING, 100 + i, t);
    }
    POINT pt;
    GetCursorPos(&pt);
    int c = TrackPopupMenu(m, TPM_RETURNCMD | TPM_NONOTIFY, pt.x, pt.y, 0, g_win, NULL);
    DestroyMenu(m);
    if(c < 100) return;
    const McpForm& f = v[c - 100];
    CString dir = AttachDir();
    if(dir.IsEmpty()) return;
    int n = 1;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(dir + "*.mxl", &fd);
    if(h != INVALID_HANDLE_VALUE) {
        do n++;
        while(FindNextFileA(h, &fd));
        FindClose(h);
    }
    CString safe = f.title;
    for(const char* p = "\\/:*?\"<>|"; *p; p++) safe.Replace(*p, '_');
    if(safe.GetLength() > 60) safe = safe.Left(60);
    CString file;
    file.Format("%d_%s.mxl", n, (LPCSTR)safe);
    if(!McpSaveSheet(f, dir + file)) {
        PopupNote(McpTr("Не удалось сохранить таблицу.", "Could not save the table.", "Таблицата не беше запазена."));
        return;
    }
    CString titleU = Cp1251ToUtf8((LPCSTR)f.title).c_str();
    RECT tr, cr;
    HBITMAP snap = NULL;
    if(McpAnimOk() && f.frame && IsWindowVisible(f.frame) && GetWindowRect(f.frame, &tr)) snap = McpSnapScreen(tr);
    InsertAttachment(askId, titleU, file);
    if(snap) {
        if(LinkRect("#att:" + askId, cr)) {
            cr.right = cr.left + 20;
            MapWindowPoints(g_hist, NULL, (POINT*)&cr, 2);
            McpFly(tr, cr, 450, snap, tr.right - tr.left, tr.bottom - tr.top);
        }
        DeleteObject(snap);
    }
    SaveRec("att", titleU, CString(Cp1251ToUtf8((LPCSTR)file).c_str()), askId);  // the record is UTF-8
}

static bool OnRateLink(const CString& id);

// ---- choices offered by the agent (reply_request choices): clickable lines under the answer
static CString g_choiceCtxU;  // the agent's question the shown choices answer (UTF-8)

static void Recolor(LONG a, LONG b, COLORREF fg, COLORREF bg, bool bold) {
    CHARRANGE fr = {a, b};
    SendMessage(g_hist, EM_EXSETSEL, 0, (LPARAM)&fr);
    CHARFORMAT2W cf;
    memset(&cf, 0, sizeof(cf));
    cf.cbSize = sizeof(cf);
    cf.dwMask = CFM_COLOR | CFM_BACKCOLOR | CFM_BOLD;
    cf.dwEffects = (bold ? CFE_BOLD : 0) | CFE_AUTOBACKCOLOR;
    cf.crTextColor = fg;
    cf.crBackColor = bg;
    SendMessageW(g_hist, EM_SETCHARFORMAT, SCF_SELECTION, (LPARAM)&cf);
    CHARRANGE e = {b, b};
    SendMessage(g_hist, EM_EXSETSEL, 0, (LPARAM)&e);
}

// the user answered (askU: the text of the question, UTF-8): the choices stop working, the chosen one stays bold
static void DisableChoices(const CString& askU) {
    bool any = false;
    for(size_t i = 0; i < g_links.size(); i++) {
        if(g_links[i].id.Left(4) != "#ch:") continue;
        bool sel = g_links[i].id.Mid(4) == askU;
        Recolor(g_links[i].from, g_links[i].to, sel ? RGB(20, 90, 50) : RGB(150, 150, 150), sel ? RGB(200, 232, 208) : RGB(240, 240, 240), sel);
        g_links[i].id = (sel ? "#chs:" : "#chx:") + g_links[i].id.Mid(4);
        any = true;
    }
    if(any) InvalidateRect(g_hist, NULL, FALSE);
}

static void PutChoices(const CString& ctxU, const std::vector<CString>& ch) {
    if(ch.empty() || !g_hist) return;
    DisableChoices(CString());
    g_choiceCtxU = ctxU;
    for(size_t i = 0; i < ch.size(); i++) {
        CString n;
        n.Format(" %u.  ", (unsigned)(i + 1));
        Put("\r\n ", 13);  // a low empty line: the plates must not touch
        LONG nl = HistEnd();
        Put("\r\n    ", 0);
        FormatRange(nl, nl + 1, 13, CString());  // its line end small too, or the line keeps the normal height
        Put(n + ch[i] + "  ", 12, "#ch:" + ch[i]);
    }
    Put("\r\n ", 13);  // and after the last one
    SendMessage(g_hist, WM_VSCROLL, SB_BOTTOM, 0);
}

static void SendAsk(const CString& t, const std::string& extraU);

static void OnChoice(const CString& id) {  // "#ch:<choice, UTF-8>": send it as the next question of the dialog
    if(g_waiting) {
        MessageBeep(MB_ICONEXCLAMATION);
        return;
    }
    CString c = Utf8ToCp1251((LPCSTR)id.Mid(4)).c_str();
    std::string extra;
    if(!g_choiceCtxU.IsEmpty()) {  // the agent that takes the choice may not remember its question
        std::string q = (LPCSTR)g_choiceCtxU;
        if(q.size() > 1500) {
            size_t n = 1500;
            while(n > 0 && ((unsigned char)q[n] & 0xC0) == 0x80) n--;
            q = q.substr(0, n) + "...";
        }
        extra = "\n\n" + Cp1251ToUtf8(McpTr("(Выбран вариант из предложенных агентом. Вопрос агента: ",
                                            "(A choice from the options the agent offered. The agent asked: ",
                                            "(Избран вариант от предложените от агента. Агентът попита: ")) + q + ")";
    }
    SendAsk(c, extra);
}

static HWND ActiveMdi() {
    HWND mf = MainFrame();
    HWND mdi = mf ? FindWindowExA(mf, NULL, "MDIClient", NULL) : NULL;
    return mdi ? (HWND)SendMessage(mdi, WM_MDIGETACTIVE, 0, 0) : NULL;
}
// the link was clicked and a window opened: a spot flies from the link to it
static void FlyLinkToWindow(const CString& id) {
    RECT from, to;
    HWND a = ActiveMdi();
    if(!McpAnimOk() || !a || !g_hist || !LinkRect(id, from) || !GetWindowRect(a, &to)) return;
    MapWindowPoints(g_hist, NULL, (POINT*)&from, 2);
    UpdateWindow(a);
    McpFly(from, to, 320, NULL, 0, 0, 1);
}

static bool OnHashLink(const CString& id) {  // links of the window itself; true: handled
    if(id.Left(4) == "#ch:") {
        OnChoice(id);
        return true;
    }
    if(id.Left(5) == "#att:") {
        AttachMenu(id.Mid(5));
        return true;
    }
    if(id.Left(6) == "#open:") {
        int bar = id.Find('|');
        CString file = bar > 0 ? id.Mid(bar + 1) : CString();
        CString dir = AttachDir();
        if(dir.IsEmpty() || file.IsEmpty() || GetFileAttributesA(dir + file) == ((DWORD)-1)) {
            PopupNote(McpTr("Файл вложения не найден.", "The attachment file is missing.", "Файлът на прикачения не е намерен."));
            return true;
        }
        CString title = file;
        int us = title.Find('_');
        if(us > 0) title = title.Mid(us + 1);
        if(title.Right(4).CompareNoCase(".mxl") == 0) title = title.Left(title.GetLength() - 4);
        HWND mf = MainFrame();
        if(mf) SetForegroundWindow(mf);
        if(!McpOpenTableFile(dir + file, title)) MessageBeep(MB_ICONEXCLAMATION);
        else FlyLinkToWindow(id);
        return true;
    }
    return OnRateLink(id);
}

// a rating thumb under the mouse (plain text ranges with "#rate:" ids): its index in g_links or -1
static int RateAt(LPARAM lp) {
    POINTL pt = {(short)LOWORD(lp), (short)HIWORD(lp)};
    LONG ch = (LONG)SendMessage(g_hist, EM_CHARFROMPOS, 0, (LPARAM)&pt);
    for(size_t i = 0; i < g_links.size(); i++)
        if((g_links[i].id.Left(6) == "#rate:" || g_links[i].id.Left(5) == "#att:" || g_links[i].id.Left(4) == "#ch:") &&
           ch >= g_links[i].from && ch < g_links[i].to)
            return (int)i;
    return -1;
}

static HICON AiIcon(int k, int sz) {  // 0 up, 1 down, 2 up grey, 3 down grey, 4 clip
    static HICON cache[2][5];
    int z = sz > 16 ? 1 : 0;
    if(!cache[z][k]) cache[z][k] = (HICON)LoadImageA(g_hInstDll, MAKEINTRESOURCE(IDI_AI_UP + k), IMAGE_ICON, sz, sz, 0);
    return cache[z][k];
}

static int IconOf(const CString& id) {
    if(id.Left(9) == "#rate:up:" || id.Left(9) == "#done:up:") return 0;
    if(id.Left(11) == "#rate:down:" || id.Left(11) == "#done:down:") return 1;
    if(id.Left(9) == "#gray:up:") return 2;
    if(id.Left(11) == "#gray:down:") return 3;
    if(id.Left(5) == "#att:" || id == "#icon:clip") return 4;
    return -1;
}

static void PaintIcons(HWND h, HDC dc, const RECT& cl) {
    for(size_t i = 0; i < g_links.size(); i++) {
        int k = IconOf(g_links[i].id);
        if(k < 0) continue;
        POINTL a, b;
        SendMessage(h, EM_POSFROMCHAR, (WPARAM)&a, g_links[i].from);
        SendMessage(h, EM_POSFROMCHAR, (WPARAM)&b, g_links[i].to);
        int lh = 20;
        LONG ln = (LONG)SendMessage(h, EM_EXLINEFROMCHAR, 0, g_links[i].from);
        LONG nx = (LONG)SendMessage(h, EM_LINEINDEX, ln + 1, 0);
        if(nx > 0) {
            POINTL c;
            SendMessage(h, EM_POSFROMCHAR, (WPARAM)&c, nx);
            if(c.y > a.y) lh = c.y - a.y;
        }
        if(a.y + lh < 0 || a.y > cl.bottom) continue;
        int sz = lh >= 30 ? 24 : 16;
        int w = (b.y == a.y && b.x > a.x) ? b.x - a.x : sz + 4;
        HICON ic = AiIcon(k, sz);
        if(ic) DrawIconEx(dc, a.x + (w - sz) / 2, a.y + (lh - sz) / 2, ic, sz, sz, 0, NULL, DI_NORMAL);
    }
}

// a rounded plate in r: white pixels inside become fill (the text stays), then a 1 px frame
static void PaintPlate(HDC dc, const RECT& r, COLORREF fillC, COLORREF lineC, int round) {
    int w = r.right - r.left, hh = r.bottom - r.top;
    if(w <= 8 || hh <= 8) return;
    HDC md = CreateCompatibleDC(dc);
    BITMAPINFO bi;
    memset(&bi, 0, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -hh;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    DWORD* px = NULL;
    HBITMAP bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void**)&px, NULL, 0);
    if(!bm) {
        DeleteDC(md);
        return;
    }
    HGDIOBJ ob = SelectObject(md, bm);
    BitBlt(md, 0, 0, w, hh, dc, r.left, r.top, SRCCOPY);
    GdiFlush();
    HRGN rg = CreateRoundRectRgn(0, 0, w + 1, hh + 1, round, round);
    DWORD fill = (GetBValue(fillC)) | (GetGValue(fillC) << 8) | (GetRValue(fillC) << 16);
    for(int y = 0; y < hh; y++)
        for(int x = 0; x < w; x++) {
            DWORD& p = px[y * w + x];
            if((p & 0xFFFFFF) == 0xFFFFFF && PtInRegion(rg, x, y)) p = fill;
        }
    HBRUSH br = CreateSolidBrush(lineC);
    FrameRgn(md, rg, br, 1, 1);
    DeleteObject(br);
    DeleteObject(rg);
    BitBlt(dc, r.left, r.top, w, hh, md, 0, 0, SRCCOPY);
    SelectObject(md, ob);
    DeleteObject(bm);
    DeleteDC(md);
}

static void PaintChoices(HWND h, HDC dc, const RECT& cl) {
    for(size_t i = 0; i < g_links.size(); i++) {
        CString p = g_links[i].id.Left(5);
        int k = p == "#chs:" ? 1 : p == "#chx:" ? 2 : g_links[i].id.Left(4) == "#ch:" ? 0 : -1;
        if(k < 0) continue;
        POINTL a, b;
        SendMessage(h, EM_POSFROMCHAR, (WPARAM)&a, g_links[i].from);
        SendMessage(h, EM_POSFROMCHAR, (WPARAM)&b, g_links[i].to);
        int right = (b.y == a.y && b.x > a.x) ? b.x + 2 : cl.right - 6;
        RECT r = {a.x - 3, a.y - 3, right, a.y + 19};
        if(r.bottom < 0 || r.top > cl.bottom) continue;
        static const COLORREF fills[3] = {RGB(222, 242, 228), RGB(200, 232, 208), RGB(244, 244, 244)};
        static const COLORREF lines[3] = {RGB(130, 190, 150), RGB(60, 140, 90), RGB(205, 205, 205)};
        PaintPlate(dc, r, fills[k], lines[k], 12);
    }
}

static void PaintAskBoxes(HWND h) {
    RECT cl;
    GetClientRect(h, &cl);
    HDC dc = GetDC(h);
    // RichEdit may hand out its parent's DC (CS_PARENTDC): without a clip a plate scrolled half out of view
    // was drawn over the form above the history
    IntersectClipRect(dc, 0, 0, cl.right, cl.bottom);
    for(size_t i = 0; i < g_askBoxes.size(); i++) {
        POINTL a, b;
        SendMessage(h, EM_POSFROMCHAR, (WPARAM)&a, g_askBoxes[i].from);
        LONG last = g_askBoxes[i].to - 1;
        SendMessage(h, EM_POSFROMCHAR, (WPARAM)&b, last);
        int lh = 17;
        LONG ln = (LONG)SendMessage(h, EM_EXLINEFROMCHAR, 0, last);
        LONG nx = (LONG)SendMessage(h, EM_LINEINDEX, ln + 1, 0);
        if(nx > 0) {
            POINTL c;
            SendMessage(h, EM_POSFROMCHAR, (WPARAM)&c, nx);
            if(c.y > b.y) lh = c.y - b.y;
        }
        RECT r = {3, a.y - 5, cl.right - 3, b.y + lh + 3};
        if(r.bottom < 0 || r.top > cl.bottom) continue;
        PaintPlate(dc, r, ASK_FILL, ASK_LINE, 14);
    }
    PaintChoices(h, dc, cl);
    PaintIcons(h, dc, cl);
    ReleaseDC(h, dc);
}

// the "AI" header of an answer under the mouse: index of its "#agent:" link or -1
static int AgentAt(HWND h, POINT p) {
    for(size_t i = 0; i < g_links.size(); i++) {
        if(g_links[i].id.Left(7) != "#agent:") continue;
        POINTL a, b;
        SendMessage(h, EM_POSFROMCHAR, (WPARAM)&a, g_links[i].from);
        SendMessage(h, EM_POSFROMCHAR, (WPARAM)&b, g_links[i].to);
        if(b.y != a.y) b.x = a.x + 20;
        if(p.x >= a.x && p.x < b.x && p.y >= a.y && p.y < a.y + 18) return (int)i;
    }
    return -1;
}

#define TIP_TIMER 0x7A1
static HWND g_tip = NULL;
static int g_tipOn = -1;

static void HideAgentTip(HWND h) {
    if(g_tipOn < 0) return;
    g_tipOn = -1;
    KillTimer(h, TIP_TIMER);
    TOOLINFOA ti;
    memset(&ti, 0, sizeof(ti));
    ti.cbSize = sizeof(ti);
    ti.hwnd = h;
    ti.uId = 1;
    if(g_tip) SendMessage(g_tip, TTM_TRACKACTIVATE, FALSE, (LPARAM)&ti);
}

static void AgentTip(HWND h) {  // on mouse move and by the timer: show/hide "Answered by ..."
    POINT p;
    GetCursorPos(&p);
    POINT c = p;
    ScreenToClient(h, &c);
    RECT cr;
    GetClientRect(h, &cr);
    int i = PtInRect(&cr, c) ? AgentAt(h, c) : -1;
    if(i == g_tipOn) return;
    HideAgentTip(h);
    if(i < 0) return;
    TOOLINFOA ti;
    memset(&ti, 0, sizeof(ti));
    ti.cbSize = sizeof(ti);
    ti.hwnd = h;
    ti.uId = 1;
    if(!g_tip || !IsWindow(g_tip)) {
        g_tip = CreateWindowExA(WS_EX_TOPMOST, TOOLTIPS_CLASSA, NULL, WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP,
                                0, 0, 0, 0, h, NULL, g_hInstDll, NULL);
        if(!g_tip) return;
        ti.uFlags = TTF_TRACK | TTF_ABSOLUTE;
        ti.lpszText = "";
        SendMessage(g_tip, TTM_ADDTOOLA, 0, (LPARAM)&ti);
        SendMessage(g_tip, TTM_SETMAXTIPWIDTH, 0, 500);
    }
    static CString txt;
    txt = CString(McpTr("Ответил агент: ", "Answered by: ", "Отговори агент: ")) +
          Utf8ToCp1251((LPCSTR)g_links[i].id.Mid(7)).c_str();
    ti.lpszText = (LPSTR)(LPCSTR)txt;
    SendMessage(g_tip, TTM_UPDATETIPTEXTA, 0, (LPARAM)&ti);
    SendMessage(g_tip, TTM_TRACKPOSITION, 0, MAKELPARAM(p.x + 12, p.y + 18));
    SendMessage(g_tip, TTM_TRACKACTIVATE, TRUE, (LPARAM)&ti);
    g_tipOn = i;
    SetTimer(h, TIP_TIMER, 200, NULL);  // hides it when the mouse leaves the window
}

static LRESULT CALLBACK HistProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if(msg == WM_MOUSEMOVE) AgentTip(h);
    if(msg == WM_TIMER && wp == TIP_TIMER) {
        AgentTip(h);
        return 0;
    }
    if(msg == WM_PAINT) {
        LRESULT r = CallWindowProc(g_histProc, h, msg, wp, lp);
        PaintAskBoxes(h);
        return r;
    }
    if(msg == WM_VSCROLL || msg == WM_MOUSEWHEEL || msg == WM_SIZE) {  // RichEdit scrolls by ScrollWindow: repaint whole
        LRESULT r = CallWindowProc(g_histProc, h, msg, wp, lp);
        InvalidateRect(h, NULL, FALSE);
        return r;
    }

    if(msg == WM_SETCURSOR && LOWORD(lp) == HTCLIENT) {
        POINT p;
        GetCursorPos(&p);
        ScreenToClient(h, &p);
        if(RateAt(MAKELPARAM(p.x, p.y)) >= 0) {
            SetCursor(LoadCursor(NULL, IDC_HAND));
            return TRUE;
        }
    }
    if(msg == WM_CHAR && wp >= '1' && wp <= '9') {  // the history has the focus: 1-9 pick a choice
        int k = (int)(wp - '1');
        for(size_t i = 0; i < g_links.size(); i++)
            if(g_links[i].id.Left(4) == "#ch:" && k-- == 0) {
                OnChoice(g_links[i].id);
                return 0;
            }
    }
    if(msg == WM_LBUTTONUP) {
        int i = RateAt(lp);
        if(i >= 0) {
            CString id = g_links[i].id;
            LRESULT r = CallWindowProc(g_histProc, h, msg, wp, lp);
            OnHashLink(id);
            return r;
        }
    }
    return CallWindowProc(g_histProc, h, msg, wp, lp);
}

static void Stop() {
    if(!g_waiting) return;
    if(!g_askId.IsEmpty()) {
        unsigned tid;
        HANDLE h = (HANDLE)_beginthreadex(NULL, 0, StopThread, new std::string((LPCSTR)g_askId), 0, &tid);
        if(h) CloseHandle(h);
    }
    SetWaiting(false);
    Append("", McpTr("Остановлено пользователем.", "Stopped by the user.", "Спряно от потребителя."));
    SetState(McpTr("Остановлено.", "Stopped.", "Спряно."));
}

static void Send() {
    char buf[4100];
    GetWindowTextA(g_input, buf, sizeof(buf));
    CString t = buf;
    t.TrimLeft();
    t.TrimRight();
    if(t.IsEmpty()) return;
    if(McpBrokerChatReady()) SetWindowTextA(g_input, "");
    SendAsk(t, std::string());
}

// a question (cp1251) to the agent; extraU goes to the agent only, not to the history
static void SendAsk(const CString& t, const std::string& extraU) {
    if(!McpBrokerChatReady()) {
        Append("", McpTr("Нет связи с MCP-брокером (Сервис > Параметры > MCP). Запрос не отправлен.", "No link to the MCP broker (Service > Options > MCP). The request was not sent.", "Няма връзка с MCP брокера (Сервиз > Параметри > MCP). Заявката не е изпратена."));
        return;
    }
    AppendAsk(t);
    SetState(McpTr("Отправляю...", "Sending...", "Изпращам..."));
    SetWaiting(true);
    AskJob* j = new AskJob;
    j->text = Cp1251ToUtf8((LPCSTR)t) + extraU;
    j->user = Cp1251ToUtf8((LPCSTR)McpUserName1C());
    j->screen = McpScreenBrief();
    unsigned tid;
    HANDLE h = (HANDLE)_beginthreadex(NULL, 0, AskThread, j, 0, &tid);
    if(h) CloseHandle(h);
    else delete j;
}

// paste the Unicode text of the clipboard as cp1251: the ANSI conversion of Windows follows the keyboard layout
// (English layout -> Russian text becomes ????)
static void PasteUnicode(HWND h) {
    if(!OpenClipboard(h)) return;
    HANDLE m = GetClipboardData(CF_UNICODETEXT);
    const wchar_t* w = m ? (const wchar_t*)GlobalLock(m) : NULL;
    if(w) {
        int n = WideCharToMultiByte(1251, 0, w, -1, NULL, 0, NULL, NULL);
        if(n > 0) {
            std::string a(n, 0);
            WideCharToMultiByte(1251, 0, w, -1, &a[0], n, NULL, NULL);
            SendMessageA(h, EM_REPLACESEL, TRUE, (LPARAM)a.c_str());
        }
        GlobalUnlock(m);
    }
    CloseClipboard();
}

static void CopyUnicode(HWND h) {  // the selection of the input as Unicode (cp1251 source)
    DWORD from = 0, to = 0;
    SendMessage(h, EM_GETSEL, (WPARAM)&from, (LPARAM)&to);
    if(to <= from) return;
    int len = GetWindowTextLengthA(h);
    std::string t(len + 1, 0);
    GetWindowTextA(h, &t[0], len + 1);
    std::string sel = t.substr(from, to - from);
    int n = MultiByteToWideChar(1251, 0, sel.c_str(), -1, NULL, 0);
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, n * sizeof(wchar_t));
    if(!g) return;
    MultiByteToWideChar(1251, 0, sel.c_str(), -1, (wchar_t*)GlobalLock(g), n);
    GlobalUnlock(g);
    if(OpenClipboard(h)) {
        EmptyClipboard();
        SetClipboardData(CF_UNICODETEXT, g);
        CloseClipboard();
    } else
        GlobalFree(g);
}

static LRESULT CALLBACK InputProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if(msg == WM_COPY || msg == WM_CUT) {
        CopyUnicode(h);
        if(msg == WM_CUT) SendMessageA(h, EM_REPLACESEL, TRUE, (LPARAM)"");
        return 0;
    }
    if(msg == WM_PASTE) {
        PasteUnicode(h);
        return 0;
    }
    if(msg == WM_KEYDOWN && wp == VK_RETURN && (GetKeyState(VK_CONTROL) & 0x8000)) {  // Ctrl+Enter: a new line
        SendMessageA(h, EM_REPLACESEL, TRUE, (LPARAM)"\r\n");
        return 0;
    }
    if(msg == WM_KEYDOWN && wp == VK_RETURN && !(GetKeyState(VK_SHIFT) & 0x8000)) {
        Send();
        return 0;
    }
    if(msg == WM_CHAR && (wp == '\r' || wp == '\n') && !(GetKeyState(VK_SHIFT) & 0x8000)) return 0;
    if(msg == WM_KEYDOWN && wp == VK_ESCAPE) {
        if(Docked()) McpAiDockShow(g_win, CString(), FALSE);
        else ShowWindow(g_win, SW_HIDE);
        return 0;
    }
    if(msg == WM_GETDLGCODE) return CallWindowProc(g_inputProc, h, msg, wp, lp) | DLGC_WANTALLKEYS;
    return CallWindowProc(g_inputProc, h, msg, wp, lp);
}

// 1C translates Ctrl+C/V/X/A/Z (and Ctrl/Shift+Insert, Shift+Delete) as its own accelerators before our window
// gets the key: catch them in the message queue of the main thread and do the edit command ourselves
static HHOOK g_keyHook = NULL;
static LRESULT CALLBACK KeyHook(int code, WPARAM wp, LPARAM lp) {
    MSG* m = (MSG*)lp;
    if(code == HC_ACTION && wp == PM_REMOVE && m->message == WM_KEYDOWN && (m->hwnd == g_hist || m->hwnd == g_input) &&
       !(GetKeyState(VK_MENU) & 0x8000)) {
        bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0, shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        bool edit = m->hwnd == g_input;
        UINT cmd = 0;
        if(ctrl && !shift && (m->wParam == 'C' || m->wParam == VK_INSERT)) cmd = WM_COPY;
        else if(edit && ((ctrl && m->wParam == 'V') || (shift && !ctrl && m->wParam == VK_INSERT))) cmd = WM_PASTE;
        else if(edit && ((ctrl && m->wParam == 'X') || (shift && !ctrl && m->wParam == VK_DELETE))) cmd = WM_CUT;
        else if(edit && ctrl && m->wParam == 'Z') cmd = WM_UNDO;
        else if(ctrl && m->wParam == 'A') cmd = EM_SETSEL;
        if(cmd) {
            if(cmd == EM_SETSEL) {
                CHARRANGE all = {0, -1};
                if(edit) SendMessage(m->hwnd, EM_SETSEL, 0, -1);
                else SendMessage(m->hwnd, EM_EXSETSEL, 0, (LPARAM)&all);
            } else
                SendMessage(m->hwnd, cmd, 0, 0);
            m->message = WM_NULL;  // 1C does not see the key
        }
    }
    return CallNextHookEx(g_keyHook, code, wp, lp);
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
    case WM_CONTEXTMENU:
        if((HWND)wp == g_hist) {  // 1C takes Ctrl+C for its own windows: copying from the history by the menu
            HMENU m = CreatePopupMenu();
            CHARRANGE cr;
            SendMessage(g_hist, EM_EXGETSEL, 0, (LPARAM)&cr);
            AppendMenuA(m, MF_STRING | (cr.cpMax > cr.cpMin ? 0 : MF_GRAYED), 1, McpTr("Копировать", "Copy", "Копирай"));
            AppendMenuA(m, MF_STRING, 2, McpTr("Копировать всё", "Copy all", "Копирай всичко"));
            AppendMenuA(m, MF_STRING, 3, McpTr("Выделить всё", "Select all", "Маркирай всичко"));
            POINT pt = {(short)LOWORD(lp), (short)HIWORD(lp)};
            if(lp == (LPARAM)-1) GetCursorPos(&pt);
            int c = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, h, NULL);
            DestroyMenu(m);
            if(c == 1) SendMessage(g_hist, WM_COPY, 0, 0);
            if(c == 2 || c == 3) {
                CHARRANGE all = {0, -1};
                SendMessage(g_hist, EM_EXSETSEL, 0, (LPARAM)&all);
                if(c == 2) {
                    SendMessage(g_hist, WM_COPY, 0, 0);
                    SendMessage(g_hist, EM_EXSETSEL, 0, (LPARAM)&cr);
                }
            }
            return 0;
        }
        break;
    case WM_NOTIFY: {
        ENLINK* el = (ENLINK*)lp;
        if(el->nmhdr.hwndFrom == g_hist && el->nmhdr.code == EN_LINK) {
            if(el->msg == WM_SETCURSOR) {
                SetCursor(LoadCursor(NULL, IDC_HAND));
                return TRUE;
            }
            if(el->msg == WM_LBUTTONUP) {
                for(size_t i = 0; i < g_links.size(); i++)
                    if(el->chrg.cpMin >= g_links[i].from && el->chrg.cpMin < g_links[i].to) {
                        CString lid = g_links[i].id;
                        if(OnHashLink(lid)) break;
                        HWND mf = MainFrame();
                        if(mf) SetForegroundWindow(mf);
                        if(!McpOpenObjectId(lid)) MessageBeep(MB_ICONEXCLAMATION);
                        else FlyLinkToWindow(lid);
                        break;
                    }
            }
        }
        return 0;
    }
    case WM_COMMAND:
        if(LOWORD(wp) == ID_SEND && g_waiting) {  // the button is Stop while the agent works
            Stop();
            return 0;
        }
        if((LOWORD(wp) == ID_NEW && HIWORD(wp) == BN_CLICKED) || (LOWORD(wp) == ID_DLG && HIWORD(wp) == CBN_SELCHANGE)) {
            if(g_waiting) {  // the answer belongs to the dialog shown now
                SetState(McpTr("Дождитесь ответа или нажмите Стоп.", "Wait for the answer or press Stop.", "Изчакайте отговора или натиснете Стоп."));
                RefillDialogs();
                return 0;
            }
            int i = LOWORD(wp) == ID_NEW ? 0 : (int)SendMessage(g_dlg, CB_GETCURSEL, 0, 0);
            if(i <= 0 || i >= (int)g_dlgFiles.size()) NewDialog();
            else OpenDialog(g_dlgFiles[i]);
            {  // the model of the broker starts a new conversation too (an old dialog shown is not in its memory either)
                unsigned tid;
                HANDLE h = (HANDLE)_beginthreadex(NULL, 0, RateThread, new std::string("reset"), 0, &tid);
                if(h) CloseHandle(h);
            }
            SetFocus(g_input);
            return 0;
        }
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

// ---- welcome tour (kind "welcome" from the broker, once for a newly approved user): the badge, the window with
// the greeting, the paperclip under it, then one of the example choices is pressed. Timer steps on the receiver
// window; waits while a modal window of 1C is open. Texts come from the broker (UTF-8).
static struct Tour {
    Tour() : step(-1), waits(0), helloShown(false) {}
    int step, waits;
    bool helloShown;
    CString helloT, helloN;
    CString id, textU, plateU, clipU, clickU, clickSayU, agentU;
    JVal choices;
} g_tour;
#define TOUR_TIMER 7301

static bool LinkRect(const CString& id, RECT& r) {  // client rectangle of a link of the history
    for(size_t i = 0; i < g_links.size(); i++) {
        if(g_links[i].id != id) continue;
        POINTL a, b;
        SendMessage(g_hist, EM_POSFROMCHAR, (WPARAM)&a, g_links[i].from);
        SendMessage(g_hist, EM_POSFROMCHAR, (WPARAM)&b, g_links[i].to);
        r.left = a.x - 2;
        r.top = a.y - 1;
        r.right = (b.y == a.y && b.x > a.x) ? b.x + 2 : a.x + 160;
        r.bottom = a.y + 19;
        return true;
    }
    return false;
}

static void TourNext(int ms) { SetTimer(g_rcv, TOUR_TIMER, ms, NULL); }

static void TourStep() {
    KillTimer(g_rcv, TOUR_TIMER);
    HWND mf = MainFrame();
    if(mf && !IsWindowEnabled(mf)) {  // a modal window: the user is busy, wait
        TourNext(1000);
        return;
    }
    RECT r;
    switch(g_tour.step++) {
    case 0:
        if(!g_tour.helloT.IsEmpty() && !g_tour.helloShown) {  // the welcome card, it flies into the badge
            g_tour.helloShown = true;
            g_tour.step = 0;
            TourNext(McpNoticeWelcome((LPCSTR)g_tour.helloT, (LPCSTR)g_tour.helloN, 10000) + 200);
            return;
        }
        if(!McpBadgeRect(r) && ++g_tour.waits < 20) {  // the badge shows up with the link to the broker: wait for it
            g_tour.step = 0;
            TourNext(500);
            return;
        }
        if(McpBadgeRect(r)) {
            McpSay((LPCSTR)g_tour.plateU);
            McpSaySide(1);  // the badge is at the right edge of the window: the note to its left
            McpFlashScreen(r, MCP_HL_FIELD, 6000);
            TourNext(6300);
            return;
        }
        TourNext(10);
        return;
    case 1: {
        JVal m = JVal::object();
        m.set("kind", JVal::string("done"));
        m.set("id", JVal::string((LPCSTR)g_tour.id));
        m.set("text", JVal::string((LPCSTR)g_tour.textU));
        m.set("choices", g_tour.choices);
        m.set("agent", JVal::string((LPCSTR)g_tour.agentU));
        std::string* s = new std::string(m.dump());
        SendMessage(g_rcv, WM_CHAT_IN, 0, (LPARAM)s);
        TourNext(2500);
        return;
    }
    case 2:
        if(g_hist && LinkRect("#att:" + g_tour.id, r)) {
            r.right = r.left + 22;
            McpSay((LPCSTR)g_tour.clipU);
            McpFlashRect(g_hist, r, MCP_HL_FIELD, 6000);
            TourNext(6300);
            return;
        }
        TourNext(10);
        return;
    case 3:
        if(g_hist && !g_tour.clickU.IsEmpty() && LinkRect("#ch:" + g_tour.clickU, r)) {
            McpSay((LPCSTR)g_tour.clickSayU);
            McpFlashRect(g_hist, r, MCP_HL_ACTION, 6000);
            TourNext(6200);
            return;
        }
        g_tour.step = -1;
        return;
    case 4:
        OnChoice("#ch:" + g_tour.clickU);
    }
    g_tour.step = -1;
}

static void TourStart(const JVal& v) {
    if(g_tour.step >= 0) return;  // one tour at a time
    g_tour.id = v.get("id").asStr().c_str();
    g_tour.textU = v.get("text").asStr().c_str();
    g_tour.plateU = v.get("plate").asStr().c_str();
    g_tour.clipU = v.get("clip").asStr().c_str();
    g_tour.clickU = v.get("click").asStr().c_str();
    g_tour.clickSayU = v.get("click_say").asStr().c_str();
    g_tour.agentU = v.get("agent").asStr().c_str();
    g_tour.choices = v.get("choices");
    g_tour.helloT = v.get("hello_title").asStr().c_str();
    g_tour.helloN = v.get("hello_note").asStr().c_str();
    g_tour.helloShown = false;
    g_tour.step = 0;
    g_tour.waits = 0;
    TourNext(1500);  // after the start of 1C settles
}

static LRESULT CALLBACK RcvProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if(msg == WM_TIMER && wp == TOUR_TIMER) {
        TourStep();
        return 0;
    }
    if(msg == WM_CHAT_ASKED) {
        std::string* s = (std::string*)lp;
        if(!s->empty() && (*s)[0] == '!') {
            Append("", CString(McpTr("Не удалось отправить запрос: ", "Could not send the request: ", "Заявката не беше изпратена: ")) + Utf8ToCp1251(s->substr(1)).c_str());
            SetWaiting(false);
            SetState("");
        } else {
            JVal v;
            std::string e;
            JVal::parse(*s, v, e);
            g_askId = v.get("id").asStr().c_str();
            const JVal& l = v.get("listeners");
            if(v.get("nobody").asBool(false))
                SetWaiting(false), SetState("");  // the broker answered in the window itself: the base is not held by anybody
            else if(l.isArr() && l.size() > 0)
                SetState(McpTr("Запрос отправлен, агент слушает - сейчас возьмёт.", "Request sent, an agent is listening - it will take it now.", "Заявката е изпратена, агентът слуша - ще я поеме веднага."));
            else {
                SetState(McpTr("Запрос ждёт агента.", "The request is waiting for an agent.", "Заявката чака агент."));
                Append("", McpTr("Сейчас ни один ИИ-агент не слушает запросы этой базы. Запрос подождёт до часа. Попросите "
                                 "ИИ-агента: «слушай запросы из окна AI».",
                                 "No AI agent is listening to this base now. The request waits up to an hour. Ask an AI agent: "
                                 "«listen to the AI window requests».",
                                 "В момента нито един ИИ агент не слуша заявките на тази база. Заявката чака до един час. Помолете "
                                 "ИИ агента: «слушай заявките от прозореца AI»."));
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
            if(kind == "welcome") {
                TourStart(v);
                delete s;
                return 0;
            }
            CString textU = v.get("text").asStr().c_str();
            CString text = Utf8ToCp1251(v.get("text").asStr()).c_str();
            McpChatShow();
            if(kind == "taken")
                SetState(text + "...");
            else {
                SYSTEMTIME st;
                GetLocalTime(&st);
                CString who;
                who.Format("AI, %02d:%02d", st.wHour, st.wMinute);
                if(kind == "done" && g_askTick) {
                    DWORD sec = (GetTickCount() - g_askTick + 500) / 1000;
                    CString d;
                    if(sec < 60) d.Format(McpTr(", за %u с", ", in %u s", ", за %u с"), sec);
                    else d.Format(McpTr(", за %u мин %u с", ", in %u min %u s", ", за %u мин %u с"), sec / 60, sec % 60);
                    who += d;
                }
                CString whoU = Cp1251ToUtf8((LPCSTR)who).c_str();
                std::vector<CString> ch;
                CString chJoined;
                const JVal& ca = v.get("choices");
                if(ca.isArr())
                    for(size_t i = 0; i < ca.size() && ch.size() < 9; i++) {
                        CString c = ca.at(i).asStr().c_str();
                        c.Replace("\r", " ");
                        c.Replace("\n", " ");
                        if(c.IsEmpty()) continue;
                        ch.push_back(c);
                        chJoined += (chJoined.IsEmpty() ? "" : "\n") + c;
                    }
                if(!ch.empty()) SaveRec("ch", whoU, chJoined);
                CString agentU = v.get("agent").asStr().c_str();
                AppendU(whoU, textU, agentU);
                PutChoices(textU, ch);
                SaveRec(kind == "done" ? "done" : "ans", whoU, textU, kind == "done" ? CString(v.get("id").asStr().c_str()) : CString(),
                        agentU);
                if(kind == "done") {
                    PutRating(v.get("id").asStr().c_str());
                    SetWaiting(false);
                    SetState(McpTr("Готово.", "Done.", "Готово."));
                    FlashWindow(g_win, TRUE);
                } else
                    SetState(McpTr("Агент работает...", "The agent is working...", "Агентът работи..."));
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

void McpBrokerSync();
static VOID CALLBACK PokeTimer(HWND, UINT, UINT, DWORD) {
    McpNoticePoke();
    McpBrokerSync();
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
    static HMODULE re41 = LoadLibraryA("msftedit.dll");  // RichEdit 4.1+: tables with shading and alignment
    static HMODULE re = re41 ? re41 : LoadLibraryA("riched20.dll");  // else RichEdit 2.0/3.0: links in the history
    g_hist = CreateWindowExA(WS_EX_CLIENTEDGE, re41 ? "RICHEDIT50W" : re ? "RichEdit20A" : "EDIT", "",
                             WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL, 0, 0, 10,
                             10, g_win, (HMENU)ID_HIST, g_hInstDll, NULL);
    if(re) {
        SendMessage(g_hist, EM_SETEVENTMASK, 0, ENM_LINK);
        SendMessage(g_hist, EM_SETBKGNDCOLOR, 0, RGB(255, 255, 255));
    SendMessage(g_hist, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELONG(14, 14));  // room for the question plates
    }
    g_dlg = CreateWindowA("COMBOBOX", "", WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, 0, 0, 10, 300,
                          g_win, (HMENU)ID_DLG, g_hInstDll, NULL);
    g_new = CreateWindowA("BUTTON", McpTr("Новый", "New", "Нов"), WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 10, 10,
                          g_win, (HMENU)ID_NEW, g_hInstDll, NULL);
    g_state = CreateWindowA("STATIC", "", WS_CHILD | WS_VISIBLE | SS_LEFTNOWORDWRAP | SS_ENDELLIPSIS, 0, 0, 10, 10, g_win,
                            (HMENU)ID_STATE, g_hInstDll, NULL);
    g_input = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", "",
                              WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL, 0, 0, 10,
                              10, g_win, (HMENU)ID_INPUT, g_hInstDll, NULL);
    g_send = CreateWindowA("BUTTON", McpTr("Отправить", "Send", "Изпрати"), WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 10, 10,
                           g_win, (HMENU)ID_SEND, g_hInstDll, NULL);
    SendMessage(g_hist, WM_SETFONT, (WPARAM)g_font, 0);
    SendMessage(g_hist, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELONG(14, 14));  // after the font: it may reset them
    SendMessage(g_state, WM_SETFONT, (WPARAM)g_font, 0);
    SendMessage(g_dlg, WM_SETFONT, (WPARAM)g_font, 0);
    SendMessage(g_new, WM_SETFONT, (WPARAM)g_font, 0);
    SendMessage(g_input, WM_SETFONT, (WPARAM)g_font, 0);
    SendMessage(g_send, WM_SETFONT, (WPARAM)g_font, 0);
    g_inputProc = (WNDPROC)SetWindowLong(g_input, GWL_WNDPROC, (LONG)InputProc);
    g_histProc = (WNDPROC)SetWindowLong(g_hist, GWL_WNDPROC, (LONG)HistProc);
    if(!g_keyHook) g_keyHook = SetWindowsHookEx(WH_GETMESSAGE, KeyHook, NULL, GetCurrentThreadId());
    g_welcome = (McpTr("Напишите, что сделать в этой базе, и нажмите Enter (Shift+Enter или Ctrl+Enter - новая строка). Запрос выполнит "
                     "ИИ-агент, который слушает запросы этой базы.",
                     "Write what to do in this base and press Enter (Shift+Enter or Ctrl+Enter - new line). An AI agent that listens to this "
                     "base will do it.",
                     "Напишете какво да се направи в тази база и натиснете Enter (Shift+Enter или Ctrl+Enter - нов ред). Заявката ще изпълни "
                     "ИИ агент, който слуша заявките на тази база."));
    Append("", g_welcome);
    DeleteOldDialogs();
    RefillDialogs();
    Layout();
}

static bool Docked() { return g_win && (GetWindowLong(g_win, GWL_STYLE) & WS_CHILD) != 0; }

// the window just showed up: a ghost grows out of the badge into it (the window waits hidden meanwhile)
static void GrowFromBadge() {
    RECT from, to;
    if(!McpAnimOk() || !McpBadgeRect(from) || !GetWindowRect(g_win, &to)) return;
    ShowWindow(g_win, SW_HIDE);
    McpFly(from, to, 260, NULL, 0, 0);
    ShowWindow(g_win, SW_SHOW);
    UpdateWindow(g_win);
}

void McpChatShow() {
    if(!g_win) Create();
    if(!g_win) return;
    if(Docked() || GetPrivateProfileIntA("Chat", "Dock", 1, McpSettingsPath()) == 1) {  // trial: docked by default
        bool was = Docked() && McpAiDockVisible();
        if(McpAiDockShow(g_win, CString("AI - ") + McpBrokerBaseTitle(), TRUE)) {
            if(!was) GrowFromBadge();
            return;
        }
    }
    if(!IsWindowVisible(g_win)) {
        // top right of the main window, under the menu bar
        RECT mf, w;
        GetWindowRect(MainFrame(), &mf);
        GetWindowRect(g_win, &w);
        int ww = w.right - w.left;
        SetWindowPos(g_win, NULL, mf.right - ww - 24, mf.top + 80, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
        ShowWindow(g_win, SW_SHOW);
        GrowFromBadge();
    }
}

void McpChatToggle() {
    if(Docked()) {
        HWND f = GetFocus();
        if(McpAiDockVisible() && f && (f == g_win || IsChild(g_win, f))) {
            McpAiDockShow(g_win, CString(), FALSE);
            return;
        }
        McpChatShow();
        SetFocus(g_input);
        return;
    }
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
