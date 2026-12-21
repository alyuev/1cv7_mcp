// 1cmcp.cpp - 1C:Enterprise 7.7 native component: MCP server for AI agents.
// Object "MCPServer" / "MCPСервер". The HTTP/MCP part lives in core\ (no 1C there);
// this file is the 1C host: hidden message window in the main thread, running 1C code,
// reading the message window. Source encoding: CP1251.
#include "StdAfx.h"
#include <afxdllx.h>
#include <contextimpl.hpp>
#include "mcp_core.h"
#include "textconv.h"
#include "mcp_page.h"
#include "mcp_version.h"
#include "forms.h"
#include "ui.h"
#include "msgwin.h"
#include "chat.h"
#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0400
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0400
#endif
#include <wincrypt.h>
#include "notice.h"
#include "mcp_log.h"
#include "mcp_broker.h"

#ifndef HWND_MESSAGE
#define HWND_MESSAGE ((HWND)-3)
#endif
#define WM_MCP_WAKE (WM_APP + 0x31)
#define WM_MCP_REPORT (WM_APP + 0x32)

static std::string McpLangNow();  // language of the notes on screen (defined after g_run)

// code of run_code/eval that ends the session: ЗавершитьРаботуСистемы / ExitSystem (CP1251, any case)
static bool McpIsExitCode(const std::string& cp) {
    std::string s(cp);
    for(size_t i = 0; i < s.size(); i++) {
        unsigned char c = (unsigned char)s[i];
        if(c >= 'A' && c <= 'Z') s[i] = (char)(c + 32);
        else if(c >= 0xC0 && c <= 0xDF) s[i] = (char)(c + 32);
        else if(c == 0xA8) s[i] = (char)0xB8;
    }
    return s.find("завершитьработусистемы") != std::string::npos || s.find("exitsystem") != std::string::npos;
}

static LONG g_actionWindow = 0;  // the server's actions go to their own message window

HINSTANCE g_hInstDll = NULL;

// ---------------------------------------------------------------- 1C module for eval/run_code
// Captures compile/runtime errors instead of letting 1C show them.
class CMcpModule : public CBLModule7 {
  public:
    CMcpModule() : CBLModule7(NULL, NULL), m_errLine(0) {}
    CString m_err;
    int m_errLine;

  protected:
    virtual int OnSyntaxError(void) {
        CString descr;
        CBLModule::GetSyntaxErrDescr(GetSyntaxErrCode(), descr);
        m_errLine = GetSyntaxErrLineNum();
        m_err.Format("Ошибка компиляции: %s\r\n%s", (LPCSTR)descr, GetSyntaxErrMarkedLine());
        return CBLModule::OnSyntaxError();
    }
    virtual int OnRuntimeError(void) {
        CString descr, line;
        GetRuntimeErrDescr(GetRuntimeErrCode(), descr);
        GetRuntimeErrSourceLine(line);
        line.TrimLeft();
        m_errLine = GetRuntimeErrLineNum();
        m_err.Format("Ошибка выполнения: %s\r\n<%s>", (LPCSTR)descr, (LPCSTR)line);
        return GetRuntimeErrLineNum();
    }
    virtual void OnErrorMessage(char const* msg) {
        if(m_err.IsEmpty()) m_err = msg;
    }
    virtual void OnErrorMessageEx(char const* msg, long, char const*, int) {
        if(m_err.IsEmpty()) m_err = msg;
    }
};

// ---------------------------------------------------------------- message window
static CTextDocument* g_msgDoc = NULL;

static BOOL CALLBACK FindMsgView(HWND h, LPARAM lp) {
    CWnd* w = CWnd::FromHandlePermanent(h);
    if(w && w->IsKindOf(RUNTIME_CLASS(CView))) {
        CDocument* d = ((CView*)w)->GetDocument();
        if(d && d != (CDocument*)McpMsgDoc() && d != (CDocument*)McpAiDockDoc() && !strcmp(d->GetRuntimeClass()->m_lpszClassName, "CMainMessageHandler")) {
            *(CDocument**)lp = d;
            return FALSE;
        }
    }
    return TRUE;
}

static CTextDocument* MsgDoc() {
    // no cache: the message window can be closed and opened again (a new document), and the template also holds
    // our own action window (msgwin.cpp) - a cached or first-found document gave an empty window (bug 2026-12-07)
    g_msgDoc = NULL;
    CDocument* found = NULL;
    CDocument* own = (CDocument*)McpMsgDoc();
    // the window on screen first: its document is not in the template's list (there only an empty one with
    // no view - read_messages returned nothing while the window was full, 2026-12-07)
    if(AfxGetMainWnd()) EnumChildWindows(AfxGetMainWnd()->m_hWnd, FindMsgView, (LPARAM)&found);
    CWinApp* app = found ? NULL : AfxGetApp();
    if(app) {
        POSITION tp = app->GetFirstDocTemplatePosition();
        while(tp) {
            CDocTemplate* t = app->GetNextDocTemplate(tp);
            POSITION dp = t->GetFirstDocPosition();
            while(dp) {
                CDocument* d = t->GetNextDoc(dp);
                // several message documents (the standard window, FormEx "ОкноСообщений" that the configuration may
                // print into, empty hidden ones): take the one with text, the longest
                if(d && d != own && d != (CDocument*)McpAiDockDoc() && !strcmp(d->GetRuntimeClass()->m_lpszClassName, "CMainMessageHandler") &&
                   (!found || ((CTextDocument*)d)->GetLineCount() > ((CTextDocument*)found)->GetLineCount()))
                    found = d;
            }
        }
    }
    if(!found && AfxGetMainWnd()) EnumChildWindows(AfxGetMainWnd()->m_hWnd, FindMsgView, (LPARAM)&found);
    g_msgDoc = (CTextDocument*)found;  // CMainMessageHandler : CBodyTextDoc : CTextDocument
    return g_msgDoc;
}

static int MsgLineCount() {
    CTextDocument* d = MsgDoc();
    return d ? d->GetLineCount() : 0;
}

static JVal MsgLines(int from, int count) {  // from is 0-based
    JVal arr = JVal::array();
    CTextDocument* d = MsgDoc();
    if(!d) return arr;
    int n = d->GetLineCount();
    for(int i = from < 0 ? 0 : from; i < n && (int)arr.size() < count; i++) {
        CString s;
        d->GetLine(i, s);
        s.TrimRight("\r\n");
        arr.push(JVal::string(Cp1251ToUtf8((LPCSTR)s)));
    }
    // the editor keeps one empty line at the end
    if(arr.size() && arr.at(arr.size() - 1).asStr().empty()) {
        JVal trimmed = JVal::array();
        for(size_t k = 0; k + 1 < arr.size(); k++) trimmed.push(arr.at(k));
        return trimmed;
    }
    return arr;
}


// ---------------------------------------------------------------- message window: filter (the window itself is not changed)
// The icon of a line (GetSymbol, checked 2026-12-07): 1 none, 2 "!", 4 "!!!", 5 "i", 7 err (the code line of a
// runtime error), 0 the line after it ({module(line)}: description).
static const char* MsgTag(int s) {
    switch(s) {
        case 7: return "err ";
        case 0: return "> ";
        case 4: return "!!! ";
        case 2: return "! ";
        case 5: return "i ";
    }
    return "";
}

static bool MsgImportant(int s) {
    return s == 7 || s == 0 || s == 4 || s == 2;
}

struct MsgOut {
    JVal arr;
    std::string last;
    int rep;
    MsgOut() : arr(JVal::array()), rep(0) {}
    void flush() {
        if(rep > 0 && arr.size()) {
            char b[40];
            sprintf(b, "  (x%d)", rep + 1);
            JVal t = JVal::array();
            for(size_t k = 0; k + 1 < arr.size(); k++) t.push(arr.at(k));
            t.push(JVal::string(arr.at(arr.size() - 1).asStr() + b));
            arr = t;
        }
        rep = 0;
    }
    void add(const std::string& key, const std::string& shown) {  // the same line again: counted, not repeated
        if(arr.size() && key == last) { rep++; return; }
        flush();
        last = key;
        arr.push(JVal::string(shown));
    }
};

// Lines [from, end of window): errors (with line numbers) and the other lines - all when there are few of them
// (or when all), else the first 3 and the last 5. Returns the number of other lines left out.
static int MsgPick(int from, int maxl, bool all, JVal& errors, JVal& lines) {
    MsgOut eo, lo;
    CTextDocument* d = MsgDoc();
    int skipped = 0;
    if(d) {
        int n = d->GetLineCount();
        if(n > 0) {  // the editor keeps one empty line at the end
            CString z;
            d->GetLine(n - 1, z);
            z.TrimRight("\r\n");
            if(z.IsEmpty()) n--;
        }
        if(from < 0) from = 0;
        int to = n;
        if(all && to > from + maxl) to = from + maxl;
        int ord = 0;
        for(int i = from; i < to; i++) if(!MsgImportant(((CMainMessageHandler*)d)->GetSymbol((unsigned)i))) ord++;
        bool few = all || ord <= 20;
        int k = 0;
        for(int j = from; j < to; j++) {
            int i = j;
            CString s;
            d->GetLine(i, s);
            s.TrimRight("\r\n");
            int sym = ((CMainMessageHandler*)d)->GetSymbol((unsigned)i);
            std::string txt = MsgTag(sym) + Cp1251ToUtf8((LPCSTR)s);
            if(MsgImportant(sym)) {
                char b[16];
                sprintf(b, "%d: ", i + 1);
                eo.add(txt, b + txt);
                if(!all) continue;
            }
            if(few || k < 3 || k >= ord - 5) lo.add(txt, txt);
            else skipped++;
            if(!MsgImportant(sym)) k++;
        }
    }
    eo.flush();
    lo.flush();
    errors = eo.arr;
    lines = lo.arr;
    return skipped;
}

static void MsgSetNew(JVal& r, int msgBefore) {  // what a tool call printed: errors first, the rest shortened
    if(MsgLineCount() <= msgBefore) return;
    JVal errors, lines;
    int skipped = MsgPick(msgBefore, 1000000, false, errors, lines);
    if(errors.size()) r.set("message_errors", errors);
    if(lines.size()) r.set("messages", lines);
    if(skipped) r.set("messages_skipped", JVal::number(skipped));
}

// ---------------------------------------------------------------- host
static std::string ValueJson(const CValue& v, JVal& out) {
    out.set("type", JVal::string(Cp1251ToUtf8(v.GetTypeString() ? v.GetTypeString() : "")));
    std::string s = Cp1251ToUtf8(v.Format() ? v.Format() : "");
    out.set("value", JVal::string(s));
    return s;
}


// ---------------------------------------------------------------- object IDs "O/1102/(AB)1234567"
// Short ID of a document (O) or catalog item (B) built from the platform's internal value string
// ЗначениеВСтрокуВнутр = {"O","0","0","<kind>","0","0","<10-char code><3-char УРБД code>"}:
// <letter>/<kind>/[(<УРБД>)]<code>.
static std::string Trim(const std::string& s) {
    size_t a = s.find_first_not_of(' '), b = s.find_last_not_of(' ');
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

static bool InternalToId(const std::string& in, std::string& id) {
    std::vector<std::string> f;
    std::string cur;
    bool q = false;
    for(size_t i = 0; i < in.size(); i++) {
        char ch = in[i];
        if(ch == '"') { q = !q; continue; }
        if(!q && (ch == '{' || ch == '}')) continue;
        if(!q && ch == ',') { f.push_back(cur); cur.erase(); continue; }
        cur += ch;
    }
    f.push_back(cur);
    if(f.size() < 7 || (f[0] != "O" && f[0] != "B")) return false;
    std::string s = f[6], kind = f[3], code;
    std::string urbd = Trim(s.size() >= 3 ? s.substr(s.size() - 3) : "");
    if(kind == "0") {  // a document taken from a journal: kind and code are both in the string
        kind = Trim(s.substr(0, 10));
        code = Trim(s.size() > 10 ? s.substr(10, 10) : "");
    } else
        code = Trim(s.substr(0, 10));
    if(kind.empty() || code.empty()) return false;
    id = f[0] + "/" + kind + "/" + (urbd.empty() ? "" : "(" + urbd + ")") + code;
    return true;
}

static bool IdToInternal(const std::string& id, std::string& in) {
    if(id.size() < 5 || (id[0] != 'O' && id[0] != 'B') || id[1] != '/') return false;
    size_t s2 = id.find('/', 2);
    if(s2 == std::string::npos) return false;
    std::string kind = id.substr(2, s2 - 2), rest = id.substr(s2 + 1), urbd;
    if(kind.empty() || kind.find_first_not_of("0123456789") != std::string::npos) return false;
    if(!rest.empty() && rest[0] == '(') {
        size_t e = rest.find(')');
        if(e == std::string::npos) return false;
        urbd = rest.substr(1, e - 1);
        rest = rest.substr(e + 1);
    }
    if(rest.empty() || rest.size() > 10 || urbd.size() > 3) return false;
    for(size_t i = 0; i < rest.size(); i++)
        if(!isalnum((unsigned char)rest[i])) return false;
    std::string code = std::string(10 - rest.size(), ' ') + rest + urbd + std::string(3 - urbd.size(), ' ');
    in = std::string("{\"") + id[0] + "\",\"0\",\"0\",\"" + kind + "\",\"0\",\"0\",\"" + code + "\"}";
    return true;
}

class CMcpHost : public McpHost {
  public:
    CMcpHost() : m_wnd(NULL), m_server(NULL) { InitializeCriticalSection(&m_repCs); }
    HWND m_wnd;
    McpServer* m_server;

    // lines for the actions window: queued from any thread, written by the main thread (WM_MCP_REPORT)
    CRITICAL_SECTION m_repCs;
    std::vector<std::pair<std::string, int> > m_rep;
    virtual void Report(const std::string& utf8, int kind) {
        if(!g_actionWindow || !m_wnd) return;
        EnterCriticalSection(&m_repCs);
        if(m_rep.size() < 1000) m_rep.push_back(std::make_pair(Utf8ToCp1251(utf8), kind));
        LeaveCriticalSection(&m_repCs);
        PostMessage(m_wnd, WM_MCP_REPORT, 0, 0);
    }
    void FlushReports() {
        std::vector<std::pair<std::string, int> > local;
        EnterCriticalSection(&m_repCs);
        local.swap(m_rep);
        LeaveCriticalSection(&m_repCs);
        for(size_t i = 0; i < local.size(); i++) McpMsgWrite(CString(local[i].first.c_str()), local[i].second);
    }

    virtual void Wake() {
        if(m_wnd) PostMessage(m_wnd, WM_MCP_WAKE, 0, 0);
    }

    struct SayScope {  // the agent's note for this call only
        SayScope(const std::string& s) { McpSay(s); }
        ~SayScope() { McpSay(""); }
    };

    // run_code/eval without a form: the say note goes to the main window
    void MainWindowNote(const std::string& say) {
        CWnd* mw = AfxGetMainWnd();
        if(!mw || say.empty()) return;
        McpSay(g_mcpBanner ? std::string() : say);  // with the banner by the badge the same words would be shown twice
        McpNote(mw->m_hWnd, 2500);  // no frame around the whole program
    }

    // banner text for code without say: not the code itself (it does not fit and says little) - just "Runs 1C code";
    // what the code is for the agent gives in say (the tool description asks for it)
    static std::string CodeAction(const std::string&) {
        std::string l = McpLangNow();
        return l == "en" ? std::string("Runs code") : Cp1251ToUtf8(l == "bg" ? "Изпълнява код" : "Выполняет код");
    }

    // badge busy + banner with the action for the time of a tool (acting tools only; the agent's say wins)
    struct NoticeScope {
        NoticeScope(const std::string& tool, const JVal& args) {
            static const char* acting[] = {"run_code", "eval", "press_button", "set_value", "call_form_procedure",
                                           "open_object", "close_form", "system_command", "press_keys", "read_table",
                                           "select_tab", NULL};
            std::string action;
            for(int i = 0; acting[i]; i++)
                if(tool == acting[i]) {
                    std::string say = args.get("say").asStr();
                    if(!say.empty())
                        action = say;
                    else if(tool == "run_code" || tool == "eval")
                        action = CodeAction(args.get(tool == "eval" ? "expression" : "code").asStr());
                    else
                        action = McpDescribeCall(tool, args, McpLangNow());
                    break;
                }
            McpNoticeBegin(action, McpLangNow() == "en" ? "AI" : Cp1251ToUtf8("ИИ"));
        }
        ~NoticeScope() { McpNoticeEnd(); }
    };

    // the agent's code ends the session: the card in the middle (countdown, Cancel). false - the user cancelled
    bool ConfirmExit(const std::string& say, std::string& text) {
        std::string l = McpLangNow();
        McpExitTexts t;
        if(l == "en") {
            t.title = "The agent closes the program via MCP";
            t.note = say.empty() ? "This is not a crash." : say;
            t.countFmt = "Closing in %d s";
            t.closing = "Closing...";
            t.cancel = "Cancel";
        } else if(l == "bg") {
            t.title = Cp1251ToUtf8("Агентът затваря програмата през MCP");
            t.note = say.empty() ? Cp1251ToUtf8("Това не е срив.") : say;
            t.countFmt = Cp1251ToUtf8("Затваряне след %d с");
            t.closing = Cp1251ToUtf8("Затваря се…");
            t.cancel = Cp1251ToUtf8("Отказ");
        } else {
            t.title = Cp1251ToUtf8("Агент закрывает программу через MCP");
            t.note = say.empty() ? Cp1251ToUtf8("Это не сбой.") : say;
            t.countFmt = Cp1251ToUtf8("Закрытие через %d с");
            t.closing = Cp1251ToUtf8("Закрывается…");
            t.cancel = Cp1251ToUtf8("Отмена");
        }
        Report(t.title + " - " + t.note, 0);
        if(McpNoticeConfirmExit(t)) return true;
        std::string msg = l == "en" ? std::string("The user cancelled closing the program")
                        : Cp1251ToUtf8(l == "bg" ? "Потребителят отказа затварянето на програмата"
                                                 : "Пользователь отменил закрытие программы");
        Report(msg, 4);
        text = Error(msg);
        return false;
    }

    // What an action changed on the screen, added to its result as "after": forms opened and closed, the active form,
    // a modal window. The agent needs no forms/screen call after a click. Code that changed nothing gets no block.
    static bool ActionTool(const std::string& t) {
        return t == "press_button" || t == "system_command" || t == "open_object" || t == "set_value" ||
               t == "close_form" || t == "call_form_procedure" || t == "press_keys" || t == "select_tab" || t == "run_code";
    }
    static JVal FormBrief(const JVal& f) {
        JVal o = JVal::object();
        o.set("title", f.get("title"));
        if(f.has("type")) o.set("type", f.get("type"));
        else o.set("kind", f.get("kind"));
        o.set("hwnd", f.get("hwnd"));
        return o;
    }
    static void AddAfter(const std::string& tool, const JVal& before, std::string& text) {
        JVal r;
        std::string pe;
        if(!JVal::parse(text, r, pe) || !r.isObj()) return;
        JVal now = McpFormsJson();
        JVal opened = JVal::array(), closed = JVal::array();
        std::string actB, actN;
        JVal act;
        for(size_t i = 0; i < now.size(); i++) {
            const JVal& f = now.at(i);
            std::string h = f.get("hwnd").asStr();
            if(f.get("active").asBool(false)) { actN = h; act = FormBrief(f); }
            bool was = false;
            for(size_t k = 0; k < before.size() && !was; k++) was = before.at(k).get("hwnd").asStr() == h;
            if(!was) opened.push(FormBrief(f));
        }
        for(size_t k = 0; k < before.size(); k++) {
            const JVal& f = before.at(k);
            if(f.get("active").asBool(false)) actB = f.get("hwnd").asStr();
            bool is = false;
            for(size_t i = 0; i < now.size() && !is; i++) is = now.at(i).get("hwnd").asStr() == f.get("hwnd").asStr();
            if(!is) closed.push(f.get("title"));
        }
        CWnd* mw = AfxGetMainWnd();
        bool modal = mw && !::IsWindowEnabled(mw->m_hWnd);
        if(!opened.size() && !closed.size() && actB == actN && !modal && tool == "run_code") return;
        JVal a = JVal::object();
        if(act.isObj()) a.set("active_form", act);
        else a.set("active_form", JVal::string(Cp1251ToUtf8("нет открытых форм")));
        if(actB != actN) a.set("active_changed", JVal::boolean(true));
        if(opened.size()) a.set("opened", opened);
        if(closed.size()) a.set("closed", closed);
        if(modal) a.set("modal", JVal::boolean(true));
        r.set("after", a);
        text = r.dump();
    }

    virtual bool RunTool(const std::string& tool, const JVal& args, std::string& text) {
        if(!ActionTool(tool)) return RunToolBody(tool, args, text);
        JVal before = McpFormsJson();
        bool ok = RunToolBody(tool, args, text);
        try {
            AddAfter(tool, before, text);
        } catch(...) {
        }
        return ok;
    }

    bool RunToolBody(const std::string& tool, const JVal& args, std::string& text) {
        SayScope say(args.get("say").asStr());
        NoticeScope notice(tool, args);
        if(tool == "eval") {
            bool exiting = McpIsExitCode(Utf8ToCp1251(args.get("expression").asStr()));
            if(exiting && !ConfirmExit(args.get("say").asStr(), text)) return false;
            bool ok = RunModule("Результат = " + Utf8ToCp1251(args.get("expression").asStr()) + ";\r\n", 1, text);
            if(exiting) McpNoticeExitDone();
            return ok;
        }
        if(tool == "run_code") {
            CBLContext* ctx = NULL;
            CBLModule7* fm = NULL;
            if(args.has("form") && !(args.get("form").isStr() && args.get("form").asStr().empty())) {
                McpForm f;
                std::string err;
                if(!McpFindForm(args, f, err) || !(ctx = McpFormContext(f))) {
                    if(err.empty()) err = Cp1251ToUtf8("у этого окна нет контекста формы (таблица/текст)");
                    text = Error(err);
                    return false;
                }
                fm = McpFormModule(f);
                McpFlashForm(f.frame, 1500);
            }
            std::string code = Utf8ToCp1251(args.get("code").asStr());
            bool exiting = McpIsExitCode(code);
            if(exiting) {
                if(!ConfirmExit(args.get("say").asStr(), text)) return false;
            } else if(!ctx)
                if(!args.get("quiet").asBool(false)) MainWindowNote(args.get("say").asStr());  // quiet: a service call of the broker
            bool ok = RunModule(code, 0, text, ctx, fm);
            if(exiting) McpNoticeExitDone();
            return ok;
        }
        if(tool == "metadata") return Metadata(args, text);
        if(tool == "caption") {
            // a note on screen: at a toolbar button / toolbar, at a control or a form (default: active form)
            JVal r = JVal::object();
            std::string err;
            McpSay(args.get("text").asStr());
            double sec = args.get("seconds").asNum(4);
            const JVal& cmd = args.get("command");
            UINT cmdId = (UINT)(cmd.isNum() ? cmd.asNum() : atol(cmd.asStr().c_str()));
            bool ok;
            if(cmdId || !args.get("toolbar").asStr().empty())
                ok = McpUiHighlight(cmdId, args.get("toolbar").asStr(), (int)(sec * 1000), r, err);
            else {
                McpForm f;
                if(McpFindForm(args, f, err)) {
                    const JVal& ctl = args.get("control");
                    ok = McpHighlight(f, ctl.isNum() ? NumStr(ctl.asNum()) : ctl.asStr(), "frame", (int)(sec * 1000), r,
                                      err);
                } else {  // nothing open: at the main window
                    bool saved = g_mcpHighlight;
                    g_mcpHighlight = true;
                    CWnd* mw = AfxGetMainWnd();
                    ok = mw && McpFlash(mw->m_hWnd, MCP_HL_FORM, (int)(sec * 1000)) != 0;
                    g_mcpHighlight = saved;
                }
            }
            if(!ok) r.set("error", JVal::string(err));
            text = r.dump();
            return ok;
        }
        if(tool == "ui_find") {
            {
                int lim = (int)args.get("limit").asNum(40);  // the broker takes the whole menu (its map) with a big limit
                text = McpUiFind(args.get("text").asStr(), lim < 1 ? 40 : lim > 5000 ? 5000 : lim).dump();
            }
            return true;
        }
        if(tool == "show_menu") {
            JVal r = JVal::object();
            std::string err;
            double sec = args.get("seconds").asNum(5);
            const JVal& cmd = args.get("command");
            UINT id = (UINT)(cmd.isNum() ? cmd.asNum() : atol(cmd.asStr().c_str()));
            bool ok = McpShowMenu(id, args.get("path").asStr(), (int)(sec * 1000), r, err);
            if(!ok) r.set("error", JVal::string(err));
            text = r.dump();
            return ok;
        }
        if(tool == "set_value") {
            McpForm f;
            std::string err, name, cls;
            if(!McpFindForm(args, f, err)) {
                text = Error(err);
                return false;
            }
            std::string field = args.get("field").asStr();
            if(!McpFindField(f, field, name, cls)) {
                text = Error(Cp1251ToUtf8("на форме нет реквизита \"") + field + Cp1251ToUtf8("\" (см. form_controls)"));
                return false;
            }
            std::string expr = Utf8ToCp1251(args.get("expression").asStr());
            if(expr.empty()) {
                const JVal& v = args.get("value");
                expr = v.isNum() ? NumStr(v.asNum()) : Lit(Utf8ToCp1251(v.asStr()));
                if(v.isNum() && v.asNum() != (long)v.asNum()) {
                    char buf[64];
                    sprintf(buf, "%.10g", v.asNum());
                    expr = buf;
                }
            }
            std::string json;
            bool ok = RunModule("Результат = " + name + ";\r\n" + name + " = " + expr + ";\r\nФорма.Обновить();\r\n", 0, json,
                                McpFormContext(f), McpFormModule(f));
            JVal r, rr;
            std::string e2;
            r = JVal::object();
            r.set("form", McpFormJson(f));
            r.set("field", JVal::string(Cp1251ToUtf8(name)));
            if(JVal::parse(json, rr, e2)) {
                if(rr.has("result")) r.set("old", rr.get("result"));
                if(rr.has("error")) r.set("error", rr.get("error"));
                if(rr.has("messages")) r.set("messages", rr.get("messages"));
            }
            if(ok) {
                JVal hi = JVal::object();
                bool saved = g_mcpHighlight;
                if(saved) McpHighlight(f, Cp1251ToUtf8(name), "", 2500, hi, e2);  // the field: colour + frame
                g_mcpHighlight = saved;
            }
            text = r.dump();
            return ok;
        }
        if(tool == "highlight") {
            const JVal& cmd = args.get("command");
            UINT cmdId = (UINT)(cmd.isNum() ? cmd.asNum() : atol(cmd.asStr().c_str()));
            if(cmdId || !args.get("toolbar").asStr().empty()) {
                JVal r2 = JVal::object();
                std::string e3;
                double s2 = args.get("seconds").asNum(3);
                bool ok2 = McpUiHighlight(cmdId, args.get("toolbar").asStr(), (int)(s2 * 1000), r2, e3);
                if(!ok2) r2.set("error", JVal::string(e3));
                text = r2.dump();
                return ok2;
            }
            McpForm f;
            std::string err;
            JVal r = JVal::object();
            if(!McpFindForm(args, f, err)) {
                text = Error(err);
                return false;
            }
            r.set("form", McpFormJson(f));
            const JVal& ctl = args.get("control");
            std::string cs = ctl.isNum() ? NumStr(ctl.asNum()) : ctl.asStr();
            double sec = args.get("seconds").asNum(2);
            if(sec > 30) sec = 30;
            bool ok = McpHighlight(f, cs, args.get("mode").asStr(), (int)(sec * 1000), r, err);
            if(!ok) r.set("error", JVal::string(err));
            text = r.dump();
            return ok;
        }
        if(tool == "select_tab") {
            McpForm f;
            std::string err;
            JVal r = JVal::object();
            if(!McpFindForm(args, f, err)) {
                text = Error(err);
                return false;
            }
            r.set("form", McpFormJson(f));
            int msgBefore = MsgLineCount();
            const JVal& t = args.get("tab");
            JVal info = JVal::object();
            bool ok = McpSelectTab(f, t.isNum() ? NumStr(t.asNum()) : t.asStr(), info, err);
            r.set("tab", info);
            if(!ok) r.set("error", JVal::string(err));
            MsgSetNew(r, msgBefore);
            text = r.dump();
            return ok;
        }
        if(tool == "open_object") {
            std::string id = Trim(Utf8ToCp1251(args.get("id").asStr())), in;
            if(!IdToInternal(id, in)) {
                text = Error(Cp1251ToUtf8("ИД должен быть вида O/<вид>/<код> (документ) или B/<вид>/<код> "
                                          "(элемент справочника), код УРБД в скобках: O/1102/(AB)1234567"));
                return false;
            }
            bool open = args.get("open").asBool(true);
            std::string code = "Об = ЗначениеИзСтрокиВнутр(" + Lit(in) + ");\r\n"
                "Если (ПустоеЗначение(Об) = 1) или (Найти(Строка(Об), \"Объект не найден\") > 0) или "
                "(Найти(Строка(Об), \"Object is not found\") > 0) Тогда\r\n"
                "    Результат = \"\";\r\n"
                "Иначе\r\n"
                "    Результат = ТипЗначенияСтр(Об) + \".\" + Об.Вид() + Симв(1) + Строка(Об);\r\n" +
                std::string(open ? "    ОткрытьФорму(Об);\r\n" : "") +
                "КонецЕсли;\r\n";
            std::string json;
            bool ok = RunModule(code, 0, json);
            JVal r, rr;
            std::string err;
            if(!ok || !JVal::parse(json, rr, err)) {
                text = json;
                return false;
            }
            std::string v = Utf8ToCp1251(rr.get("result").get("value").asStr());
            r = JVal::object();
            r.set("id", JVal::string(Cp1251ToUtf8(id)));
            if(v.empty()) {
                r.set("error", JVal::string(Cp1251ToUtf8("объект с таким ИД не найден в этой базе")));
                text = r.dump();
                return false;
            }
            size_t sep = v.find('\1');
            r.set("type", JVal::string(Cp1251ToUtf8(v.substr(0, sep))));
            r.set("presentation", JVal::string(Cp1251ToUtf8(sep == std::string::npos ? "" : v.substr(sep + 1))));
            r.set("opened", JVal::boolean(open));
            if(open) {
                McpForm nf;
                std::string e2;
                if(McpFindForm(JVal::object(), nf, e2)) McpFlashForm(nf.frame, 1500);
            }
            if(rr.has("messages")) r.set("messages", rr.get("messages"));
            text = r.dump();
            return true;
        }
        if(tool == "object_id") {
            // the value: an expression, or the current object of a form (document / catalog item / journal row)
            std::string expr = Utf8ToCp1251(args.get("expression").asStr());
            CBLContext* ctx = NULL;
            CBLModule7* fm = NULL;
            JVal formJson;
            if(expr.empty()) {
                McpForm f;
                std::string err;
                if(!McpFindForm(args, f, err)) {
                    text = Error(err);
                    return false;
                }
                if(f.kind == "Документ" || f.kind == "Журнал") expr = "ТекущийДокумент()";
                else if(f.kind == "Справочник") expr = "ТекущийЭлемент()";
                else {
                    text = Error(Cp1251ToUtf8("у формы вида \"") + Cp1251ToUtf8((LPCSTR)f.kind) +
                                 Cp1251ToUtf8("\" нет текущего объекта; передайте expression"));
                    return false;
                }
                ctx = McpFormContext(f);
                fm = McpFormModule(f);
                formJson = McpFormJson(f);
            }
            std::string json;
            bool ok = RunModule("Результат = ЗначениеВСтрокуВнутр(" + expr + ");\r\n", 0, json, ctx, fm);
            JVal rr;
            std::string err, id;
            if(!ok || !JVal::parse(json, rr, err)) {
                text = json;
                return false;
            }
            JVal r = JVal::object();
            if(!formJson.isNull()) r.set("form", formJson);
            if(!InternalToId(Utf8ToCp1251(rr.get("result").get("value").asStr()), id)) {
                r.set("error", JVal::string(Cp1251ToUtf8("значение не документ и не элемент справочника "
                                                         "(или пустое)")));
                text = r.dump();
                return false;
            }
            r.set("id", JVal::string(Cp1251ToUtf8(id)));
            text = r.dump();
            return true;
        }
        if(tool == "read_table") {
            McpForm f;
            std::string err;
            JVal r = JVal::object();
            if(!McpFindForm(args, f, err)) {
                text = Error(err);
                return false;
            }
            r.set("form", McpFormJson(f));
            if(g_mcpHighlight) McpNote(f.frame, 1200);  // reading: no frame
            bool ok = McpReadTable(f, (int)args.get("from_row").asNum(1), (int)args.get("max_rows").asNum(200),
                                   (int)args.get("max_columns").asNum(50), r, err);
            if(!ok) r.set("error", JVal::string(err));
            text = r.dump();
            return ok;
        }
        if(tool == "_form_title") {  // internal: the title of the form for the call log line
            McpForm f;
            std::string err;
            text = McpFindForm(args, f, err) ? Cp1251ToUtf8((LPCSTR)f.title) : std::string();
            return true;
        }
        if(tool == "close_form") {
            McpForm f;
            std::string err;
            const JVal& fa = args.get("form");
            if(!fa.isNum() && fa.asStr().empty()) {  // "the active one" is a guess when several are open: name it
                JVal all = McpFormsJson();
                if(all.size() > 1) {
                    JVal r = JVal::object();
                    r.set("error", JVal::string(Cp1251ToUtf8("открыто несколько форм: укажите form (hwnd или часть "
                                                             "заголовка) той, которую закрыть")));
                    JVal lst = JVal::array();
                    for(size_t i = 0; i < all.size(); i++) lst.push(FormBrief(all.at(i)));
                    r.set("forms", lst);
                    text = r.dump();
                    return false;
                }
            }
            if(!McpFindForm(args, f, err)) {
                text = Error(err);
                return false;
            }
            JVal r = JVal::object();
            r.set("form", McpFormJson(f));
            JVal info = JVal::object();
            bool ok = McpCloseForm(f, err, info);
            r.set("closed", info.get("closed"));
            if(!ok) r.set("error", JVal::string(err));
            text = r.dump();
            return ok;
        }
        if(tool == "forms") {
            JVal r = JVal::object();
            r.set("forms", McpFormsJson());
            text = r.dump();
            return true;
        }
        if(tool == "press_keys") {
            McpForm f;
            std::string err;
            bool hasForm = args.has("form");
            if(hasForm && !McpFindForm(args, f, err)) {
                text = Error(err);
                return false;
            }
            int msgBefore = MsgLineCount();
            JVal r = JVal::object(), info = JVal::object();
            bool ok = McpPressKeys(args.get("keys").asStr(), hasForm ? &f : NULL, args.get("method").asStr() == "post", err, info);
            if(ok) {  // let 1C handle the posted keys (and open what they open) before answering
                DWORD end = GetTickCount() + 1500;
                MSG m;
                while(GetTickCount() < end) {
                    while(PeekMessage(&m, NULL, 0, 0, PM_REMOVE)) {
                        if(!AfxGetApp()->PreTranslateMessage(&m)) {
                            TranslateMessage(&m);
                            DispatchMessage(&m);
                        }
                    }
                    Sleep(20);
                }
            }
            r.set("keys", info);
            if(!ok) r.set("error", JVal::string(err));
            r.set("forms", McpFormsJson());
            MsgSetNew(r, msgBefore);
            text = r.dump();
            return ok;
        }
        if(tool == "form_controls" || tool == "press_button" || tool == "system_command" ||
           tool == "call_form_procedure") {
            McpForm f;
            std::string err;
            bool needForm = tool != "system_command" || args.has("form");
            if(needForm && !McpFindForm(args, f, err)) {
                text = Error(err);
                return false;
            }
            JVal r = JVal::object();
            if(tool == "form_controls") {
                r.set("form", McpFormJson(f));
                r.set("controls", McpFormControls(f, args.get("values").asBool(true)));
                text = r.dump();
                return true;
            }
            int msgBefore = MsgLineCount();
            bool ok;
            if(tool == "call_form_procedure") {
                r.set("form", McpFormJson(f));
                McpFlashForm(f.frame, 1500);
                ok = McpCallFormProc(f, args.get("name").asStr(), args.get("args"), r, err);
            } else if(tool == "press_button") {
                r.set("form", McpFormJson(f));
                JVal info = JVal::object();
                ok = McpPressButton(f, args.get("button").isNum() ? NumStr(args.get("button").asNum()) : args.get("button").asStr(),
                                    err, info);
                r.set("button", info);
            } else {
                const JVal& c = args.get("code");
                long code = c.isNum() ? (long)c.asNum() : atol(c.asStr().c_str());
                ok = McpSystemCommand(code, needForm ? &f : NULL, err);
                r.set("code", JVal::number(code));
            }
            if(!ok) r.set("error", JVal::string(err));
            MsgSetNew(r, msgBefore);
            text = r.dump();
            return ok;
        }
        if(tool == "read_messages") {
            JVal r = JVal::object();
            int total = MsgLineCount();
            int maxl = (int)args.get("max_lines").asNum(100);
            if(maxl < 1) maxl = 1;
            int from = args.has("from_line") ? (int)args.get("from_line").asNum(1) - 1 : total - maxl;
            bool all = args.get("all").asBool();
            JVal errors, lines;
            int skipped = MsgPick(from < 0 ? 0 : from, maxl, all, errors, lines);
            r.set("total_lines", JVal::number(total));
            r.set("from_line", JVal::number((from < 0 ? 0 : from) + 1));
            r.set("next_from_line", JVal::number(total + 1));
            if(errors.size()) r.set("errors", errors);
            r.set("lines", lines);
            if(skipped) r.set("skipped", JVal::number(skipped));
            if(args.get("debug").asBool()) {  // which message documents exist (diagnostics)
                JVal dl = JVal::array();
                CWinApp* app = AfxGetApp();
                POSITION tp = app ? app->GetFirstDocTemplatePosition() : NULL;
                while(tp) {
                    CDocTemplate* t = app->GetNextDocTemplate(tp);
                    POSITION dp = t->GetFirstDocPosition();
                    while(dp) {
                        CDocument* d = t->GetNextDoc(dp);
                        if(!d) continue;
                        CString one;
                        int vis = 0, nv = 0;
                        POSITION vp = d->GetFirstViewPosition();
                        while(vp) { CView* v = d->GetNextView(vp); nv++; if(v && ::IsWindowVisible(v->m_hWnd)) vis++; }
                        int lc = d->IsKindOf(RUNTIME_CLASS(CTextDocument)) ? ((CTextDocument*)d)->GetLineCount() : -1;
                        one.Format("%s %p lines=%d views=%d visible=%d%s", d->GetRuntimeClass()->m_lpszClassName, d, lc, nv, vis,
                                   d == (CDocument*)McpMsgDoc() ? " own" : (d == (CDocument*)MsgDoc() ? " chosen" : ""));
                        dl.push(JVal::string(Cp1251ToUtf8((LPCSTR)one)));
                    }
                }
                r.set("docs", dl);
                {   // experiment: the line marker (icon) of the message window
                    JVal sl = JVal::array();
                    CTextDocument* md = MsgDoc();
                    int n2 = md ? md->GetLineCount() : 0;
                    for(int i = (from < 0 ? 0 : from); md && i < n2 && i < (from < 0 ? 0 : from) + maxl; i++) {
                        CString one;
                        one.Format("%d:%d", i + 1, ((CMainMessageHandler*)md)->GetSymbol((unsigned)i));
                        sl.push(JVal::string((LPCSTR)one));
                    }
                    r.set("symbols", sl);
                }
            }
            if(!MsgDoc()) r.set("note", JVal::string(Cp1251ToUtf8("окно сообщений ещё не создано (сообщений не было)")));
            text = r.dump();
            return true;
        }
        if(tool == "clear_messages") {
            CTextDocument* d = MsgDoc();
            if(d) ((CMainMessageHandler*)d)->ClearAll();
            text = Cp1251ToUtf8("окно сообщений очищено");
            return true;
        }
        text = "unknown tool " + tool;
        return false;
    }

    // 1C string literal: "..." with doubled quotes
    static std::string Lit(const std::string& s1251) {
        std::string r = "\"";
        for(size_t i = 0; i < s1251.size(); i++) {
            if(s1251[i] == '"') r += '"';
            if(s1251[i] != '\r' && s1251[i] != '\n') r += s1251[i];
        }
        return r + "\"";
    }

    // metadata.1c (RCDATA in this DLL) with the kind and name substituted; the text result is returned as is
    bool Metadata(const JVal& args, std::string& text) {
        HRSRC rs = FindResourceA(g_hInstDll, "METADATA1C", RT_RCDATA);
        HGLOBAL hg = rs ? LoadResource(g_hInstDll, rs) : NULL;
        if(!hg) {
            text = Error("metadata.1c resource is missing");
            return false;
        }
        std::string src((const char*)LockResource(hg), SizeofResource(g_hInstDll, rs));
        std::string::size_type at = src.find("%ВИД%");
        if(at != std::string::npos) src.replace(at, 5, Lit(Utf8ToCp1251(args.get("kind").asStr())));
        at = src.find("%ИМЯ%");
        if(at != std::string::npos) src.replace(at, 5, Lit(Utf8ToCp1251(args.get("name").asStr())));
        std::string json;
        bool ok = RunModule(src, 0, json);
        JVal r;
        std::string err;
        if(ok && JVal::parse(json, r, err) && r.get("result").get("value").isStr())
            text = r.get("result").get("value").asStr();
        else
            text = json;
        return ok;
    }

    static std::string Error(const std::string& utf8) {
        JVal r = JVal::object();
        r.set("error", JVal::string(utf8));
        return r.dump();
    }
    static std::string NumStr(double d) {
        char buf[32];
        sprintf(buf, "%ld", (long)d);
        return buf;
    }

    // Main thread only. offset = number of lines we prepend before the user code.
    // ctx: form context - the code is compiled in it, as if written in the form module
    // (form attributes, Форма, Контекст are visible directly).
    // formModule: friend module instead of the global one - the form's exported procedures by name
    // (the form module's own friend is the global module, so global procedures stay visible).
    bool RunModule(const std::string& code1251, int isEval, std::string& text, CBLContext* ctx = NULL,
                   CBLModule7* formModule = NULL) {
        std::string src = "Перем Результат;\r\n";
        // normalise line ends to CRLF
        for(size_t i = 0; i < code1251.size(); i++) {
            char c = code1251[i];
            if(c == '\n' && (i == 0 || code1251[i - 1] != '\r')) src += '\r';
            src += c;
        }
        const int offset = 1;
        int msgBefore = MsgLineCount();
        JVal r = JVal::object();
        bool ok = false;
        CMcpModule* m = new CMcpModule();
        try {
            CBLModule7* gm = GetGlobalModule();
            if(formModule) m->AssignFriendModule(formModule);
            else if(gm) m->AssignFriendModule(gm);
            if(ctx) m->AssignContext(ctx);
            m->AssignSource(src.c_str());
            if(!m->Compile()) {
                if(m->m_err.IsEmpty()) m->m_err = "Ошибка компиляции";
            } else {
                m->Execute();
                if(m->m_err.IsEmpty()) {
                    int idx = m->FindStaticVar("Результат");
                    CValue val;
                    if(idx >= 0) m->GetStaticVarValue(idx, val, 0);
                    JVal res = JVal::object();
                    ValueJson(val, res);
                    if(isEval) {
                        r = res;
                    } else
                        r.set("result", res);
                    ok = true;
                }
            }
        } catch(...) {
            if(m->m_err.IsEmpty()) m->m_err = "исключение при выполнении";
        }
        if(!ok) {
            r.set("error", JVal::string(Cp1251ToUtf8((LPCSTR)m->m_err)));
            if(m->m_errLine > offset) r.set("line", JVal::number(m->m_errLine - offset));
        }
        delete m;
        MsgSetNew(r, msgBefore);
        text = r.dump();
        return ok;
    }
};

static CMcpHost g_host;
static McpServer* g_server = NULL;  // never deleted: threads may outlive the 1C object

static LRESULT CALLBACK MsgWndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if(msg == WM_MCP_WAKE) {
        if(g_server) g_server->ProcessQueue();
        return 0;
    }
    if(msg == WM_MCP_REPORT) {
        g_host.FlushReports();
        return 0;
    }
    return DefWindowProc(h, msg, wp, lp);
}

static HWND CreateMsgWindow() {
    static const char* cls = "1cmcp_wake";
    WNDCLASSA wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = MsgWndProc;
    wc.hInstance = g_hInstDll;
    wc.lpszClassName = cls;
    RegisterClassA(&wc);
    return CreateWindowExA(0, cls, "", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, g_hInstDll, NULL);
}

// Форма.Закладки of a form, read in the form's context (value, caption)
static bool FormTabsImpl(const McpForm& f, std::vector<McpTab>& tabs) {
    CBLContext* ctx = McpFormContext(f);
    if(!ctx) return false;
    std::string text;
    if(!g_host.RunModule("Результат = \"\";\r\n"
                         "Зкл = Форма.Закладки;\r\n"
                         "Для Нзкл = 1 По Зкл.РазмерСписка() Цикл\r\n"
                         "  Пзкл = \"\";\r\n"
                         "  Ззкл = Зкл.ПолучитьЗначение(Нзкл, Пзкл);\r\n"
                         "  Результат = Результат + Строка(Ззкл) + Симв(1) + Пзкл + Симв(2);\r\n"
                         "КонецЦикла;\r\n",
                         0, text, ctx, McpFormModule(f)))
        return false;
    JVal v;
    std::string err;
    if(!JVal::parse(text, v, err)) return false;
    std::string s = Utf8ToCp1251(v.get("result").get("value").asStr());
    size_t p = 0;
    while(p < s.size()) {
        size_t e = s.find('\x02', p);
        if(e == std::string::npos) break;
        std::string one = s.substr(p, e - p);
        size_t c = one.find('\x01');
        McpTab t;
        t.value = one.substr(0, c).c_str();
        t.caption = c == std::string::npos ? "" : one.substr(c + 1).c_str();
        if(t.caption.IsEmpty()) t.caption = t.value;
        tabs.push_back(t);
        p = e + 1;
    }
    return true;
}

static CString EvalString(const char* expr) {
    std::string text;
    if(!g_host.RunModule(std::string("Результат = ") + expr + ";", 1, text)) return CString();
    JVal v;
    std::string err;
    if(!JVal::parse(text, v, err)) return CString();
    return Utf8ToCp1251(v.get("value").asStr()).c_str();
}

// ---------------------------------------------------------------- what the user sees, sent with a question of the AI window
// Short, for the model's first prompt (no need to call forms first): open forms (active first), the current object of the
// active form (its presentation and ID for open_object), the newest error lines of the message window. Main thread only.
std::string McpScreenBrief() {
    JVal r = JVal::object();
    try {
        CWnd* mw = AfxGetMainWnd();
        bool modal = mw && !::IsWindowEnabled(mw->m_hWnd);
        JVal all = McpFormsJson();
        JVal forms = JVal::array();
        for(size_t i = 0; i < all.size() && forms.size() < 6; i++) {
            const JVal& f = all.at(i);
            if(f.get("hidden").asBool(false)) continue;
            JVal o = JVal::object();
            o.set("title", f.get("title"));
            if(f.has("type")) o.set("type", f.get("type"));
            else o.set("kind", f.get("kind"));
            if(f.get("active").asBool(false)) o.set("active", JVal::boolean(true));
            if(f.get("choice_mode").asBool(false)) o.set("choice_mode", JVal::boolean(true));
            forms.push(o);
        }
        r.set("forms", forms);
        McpForm f;
        std::string err;
        if(!modal && McpFindForm(JVal::object(), f, err) && IsWindowVisible(f.frame)) {
            const char* expr = (f.kind == "Документ" || f.kind == "Журнал") ? "ТекущийДокумент()" :
                               f.kind == "Справочник" ? "ТекущийЭлемент()" : NULL;
            CBLContext* ctx = expr ? McpFormContext(f) : NULL;
            std::string json;
            if(ctx && g_host.RunModule(std::string("МсрТек = ") + expr + ";\r\n"
                                       "Если ПустоеЗначение(МсрТек) = 0 Тогда\r\n"
                                       "  Результат = Строка(МсрТек) + Симв(1) + ЗначениеВСтрокуВнутр(МсрТек);\r\n"
                                       "КонецЕсли;\r\n",
                                       0, json, ctx, McpFormModule(f))) {
                JVal v;
                std::string pe;
                if(JVal::parse(json, v, pe)) {
                    std::string s = Utf8ToCp1251(v.get("result").get("value").asStr());
                    size_t c = s.find('\x01');
                    if(c != std::string::npos) {
                        std::string pres = s.substr(0, c), id;
                        if(pres.size() > 150) pres = pres.substr(0, 150) + "...";
                        r.set("current", JVal::string(Cp1251ToUtf8(pres)));
                        if(InternalToId(s.substr(c + 1), id)) r.set("current_id", JVal::string(Cp1251ToUtf8(id)));
                    }
                }
            }
        }
        if(modal) r.set("modal", JVal::boolean(true));
        int total = MsgLineCount();
        JVal errors, lines;
        MsgPick(total > 30 ? total - 30 : 0, 30, false, errors, lines);
        if(errors.size()) {
            JVal last = JVal::array();
            for(size_t k = errors.size() > 3 ? errors.size() - 3 : 0; k < errors.size(); k++) last.push(errors.at(k));
            r.set("recent_errors", last);
        }
    } catch(...) {
    }
    return r.dump();
}

static CString RandomToken() {
    // RtlGenRandom (advapi32!SystemFunction036): VC6 headers have no wincrypt without _WIN32_WINNT
    typedef BOOLEAN(WINAPI * PGenRandom)(PVOID, ULONG);
    PGenRandom gen = (PGenRandom)GetProcAddress(LoadLibraryA("advapi32.dll"), "SystemFunction036");
    BYTE buf[24];
    if(!gen || !gen(buf, sizeof(buf))) return CString();
    CString s;
    for(int i = 0; i < sizeof(buf); i++) {
        CString h;
        h.Format("%02x", buf[i]);
        s += h;
    }
    return s;
}

// ---------------------------------------------------------------- settings and server control
static CString g_baseDir;
static CString g_userDir;
static CString g_url;
static McpSettings g_run;  // settings of the running server

// language of the notes on screen: ru / en / bg
static std::string McpLangNow() {
    return std::string((LPCSTR)McpLanguage(g_run));
}

static CString BaseDir() {
    if(g_baseDir.IsEmpty()) g_baseDir = EvalString("КаталогИБ()");
    return g_baseDir;
}

// Settings are per user: КаталогПользователя() (Users\<имя>\ of the infobase).
// A base without a user list returns the infobase folder itself.
static CString SettingsDir() {
    if(g_userDir.IsEmpty()) {
        g_userDir = EvalString("КаталогПользователя()");
        if(g_userDir.IsEmpty()) g_userDir = BaseDir();
        if(!g_userDir.IsEmpty() && g_userDir.Right(1) != "\\") g_userDir += "\\";
    }
    return g_userDir;
}

// ---- technical trace: what the options page and the server control do, with thread ids and
// exceptions; kept small (cut at 256 KB). No 1C calls here: it may run when 1C is in a bad state.
static CRITICAL_SECTION g_traceCs;
static LONG g_traceInit = 0;

static void TraceLock() {
    if(InterlockedExchange(&g_traceInit, 1) == 0) InitializeCriticalSection(&g_traceCs);
    EnterCriticalSection(&g_traceCs);
}

static void TraceWrite(const char* line) {
    char path[MAX_PATH + 32];
    if(!g_userDir.IsEmpty()) lstrcpynA(path, g_userDir, MAX_PATH);
    else if(!GetTempPathA(MAX_PATH, path)) return;
    lstrcatA(path, "1cmcp_trace.log");
    SYSTEMTIME st;
    GetLocalTime(&st);
    TraceLock();
    HANDLE f = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if(f != INVALID_HANDLE_VALUE) {
        if(GetFileSize(f, NULL) > 262144) SetEndOfFile(f);  // restart the file
        SetFilePointer(f, 0, NULL, FILE_END);
        char out[1200];
        int n = wsprintfA(out, "%04d-%02d-%02d %02d:%02d:%02d.%03d | v%s | pid %lu thr %lu | %s\r\n", st.wYear,
                          st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, MCP_VERSION,
                          GetCurrentProcessId(), GetCurrentThreadId(), line);
        DWORD w;
        WriteFile(f, out, n, &w, NULL);
        CloseHandle(f);
    }
    LeaveCriticalSection(&g_traceCs);
}

// detailed trace only in the trace build (build.ps1 -Trace, /DMCP_TRACE): the component is not loaded yet
// when the settings could be read, so the switch is made at build time
void McpTrace(const char* fmt, ...) {
#ifdef MCP_TRACE
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf(line, sizeof(line) - 1, fmt, ap);
    va_end(ap);
    line[sizeof(line) - 1] = 0;
    TraceWrite(line);
#endif
}

// exceptions are logged by every build: the file appears only when something really failed
static void TraceExcF(const char* fmt, ...) {
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf(line, sizeof(line) - 1, fmt, ap);
    va_end(ap);
    line[sizeof(line) - 1] = 0;
    TraceWrite(line);
}

long McpTraceExc(const char* where, void* exceptionPointers) {
    EXCEPTION_POINTERS* ep = (EXCEPTION_POINTERS*)exceptionPointers;
    char mod[MAX_PATH] = "?";
    DWORD code = 0;
    void* addr = NULL;
    if(ep && ep->ExceptionRecord) {
        code = ep->ExceptionRecord->ExceptionCode;
        addr = ep->ExceptionRecord->ExceptionAddress;
        MEMORY_BASIC_INFORMATION mbi;
        if(VirtualQuery(addr, &mbi, sizeof(mbi)) && mbi.AllocationBase)
            GetModuleFileNameA((HMODULE)mbi.AllocationBase, mod, sizeof(mod));
    }
    TraceExcF("ИСКЛЮЧЕНИЕ в %s: код 0x%08lX, адрес %p, модуль %s%s", where, code, addr, mod,
             ep && ep->ExceptionRecord && ep->ExceptionRecord->NumberParameters >= 2 && code == 0xC0000005
                 ? (ep->ExceptionRecord->ExceptionInformation[0] ? " (запись по адресу)" : " (чтение по адресу)")
                 : "");
    if(ep && ep->ExceptionRecord && code == 0xC0000005 && ep->ExceptionRecord->NumberParameters >= 2)
        TraceExcF("  адрес обращения 0x%08lX", (unsigned long)ep->ExceptionRecord->ExceptionInformation[1]);
    return EXCEPTION_EXECUTE_HANDLER;
}

static CString g_uiLang;  // language of the component's windows, cached; changes when the settings are saved
CString McpSettingsPath() {
    CString d = SettingsDir();
    return d.IsEmpty() ? CString() : d + "1cmcp.ini";
}

// Versions up to 0.2 kept one 1cmcp.ini in the infobase folder for everybody. The first user
// who loads the component takes it over (copy to the user folder); the shared file is renamed
// to 1cmcp.ini.old so that other users get settings and a token of their own.
static void MigrateSharedSettings() {
    CString base = BaseDir(), user = SettingsDir();
    if(base.IsEmpty() || user.IsEmpty() || base.CompareNoCase(user) == 0) return;
    CString shared = base + "1cmcp.ini", own = user + "1cmcp.ini";
    if(GetFileAttributesA(shared) == 0xFFFFFFFF || GetFileAttributesA(own) != 0xFFFFFFFF) return;
    if(!CopyFileA(shared, own, TRUE)) return;
    DeleteFileA(shared + ".old");
    MoveFileA(shared, shared + ".old");
    if(pBkEndUI)
        pBkEndUI->DoMessageLine("1cmcp: общие настройки перенесены в каталог пользователя: " + own, mmInformation);
}

BOOL McpSettingsExist() {
    CString p = McpSettingsPath();
    return !p.IsEmpty() && GetFileAttributesA(p) != 0xFFFFFFFF;
}

bool g_mcpPreview = false;

void McpLoadSettings(McpSettings& s) {
    s.port = 8777;
    s.addr = "127.0.0.1";
    s.token.Empty();
    s.allowCode = TRUE;
    s.autoStart = TRUE;
    s.highlight = TRUE;
    s.language.Empty();
    s.logFile.Empty();
    s.actionWindow = FALSE;  // the window of the agent's actions is for admins: off unless switched on
    s.badge = TRUE;
    s.banner = TRUE;
    s.bannerMenu = TRUE;
    s.confirmExit = TRUE;
    s.dockChat = TRUE;
    s.listen = TRUE;
    CString p = McpSettingsPath();
    if(p.IsEmpty()) return;
    char buf[512];
    s.port = GetPrivateProfileIntA("Server", "Port", 8777, p);
    GetPrivateProfileStringA("Server", "Address", "127.0.0.1", buf, sizeof(buf), p);
    s.addr = buf;
    GetPrivateProfileStringA("Server", "Token", "", buf, sizeof(buf), p);
    s.token = buf;
    s.allowCode = GetPrivateProfileIntA("Server", "AllowCode", 1, p) != 0;
    s.autoStart = GetPrivateProfileIntA("Server", "AutoStart", 1, p) != 0;
    s.highlight = GetPrivateProfileIntA("Server", "Highlight", 1, p) != 0;
    GetPrivateProfileStringA("Server", "Language", "", buf, sizeof(buf), p);
    s.language = buf;
    GetPrivateProfileStringA("Server", "LogFile", "", buf, sizeof(buf), p);
    s.logFile = buf;
    s.actionWindow = GetPrivateProfileIntA("Server", "ActionWindow", 0, p) != 0;
    s.badge = GetPrivateProfileIntA("Server", "Badge", 1, p) != 0;
    s.banner = GetPrivateProfileIntA("Server", "Banner", 1, p) != 0;
    s.bannerMenu = GetPrivateProfileIntA("Server", "BannerInMenu", 1, p) != 0;
    s.confirmExit = GetPrivateProfileIntA("Server", "ConfirmExit", 1, p) != 0;
    s.listen = GetPrivateProfileIntA("Server", "Listen", 1, p) != 0;
    s.dockChat = GetPrivateProfileIntA("Chat", "Dock", 1, p) != 0;
    GetPrivateProfileStringA("Server", "Product", "", buf, sizeof(buf), p);
    s.product = buf;
    s.product.TrimLeft();
    s.product.TrimRight();
    if(g_mcpPreview) return;  // the options page shows unsaved flags as an example: keep them
    g_mcpHighlight = s.highlight != 0;  // what is in the file is what is shown
    g_mcpBadge = s.badge != 0;
    g_mcpBanner = s.banner != 0;
    g_mcpBannerMenu = s.bannerMenu != 0;
    g_mcpConfirmExit = s.confirmExit != 0;
}

BOOL McpSaveSettings(const McpSettings& s) {
    CString p = McpSettingsPath();
    if(p.IsEmpty()) return FALSE;
    CString port;
    port.Format("%d", s.port);
    return WritePrivateProfileStringA("Server", "Port", port, p) &&
           WritePrivateProfileStringA("Server", "Address", s.addr, p) &&
           WritePrivateProfileStringA("Server", "Token", s.token, p) &&
           WritePrivateProfileStringA("Server", "AllowCode", s.allowCode ? "1" : "0", p) &&
           WritePrivateProfileStringA("Server", "AutoStart", s.autoStart ? "1" : "0", p) &&
           (g_mcpHighlight = s.highlight != 0, 1) &&
           WritePrivateProfileStringA("Server", "Highlight", s.highlight ? "1" : "0", p) &&
           (g_uiLang = McpLanguage(s), 1) &&
           WritePrivateProfileStringA("Server", "Language", s.language.IsEmpty() ? NULL : (LPCSTR)s.language, p) &&
           WritePrivateProfileStringA("Server", "LogFile", s.logFile.IsEmpty() ? NULL : (LPCSTR)s.logFile, p) &&
           WritePrivateProfileStringA("Server", "ActionWindow", s.actionWindow ? "1" : "0", p) &&
           (g_mcpPreview = false, g_mcpBadge = s.badge != 0, g_mcpBanner = s.banner != 0, g_mcpBannerMenu = s.bannerMenu != 0,
            g_mcpConfirmExit = s.confirmExit != 0, 1) &&
           WritePrivateProfileStringA("Server", "Badge", s.badge ? "1" : "0", p) &&
           WritePrivateProfileStringA("Server", "Banner", s.banner ? "1" : "0", p) &&
           WritePrivateProfileStringA("Server", "BannerInMenu", s.bannerMenu ? "1" : "0", p) &&
           WritePrivateProfileStringA("Server", "Product", s.product.IsEmpty() ? NULL : (LPCSTR)s.product, p) &&
           WritePrivateProfileStringA("Server", "ConfirmExit", s.confirmExit ? "1" : "0", p) &&
           WritePrivateProfileStringA("Server", "Listen", s.listen ? "1" : "0", p) &&
           WritePrivateProfileStringA("Chat", "Dock", s.dockChat ? "1" : "0", p) &&
           (McpApplyActionWindow(s.actionWindow), 1);
}

// ru / en / bg: from the settings, else from the Windows UI language (Russian, Bulgarian, else English)

CString McpUiLang() {
    if(g_uiLang.IsEmpty()) {
        McpSettings s;
        McpLoadSettings(s);
        g_uiLang = McpLanguage(s);
    }
    return g_uiLang;
}

const char* McpTr(const char* ru, const char* en, const char* bg) {
    CString l = McpUiLang();
    return l == "en" ? en : l == "bg" ? bg : ru;
}

CString McpDefaultProduct() {
    CString n = EvalString("Метаданные.Синоним");
    n.TrimLeft();
    n.TrimRight();
    // drop a trailing version: "v4.0", "4.1", "ver. 2"
    for(;;) {
        int sp = n.ReverseFind(' ');
        CString last = sp >= 0 ? n.Mid(sp + 1) : n;
        CString t = last;
        t.TrimLeft("vV.");
        if(sp < 0 || t.IsEmpty() || t.SpanIncluding("0123456789.,") != t) {
            if(sp >= 0 && (last.CompareNoCase("ver.") == 0 || last.CompareNoCase("ver") == 0 || last.CompareNoCase("version") == 0)) {
                n = n.Left(sp);
                n.TrimRight();
                continue;
            }
            break;
        }
        n = n.Left(sp);
        n.TrimRight();
    }
    return n;
}

CString McpProduct(const McpSettings& s) {
    return s.product.IsEmpty() ? McpDefaultProduct() : s.product;
}

CString McpLanguage(const McpSettings& s) {
    CString l = s.language;
    l.MakeLower();
    if(l == "ru" || l == "en" || l == "bg") return l;
    typedef LANGID(WINAPI * Fn)(void);
    Fn fn = (Fn)GetProcAddress(GetModuleHandleA("kernel32.dll"), "GetUserDefaultUILanguage");
    LANGID id = fn ? fn() : GetUserDefaultLangID();
    if(PRIMARYLANGID(id) == LANG_RUSSIAN) return "ru";
    if(PRIMARYLANGID(id) == LANG_BULGARIAN) return "bg";
    return "en";
}

CString McpDefaultLogPath() {
    CString dir = BaseDir();
    return dir.IsEmpty() ? CString() : dir + "SYSLOG\\1cmcp.log";
}

// the file of the call log: empty = SYSLOG\1cmcp.log; relative = from the infobase folder; a folder = 1cmcp.log in it
CString McpLogPath(const McpSettings& s) {
    CString p = s.logFile;
    p.TrimLeft();
    p.TrimRight();
    if(p.IsEmpty()) return McpDefaultLogPath();
    BOOL absolute = (p.GetLength() > 1 && p[1] == ':') || p.Left(2) == "\\\\";
    if(!absolute) p = BaseDir() + p;
    DWORD a = GetFileAttributesA(p);
    char last = p[p.GetLength() - 1];
    if((a != 0xFFFFFFFF && (a & FILE_ATTRIBUTE_DIRECTORY)) || last == '\\' || last == '/') {
        p.TrimRight("\\/");
        p += "\\1cmcp.log";
    }
    return p;
}

void McpApplyActionWindow(BOOL on) {
    InterlockedExchange(&g_actionWindow, on ? 1 : 0);
    if(on) {
        CString e;
        if(!McpMsgOpen(e) && pBkEndUI) pBkEndUI->DoMessageLine("1cmcp: окно действий не открыто: " + e, mmExclamation);
    } else
        McpMsgShow(FALSE);
}

BOOL McpActionWindowVisible() { return McpMsgVisible(); }

BOOL McpServerSetLogPath(const CString& path, BOOL save) {
    McpSettings s;
    McpLoadSettings(s);
    s.logFile = path;
    if(save && !McpSaveSettings(s)) return FALSE;
    if(McpServerRunning() && g_server) {
        g_server->SetAuditPath((LPCSTR)McpLogPath(s));
        g_run.logFile = path;
    }
    return TRUE;
}

// "1c-<folder of the infobase>": one MCP server entry per base, so that the agent tells them apart
// latin letters/digits and '-' only (Cyrillic transliterated): MCP server names, base IDs on the broker
static CString LatinId(const CString& last) {
    static const char* tr[32] = {"a", "b", "v", "g", "d", "e", "zh", "z", "i", "y", "k", "l", "m", "n", "o", "p",
                                 "r", "s", "t", "u", "f", "h", "c", "ch", "sh", "sch", "", "y", "", "e", "yu", "ya"};
    CString name;
    for(int i = 0; i < last.GetLength(); i++) {
        unsigned char ch = (unsigned char)last[i];
        if(ch >= 0xC0) ch |= 0x20;  // upper -> lower case Cyrillic
        if(ch >= 0xE0) name += tr[ch - 0xE0];
        else if(ch == 0xB8 || ch == 0xA8) name += "e";
        else if((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9')) name += (char)ch;
        else if(ch >= 'A' && ch <= 'Z') name += (char)(ch + 32);
        else if(ch == ' ' || ch == '_' || ch == '-' || ch == '.') name += '-';
    }
    name.TrimLeft("-");
    name.TrimRight("-");
    while(name.Find("--") >= 0) name.Replace("--", "-");
    return name;
}

CString McpServerName() {
    CString dir = BaseDir();
    while(dir.Right(1) == "\\") dir = dir.Left(dir.GetLength() - 1);
    int p = dir.ReverseFind('\\');
    CString name = LatinId(p >= 0 ? dir.Mid(p + 1) : dir);
    return name.IsEmpty() ? CString("1c") : "1c-" + name;
}

BOOL McpServerStart(const McpSettings& s, CString& err) {
    err = s.listen ? McpTokenProblem(s.token) : CString();  // no port - no token to check
    if(!err.IsEmpty()) return FALSE;
    McpConfig cfg;
    cfg.port = s.port > 0 ? s.port : 8777;
    cfg.portFallback = 22;  // taken by another base: the next free port
    cfg.token = (LPCSTR)s.token;
    cfg.bindAddr = s.addr.IsEmpty() ? "127.0.0.1" : (LPCSTR)s.addr;
    cfg.allowCode = s.allowCode != 0;
    cfg.language = (LPCSTR)McpLanguage(s);
    cfg.productName = Cp1251ToUtf8((LPCSTR)McpProduct(s));
    cfg.listen = s.listen != 0;

    CWnd* mainWnd = AfxGetMainWnd();
    cfg.mainWnd = mainWnd ? mainWnd->m_hWnd : NULL;
    if(!g_host.m_wnd) g_host.m_wnd = CreateMsgWindow();
    g_mcpFormTabs = FormTabsImpl;
    if(!g_host.m_wnd) {
        err = "не удалось создать служебное окно";
        return FALSE;
    }
    CString dir = BaseDir();
    if(!dir.IsEmpty()) cfg.mlgPath = (LPCSTR)(dir + "SYSLOG\\1cv7.mlg");
    cfg.auditPath = (LPCSTR)McpLogPath(s);
    CString user = EvalString("ИмяПользователя()");
    {
        // a base without a user list has no 1C user name: the log then names the Windows user
        CString shown = user;
        if(shown.IsEmpty()) {
            char wu[260] = "";
            DWORD wl = sizeof(wu);
            if(GetUserNameA(wu, &wl)) shown = CString(wu) + " (Windows)";
        }
        cfg.userName = Cp1251ToUtf8((LPCSTR)shown);
    }
    {
        char cn[MAX_COMPUTERNAME_LENGTH + 2] = "";
        DWORD cl = sizeof(cn);
        GetComputerNameA(cn, &cl);
        cfg.computer = Cp1251ToUtf8(cn);
    }
    cfg.pid = GetCurrentProcessId();
    McpApplyActionWindow(s.actionWindow);  // before Start: its first lines go to the window
    CString info = "Каталог ИБ: " + dir + "; пользователь: " + user + "; конфигурация: " + EvalString("Метаданные.Синоним");
    cfg.baseInfo = Cp1251ToUtf8((LPCSTR)info);

    if(!g_server) g_server = new McpServer();
    g_host.m_server = g_server;
    if(g_server->IsRunning()) g_server->Stop();
    std::string e;
    if(!g_server->Start(cfg, &g_host, e)) {
        err = e.c_str();
        return FALSE;
    }
    int port = g_server->Port();
    if(cfg.listen) g_url.Format("http://%s:%d/mcp", cfg.bindAddr.c_str(), port);
    else g_url.Empty();  // no local entry: Адрес() is empty
    g_run = s;
    g_run.port = port;
    g_run.addr = cfg.bindAddr.c_str();
    return TRUE;
}

void McpServerStop() {
    McpNoticeStop();
    if(g_server) g_server->Stop();
}
BOOL McpServerRunning() { return g_server && g_server->IsRunning(); }
CString McpServerUrl() { return g_url; }
BOOL McpRunningSettings(McpSettings& s) {
    if(!McpServerRunning()) return FALSE;
    s = g_run;
    return TRUE;
}
long McpServerRequests() { return g_server ? g_server->RequestCount() : 0; }
CString McpNewToken() { return RandomToken(); }

CString McpTokenProblem(const CString& token) {
    if(McpCheckToken((LPCSTR)token).empty()) return CString();
    CString s;
    s.Format("нужен токен не короче %d символов: латинские буквы, цифры, знаки, без пробелов "
             "(кнопка «Сгенерировать»)", MCP_MIN_TOKEN);
    return s;
}

// ---------------------------------------------------------------- MCP broker (outgoing connection)
static McpBroker* g_broker = NULL;
static bool g_brokerDerived = false;  // connected with the key of a copy (derived), not the saved one  // never deleted: its threads may outlive the 1C object

static CString PairCode() {
    typedef BOOLEAN(WINAPI * PGenRandom)(PVOID, ULONG);
    PGenRandom gen = (PGenRandom)GetProcAddress(LoadLibraryA("advapi32.dll"), "SystemFunction036");
    static const char abc[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    BYTE b[6] = {0};
    if(gen) gen(b, sizeof(b));
    CString s;
    for(int i = 0; i < 6; i++) {
        if(i == 3) s += '-';
        s += abc[b[i] % 32];
    }
    return s;
}

static CString DefaultBrokerName() {
    // the infobase folder name, latin letters/digits only (same rule as the MCP server name)
    CString n = McpServerName();
    if(n.Left(3) == "1c-") n = n.Mid(3);
    return n;
}

void McpLoadBroker(McpBrokerSettings& b) {
    CString p = McpSettingsPath();
    char buf[512];
    b.enabled = GetPrivateProfileIntA("Broker", "Enabled", 0, p) != 0;
    GetPrivateProfileStringA("Broker", "Url", "", buf, sizeof(buf), p);
    b.url = buf;
    GetPrivateProfileStringA("Broker", "Name", "", buf, sizeof(buf), p);
    b.name = buf;
    if(b.name.IsEmpty()) b.name = DefaultBrokerName();
    GetPrivateProfileStringA("Broker", "Key", "", buf, sizeof(buf), p);
    b.key = buf;
    GetPrivateProfileStringA("Broker", "Code", "", buf, sizeof(buf), p);
    b.code = buf;
    GetPrivateProfileStringA("Broker", "Folder", "", buf, sizeof(buf), p);
    b.folder = buf;
}

BOOL McpSaveBroker(const McpBrokerSettings& b) {
    CString p = McpSettingsPath();
    if(p.IsEmpty()) return FALSE;
    return WritePrivateProfileStringA("Broker", "Enabled", b.enabled ? "1" : "0", p) &&
           WritePrivateProfileStringA("Broker", "Url", b.url, p) &&
           WritePrivateProfileStringA("Broker", "Name", b.name, p) &&
           WritePrivateProfileStringA("Broker", "Key", b.key.IsEmpty() ? NULL : (LPCSTR)b.key, p) &&
           WritePrivateProfileStringA("Broker", "Code", b.code.IsEmpty() ? NULL : (LPCSTR)b.code, p) &&
           WritePrivateProfileStringA("Broker", "Folder", b.folder.IsEmpty() ? NULL : (LPCSTR)b.folder, p);
}

static CString NormFolder(CString f) {
    f.TrimLeft();
    f.TrimRight();
    f.Replace('/', '\\');
    f.TrimRight('\\');
    f.MakeLower();
    return f;
}

static CString Sha1Hex(const CString& s) {
    CString r;
    HCRYPTPROV h = 0;
    HCRYPTHASH hh = 0;
    if(CryptAcquireContextA(&h, NULL, NULL, PROV_RSA_FULL, CRYPT_VERIFYCONTEXT)) {
        if(CryptCreateHash(h, CALG_SHA1, 0, 0, &hh)) {
            BYTE v[20];
            DWORD n = sizeof(v);
            if(CryptHashData(hh, (const BYTE*)(LPCSTR)s, s.GetLength(), 0) && CryptGetHashParam(hh, HP_HASHVAL, v, &n, 0))
                for(DWORD i = 0; i < n; i++) {
                    char x[3];
                    sprintf(x, "%02x", v[i]);
                    r += x;
                }
            CryptDestroyHash(hh);
        }
        CryptReleaseContext(h, 0);
    }
    return r;
}

BOOL McpBrokerIsCopy(const McpBrokerSettings& b) {
    return !b.folder.IsEmpty() && !b.key.IsEmpty() && NormFolder(b.folder) != NormFolder(BaseDir());
}

void McpBrokerEffective(McpBrokerSettings& b) {
    if(!McpBrokerIsCopy(b)) return;
    CString h = Sha1Hex(b.key + "|" + NormFolder(BaseDir()));
    if(h.GetLength() < 40) return;
    static const char abc[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    CString code;
    for(int i = 0; i < 6; i++) {
        if(i == 3) code += '-';
        int v = 0;
        sscanf((LPCSTR)h.Mid(i * 2, 2), "%x", &v);
        code += abc[v % 32];
    }
    b.key = "c" + h + Sha1Hex(h + b.key).Left(8);  // 49 chars, secret like the key it is made from
    b.code = code;
    b.name += "-copy";
}

void McpBrokerNewKey(McpBrokerSettings& b) {
    b.key = RandomToken();
    b.code = PairCode();
    b.folder = BaseDir();  // the key belongs to this folder; a copy of the base derives its own
}

// (Re)connect to the broker according to the saved settings. Main thread.
CString McpBrokerApply() {
    if(g_broker) g_broker->Stop();
    McpBrokerSettings b;
    McpLoadBroker(b);
    if(!b.enabled || b.url.IsEmpty()) return CString();
    if(b.key.GetLength() < 24 || b.code.IsEmpty()) {
        McpBrokerNewKey(b);
        McpSaveBroker(b);
    }
    if(!McpServerRunning()) return McpTr("MCP-сервер остановлен", "the MCP server is stopped", "MCP сървърът е спрян");
    g_brokerDerived = McpBrokerIsCopy(b) != 0;
    std::string parentKey = g_brokerDerived ? std::string((LPCSTR)b.key) : std::string();
    McpBrokerEffective(b);  // a copy of the base: its own key, derived from the key and its folder
    McpBrokerConfig c;
    c.url = (LPCSTR)b.url;
    c.key = (LPCSTR)b.key;
    c.code = (LPCSTR)b.code;
    c.name = (LPCSTR)b.name;
    c.title = Cp1251ToUtf8((LPCSTR)EvalString("Метаданные.Синоним"));
    {   // the full DNS name (SRV.domain.local) tells apart computers of different domains; else the NetBIOS name
        char fq[300] = "";
        DWORD fl = sizeof(fq);
        typedef BOOL(WINAPI * GetCnEx)(int, LPSTR, LPDWORD);  // not in the VC6 headers; 3 = ComputerNameDnsFullyQualified
        GetCnEx gx = (GetCnEx)GetProcAddress(GetModuleHandleA("kernel32.dll"), "GetComputerNameExA");
        if(!gx || !gx(3, fq, &fl) || !fq[0]) {
            fl = sizeof(fq);
            GetComputerNameA(fq, &fl);
        }
        c.computer = Cp1251ToUtf8(fq);
    }
    {   // MachineGuid: unique per Windows installation (64-bit view: 1C is a 32-bit process)
        HKEY hk;
        if(RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Cryptography", 0, KEY_READ | 0x0100 /*KEY_WOW64_64KEY*/, &hk) == ERROR_SUCCESS) {
            char g[64] = "";
            DWORD gl = sizeof(g), t = 0;
            if(RegQueryValueExA(hk, "MachineGuid", NULL, &t, (LPBYTE)g, &gl) == ERROR_SUCCESS && t == REG_SZ) c.machineId = g;
            RegCloseKey(hk);
        }
    }
    c.info = Cp1251ToUtf8((LPCSTR)("Каталог ИБ: " + BaseDir() + "; пользователь: " + EvalString("ИмяПользователя()")));
    {   // creation time of the 1C process (FILETIME, 100 ns): the same value for every reconnect of this session
        FILETIME cr, ex, kn, us;
        if(GetProcessTimes(GetCurrentProcess(), &cr, &ex, &kn, &us)) {
            char t[40];
            wsprintfA(t, "%lu-%08lX%08lX", GetCurrentProcessId(), cr.dwHighDateTime, cr.dwLowDateTime);
            c.started = t;
        }
    }
    c.version = MCP_VERSION;
    c.folder = Cp1251ToUtf8((LPCSTR)BaseDir());
    c.user = Cp1251ToUtf8((LPCSTR)EvalString("ИмяПользователя()"));
    c.parentKey = parentKey;
    if(!g_broker) g_broker = new McpBroker();
    if(!g_broker->Start(c, g_server)) return McpTr("неверный адрес брокера", "bad broker address", "грешен адрес на брокера");
    return CString();
}

CString McpUserName1C();

// НастроитьБрокер(Адрес): the configuration passes the broker address shared by all users of the base (e.g. ИНИ()).
// A user without broker settings gets them: on, this address, base ID <base folder>-<user> - the component sends the
// registration request itself and the broker admin approves it. "Off" chosen by the user on the options page is kept;
// the ID and key of a user who is registered already are not touched. Returns "" or what was not done.
CString McpBrokerSetup(CString url) {
    url.TrimLeft();
    url.TrimRight();
    if(url.IsEmpty()) return CString();
    CString p = McpSettingsPath();
    if(p.IsEmpty()) return McpTr("нет каталога настроек пользователя", "no user settings folder", "няма папка с настройки");
    char en[8] = "";
    GetPrivateProfileStringA("Broker", "Enabled", "", en, sizeof(en), p);
    if(!strcmp(en, "0"))
        return McpTr("брокер выключен пользователем", "the user turned the broker off", "брокерът е изключен от потребителя");
    char nm[200] = "";
    GetPrivateProfileStringA("Broker", "Name", "", nm, sizeof(nm), p);
    McpBrokerSettings b;
    McpLoadBroker(b);
    bool changed = false;
    if(!b.enabled) {
        b.enabled = true;
        changed = true;
    }
    if(b.url != url) {
        b.url = url;
        changed = true;
    }
    if(!nm[0]) {  // a new user: the ID is made, nobody types it
        CString u = LatinId(McpUserName1C());
        b.name = DefaultBrokerName() + (u.IsEmpty() ? CString("") : "-" + u);
        changed = true;
    }
    if(!changed && g_broker && g_broker->IsRunning()) return CString();
    if(changed && !McpSaveBroker(b))
        return McpTr("не удалось записать настройки", "could not save the settings", "настройките не са записани");
    char ls[8] = "";
    GetPrivateProfileStringA("Server", "Listen", "", ls, sizeof(ls), p);
    if(!ls[0]) {  // connected by the configuration: the local entry is not needed (the broker works in-process)
        WritePrivateProfileStringA("Server", "Listen", "0", p);
        if(McpServerRunning()) {  // started with a port a moment ago: start again without it
            McpSettings s;
            McpLoadSettings(s);
            CString err;
            McpServerStart(s, err);
        }
    }
    if(!McpServerRunning()) return CString();  // the start of the component connects a moment later
    return McpBrokerApply();
}

void McpBrokerStop() {
    if(g_broker) g_broker->Stop();
}

CString McpBrokerStatus() {
    if(!g_broker || !g_broker->IsRunning()) return "Отключено";
    return Utf8ToCp1251(g_broker->StateText()).c_str();
}

long McpBrokerCalls() { return g_broker ? g_broker->Calls() : 0; }

// WinINet error number in "connect error 12029" / "send error 12007" -> words for the user
static CString NetErrorText(const std::string& e) {
    size_t sp = e.find_last_of(' ');
    long code = sp == std::string::npos ? 0 : atol(e.c_str() + sp + 1);
    switch(code) {
        case 12007: return McpTr("адрес брокера не найден", "broker address not found", "адресът на брокера не е намерен");
        case 12029: return McpTr("брокер недоступен", "broker unreachable", "брокерът е недостъпен");
        case 12002: return McpTr("брокер не отвечает", "broker does not answer", "брокерът не отговаря");
        case 12030: case 12031: return McpTr("соединение оборвалось", "connection dropped", "връзката прекъсна");
        case 12157: case 12175: case 12045: case 12038: case 12037: case 12044:
            return McpTr("ошибка TLS/сертификата (обновите Windows)", "TLS/certificate error (update Windows)", "грешка в TLS/сертификата (обновете Windows)");
    }
    return e.empty() ? CString(McpTr("нет ответа", "no answer", "няма отговор")) : CString(e.c_str());
}

// "Связь с брокером: ..." line
CString McpNetErrorText(const std::string& e) {
    if(e == "not a 1cmcp broker") return McpTr("по этому адресу не MCP-брокер", "no MCP broker at this address", "на този адрес няма MCP брокер");
    if(e == "bad url") return McpTr("неверный адрес", "bad address", "грешен адрес");
    return NetErrorText(e);
}

CString McpBrokerModel() {
    if(!g_broker || !g_broker->IsRunning()) return CString();
    return Utf8ToCp1251(g_broker->Model()).c_str();
}

CString McpBrokerLinkText() {
    McpBrokerSettings b;
    McpLoadBroker(b);
    if(!b.enabled) return McpTr("Связь с брокером: выключена", "Broker link: off", "Връзка с брокера: изключена");
    if(!McpServerRunning()) return McpTr("Связь с брокером: НЕТ - MCP-сервер остановлен", "Broker link: NO - the MCP server is stopped", "Връзка с брокера: НЯМА - MCP сървърът е спрян");
    if(!g_broker || !g_broker->IsRunning()) return McpTr("Связь с брокером: не запущена (нажмите «Применить»)", "Broker link: not started (press Apply)", "Връзка с брокера: не е стартирана (натиснете «Приложи»)");
    long ago = g_broker->SecondsSinceAnswer();
    CString t;
    if(g_broker->LinkOk() && ago >= 0) {
        // a poll waits up to 25 s for work: an answer within 45 s is a live link
        if(ago < 45) {
            return McpTr("Связь с брокером: есть", "Broker link: OK", "Връзка с брокера: има");
        }
        t.Format(McpTr("Связь с брокером: брокер молчит %ld с", "Broker link: no answer for %ld s", "Връзка с брокера: брокерът мълчи %ld с"), ago);
        return t;
    }
    t = CString(McpTr("Связь с брокером: НЕТ - ", "Broker link: NO - ", "Връзка с брокера: НЯМА - ")) + NetErrorText(g_broker->LastError());
    return t;  // retried every 10 s
}

// state of the broker for the colour dots: link 0 off, 1 ok, 2 no link; registration 0 -, 1 approved, 2 waiting, 3 blocked
int McpBrokerLinkState() {
    McpBrokerSettings b;
    McpLoadBroker(b);
    if(!b.enabled) return 0;
    if(!McpServerRunning() || !g_broker || !g_broker->IsRunning()) return 2;
    long ago = g_broker->SecondsSinceAnswer();
    return g_broker->LinkOk() && ago >= 0 && ago < 45 ? 1 : 2;
}

int McpBrokerRegState() {
    McpBrokerSettings b;
    McpLoadBroker(b);
    if(!b.enabled || !g_broker || !g_broker->IsRunning()) return 0;
    switch(g_broker->Reg()) {
        case McpBroker::REG_ACTIVE: return 1;
        case McpBroker::REG_PENDING: return 2;
        case McpBroker::REG_BLOCKED: return 3;
        case McpBroker::REG_TAKEN: return 3;
    }
    return 0;
}

// "Регистрация: ..." line
CString McpBrokerRegText() {
    McpBrokerSettings b;
    McpLoadBroker(b);
    if(!b.enabled || !g_broker || !g_broker->IsRunning()) return McpTr("Регистрация: -", "Registration: -", "Регистрация: -");
    CString name = Utf8ToCp1251(g_broker->BaseName()).c_str();
    CString t;
    switch(g_broker->Reg()) {
        case McpBroker::REG_PENDING:
            McpBrokerEffective(b);
            return CString(McpTr("Регистрация: ждёт подтверждения, код ", "Registration: waiting for approval, code ", "Регистрация: чака одобрение, код ")) + b.code;
        case McpBroker::REG_ACTIVE:
            return McpTr("Регистрация: подтверждена", "Registration: approved", "Регистрация: одобрена");
        case McpBroker::REG_BLOCKED:
            return McpTr("Регистрация: ЗАБЛОКИРОВАНА администратором", "Registration: BLOCKED by the admin", "Регистрация: БЛОКИРАНА от администратора");
        case McpBroker::REG_TAKEN:
            return CString(McpTr("Регистрация: ID «", "Registration: ID '", "Регистрация: ID «")) + b.name +
                   McpTr("» занят - введите другой", "' is taken - enter another", "» е зает - въведете друго");
    }
    return McpTr("Регистрация: нет ответа брокера", "Registration: no answer from the broker", "Регистрация: няма отговор от брокера");
}

// Every 2 s in the main thread (chat.cpp timer). Bases set up before 0.12.2 have no Folder in the ini: the broker
// knows it (the folder the key was registered from) - save it. Refused as a copy: switch to the derived key.
void McpBrokerSync() {
    {   // the request waits for the broker admin: say the code once in the message window, the admin may ask for it
        static int lastReg = -1;
        int r = g_broker && g_broker->IsRunning() ? (int)g_broker->Reg() : -1;
        if(r != lastReg) {
            if(lastReg == McpBroker::REG_PENDING && r == McpBroker::REG_ACTIVE && pBkEndUI)  // approved while 1C runs
                pBkEndUI->DoMessageLine(McpTr("ИИ-брокер: подключение подтверждено, ИИ-помощник готов к работе",
                                              "AI broker: the connection is approved, the AI assistant is ready",
                                              "ИИ-брокер: връзката е одобрена, ИИ асистентът е готов"),
                                        mmBlueTriangle);
            lastReg = r;
            if(r == McpBroker::REG_PENDING && pBkEndUI) {
                McpBrokerSettings b;
                McpLoadBroker(b);
                McpBrokerEffective(b);
                pBkEndUI->DoMessageLine(CString(McpTr("ИИ-брокер: заявка на подключение ждёт подтверждения администратора брокера, код ",
                                                      "AI broker: the connection request waits for the broker admin, code ",
                                                      "ИИ-брокер: заявката за връзка чака одобрение от администратора, код ")) + b.code,
                                        mmBlueTriangle);
            }
        }
    }
    // the answer about the derived key of a copy names the copy's own folder: not the folder of the saved key
    if(!g_broker || !g_broker->IsRunning() || g_brokerDerived) return;
    std::string owner = g_broker->OwnerFolder();
    if(owner.empty()) return;
    McpBrokerSettings b;
    McpLoadBroker(b);
    if(!b.folder.IsEmpty()) return;  // already known (a copy refused even so: leave it to the admin)
    b.folder = Utf8ToCp1251(owner).c_str();
    McpSaveBroker(b);
    if(g_broker->Foreign()) {
        CString e = McpBrokerApply();
        if(pBkEndUI)
            pBkEndUI->DoMessageLine("1cmcp: эта база - копия базы " + b.folder + ", подключаюсь к брокеру со своим ключом" +
                                    (e.IsEmpty() ? CString("") : " (" + e + ")"), mmExclamation);
    }
}

// ---------------------------------------------------------------- AI window (chat.cpp)
// a link of the AI window: short ID (O/<kind>/<code>, B/...) or the internal string {"B","0","0",...}
bool McpLinkToId(const CString& target, CString& id) {
    std::string t = Trim(std::string((LPCSTR)target)), r;
    if(!t.empty() && t[0] == '{') {
        if(!InternalToId(t, r)) return false;
    } else {
        std::string in;
        if(!IdToInternal(t, in)) return false;
        r = t;
    }
    id = r.c_str();
    return true;
}

bool McpOpenObjectId(const CString& id) {
    std::string in, text;
    if(!IdToInternal((LPCSTR)id, in)) return false;
    std::string code = "Об = ЗначениеИзСтрокиВнутр(" + CMcpHost::Lit(in) + ");\r\n"
                       "Если ПустоеЗначение(Об) = 0 Тогда ОткрытьФорму(Об); КонецЕсли;\r\n";
    return g_host.RunModule(code, 0, text);
}

bool McpOpenTableFile(const CString& path, const CString& title) {  // an attachment of the AI window
    std::string text;
    std::string code = std::string("Т = СоздатьОбъект(\"Таблица\");\r\nТ.Открыть(") + CMcpHost::Lit((LPCSTR)path) +
                       ");\r\nТ.Показать(" + CMcpHost::Lit((LPCSTR)title) + ");\r\n";
    return g_host.RunModule(code, 0, text);
}

bool McpBrokerChatReady() {
    return McpServerRunning() && g_broker && g_broker->IsRunning() && g_broker->State() == MCPB_ONLINE;
}

CString McpBrokerBaseTitle() {
    if(g_broker && !g_broker->BaseName().empty()) return Utf8ToCp1251(g_broker->BaseName()).c_str();
    McpBrokerSettings b;
    McpLoadBroker(b);
    return b.name;
}

CString McpUserName1C() {
    CString u = EvalString("ИмяПользователя()");
    if(u.IsEmpty()) {
        char b[128];
        DWORD n = sizeof(b);
        if(GetUserNameA(b, &n)) u = b;
    }
    return u;
}

bool McpBrokerAskBlocking(const std::string& text, const std::string& user, std::string& resp, std::string& err,
                          const std::string& stopId, const std::string& screen) {
    McpBroker* b = g_broker;
    if(!b) {
        err = "broker is off";
        return false;
    }
    return b->Ask(text, user, resp, err, stopId, screen);
}

// Runs once in the 1C main thread right after the DLL is loaded (posted from DllMain):
// adds the options page, creates the user's 1cmcp.ini with a fresh token, starts the server if asked.
static UINT g_initTimer = 0;
static VOID CALLBACK InitTimerProc(HWND, UINT, UINT, DWORD) {
    KillTimer(NULL, g_initTimer);
    g_initTimer = 0;
    // A modal window of 1C is open (e.g. Сервис -> Параметры opened while the component was loading): touch nothing
    // until it is closed - running 1C code / adding windows / the options page then crashed 1C in frame.dll when
    // that window was closed. Check again every 0.5 s.
    {
        CWnd* mw = AfxGetMainWnd();
        if(mw && IsWindow(mw->m_hWnd) && !IsWindowEnabled(mw->m_hWnd)) {
            g_initTimer = SetTimer(NULL, 0, 500, InitTimerProc);
            return;
        }
    }
    SettingsDir();  // the user folder first: the trace file lives there
#ifdef MCP_TRACE
    McpTrace("ТРАССИРОЧНАЯ сборка %s: запуск компоненты, регистрация страницы настроек", MCP_VERSION);
#endif
    McpRegisterOptionsPage();
    MigrateSharedSettings();
    McpSettings s;
    McpLoadSettings(s);
    if(!McpSettingsPath().IsEmpty() && (!McpSettingsExist() || s.token.IsEmpty())) {
        s.token = RandomToken();
        McpSaveSettings(s);
    }
    if(s.autoStart && !McpServerRunning()) {
        CString err;
        if(!McpServerStart(s, err) && pBkEndUI)
            pBkEndUI->DoMessageLine("1cmcp: сервер не запущен: " + err, mmExclamation);
    }
    McpChatInit();
    CString berr = McpBrokerApply();
    if(!berr.IsEmpty() && pBkEndUI) pBkEndUI->DoMessageLine("1cmcp: брокер: " + berr, mmExclamation);
}

// ---------------------------------------------------------------- 1C object
class CMcpServerObj : public CContextImpl<CMcpServerObj> {
  public:
    BL_BEGIN_CONTEXT("MCPServer", "MCPСервер");

    // Запустить(Порт, Токен, Адрес, РазрешитьКод) -> 1/0.
    // Не заданные параметры (0, "", "", -1) берутся из 1cmcp.ini (Сервис -> Параметры -> MCP-сервер).
    BL_FUNC_WITH_DEFVAL(Start, "Запустить", 4) {
        m_lastErr.Empty();
        McpSettings s;
        McpLoadSettings(s);
        long port = (long)ppParams[0]->GetNumeric();
        CString token = ppParams[1]->GetString();
        CString addr = ppParams[2]->GetString();
        long allow = (long)ppParams[3]->GetNumeric();
        if(port > 0) s.port = (int)port;
        if(!token.IsEmpty()) s.token = token;
        if(!addr.IsEmpty()) s.addr = addr;
        if(allow >= 0) s.allowCode = allow != 0;
        if(McpServerRunning()) {  // already running: keep it unless asked for other settings
            setNum(retVal, 1);
            return TRUE;
        }
        if(!McpServerStart(s, m_lastErr)) {
            setNum(retVal, 0);
            return TRUE;
        }
        setNum(retVal, 1);
        return TRUE;
    }
    BL_DEFVAL_FOR(Start) {
        if(!pValue) return nParam >= 0 && nParam <= 3;
        switch(nParam) {
            case 0: *pValue = 0L; return TRUE;
            case 1:
            case 2: pValue->Reset(); pValue->type = 2; pValue->m_String = ""; return TRUE;
            case 3: *pValue = -1L; return TRUE;
        }
        return FALSE;
    }
    BL_PROC(Stop, "Остановить", 0) {
        McpServerStop();
        return TRUE;
    }
    BL_FUNC(IsRunning, "Работает", 0) {
        setNum(retVal, McpServerRunning() ? 1 : 0);
        return TRUE;
    }
    BL_FUNC(Url, "Адрес", 0) {
        setStr(retVal, McpServerUrl());
        return TRUE;
    }
    BL_FUNC(Requests, "ЧислоЗапросов", 0) {
        setNum(retVal, McpServerRequests());
        return TRUE;
    }
    BL_FUNC(NewToken, "СгенерироватьТокен", 0) {
        setStr(retVal, RandomToken());
        return TRUE;
    }
    BL_FUNC(SettingsFile, "ФайлНастроек", 0) {
        setStr(retVal, McpSettingsPath());
        return TRUE;
    }
    BL_FUNC(LastError, "ПоследняяОшибка", 0) {
        setStr(retVal, m_lastErr);
        return TRUE;
    }
    // ФайлЖурнала() - the file the call log is written to now (the running server's, else from 1cmcp.ini)
    BL_FUNC(LogFile, "ФайлЖурнала", 0) {
        std::string run = McpServerRunning() && g_server ? g_server->AuditPath() : std::string();
        if(!run.empty() || McpServerRunning()) {
            setStr(retVal, run.c_str());
        } else {
            McpSettings s;
            McpLoadSettings(s);
            setStr(retVal, McpLogPath(s));
        }
        return TRUE;
    }
    // УстановитьФайлЖурнала(Путь, Сохранить=0): file or folder (empty = the default SYSLOG\1cmcp.log);
    // acts at once on a running server; Сохранить=1 also writes it to 1cmcp.ini
    BL_FUNC_WITH_DEFVAL(SetLogFile, "УстановитьФайлЖурнала", 2) {
        setNum(retVal, McpServerSetLogPath(ppParams[0]->GetString(), ppParams[1]->GetNumeric() != 0) ? 1 : 0);
        return TRUE;
    }
    BL_DEFVAL_FOR(SetLogFile) {
        if(!pValue) return nParam == 1;
        if(nParam == 1) {
            *pValue = 0L;
            return TRUE;
        }
        return FALSE;
    }
    // ОкноДействий(Флаг=-1): 1 - show the window with the server's actions, 0 - hide, -1 - only ask.
    // Returns 1 when the window is visible. A change here is not saved to 1cmcp.ini
    BL_FUNC_WITH_DEFVAL(ActionWindow, "ОкноДействий", 1) {
        long f = (long)ppParams[0]->GetNumeric();
        if(f >= 0) McpApplyActionWindow(f != 0);
        setNum(retVal, McpActionWindowVisible() ? 1 : 0);
        return TRUE;
    }
    BL_DEFVAL_FOR(ActionWindow) {
        if(!pValue) return nParam == 0;
        if(nParam == 0) {
            *pValue = -1L;
            return TRUE;
        }
        return FALSE;
    }
    // СостояниеБрокера() - text of the connection to the MCP broker
    BL_FUNC(BrokerState, "СостояниеБрокера", 0) {
        setStr(retVal, McpBrokerStatus());
        return TRUE;
    }
    // НастроитьБрокер(Адрес) - the broker address for all users of the base (from the configuration at start):
    // a user without settings registers on the broker by himself; "" or what was not done
    BL_FUNC(BrokerSetup, "НастроитьБрокер", 1) {
        setStr(retVal, McpBrokerSetup(ppParams[0]->GetString()));
        return TRUE;
    }
    // ПодключитьБрокер() - reconnect according to the saved settings; "" or the error text
    BL_FUNC(BrokerApply, "ПодключитьБрокер", 0) {
        setStr(retVal, McpBrokerApply());
        return TRUE;
    }
    BL_FUNC(Version, "Версия", 0) {
        setStr(retVal, MCP_VERSION);
        return TRUE;
    }
    // for tests: run a tool in-process exactly as an MCP call would (main thread)
    BL_FUNC(RunTool, "ВыполнитьИнструмент", 2) {
        JVal args;
        std::string err, text;
        std::string a = Cp1251ToUtf8((LPCSTR)ppParams[1]->GetString());
        if(a.empty()) a = "{}";
        if(!JVal::parse(a, args, err)) args = JVal::object();
        g_host.RunTool((LPCSTR)ppParams[0]->GetString(), args, text);
        setStr(retVal, Utf8ToCp1251(text).c_str());
        return TRUE;
    }
    BL_END_CONTEXT();

  private:
    static void setStr(CValue& v, LPCSTR s) {
        v.Reset();
        v.type = 2;
        v.m_String = s;
    }
    static void setNum(CValue& v, long n) {
        v.Reset();
        v = n;
    }
    CString m_lastErr;
};

BL_INIT_CONTEXT(CMcpServerObj);

extern "C" int APIENTRY DllMain(HINSTANCE hInstance, DWORD dwReason, LPVOID) {
    if(dwReason == DLL_PROCESS_ATTACH) {
        g_hInstDll = hInstance;
        DisableThreadLibraryCalls(hInstance);
        Init1CGlobal(hInstance);
        context_obj::CContextBase::InitAllContextClasses();
        // ЗагрузитьВнешнююКомпоненту runs in the 1C main thread: the timer fires there
        // once the loader returns (nothing heavy may happen inside DllMain)
        g_initTimer = SetTimer(NULL, 0, 10, InitTimerProc);
    } else if(dwReason == DLL_PROCESS_DETACH) {
        McpTrace("DLL выгружается (DLL_PROCESS_DETACH)");
        context_obj::CContextBase::DoneAllContextClasses();
    }
    return 1;
}
