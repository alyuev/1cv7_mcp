// optpage.cpp - page "MCP-сервер" in Сервис -> Параметры.
// 1C's options sheet hosts OLE property pages through CAppFrame::m_OlePropertyPageSite
// (frame.dll, COlePropertyPageSite::AddPropertyPage - the same API FormEx uses). The page is a plain IPropertyPage over a dialog
// from our own resources - no COM registration, no MFC resource chain.
// Source encoding: CP1251.
#include "StdAfx.h"
#include "mcp_page.h"
#include "resource.h"
#include "mcp_version.h"
#include "mcp_log.h"
#include "notice.h"
#include "forms.h"
#include "msgwin.h"
#include "textconv.h"
#include "mcp_broker.h"
#include <process.h>
CString McpNetErrorText(const std::string& e);

// {6E1C3A1D-9B7F-4C1E-A6B2-1C0D0E0F4D50}
static const GUID GUID_McpPage = {0x6e1c3a1d, 0x9b7f, 0x4c1e, {0xa6, 0xb2, 0x1c, 0x0d, 0x0e, 0x0f, 0x4d, 0x50}};
#define STATUS_TIMER 1
// colours of the status dots
#define DOT_OK RGB(30, 160, 70)     // works / connected
#define DOT_WARN RGB(235, 130, 0)   // error, no link, waiting
#define DOT_BAD RGB(210, 40, 40)    // blocked
#define DOT_OFF RGB(160, 160, 160)  // off / stopped
extern bool g_mcpPreview;
#define DEMO_NOTICE_TIMER 2  // ends the badge/banner example
#define PROBE_TIMER 4  // checks the broker address 0.7 s after it was typed
#define WM_MCP_PROBE (WM_APP + 90)  // the probe thread is done: wParam = ok, lParam = new std::string (error)
#define DEMO_EXIT_TIMER 3    // shows the exit card example after the click has been handled

static void CopyToClipboard(HWND owner, const CString& text) {
    if(!OpenClipboard(owner)) return;
    EmptyClipboard();
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, text.GetLength() + 1);
    if(h) {
        memcpy(GlobalLock(h), (LPCSTR)text, text.GetLength() + 1);
        GlobalUnlock(h);
        SetClipboardData(CF_TEXT, h);
    }
    CloseClipboard();
}

class CMcpOptPage : public IPropertyPage {
  public:
    CMcpOptPage()
        : m_ref(1), m_site(NULL), m_hwnd(NULL), m_dirty(FALSE), m_filling(FALSE), m_noticeDemo(FALSE), m_exitDemo(FALSE),
          m_nDots(0), m_tip(NULL), m_probe(0) {}

    // IUnknown
    STDMETHOD(QueryInterface)(REFIID riid, void** ppv) {
        if(riid == IID_IUnknown || riid == IID_IPropertyPage) {
            *ppv = (IPropertyPage*)this;
            AddRef();
            return S_OK;
        }
        *ppv = NULL;
        return E_NOINTERFACE;
    }
    STDMETHOD_(ULONG, AddRef)() { return InterlockedIncrement(&m_ref); }
    STDMETHOD_(ULONG, Release)() {
        // the single static instance lives as long as the DLL
        return InterlockedDecrement(&m_ref);
    }

    // IPropertyPage: every method is guarded - an exception is logged to 1cmcp_trace.log
    // and turned into E_FAIL instead of taking 1C down
    STDMETHOD(SetPageSite)(IPropertyPageSite* site) {
        __try { return SetPageSiteImpl(site); }
        __except(McpTraceExc("SetPageSite", GetExceptionInformation())) { return E_FAIL; }
    }
    STDMETHOD(Activate)(HWND parent, LPCRECT rc, BOOL modal) {
        __try { return ActivateImpl(parent, rc, modal); }
        __except(McpTraceExc("Activate", GetExceptionInformation())) { return E_FAIL; }
    }
    STDMETHOD(Deactivate)() {
        __try { return DeactivateImpl(); }
        __except(McpTraceExc("Deactivate", GetExceptionInformation())) { m_hwnd = NULL; return E_FAIL; }
    }
    STDMETHOD(GetPageInfo)(PROPPAGEINFO* info) {
        __try { return GetPageInfoImpl(info); }
        __except(McpTraceExc("GetPageInfo", GetExceptionInformation())) { return E_FAIL; }
    }
    STDMETHOD(Show)(UINT cmd) {
        __try { return ShowImpl(cmd); }
        __except(McpTraceExc("Show", GetExceptionInformation())) { return E_FAIL; }
    }
    STDMETHOD(Move)(LPCRECT rc) {
        __try { return MoveImpl(rc); }
        __except(McpTraceExc("Move", GetExceptionInformation())) { return E_FAIL; }
    }
    STDMETHOD(Apply)() {
        __try { return ApplyImpl(); }
        __except(McpTraceExc("Apply", GetExceptionInformation())) { return E_FAIL; }
    }
    STDMETHOD(TranslateAccelerator)(MSG* msg) {
        __try { return TranslateAcceleratorImpl(msg); }
        __except(McpTraceExc("TranslateAccelerator", GetExceptionInformation())) { return S_FALSE; }
    }
    STDMETHOD(SetObjects)(ULONG, IUnknown**) { return S_OK; }
    STDMETHOD(IsPageDirty)() { return m_dirty ? S_OK : S_FALSE; }
    STDMETHOD(Help)(LPCOLESTR) { return E_NOTIMPL; }

    HRESULT SetPageSiteImpl(IPropertyPageSite* site) {
        McpTrace("Страница: SetPageSite(%p), был %p", site, m_site);
        if(m_site) m_site->Release();
        m_site = site;
        if(m_site) m_site->AddRef();
        return S_OK;
    }
    HRESULT ActivateImpl(HWND parent, LPCRECT rc, BOOL modal) {
        McpTrace("Страница: Activate, родитель=0x%08lX (окно есть: %d), область=%s, modal=%d, старое окно=0x%08lX", (DWORD)parent,
                 parent && IsWindow(parent), rc ? "да" : "НЕТ", modal, (DWORD)m_hwnd);
        if(!rc || !parent || !IsWindow(parent)) return E_INVALIDARG;
        if(m_hwnd) {  // activated again without Deactivate: do not lose the old window
            McpTrace("Страница: Activate при живом окне, старое закрывается");
            DeactivateImpl();
        }
        m_hwnd = CreateDialogParamA(g_hInstDll, MAKEINTRESOURCE(IDD_MCP_PAGE), parent, DlgProc, (LPARAM)this);
        if(!m_hwnd) {
            McpTrace("Страница: CreateDialogParam не удался, ошибка %lu, g_hInstDll=%p", GetLastError(), g_hInstDll);
            return E_FAIL;
        }
        MoveWindow(m_hwnd, rc->left, rc->top, rc->right - rc->left, rc->bottom - rc->top, TRUE);
        m_nDots = 0;
        CreateTips();
        Fill();
        ApplyLanguage();
        SetTimer(m_hwnd, STATUS_TIMER, 1000, NULL);
        SetTimer(m_hwnd, PROBE_TIMER, 300, NULL);  // the flag is set but not applied yet: check the address at once
        McpTrace("Страница: Activate выполнен, окно=0x%08lX", (DWORD)m_hwnd);
        return S_OK;
    }
    HRESULT DeactivateImpl() {
        McpTrace("Страница: Deactivate, окно=0x%08lX (живо: %d)", (DWORD)m_hwnd, m_hwnd && IsWindow(m_hwnd));
        HWND w = m_hwnd;
        m_hwnd = NULL;
        if(w && IsWindow(w)) {
            KillTimer(w, STATUS_TIMER);
            KillTimer(w, DEMO_NOTICE_TIMER);
            KillTimer(w, DEMO_EXIT_TIMER);
            DestroyWindow(w);
        }
        EndNoticeDemo();
        if(m_dirty) RevertPreview();  // Отмена: the flags shown as examples go back to the saved settings
        McpTrace("Страница: Deactivate выполнен");
        return S_OK;
    }
    HRESULT GetPageInfoImpl(PROPPAGEINFO* info) {
        McpTrace("Страница: GetPageInfo");
        if(!info) return E_POINTER;
        info->cb = sizeof(PROPPAGEINFO);
        static const wchar_t title[] = L"MCP";
        info->pszTitle = (LPOLESTR)CoTaskMemAlloc(sizeof(title));
        if(info->pszTitle) memcpy(info->pszTitle, title, sizeof(title));
        info->size = DialogSize();
        info->pszDocString = NULL;
        info->pszHelpFile = NULL;
        info->dwHelpContext = 0;
        return S_OK;
    }
    HRESULT ShowImpl(UINT cmd) {
        McpTrace("Страница: Show(%u), окно=0x%08lX", cmd, (DWORD)m_hwnd);
        if(m_hwnd && IsWindow(m_hwnd)) ShowWindow(m_hwnd, cmd);
        return S_OK;
    }
    HRESULT MoveImpl(LPCRECT rc) {
        if(rc && m_hwnd && IsWindow(m_hwnd))
            MoveWindow(m_hwnd, rc->left, rc->top, rc->right - rc->left, rc->bottom - rc->top, TRUE);
        return S_OK;
    }
    HRESULT ApplyImpl() {
        McpTrace("Страница: Apply, окно=0x%08lX, изменено=%d", (DWORD)m_hwnd, m_dirty);
        if(!m_hwnd || !m_dirty) return S_OK;
        McpSettings s;
        Read(s);
        CString bad = s.listen ? McpTokenProblem(s.token) : CString();  // no local entry: the token is not used
        if(!bad.IsEmpty()) {  // never save a setup that would run without a real token
            MessageBoxA(m_hwnd, CString(McpTr("Настройки не сохранены: ", "Settings not saved: ", "Настройките не са запазени: ")) + bad + ".", "MCP", MB_OK | MB_ICONWARNING);
            SetFocus(GetDlgItem(m_hwnd, IDC_TOKEN));
            return E_FAIL;
        }
        McpBrokerSettings b;
        McpLoadBroker(b);
        ReadBroker(b);
        if(b.enabled && b.url.IsEmpty()) {
            MessageBoxA(m_hwnd, McpTr("Настройки не сохранены: укажите адрес MCP-брокера.", "Settings not saved: enter the MCP broker address.", "Настройките не са запазени: въведете адреса на MCP брокера."), "MCP", MB_OK | MB_ICONWARNING);
            SetFocus(GetDlgItem(m_hwnd, IDC_B_URL));
            return E_FAIL;
        }
        McpBrokerSettings oldB;
        McpLoadBroker(oldB);
        McpSaveBroker(b);
        BOOL brokerChanged = b.enabled != oldB.enabled || b.url != oldB.url || b.name != oldB.name;
        McpSettings old;
        McpLoadSettings(old);  // what the running server was started with
        McpSaveSettings(s);
        m_dirty = FALSE;
        // only what the server is built from needs a restart; flags and the log path apply on the fly
        BOOL need = s.port != old.port || s.addr != old.addr || s.token != old.token || s.allowCode != old.allowCode ||
                    s.listen != old.listen ||
                    McpLanguage(s) != McpLanguage(old) || McpProduct(s) != McpProduct(old);
        if(McpServerRunning() && need) {  // apply new port/token at once
            CString err;
            McpTrace("Страница: Apply перезапускает сервер (порт %d)", s.port);
            BOOL ok = McpServerStart(s, err);
            McpTrace("Страница: перезапуск сервера: %s %s", ok ? "готово" : "ОШИБКА", (LPCSTR)err);
        }
        if(McpServerRunning() && !need && s.logFile != old.logFile) McpServerSetLogPath(McpLogPath(s), FALSE);
        if(brokerChanged || need) m_brokerErr = McpBrokerApply();  // the broker answers through the server
        FillBroker();
        if(McpLanguage(s) != McpLanguage(old)) ApplyLanguage();
        UpdateStatus();
        McpTrace("Страница: Apply выполнен");
        return S_OK;
    }
    HRESULT TranslateAcceleratorImpl(MSG* msg) {
        return msg && m_hwnd && IsWindow(m_hwnd) && IsDialogMessage(m_hwnd, msg) ? S_OK : S_FALSE;
    }

  private:
    SIZE DialogSize() {
        McpTrace("Страница: измерение размера диалога");
        SIZE sz = {400, 300};
        CWnd* main = AfxGetMainWnd();
        HWND tmp = CreateDialogParamA(g_hInstDll, MAKEINTRESOURCE(IDD_MCP_PAGE), main ? main->m_hWnd : NULL,
                                      DefDlgProcStub, 0);
        if(tmp) {
            RECT r;
            GetWindowRect(tmp, &r);
            sz.cx = r.right - r.left;
            sz.cy = r.bottom - r.top;
            DestroyWindow(tmp);
        }
        return sz;
    }
    static BOOL CALLBACK DefDlgProcStub(HWND, UINT, WPARAM, LPARAM) { return FALSE; }

    // captions of the tab in the language of the component (the .rc has the Russian ones)
    void ApplyLanguage() {
        static const struct { int id; const char *ru, *en, *bg; } cap[] = {
            {IDC_G_LOCAL, "Локальный вход для ИИ-агентов на этом компьютере", "Local entry for AI agents on this computer",
             "Локален вход за ИИ агенти на този компютър"},
            {IDC_LISTEN, "Включён", "On", "Включен"},
            {IDC_L_ADDR, "Адрес:", "Addr.:", "Адрес:"},
            {IDC_L_PORT, "Порт:", "Port:", "Порт:"},
            {IDC_L_TOKEN, "Токен:", "Token:", "Токен:"},
            {IDC_GEN, "Новый токен", "New token", "Нов токен"},
            {IDC_COPYCMD, "Скопировать для ИИ-агента", "Copy for the AI agent", "Копирай за ИИ агента"},
            {IDC_ALLOWCODE, "Выполнять код 1С агентом", "Agent may run code", "Агентът изпълнява код"},
            {IDC_AUTOSTART, "Запускать при загрузке", "Start on load", "Стартиране при зареждане"},
            {IDC_DOCKCHAT, "Окно ИИ пристёгивать к краям", "Dock the AI window to the edges", "Прозорецът на ИИ да се закрепва към краищата"},
            {IDC_CONFIRMEXIT, "Вопрос перед закрытием 1С", "Ask before closing", "Въпрос преди затваряне"},
            {IDC_HIGHLIGHT, "Подсветка действий на формах", "Highlight actions on forms", "Осветяване на действията"},
            {IDC_ACTIONWIN, "Окно действий ИИ", "AI actions window", "Прозорец с действия на ИИ"},
            {IDC_BADGE, "Значок ИИ у панелей кнопок", "AI badge in the menu bar", "Значка ИИ в менюто"},
            {IDC_BANNER, "Плашка действия", "Action banner", "Лента с действие"},
            {IDC_BANNERMENU, "в меню", "in menu", "в менюто"},
            {IDC_L_PRODUCT, "Программа:", "Program:", "Програма:"},
            {IDC_LOGLABEL, "Журнал:", "Log:", "Журнал:"},
            {IDC_L_LANG, "Язык:", "Lang.:", "Език:"},
            {IDC_L_LOGHINT, "Пусто - SYSLOG\\1cmcp.log базы; можно указать папку", "Empty - SYSLOG\\1cmcp.log of the base; a folder is fine too",
             "Празно - SYSLOG\\1cmcp.log на базата; може и папка"},
            {IDC_G_BROKER, "MCP-брокер (доступ к базе через сервер компании)", "MCP broker (access to the base through the company server)",
             "MCP брокер (достъп до базата през сървъра на фирмата)"},
            {IDC_B_ENABLED, "Подключаться к:", "Connect to:", "Свързване към:"},
            {IDC_L_BNAME, "ID базы:", "Base ID:", "ID база:"},
        };
        for(int i = 0; i < (int)(sizeof(cap) / sizeof(cap[0])); i++)
            SetDlgItemTextA(m_hwnd, cap[i].id, McpTr(cap[i].ru, cap[i].en, cap[i].bg));
        HWND cb = GetDlgItem(m_hwnd, IDC_LANG);
        if(cb) {
            int sel = (int)SendMessageA(cb, CB_GETCURSEL, 0, 0);
            SendMessageA(cb, CB_RESETCONTENT, 0, 0);
            SendMessageA(cb, CB_ADDSTRING, 0, (LPARAM)McpTr("Авто", "Auto", "Авто"));
            SendMessageA(cb, CB_ADDSTRING, 0, (LPARAM) "Русский");
            SendMessageA(cb, CB_ADDSTRING, 0, (LPARAM) "English");
            SendMessageA(cb, CB_ADDSTRING, 0, (LPARAM) "Български");
            if(sel < 0) {  // the first fill: the list was still empty when Fill() chose the item
                McpSettings ls;
                McpLoadSettings(ls);
                CString l = ls.language;
                l.MakeLower();
                sel = l == "ru" ? 1 : l == "en" ? 2 : l == "bg" ? 3 : 0;
            }
            SendMessageA(cb, CB_SETCURSEL, sel, 0);
        }
        SetDlgItemTextA(m_hwnd, IDC_INIPATH, CString(McpTr("Файл настроек: ", "Settings file: ", "Файл с настройки: ")) + McpSettingsPath());
        SetDlgItemTextA(m_hwnd, IDC_VERSION, CString(McpTr("Сервер MCP для ИИ-агентов", "MCP server for AI agents",
                                                           "MCP сървър за ИИ агенти")) + " (1cmcp " MCP_VERSION ")");
        if(m_tip) {  // the tooltips are made again in the new language
            DestroyWindow(m_tip);
            m_tip = NULL;
        }
        CreateTips();
        UpdateStatus();
    }
    void Fill() {
        McpSettings s;
        McpLoadSettings(s);
        m_filling = TRUE;
        SetDlgItemInt(m_hwnd, IDC_PORT, s.port, FALSE);
        SetDlgItemTextA(m_hwnd, IDC_ADDR, s.addr);
        SetDlgItemTextA(m_hwnd, IDC_TOKEN, s.token);
        CheckDlgButton(m_hwnd, IDC_ALLOWCODE, s.allowCode ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(m_hwnd, IDC_AUTOSTART, s.autoStart ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(m_hwnd, IDC_HIGHLIGHT, s.highlight ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(m_hwnd, IDC_ACTIONWIN, s.actionWindow ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(m_hwnd, IDC_BADGE, s.badge ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(m_hwnd, IDC_BANNER, s.banner ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(m_hwnd, IDC_BANNERMENU, s.bannerMenu ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(m_hwnd, IDC_CONFIRMEXIT, s.confirmExit ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(m_hwnd, IDC_DOCKCHAT, s.dockChat ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(m_hwnd, IDC_LISTEN, s.listen ? BST_CHECKED : BST_UNCHECKED);
        EnableLocal();
        SetDlgItemTextA(m_hwnd, IDC_LOGFILE, s.logFile);
        SetDlgItemTextA(m_hwnd, IDC_PRODUCT, McpProduct(s));
        {
            CString l = s.language;
            l.MakeLower();
            SendDlgItemMessageA(m_hwnd, IDC_LANG, CB_SETCURSEL, l == "ru" ? 1 : l == "en" ? 2 : l == "bg" ? 3 : 0, 0);
        }
        m_filling = FALSE;
        FillBroker();
        m_dirty = FALSE;
        UpdateStatus();
    }
    void FillBroker() {
        McpBrokerSettings b;
        McpLoadBroker(b);
        BOOL f = m_filling;
        m_filling = TRUE;
        CheckDlgButton(m_hwnd, IDC_B_ENABLED, b.enabled ? BST_CHECKED : BST_UNCHECKED);
        SetDlgItemTextA(m_hwnd, IDC_B_URL, b.url);
        SetDlgItemTextA(m_hwnd, IDC_B_NAME, McpBrokerBaseTitle());
        SendDlgItemMessageA(m_hwnd, IDC_B_NAME, EM_SETREADONLY, TRUE, 0);
        {
            McpBrokerSettings e = b;
            McpBrokerEffective(e);  // a copy of the base shows its own code
            SetDlgItemTextA(m_hwnd, IDC_B_CODE, e.code);
        }
        m_filling = f;
    }
    void ReadBroker(McpBrokerSettings& b) {
        char buf[512];
        b.enabled = IsDlgButtonChecked(m_hwnd, IDC_B_ENABLED) == BST_CHECKED;
        GetDlgItemTextA(m_hwnd, IDC_B_URL, buf, sizeof(buf));
        b.url = buf;
        b.url.TrimLeft();
        b.url.TrimRight();
        // the base ID is given by the broker: shown, not typed (b.name keeps what the ini has)
    }
    void Read(McpSettings& s) {
        char buf[512];
        BOOL ok;
        s.port = (int)GetDlgItemInt(m_hwnd, IDC_PORT, &ok, FALSE);
        if(!ok || s.port <= 0 || s.port > 65535) s.port = 8777;
        GetDlgItemTextA(m_hwnd, IDC_ADDR, buf, sizeof(buf));
        s.addr = buf;
        s.addr.TrimLeft();
        s.addr.TrimRight();
        if(s.addr.IsEmpty()) s.addr = "127.0.0.1";
        GetDlgItemTextA(m_hwnd, IDC_TOKEN, buf, sizeof(buf));
        s.token = buf;
        s.token.TrimLeft();
        s.token.TrimRight();
        s.allowCode = IsDlgButtonChecked(m_hwnd, IDC_ALLOWCODE) == BST_CHECKED;
        s.autoStart = IsDlgButtonChecked(m_hwnd, IDC_AUTOSTART) == BST_CHECKED;
        s.highlight = IsDlgButtonChecked(m_hwnd, IDC_HIGHLIGHT) == BST_CHECKED;
        s.actionWindow = IsDlgButtonChecked(m_hwnd, IDC_ACTIONWIN) == BST_CHECKED;
        s.badge = IsDlgButtonChecked(m_hwnd, IDC_BADGE) == BST_CHECKED;
        s.banner = IsDlgButtonChecked(m_hwnd, IDC_BANNER) == BST_CHECKED;
        s.bannerMenu = IsDlgButtonChecked(m_hwnd, IDC_BANNERMENU) == BST_CHECKED;
        s.confirmExit = IsDlgButtonChecked(m_hwnd, IDC_CONFIRMEXIT) == BST_CHECKED;
        s.dockChat = IsDlgButtonChecked(m_hwnd, IDC_DOCKCHAT) == BST_CHECKED;
        s.listen = IsDlgButtonChecked(m_hwnd, IDC_LISTEN) == BST_CHECKED;
        {
            char pb[128];
            GetDlgItemTextA(m_hwnd, IDC_PRODUCT, pb, sizeof(pb));
            CString pr = pb;
            pr.TrimLeft();
            pr.TrimRight();
            s.product = pr == McpDefaultProduct() ? CString() : pr;  // the default is not written: it follows the configuration
        }
        {
            int li = (int)SendDlgItemMessageA(m_hwnd, IDC_LANG, CB_GETCURSEL, 0, 0);
            s.language = li == 1 ? "ru" : li == 2 ? "en" : li == 3 ? "bg" : "";
        }
        GetDlgItemTextA(m_hwnd, IDC_LOGFILE, buf, sizeof(buf));
        s.logFile = buf;
        s.logFile.TrimLeft();
        s.logFile.TrimRight();
    }
    void SetDirty() {
        if(m_filling) return;
        m_dirty = TRUE;
        if(m_site) m_site->OnStatusChange(PROPPAGESTATUS_DIRTY);
    }
    // colour of a status dot; the control is redrawn only when the colour changes
    void SetDot(int id, COLORREF c) {
        int i;
        for(i = 0; i < m_nDots && m_dots[i].id != id; i++)
            ;
        if(i == m_nDots) {
            if(m_nDots >= (int)(sizeof(m_dots) / sizeof(m_dots[0]))) return;
            m_dots[m_nDots].id = id;
            m_dots[m_nDots].color = (COLORREF)-1;
            m_nDots++;
        }
        if(m_dots[i].color == c) return;
        m_dots[i].color = c;
        HWND h = GetDlgItem(m_hwnd, id);
        if(h) InvalidateRect(h, NULL, TRUE);
    }
    void DrawDot(const DRAWITEMSTRUCT* d) {
        COLORREF c = DOT_OFF;
        for(int i = 0; i < m_nDots; i++)
            if(m_dots[i].id == (int)d->CtlID) c = m_dots[i].color;
        RECT r = d->rcItem;
        FillRect(d->hDC, &r, GetSysColorBrush(COLOR_BTNFACE));
        int sz = r.right - r.left < r.bottom - r.top ? r.right - r.left : r.bottom - r.top;
        HBRUSH b = CreateSolidBrush(c);
        HPEN p = CreatePen(PS_SOLID, 1, RGB(GetRValue(c) * 2 / 3, GetGValue(c) * 2 / 3, GetBValue(c) * 2 / 3));
        HGDIOBJ ob = SelectObject(d->hDC, b), op = SelectObject(d->hDC, p);
        Ellipse(d->hDC, r.left, r.top, r.left + sz, r.top + sz);
        SelectObject(d->hDC, ob);
        SelectObject(d->hDC, op);
        DeleteObject(b);
        DeleteObject(p);
    }
    struct ProbeJob {
        HWND wnd;
        std::string url;
    };
    static unsigned __stdcall ProbeThread(void* p) {
        ProbeJob* j = (ProbeJob*)p;
        std::string err;
        bool ok = McpBrokerProbe(j->url, err);
        std::string* e = new std::string(j->url + "" + err);  // the address it was for: the page may have a newer one
        if(!IsWindow(j->wnd) || !PostMessage(j->wnd, WM_MCP_PROBE, ok ? 1 : 0, (LPARAM)e)) delete e;
        delete j;
        return 0;
    }

    void StartProbe() {
        char ub[512];
        GetDlgItemTextA(m_hwnd, IDC_B_URL, ub, sizeof(ub));
        CString u = ub;
        u.TrimLeft();
        u.TrimRight();
        if(u.IsEmpty() || IsDlgButtonChecked(m_hwnd, IDC_B_ENABLED) != BST_CHECKED) {
            m_probe = 0;
            UpdateStatus();
            return;
        }
        if(u == m_probeUrl && m_probe != 0) return;  // this address is checked or being checked
        m_probeUrl = u;
        m_probe = 3;
        ProbeJob* j = new ProbeJob;
        j->wnd = m_hwnd;
        j->url = (LPCSTR)u;
        unsigned tid;
        HANDLE th = (HANDLE)_beginthreadex(NULL, 0, ProbeThread, j, 0, &tid);
        if(th) CloseHandle(th);
        else {
            delete j;
            m_probe = 0;
        }
        UpdateStatus();
    }

    void ProbeDone(bool ok, const std::string& urlErr) {
        size_t sep = urlErr.find('');
        if(sep == std::string::npos || m_probeUrl != urlErr.substr(0, sep).c_str()) return;  // an older address
        std::string err = urlErr.substr(sep + 1);
        m_probe = ok ? 1 : 2;
        m_probeErr = McpNetErrorText(err);
        UpdateStatus();
    }

    void UpdateStatus() {
        if(!m_hwnd) return;
        // local entry: green while the server listens on its port
        SetDot(IDC_DOT_LOCAL, McpServerRunning() && !McpServerUrl().IsEmpty() ? DOT_OK : DOT_OFF);
        SetDot(IDC_DOT_SERVER, McpServerRunning() ? (m_lastErr.IsEmpty() ? DOT_OK : DOT_WARN)
                                                  : (m_lastErr.IsEmpty() ? DOT_OFF : DOT_WARN));
        CString st;
        McpSettings run;
        if(McpRunningSettings(run)) {
            st = McpServerUrl().IsEmpty() ? CString(McpTr("Работает (только через брокер)", "Running (broker only)", "Работи (само през брокера)"))
                                          : CString(McpTr("Работает: ", "Running: ", "Работи: ")) + McpServerUrl();
            CString diff = RunDiff(run);
            if(!diff.IsEmpty())
                st += CString(McpTr("\r\nЗапущен из кода с другими параметрами: ", "\r\nStarted from code with other parameters: ", "\r\nСтартиран от код с други параметри: ")) + diff;
        } else
            st = McpTr("Сервер остановлен", "Server stopped", "Сървърът е спрян");
        if(!m_lastErr.IsEmpty()) st += CString(McpTr("\r\nОшибка: ", "\r\nError: ", "\r\nГрешка: ")) + m_lastErr;
        {
            McpBrokerSettings b;
            McpLoadBroker(b);
            CString link = McpBrokerLinkText(), reg = McpBrokerRegText();
            int probeDot = -1;
            {   // the flag and the address on the screen are not applied yet: show the quick check of the address instead
                char ub[512];
                GetDlgItemTextA(m_hwnd, IDC_B_URL, ub, sizeof(ub));
                CString u = ub;
                u.TrimLeft();
                u.TrimRight();
                BOOL on = IsDlgButtonChecked(m_hwnd, IDC_B_ENABLED) == BST_CHECKED;
                BOOL applied = b.enabled && b.url == u && McpBrokerLinkState() != 0;
                if(on && !u.IsEmpty() && !applied && m_probe != 0 && m_probeUrl == u) {
                    const char* act = b.key.IsEmpty() ? McpTr("нажмите «Зарегистрировать»", "press Register", "натиснете «Регистрирай»") : McpTr("нажмите «Применить»", "press Apply", "натиснете «Приложи»");
                    if(m_probe == 3) link = McpTr("Связь с брокером: проверяю адрес...", "Broker link: checking the address...", "Връзка с брокера: проверявам адреса..."), probeDot = 0;
                    else if(m_probe == 1) link = CString(McpTr("Связь с брокером: адрес отвечает - ", "Broker link: the address answers - ", "Връзка с брокера: адресът отговаря - ")) + act, probeDot = 1;
                    else link = CString(McpTr("Связь с брокером: НЕТ - ", "Broker link: NO - ", "Връзка с брокера: НЯМА - ")) + m_probeErr, probeDot = 2;
                }
            }
            if(!m_brokerErr.IsEmpty() && link.Find(m_brokerErr) < 0) link += " (" + m_brokerErr + ")";
            char cur2[1024];
            GetDlgItemTextA(m_hwnd, IDC_B_LINK, cur2, sizeof(cur2));
            if(link != cur2) SetDlgItemTextA(m_hwnd, IDC_B_LINK, link);
            GetDlgItemTextA(m_hwnd, IDC_B_REG, cur2, sizeof(cur2));
            if(reg != cur2) SetDlgItemTextA(m_hwnd, IDC_B_REG, reg);
            {   // the AI model of the broker, right of the link line; the link line is narrowed while it is shown
                CString model = McpBrokerLinkState() == 1 ? McpBrokerModel() : CString();
                if(!model.IsEmpty()) model = CString(McpTr("\xC8\xC8: ", "AI: ", "\xD8\xB2: ")) + model;
                GetDlgItemTextA(m_hwnd, IDC_B_MODEL, cur2, sizeof(cur2));
                if(model != cur2) {
                    SetDlgItemTextA(m_hwnd, IDC_B_MODEL, model);
                    HWND hm = GetDlgItem(m_hwnd, IDC_B_MODEL), hl = GetDlgItem(m_hwnd, IDC_B_LINK);
                    RECT rm, rl;
                    GetWindowRect(hm, &rm);
                    GetWindowRect(hl, &rl);
                    MapWindowPoints(NULL, m_hwnd, (POINT*)&rm, 2);
                    MapWindowPoints(NULL, m_hwnd, (POINT*)&rl, 2);
                    int right = model.IsEmpty() ? rm.right : rm.left - 4;
                    if(!model.IsEmpty()) {  // the model text takes only the width it needs
                        HDC dc = GetDC(hm);
                        HGDIOBJ of = SelectObject(dc, (HGDIOBJ)SendMessage(hm, WM_GETFONT, 0, 0));
                        SIZE sz;
                        GetTextExtentPoint32A(dc, model, model.GetLength(), &sz);
                        SelectObject(dc, of);
                        ReleaseDC(hm, dc);
                        int w = sz.cx + 2, maxw = rm.right - rm.left;
                        if(w < maxw) right = rm.right - w - 6;
                    }
                    SetWindowPos(hl, NULL, 0, 0, right - rl.left, rl.bottom - rl.top, SWP_NOMOVE | SWP_NOZORDER);
                    ShowWindow(hm, model.IsEmpty() ? SW_HIDE : SW_SHOW);
                    SetTipText(IDC_B_MODEL, model.IsEmpty() ? CString("-") : CString(McpTr(
                        "\xCC\xEE\xE4\xE5\xEB\xFC \xC8\xC8, \xEA\xEE\xF2\xEE\xF0\xE0\xFF \xF1\xE5\xE9\xF7\xE0\xF1 \xEE\xF2\xE2\xE5\xF7\xE0\xE5\xF2 \xE2 \xFD\xF2\xEE\xE9 \xE1\xE0\xE7\xE5: ",
                        "AI model that answers in this base now: ", "AI model: ")) + model.Mid(4));
                }
            }
            static const COLORREF linkC[] = {DOT_OFF, DOT_OK, DOT_WARN};
            static const COLORREF regC[] = {DOT_OFF, DOT_OK, DOT_WARN, DOT_BAD};
            int ls = McpBrokerLinkState(), rs = McpBrokerRegState();
            if(probeDot >= 0) ls = probeDot;
            SetDot(IDC_DOT_LINK, linkC[ls >= 0 && ls <= 2 ? ls : 0]);
            SetDot(IDC_DOT_REG, regC[rs >= 0 && rs <= 3 ? rs : 0]);
            {
                BOOL regd = !b.key.IsEmpty();  // the key is made on the first registration
                const char* cap = regd ? McpTr("Перерегистрировать", "Register again", "Нова регистрация") : McpTr("Зарегистрировать", "Register", "Регистрирай");
                char curb[64];
                GetDlgItemTextA(m_hwnd, IDC_B_NEWKEY, curb, sizeof(curb));
                if(strcmp(cap, curb) != 0) {
                    SetDlgItemTextA(m_hwnd, IDC_B_NEWKEY, cap);
                    m_tipReg = regd ? McpTr("Зарегистрировать базу на брокере заново: компонента создаст новый секретный ключ и "
                                            "код сопряжения, брокер увидит новую заявку, администратор должен будет подтвердить "
                                            "её снова. Нужно, если базу удалили на брокере или ключ мог попасть к посторонним.",
                                            "Register the base on the broker again: a new secret key and pairing code, the broker sees "
                                            "a new request, the admin approves it again. Needed if the base was deleted on the broker "
                                            "or the key may have leaked.",
                                            "Нова регистрация на базата в брокера: нов таен ключ и код, брокерът вижда нова заявка, "
                                            "администраторът я одобрява отново. Нужно е, ако базата е изтрита в брокера или ключът "
                                            "може да е изтекъл.")
                                    : McpTr("Отправить заявку на брокер по указанному адресу. Администратор брокера сверит код "
                                            "(он появится в строке «Регистрация») и подтвердит базу.",
                                            "Send a request to the broker at this address. The broker admin checks the code (shown "
                                            "in the Registration line) and approves the base.",
                                            "Изпращане на заявка към брокера на този адрес. Администраторът сверява кода (вижда се "
                                            "на реда «Регистрация») и одобрява базата.");
                    SetTipText(IDC_B_NEWKEY, m_tipReg);
                }
            }
            char cur[64];
            GetDlgItemTextA(m_hwnd, IDC_B_CODE, cur, sizeof(cur));
            McpBrokerSettings e = b;
            McpBrokerEffective(e);
            if(e.code != cur) SetDlgItemTextA(m_hwnd, IDC_B_CODE, e.code);  // appears after the first connection
        }
        // a short word next to the dot; the full text is the tooltip of the word and of the dot
        CString word = !m_lastErr.IsEmpty() ? McpTr("Ошибка", "Error", "Грешка") : McpServerRunning() ? McpTr("Работает", "Running", "Работи") : McpTr("Остановлен", "Stopped", "Спрян");
        char old[1024];
        GetDlgItemTextA(m_hwnd, IDC_STATUS, old, sizeof(old));
        if(word != old) SetDlgItemTextA(m_hwnd, IDC_STATUS, word);  // no flicker every second
        if(st != m_tipState) {
            m_tipState = st;
            SetTipText(IDC_STATUS, m_tipState);
            SetTipText(IDC_DOT_SERVER, m_tipState);
        }
        const char* bt = McpServerRunning() ? McpTr("Остановить", "Stop", "Спри") : McpTr("Запустить", "Start", "Стартирай");
        GetDlgItemTextA(m_hwnd, IDC_STARTSTOP, old, sizeof(old));
        if(strcmp(bt, old) != 0) SetDlgItemTextA(m_hwnd, IDC_STARTSTOP, bt);
    }
    // Differences between the running server and the saved settings (1cmcp.ini).
    // The token itself is not shown: only that it differs.
    static CString RunDiff(const McpSettings& run) {
        McpSettings ini;
        McpLoadSettings(ini);
        CString d, part;
        if(run.port != ini.port) {
            part.Format("порт %d (в настройках %d)", run.port, ini.port);
            d += part;
        }
        if(run.addr.CompareNoCase(ini.addr) != 0) {
            if(!d.IsEmpty()) d += ", ";
            d += "адрес " + run.addr + " (в настройках " + ini.addr + ")";
        }
        if(run.token != ini.token) {
            if(!d.IsEmpty()) d += ", ";
            d += "другой токен";
        }
        if(!run.allowCode != !ini.allowCode) {
            if(!d.IsEmpty()) d += ", ";
            d += run.allowCode ? "выполнение кода разрешено" : "выполнение кода запрещено";
        }
        return d;
    }
    // Text for an AI agent / MCP client: the address and the token of the server that answers right now (when stopped -
    // of the settings on screen), the command for Claude Code and the JSON block most MCP clients take
    // (Claude Desktop, Cursor, Windsurf, VS Code...).
    CString AgentText() {
        McpSettings s;
        if(!McpRunningSettings(s)) Read(s);
        CString host = s.addr == "0.0.0.0" ? CString("127.0.0.1") : s.addr;
        CString url, name = McpServerName(), t;
        url.Format("http://%s:%d/mcp", (LPCSTR)host, s.port);
        t = "MCP-сервер 1С (Streamable HTTP): " + url + "\r\n";
        t += "Заголовок: Authorization: Bearer " + s.token + "\r\n\r\n";
        t += "Claude Code:\r\nclaude mcp add --transport http " + name + " " + url + " --header \"Authorization: Bearer " +
             s.token + "\"\r\n\r\n";
        t += "Настройка для других MCP-клиентов (mcpServers):\r\n";
        t += "{\"mcpServers\": {\"" + name + "\": {\"type\": \"http\", \"url\": \"" + url +
             "\", \"headers\": {\"Authorization\": \"Bearer " + s.token + "\"}}}}\r\n";
        return t;
    }
    // tooltips of the buttons (TTF_SUBCLASS: the tooltip watches the mouse itself)
    void AddTip(HWND tip, int id, const char* text) {
        HWND c = GetDlgItem(m_hwnd, id);
        if(!c) return;
        TOOLINFOA ti;
        memset(&ti, 0, sizeof(ti));
        ti.cbSize = sizeof(ti);
        ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
        {   // an edit field: the tip must not take the mouse from it, or it hides and shows again in a loop
            char cls[16] = "";
            GetClassNameA(c, cls, sizeof(cls));
            if(!lstrcmpiA(cls, "Edit")) ti.uFlags |= TTF_TRANSPARENT;
        }
        ti.hwnd = m_hwnd;
        ti.uId = (UINT)c;
        ti.lpszText = (LPSTR)text;
        SendMessageA(tip, TTM_ADDTOOLA, 0, (LPARAM)&ti);
    }
    // new text of a tooltip (the text must live as long as the tool: a member string)
    void SetTipText(int id, const CString& text) {
        HWND c = GetDlgItem(m_hwnd, id);
        if(!m_tip || !c) return;
        TOOLINFOA ti;
        memset(&ti, 0, sizeof(ti));
        ti.cbSize = sizeof(ti);
        ti.hwnd = m_hwnd;
        ti.uId = (UINT)c;
        ti.lpszText = (LPSTR)(LPCSTR)text;
        SendMessageA(m_tip, TTM_UPDATETIPTEXTA, 0, (LPARAM)&ti);
    }
    void CreateTips() {
        HWND tip = CreateWindowExA(WS_EX_TOPMOST, TOOLTIPS_CLASSA, NULL, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
                                   CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, m_hwnd, NULL, g_hInstDll, NULL);
        m_tip = tip;
        m_tipState.Empty();
        SetDlgItemTextA(m_hwnd, IDC_B_NEWKEY, "");  // caption and tooltip are set by UpdateStatus from the state
        if(!tip) return;
        AddTip(tip, IDC_STATUS, "-");
        AddTip(tip, IDC_B_MODEL, "-");
        AddTip(tip, IDC_DOT_SERVER, "-");
        SendMessageA(tip, TTM_SETMAXTIPWIDTH, 0, 320);
        SendMessageA(tip, TTM_SETDELAYTIME, TTDT_AUTOPOP, 15000);
        AddTip(tip, IDC_COPYCMD,
               McpTr("Копирует в буфер обмена всё, что нужно ИИ-агенту для подключения к этой базе: адрес сервера, токен, "
                     "команду для Claude Code и настройку для других MCP-клиентов (Claude Desktop, Cursor, VS Code и др.). "
                     "Можно вставить агенту прямо в чат.",
                     "Copies everything an AI agent needs to connect to this base: the server address, the token, the command "
                     "for Claude Code and the setup for other MCP clients (Claude Desktop, Cursor, VS Code...). Paste it to the agent.",
                     "Копира всичко, което е нужно на ИИ агента, за да се свърже с тази база: адреса на сървъра, токена, "
                     "командата за Claude Code и настройката за други MCP клиенти. Може да се постави на агента в чата."));
        AddTip(tip, IDC_GEN, McpTr("Создать новый токен. Старый перестанет работать после «Применить»: агентам нужно будет "
                                   "передать новый.",
                                   "Make a new token. The old one stops working after Apply: give the new one to the agents.",
                                   "Създаване на нов токен. Старият спира да работи след «Приложи»: дайте новия на агентите."));
        AddTip(tip, IDC_STARTSTOP, McpTr("Запустить или остановить MCP-сервер в этом сеансе.",
                                         "Start or stop the MCP server in this session.",
                                         "Стартиране или спиране на MCP сървъра в тази сесия."));
        AddTip(tip, IDC_LOGBROWSE, McpTr("Выбрать файл журнала вызовов.", "Choose the call log file.", "Избор на файла с журнала."));
        AddTip(tip, IDC_LANG, McpTr("Язык окон компоненты: эта вкладка, окно AI, окно действий, плашки. Авто - как в Windows.",
                                    "Language of the component's windows: this tab, the AI window, the actions window, the badges. "
                                    "Auto - as in Windows.",
                                    "Език на прозорците на компонентата: този раздел, прозорецът AI, прозорецът с действия. "
                                    "Авто - както в Windows."));
        AddTip(tip, IDC_ACTIONWIN, McpTr("Окно с вызовами ИИ-агента и их результатом - для администратора. У пользователей лучше "
                                         "выключить.",
                                         "A window with the AI agent's calls and their results - for the admin. Better off for users.",
                                         "Прозорец с извикванията на ИИ агента и резултата им - за администратора. За потребителите е "
                                         "по-добре изключен."));
#ifdef IDC_B_NEWKEY
        AddTip(tip, IDC_B_NEWKEY, "-");  // the text depends on the state, see UpdateStatus
        AddTip(tip, IDC_TOKEN, McpTr("Пароль этого MCP-сервера: ИИ-агент передаёт его в заголовке Authorization. «Новый токен» - "
                                     "сменить (старые настройки агентов перестанут работать).",
                                     "Password of this MCP server: the AI agent sends it in the Authorization header. "
                                     "«New token» changes it (old agent setups stop working).",
                                     "Парола на този MCP сървър: ИИ агентът я изпраща в заглавката Authorization. «Нов токен» - "
                                     "смяна (старите настройки на агентите спират да работят)."));
        AddTip(tip, IDC_PRODUCT, McpTr("Как пользователи называют программу. ИИ-агент называет её так и никогда не упоминает "
                                       "платформу. По умолчанию - синоним конфигурации без номера версии.",
                                       "How the users call the program. The AI agent uses this name and never names the platform. "
                                       "Default - the configuration name without the version.",
                                       "Как потребителите наричат програмата. ИИ агентът я нарича така и никога не споменава "
                                       "платформата. По подразбиране - името на конфигурацията без версията."));
        AddTip(tip, IDC_B_NAME, McpTr("ID базы на брокере: его присваивает брокер, по нему ИИ-агент выбирает базу. Изменить может администратор брокера.", "Base ID on the broker: the broker assigns it, the AI agent picks the base by it. The broker admin can change it.", "ID на базата в брокера: дава го брокерът, по него ИИ агентът избира базата. Може да го промени администраторът на брокера."));
        AddTip(tip, IDC_B_ENABLED, McpTr("База сама подключается к брокеру по этому адресу (входящие порты не нужны).",
                                         "The base connects to the broker at this address by itself (no incoming ports needed).",
                                         "Базата сама се свързва с брокера на този адрес (не са нужни входящи портове)."));
#endif
    }
    // without the local entry the address, port and token are not used: grey
    void EnableLocal() {
        BOOL on = IsDlgButtonChecked(m_hwnd, IDC_LISTEN) == BST_CHECKED;
        static const int ids[] = {IDC_L_ADDR, IDC_ADDR, IDC_L_PORT, IDC_PORT, IDC_L_TOKEN, IDC_TOKEN, IDC_GEN, IDC_COPYCMD};
        for(int i = 0; i < (int)(sizeof(ids) / sizeof(ids[0])); i++) EnableWindow(GetDlgItem(m_hwnd, ids[i]), on);
    }
    void OnCommand(int id, int code) {
        switch(id) {
            case IDC_LISTEN:
                if(code == BN_CLICKED) {
                    EnableLocal();
                    SetDirty();
                }
                break;
            case IDC_PORT:
            case IDC_ADDR:
            case IDC_TOKEN:
                if(code == EN_CHANGE) SetDirty();
                break;
            case IDC_ALLOWCODE:
            case IDC_AUTOSTART:
            case IDC_DOCKCHAT:
                if(code == BN_CLICKED) SetDirty();
                break;
            case IDC_HIGHLIGHT:
            case IDC_ACTIONWIN:
            case IDC_BADGE:
            case IDC_BANNER:
            case IDC_BANNERMENU:
            case IDC_CONFIRMEXIT:
                if(code == BN_CLICKED) {
                    SetDirty();
                    g_mcpPreview = true;
                    Preview(id, IsDlgButtonChecked(m_hwnd, id) == BST_CHECKED);
                }
                break;
            case IDC_LANG:
                if(code == CBN_SELCHANGE) SetDirty();
                break;
            case IDC_PRODUCT:
            case IDC_LOGFILE:
                if(code == EN_CHANGE) SetDirty();
                break;
            case IDC_B_URL:
                if(code == EN_CHANGE) {
                    SetDirty();
                    SetTimer(m_hwnd, PROBE_TIMER, 700, NULL);  // check once the typing stops
                }
                break;
            case IDC_B_ENABLED:
                if(code == BN_CLICKED) {
                    SetDirty();
                    SetTimer(m_hwnd, PROBE_TIMER, 50, NULL);
                }
                break;
            case IDC_B_NEWKEY: {
                McpBrokerSettings cur;
                McpLoadBroker(cur);
                if(cur.key.IsEmpty()) {  // the first registration: what is on the screen + the flag, at once
                    McpBrokerSettings b;
                    McpLoadBroker(b);
                    ReadBroker(b);
                    if(b.url.IsEmpty()) {
                        MessageBoxA(m_hwnd, McpTr("Укажите адрес брокера в поле «Подключаться к:».", "Enter the broker address in «Connect to:».", "Въведете адреса на брокера в «Свързване към:»."), "MCP", MB_OK | MB_ICONWARNING);
                        SetFocus(GetDlgItem(m_hwnd, IDC_B_URL));
                        break;
                    }
                    b.enabled = TRUE;
                    McpSaveBroker(b);
                    m_brokerErr = McpBrokerApply();  // makes the key and the code, sends the request
                    FillBroker();
                    UpdateStatus();
                    break;
                }
                if(MessageBoxA(m_hwnd,
                               McpTr("Зарегистрировать базу на брокере заново? Брокер увидит её как новую заявку, "
                                     "администратору нужно будет подтвердить её снова (по новому коду).",
                                     "Register the base on the broker again? The broker sees a new request; the admin has to "
                                     "approve it again (with the new code).",
                                     "Нова регистрация на базата в брокера? Брокерът ще види нова заявка; администраторът трябва "
                                     "да я одобри отново (с новия код)."),
                               "MCP", MB_YESNO | MB_ICONQUESTION) == IDYES) {
                    McpBrokerSettings b;
                    McpLoadBroker(b);
                    ReadBroker(b);  // the ID / address typed on the screen (not yet applied) go into the new request
                    McpBrokerNewKey(b);
                    McpSaveBroker(b);
                    m_brokerErr = McpBrokerApply();
                    FillBroker();
                    UpdateStatus();
                }
                break;
            }
            case IDC_LOGBROWSE: {
                char cur[512];
                GetDlgItemTextA(m_hwnd, IDC_LOGFILE, cur, sizeof(cur));
                McpSettings tmp;
                tmp.logFile = cur;
                CString shown = McpLogPath(tmp);
                char file[512];
                lstrcpynA(file, shown, sizeof(file));
                OPENFILENAMEA ofn;
                memset(&ofn, 0, sizeof(ofn));
                ofn.lStructSize = sizeof(ofn);
                ofn.hwndOwner = m_hwnd;
                ofn.lpstrFilter = "Журнал (*.log;*.txt)\0*.log;*.txt\0Все файлы\0*.*\0";
                ofn.lpstrFile = file;
                ofn.nMaxFile = sizeof(file);
                ofn.lpstrDefExt = "log";
                ofn.lpstrTitle = "Файл журнала вызовов MCP";
                ofn.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY;
                if(GetSaveFileNameA(&ofn)) SetDlgItemTextA(m_hwnd, IDC_LOGFILE, file);
                break;
            }
                break;
            case IDC_GEN:
                SetDlgItemTextA(m_hwnd, IDC_TOKEN, McpNewToken());
                break;
            case IDC_COPY: {
                char buf[512];
                GetDlgItemTextA(m_hwnd, IDC_TOKEN, buf, sizeof(buf));
                CopyToClipboard(m_hwnd, buf);
                break;
            }
            case IDC_COPYCMD:
                CopyToClipboard(m_hwnd, AgentText());
                break;
            case IDC_STARTSTOP:
                m_lastErr.Empty();
                if(McpServerRunning())
                    McpServerStop();
                else {
                    McpSettings s;
                    Read(s);
                    if(m_dirty) {  // start with what is on the screen and keep it
                        McpSaveSettings(s);
                        m_dirty = FALSE;
                    }
                    McpServerStart(s, m_lastErr);
                }
                UpdateStatus();
                break;
        }
    }
    // ---- live preview of the display settings: the user sees at once what a flag does.
    // The global flags follow the checkbox while the page is open; Отмена (Deactivate while dirty) restores them.
    void Preview(int id, BOOL on) {
        switch(id) {
            case IDC_ACTIONWIN:
                McpApplyActionWindow(on);
                if(on)
                    McpMsgWrite("Пример: в этом окне видно, что делает ИИ-агент (вызовы и их результат)", MCP_REP_INFO);
                break;
            case IDC_HIGHLIGHT: {
                g_mcpHighlight = on != 0;
                if(!on) break;
                HWND target = GetDlgItem(m_hwnd, IDC_HIGHLIGHT);
                McpSay(Cp1251ToUtf8("Пример подсветки: так ИИ показывает элемент, с которым работает"));
                McpFlash(target, MCP_HL_ACTION, 3500);
                break;
            }
            case IDC_BADGE:
            case IDC_BANNER:
            case IDC_BANNERMENU:
                g_mcpBadge = IsDlgButtonChecked(m_hwnd, IDC_BADGE) == BST_CHECKED;
                g_mcpBanner = IsDlgButtonChecked(m_hwnd, IDC_BANNER) == BST_CHECKED;
                g_mcpBannerMenu = IsDlgButtonChecked(m_hwnd, IDC_BANNERMENU) == BST_CHECKED;
                if(id == IDC_BANNERMENU) on = g_mcpBanner;  // show the example where the banner goes now
                if(!on) break;
                EndNoticeDemo();
                McpNoticeBegin(Cp1251ToUtf8(id != IDC_BADGE ? "Пример: здесь будет текущее действие ИИ"
                                                             : "Пример значка: агент на связи и работает"),
                               Cp1251ToUtf8("ИИ"));
                m_noticeDemo = TRUE;
                SetTimer(m_hwnd, DEMO_NOTICE_TIMER, 3500, NULL);
                break;
            case IDC_CONFIRMEXIT:
                g_mcpConfirmExit = on != 0;
                if(on) SetTimer(m_hwnd, DEMO_EXIT_TIMER, 50, NULL);  // not inside the click: the card has its own loop
                break;
        }
    }
    void EndNoticeDemo() {
        if(!m_noticeDemo) return;
        m_noticeDemo = FALSE;
        McpNoticeEnd();
    }
    void ExitCardDemo() {
        if(m_exitDemo) return;
        m_exitDemo = TRUE;
        McpExitTexts t;
        t.title = Cp1251ToUtf8("Пример: агент закрывает программу через MCP");
        t.note = Cp1251ToUtf8("Так выглядит предупреждение перед закрытием. Сейчас программа не закроется.");
        t.countFmt = Cp1251ToUtf8("Закрытие через %d с");
        t.closing = Cp1251ToUtf8("Пример окончен");
        t.cancel = Cp1251ToUtf8("Отмена");
        McpNoticeConfirmExit(t);  // the result is ignored: nothing is closed
        McpNoticeExitDone();
        m_exitDemo = FALSE;
    }
    void RevertPreview() {
        g_mcpPreview = false;
        McpSettings s;
        McpLoadSettings(s);
        g_mcpHighlight = s.highlight != 0;
        g_mcpBadge = s.badge != 0;
        g_mcpBanner = s.banner != 0;
        g_mcpBannerMenu = s.bannerMenu != 0;
        g_mcpConfirmExit = s.confirmExit != 0;
        if(!McpActionWindowVisible() != !s.actionWindow) McpApplyActionWindow(s.actionWindow);
    }

    static BOOL CALLBACK DlgProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
        __try { return DlgProcImpl(h, msg, wp, lp); }
        __except(McpTraceExc("DlgProc", GetExceptionInformation())) { return FALSE; }
    }
    static BOOL DlgProcImpl(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
        CMcpOptPage* self = (CMcpOptPage*)GetWindowLong(h, GWL_USERDATA);
        switch(msg) {
            case WM_INITDIALOG:
                SetWindowLong(h, GWL_USERDATA, (LONG)lp);
                return TRUE;
            case WM_DESTROY:
                KillTimer(h, STATUS_TIMER);
                if(self && self->m_hwnd == h) self->m_hwnd = NULL;
                SetWindowLong(h, GWL_USERDATA, 0);
                return FALSE;
            case WM_COMMAND:
                if(self) self->OnCommand(LOWORD(wp), HIWORD(wp));
                return TRUE;
            case WM_DRAWITEM:
                if(self && lp) {
                    self->DrawDot((const DRAWITEMSTRUCT*)lp);
                    return TRUE;
                }
                return FALSE;
            case WM_MCP_PROBE: {
                std::string* e = (std::string*)lp;
                if(self) self->ProbeDone(wp != 0, *e);
                delete e;
                return TRUE;
            }
            case WM_TIMER:
                if(self && wp == STATUS_TIMER) self->UpdateStatus();
                if(self && wp == PROBE_TIMER) {
                    KillTimer(h, PROBE_TIMER);
                    self->StartProbe();
                }
                if(self && wp == DEMO_NOTICE_TIMER) {
                    KillTimer(h, DEMO_NOTICE_TIMER);
                    self->EndNoticeDemo();
                }
                if(self && wp == DEMO_EXIT_TIMER) {
                    KillTimer(h, DEMO_EXIT_TIMER);
                    self->ExitCardDemo();
                }
                return TRUE;
        }
        return FALSE;
    }

    LONG m_ref;
    IPropertyPageSite* m_site;
    HWND m_hwnd;
    BOOL m_dirty;
    BOOL m_filling;
    CString m_lastErr;
    CString m_brokerErr;
    CString m_probeUrl;   // the address the last check was made for
    int m_probe;          // 0 - no check, 1 - answers, 2 - does not answer, 3 - checking
    CString m_probeErr;
    BOOL m_noticeDemo, m_exitDemo;
    HWND m_tip;          // tooltips of the page
    CString m_tipReg;    // tooltip of the register / re-register button
    CString m_tipState;  // the full state text shown in the tooltip of the state word
    struct Dot {
        int id;
        COLORREF color;
    };
    Dot m_dots[4];
    int m_nDots;
};

static CMcpOptPage g_page;

// 1C creates the page itself by CLSID (CoCreateInstance), so we register a class
// factory for this process only - nothing goes to the registry.
class CMcpPageFactory : public IClassFactory {
  public:
    STDMETHOD(QueryInterface)(REFIID riid, void** ppv) {
        McpTrace("Фабрика страницы: QueryInterface {%08lX-...}", riid.Data1);
        if(riid == IID_IUnknown || riid == IID_IClassFactory) {
            *ppv = (IClassFactory*)this;
            return S_OK;
        }
        *ppv = NULL;
        return E_NOINTERFACE;
    }
    STDMETHOD_(ULONG, AddRef)() { return 2; }
    STDMETHOD_(ULONG, Release)() { return 1; }
    STDMETHOD(CreateInstance)(IUnknown* outer, REFIID riid, void** ppv) {
        if(outer) return CLASS_E_NOAGGREGATION;
        HRESULT hr = g_page.QueryInterface(riid, ppv);
        McpTrace("Фабрика страницы: CreateInstance -> 0x%08lX", (DWORD)hr);
        return hr;
    }
    STDMETHOD(LockServer)(BOOL) { return S_OK; }
};

static CMcpPageFactory g_factory;
static DWORD g_cookie = 0;
static BOOL g_pageAdded = FALSE;

static UINT g_watchTimer = 0;
static int g_watchState = -2;
static VOID CALLBACK WatchTimerProc(HWND, UINT, UINT, DWORD) {
    __try {
        CAppFrame* app = (CAppFrame*)AfxGetApp();
        if(!app) return;
        int found = app->m_OlePropertyPageSite.FindPropertyPage(GUID_McpPage);
        // is our class object still known to COM in this thread? (CoUninitialize would revoke it)
        IUnknown* cf = NULL;
        HRESULT hr = CoGetClassObject(GUID_McpPage, CLSCTX_INPROC_SERVER | CLSCTX_LOCAL_SERVER, NULL, IID_IUnknown,
                                      (void**)&cf);
        if(cf) cf->Release();
        static HRESULT lastHr = 1;
        HWND site = app->m_OlePropertyPageSite.m_hWnd;
        static HWND lastSite = (HWND)1;
        if(hr != lastHr || site != lastSite) {
            McpTrace("COM: CoGetClassObject(нашей страницы) = 0x%08lX; окно параметров hwnd=0x%08lX IsWindow=%d видимо=%d",
                     (DWORD)hr, (DWORD)site, site && IsWindow(site), site && IsWindowVisible(site));
            lastHr = hr;
            lastSite = site;
        }
        int state = found ? 1 : 0;
        if(state != g_watchState) {
            McpTrace("Страница %s в списке параметров (окно параметров: %s)", state ? "ЕСТЬ" : "ПРОПАЛА",
                     app->m_OlePropertyPageSite.m_hWnd ? "открыто" : "закрыто");
            g_watchState = state;
        }
    }
    __except(McpTraceExc("WatchTimerProc", GetExceptionInformation())) { g_watchState = -2; }
}

// The options window of 1C (Сервис -> Параметры) is open right now? Adding a page to its site while it is open
// crashed 1C in frame.dll when that window was closed (component loaded while the user had the options open).
static BOOL OptionsWindowOpen(CAppFrame* app) {
    HWND site = app->m_OlePropertyPageSite.m_hWnd;
    if(site && IsWindow(site) && IsWindowVisible(site)) return TRUE;  // 1C hides the window on close, keeps it
    HWND h = NULL;
    while((h = FindWindowExA(NULL, h, "#32770", NULL)) != NULL) {
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        char t[128] = "";
        if(pid == GetCurrentProcessId() && IsWindowVisible(h) && GetWindowTextA(h, t, sizeof(t)) &&
           strcmp(t, "Настройка параметров системы") == 0)
            return TRUE;
    }
    return FALSE;
}

// Was the options window already opened in this session (before our page is added)? 1C builds the list of tabs
// when the options window is opened the first time; a page added to m_OlePropertyPageSite later never gets a page
// object, but on closing the window frame.dll still releases it - Release(NULL) -> 1C crashes (frame.dll+0x3412,
// COlePropertyPageSite::OnCancel). frame.dll keeps the pages in an array at site+0xAC (count at +0xB0), 0x4C bytes
// per page, the IPropertyPage* at +0x30; it is created on the first opening and is not cleared on close. So any
// page with an object = the window has been opened already.
static int g_openedPages = -1;  // for the trace
static BOOL OptionsOpenedBefore(CAppFrame* app) {
    BYTE* site = (BYTE*)&app->m_OlePropertyPageSite;
    if(IsBadReadPtr(site + 0xAC, 8)) return FALSE;
    BYTE* arr = *(BYTE**)(site + 0xAC);
    int n = *(int*)(site + 0xB0);
    g_openedPages = 0;
    if(!arr || n <= 0 || n > 200 || IsBadReadPtr(arr, n * 0x4C)) return FALSE;
    for(int i = 0; i < n; i++)
        if(*(void**)(arr + i * 0x4C + 0x30)) g_openedPages++;
    McpTrace("Окно параметров: страниц в списке %d, с созданным объектом %d", n, g_openedPages);
    return g_openedPages > 0;
}

static UINT g_deferTimer = 0;
static VOID CALLBACK DeferTimerProc(HWND, UINT, UINT, DWORD) {
    KillTimer(NULL, g_deferTimer);
    g_deferTimer = 0;
    McpRegisterOptionsPage();
}

void McpRegisterOptionsPage() {
    McpTrace("McpRegisterOptionsPage: уже добавлена=%d", g_pageAdded);
    if(g_pageAdded) return;
    CAppFrame* app = (CAppFrame*)AfxGetApp();
    if(!app) return;
    if(OptionsWindowOpen(app)) {  // add the page once the options window is closed
        McpTrace("Регистрация страницы отложена: открыто окно параметров");
        if(!g_deferTimer) g_deferTimer = SetTimer(NULL, 0, 1000, DeferTimerProc);
        return;
    }
    if(OptionsOpenedBefore(app)) {
        // adding now would crash 1C when the options window is closed: the tab appears after 1C is restarted
        McpTrace("Страница НЕ добавлена: окно параметров уже открывали до загрузки компоненты");
        g_pageAdded = TRUE;  // do not try again in this session
        if(pBkEndUI)
            pBkEndUI->DoMessageLine("1cmcp: вкладка «MCP» в Сервис -> Параметры появится после перезапуска 1С "
                                    "(окно параметров открывали до загрузки компоненты)", mmExclamation);
        return;
    }
    if(!g_cookie) {
        HRESULT hr = CoRegisterClassObject(GUID_McpPage, &g_factory, CLSCTX_INPROC_SERVER, REGCLS_MULTIPLEUSE, &g_cookie);
        McpTrace("Регистрация страницы: CoRegisterClassObject = 0x%08lX, cookie=%lu", (DWORD)hr, g_cookie);
    }
    // same sequence as FormEx: the page site gets only the CLSID
    int found = app->m_OlePropertyPageSite.FindPropertyPage(GUID_McpPage);
    McpTrace("Регистрация страницы: наша найдена в списке=%d", found);
    if(!found) app->m_OlePropertyPageSite.AddPropertyPage(GUID_McpPage, NULL);
    McpTrace("Регистрация страницы: после добавления наша найдена в списке=%d",
             app->m_OlePropertyPageSite.FindPropertyPage(GUID_McpPage));
    g_pageAdded = TRUE;
    // FormEx adds its page every time the options window opens; we add once. Watch whether our page
    // disappears from the list later (the site may be rebuilt) - only logged, nothing is re-added here.
#ifdef MCP_TRACE
    if(!g_watchTimer) g_watchTimer = SetTimer(NULL, 0, 500, WatchTimerProc);
#endif
}

void McpUnregisterOptionsPage() {
    McpTrace("McpUnregisterOptionsPage: добавлена=%d", g_pageAdded);
    if(g_deferTimer) KillTimer(NULL, g_deferTimer);
    g_deferTimer = 0;
    if(g_watchTimer) KillTimer(NULL, g_watchTimer);
    g_watchTimer = 0;
    if(!g_pageAdded) return;
    CAppFrame* app = (CAppFrame*)AfxGetApp();
    if(app) app->m_OlePropertyPageSite.RemovePropertyPage(GUID_McpPage);
    if(g_cookie) CoRevokeClassObject(g_cookie);
    g_cookie = 0;
    g_pageAdded = FALSE;
}
