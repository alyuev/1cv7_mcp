// forms.cpp - open forms of the 1C session (MDI children): list, controls, buttons, system commands.
// Same way FormEx finds them (Сервис.СписокВсехОткрытыхОкон / РасширениеФормы.ТипОбъекта):
// MDI children of the main frame -> CGetDoc7 -> group context, type from the typed container.
// Source encoding: CP1251.
#include "StdAfx.h"
#include "forms.h"
#include <math.h>
#include "textconv.h"
#include "notice.h"
#include <commctrl.h>

static std::string U(const CString& s) { return Cp1251ToUtf8((LPCSTR)s); }

// lower case + Latin look-alikes for Cyrillic, without '&': "С&формировать" ~ "сформировать", "OK" ~ "ОК"
static CString Fold(const CString& in) {
    static const char cyr[] = "аеорсухкмт";
    static const char lat[] = "aeopcyxkmt";
    CString out;
    for(int i = 0; i < in.GetLength(); i++) {
        unsigned char c = (unsigned char)in[i];
        if(c == '&') continue;
        if(c >= 0xC0 && c <= 0xDF) c = (unsigned char)(c + 0x20);
        else if(c == 0xA8) c = 0xB8;
        else if(c >= 'A' && c <= 'Z') c = (unsigned char)(c + 0x20);
        const char* p = strchr(cyr, (char)c);
        if(c && p) c = (unsigned char)lat[p - cyr];
        out += (char)c;
    }
    out.TrimLeft();
    out.TrimRight();
    return out;
}

static CString ClassOf(HWND h) {
    char buf[128] = "";
    GetClassNameA(h, buf, sizeof(buf));
    return buf;
}

static CString TextOf(HWND h) {
    CString s;
    int n = GetWindowTextLengthA(h);
    if(n > 0) {
        GetWindowTextA(h, s.GetBuffer(n + 1), n + 1);
        s.ReleaseBuffer();
    }
    return s;
}

// By class name: IsKindOf(RUNTIME_CLASS(CGetDoc7)) is false for CReportForm (external report),
// although it derives from CGetDoc7 - the runtime-class objects are not the same pointer.
static CGetDoc7* Doc7(const McpForm& f) {
    if(!f.doc) return NULL;
    for(CRuntimeClass* rc = f.doc->GetRuntimeClass(); rc;) {
        if(!strcmp(rc->m_lpszClassName, "CGetDoc7")) return (CGetDoc7*)f.doc;
#ifdef _AFXDLL
        rc = rc->m_pfnGetBaseClass ? rc->m_pfnGetBaseClass() : NULL;
#else
        rc = rc->m_pBaseClass;
#endif
    }
    return NULL;
}

static void Describe(McpForm& f) {
    f.title = TextOf(f.frame);
    CGetDoc7* d = Doc7(f);
    if(d) {
        f.choice = d->m_bOpenForChoise != 0;
        CTypedCont* tc = d->m_pTypedCont;
        if(tc) {
            CString folder;
            long id = CConfigCont::DocumentToID((CDocument*)tc, folder);
            f.fullType = id > 0 ? GetModuleFullName(id, folder, 0, GetMetaData()) : CString("НеизвестныйОбъект");
            // GetModuleFullName repeats the form name for list forms: X.ФормаСписка.ФормаСписка
            int last = f.fullType.ReverseFind('.');
            if(last > 0) {
                CString tail = f.fullType.Mid(last);
                CString head = f.fullType.Left(last);
                if(head.GetLength() >= tail.GetLength() && head.Right(tail.GetLength()) == tail) f.fullType = head;
            }
            int dot = f.fullType.Find('.');
            f.kind = dot >= 0 ? f.fullType.Left(dot) : f.fullType;
        } else {
            f.kind = "ВнешнийОтчет";
            f.path = d->GetPathName();
            if(f.path.IsEmpty()) f.path = f.title;
        }
    } else if(f.doc) {
        CString cls = f.doc->GetRuntimeClass()->m_lpszClassName;
        if(cls.Find("Sheet") >= 0 || cls.Find("Table") >= 0 || cls.Find("Moxel") >= 0) f.kind = "Таблица";
        else if(cls.Find("Text") >= 0) f.kind = "Текст";
        else f.kind = cls;
        f.path = f.doc->GetPathName();
    }
}

static void EnumForms(std::vector<McpForm>& out) {
    CMDIFrameWnd* mf = GetMainFrame();
    if(!mf) return;
    CMDIChildWnd* ch = mf->MDIGetActive();
    int n = 0;
    while(ch) {
        if(ch->IsKindOf(RUNTIME_CLASS(CMDIChildWnd))) {
            McpForm f;
            f.frame = ch->m_hWnd;
            f.doc = ch->GetActiveDocument();
            f.index = ++n;
            Describe(f);
            out.push_back(f);
        }
        ch = (CMDIChildWnd*)ch->GetNextWindow();
    }
}

JVal McpFormJson(const McpForm& f) {
    JVal o = JVal::object();
    char hw[16];
    sprintf(hw, "0x%08X", (unsigned)(UINT_PTR)f.frame);
    o.set("form", JVal::number(f.index));
    o.set("hwnd", JVal::string(hw));
    o.set("title", JVal::string(U(f.title)));
    o.set("kind", JVal::string(U(f.kind)));
    if(!f.fullType.IsEmpty()) o.set("type", JVal::string(U(f.fullType)));
    if(!f.path.IsEmpty()) o.set("file", JVal::string(U(f.path)));
    if(f.index == 1) o.set("active", JVal::boolean(true));
    if(f.choice) o.set("choice_mode", JVal::boolean(true));
    if(!IsWindowVisible(f.frame)) o.set("hidden", JVal::boolean(true));
    return o;
}

JVal McpFormsJson() {
    std::vector<McpForm> v;
    EnumForms(v);
    JVal arr = JVal::array();
    for(size_t i = 0; i < v.size(); i++) arr.push(McpFormJson(v[i]));
    return arr;
}

bool McpFindForm(const JVal& args, McpForm& f, std::string& err) {
    std::vector<McpForm> v;
    EnumForms(v);
    if(v.empty()) {
        err = Cp1251ToUtf8("в 1С нет открытых форм");
        return false;
    }
    const JVal& a = args.get("form");
    std::string key = a.isNum() ? "" : a.asStr();
    if(a.isNum() || (!key.empty() && key.find_first_not_of("0123456789") == std::string::npos)) {
        int n = a.isNum() ? (int)a.asNum(0) : atoi(key.c_str());
        for(size_t i = 0; i < v.size(); i++)
            if(v[i].index == n) { f = v[i]; return true; }
        err = Cp1251ToUtf8("нет формы с таким номером, см. forms");
        return false;
    }
    if(key.empty()) { f = v[0]; return true; }
    if(key.size() > 2 && key[0] == '0' && (key[1] == 'x' || key[1] == 'X')) {
        HWND h = (HWND)(UINT_PTR)strtoul(key.c_str() + 2, NULL, 16);
        for(size_t i = 0; i < v.size(); i++)
            if(v[i].frame == h) { f = v[i]; return true; }
        err = Cp1251ToUtf8("нет формы с таким hwnd, см. forms");
        return false;
    }
    CString want = Fold(Utf8ToCp1251(key).c_str());
    // the title said in full first, then a part of a title, then the type: "Клиенты" is the list titled so, not
    // the card of type Справочник.Клиенты.Форма that happens to be active
    for(int pass = 0; pass < 3; pass++)
        for(size_t i = 0; i < v.size(); i++) {
            CString ti = Fold(v[i].title);
            ti.TrimRight();
            if(pass == 0 ? ti == want
                         : pass == 1 ? ti.Find(want) >= 0
                                     : Fold(v[i].fullType).Find(want) >= 0 || Fold(v[i].path).Find(want) >= 0) {
                f = v[i];
                return true;
            }
        }
    err = Cp1251ToUtf8("не найдена открытая форма \"") + key + Cp1251ToUtf8("\", см. forms");
    return false;
}

CBLContext* McpFormContext(const McpForm& f) {
    CGetDoc7* d = Doc7(f);
    return d ? (CBLContext*)d->GetGroupContext() : NULL;
}

// the form's own module (its friend is the global module)
CBLModule7* McpFormModule(const McpForm& f) {
    CGetDoc7* d = Doc7(f);
    return d ? d->m_pBLModule : NULL;
}

// control windows of the form: child of a dialog (#32770) inside the frame
struct CtrlFind {
    UINT id;
    HWND found;
};
static BOOL CALLBACK FindCtrl(HWND h, LPARAM lp) {
    CtrlFind* cf = (CtrlFind*)lp;
    if((UINT)GetDlgCtrlID(h) == cf->id && ClassOf(GetParent(h)) == "#32770") {
        cf->found = h;
        return FALSE;
    }
    return TRUE;
}
static HWND CtrlWnd(const McpForm& f, UINT id) {
    CtrlFind cf = {id, NULL};
    EnumChildWindows(f.frame, FindCtrl, (LPARAM)&cf);
    return cf.found;
}

struct McpCtrl {
    UINT id;
    HWND wnd;
    CControlID* ctl;
    CString cls, title, name, formula, layer;
    CString label;  // the caption the user sees next to a field (a separate Static: «Страна регистрации:»)
};

// A field that takes a value (not a caption, button or tab strip): it may have a caption beside it.
static bool IsValueField(const McpCtrl& m) {
    return m.wnd && m.cls != "Static" && m.cls != "Button" && m.cls.Left(4) != "Afx:" && m.cls != "SysTabControl32";
}

// The caption of each field: the nearest Static of the same layer to the left on the same line, else right above it.
// Window rects are known for hidden controls too (another tab), so a field on a closed tab gets its caption as well.
static void Labels(std::vector<McpCtrl>& v) {
    for(size_t i = 0; i < v.size(); i++) {
        McpCtrl& f = v[i];
        if(!IsValueField(f)) continue;
        RECT fr;
        if(!GetWindowRect(f.wnd, &fr)) continue;
        int best = -1, bestD = 1 << 30;
        for(size_t j = 0; j < v.size(); j++) {
            const McpCtrl& t = v[j];
            if(t.cls != "Static" || !t.wnd || t.layer != f.layer) continue;
            CString txt = t.title;
            txt.TrimLeft();
            txt.TrimRight();
            if(txt.IsEmpty()) continue;
            RECT tr;
            if(!GetWindowRect(t.wnd, &tr)) continue;
            int d = -1;
            int cy = (fr.top + fr.bottom) / 2, ty = (tr.top + tr.bottom) / 2;
            if(tr.right <= fr.left + 6 && fr.left - tr.right <= 400 && abs(cy - ty) <= (fr.bottom - fr.top) / 2 + 4)
                d = fr.left - tr.right;  // to the left, on the same line
            else if(tr.bottom <= fr.top + 3 && fr.top - tr.bottom <= 22 && tr.left < fr.right && tr.right > fr.left)
                d = 1000 + fr.top - tr.bottom;  // right above
            if(d >= 0 && d < bestD) {
                bestD = d;
                best = (int)j;
            }
        }
        if(best >= 0) {
            CString txt = v[best].title;
            txt.TrimLeft();
            txt.TrimRight();
            txt.TrimRight(":");
            txt.TrimRight();
            f.label = txt;
        }
    }
}

static void Controls(const McpForm& f, std::vector<McpCtrl>& out) {
    CGetDoc7* d = Doc7(f);
    if(!d) return;
    CControlList& cl = d->m_ControlList;
    POSITION pos = cl.GetHeadPosition();
    while(pos) {
        CControlID* c = cl.GetNext(pos);
        if(!c) continue;
        McpCtrl m;
        m.id = c->m_CtrlID;
        m.ctl = c;
        m.wnd = CtrlWnd(f, m.id);
        m.cls = m.wnd ? ClassOf(m.wnd) : CString("");
        m.title = c->m_Title ? c->m_Title : "";
        m.name = c->m_CodeName ? c->m_CodeName : "";
        m.formula = c->m_Formul ? c->m_Formul : "";
        m.layer = c->m_LayerName ? c->m_LayerName : "";
        if(m.title.IsEmpty() && m.wnd && m.cls == "Button") m.title = TextOf(m.wnd);
        out.push_back(m);
    }
    Labels(out);
}

static CString Kind(const McpCtrl& m) {
    if(m.cls == "Button") {
        LONG st = GetWindowLong(m.wnd, GWL_STYLE) & 0x0F;
        if(st == BS_CHECKBOX || st == BS_AUTOCHECKBOX || st == BS_3STATE || st == BS_AUTO3STATE) return "флажок";
        if(st == BS_RADIOBUTTON || st == BS_AUTORADIOBUTTON) return "переключатель";
        if(st == BS_GROUPBOX) return "рамка";
        return "кнопка";
    }
    if(m.cls == "1CEDIT") return "поле";
    if(m.cls == "Static") return "надпись";
    if(m.cls == "ComboBox") return "поле со списком";
    if(m.cls == "ListBox") return "список";
    if(m.cls == "SysTabControl32") return "закладки";
    // buttons drawn by add-ins (FormEx/1C++): MFC windows "Afx:400000:3:..." instead of "Button"
    if(m.cls.Left(4) == "Afx:") return "кнопка";
    return m.cls;
}

JVal McpFormControls(const McpForm& f, bool withValues) {
    std::vector<McpCtrl> v;
    Controls(f, v);
    CBLContext* ctx = withValues ? McpFormContext(f) : NULL;
    JVal arr = JVal::array();
    for(size_t i = 0; i < v.size(); i++) {
        const McpCtrl& m = v[i];
        JVal o = JVal::object();
        o.set("id", JVal::number(m.id));
        o.set("kind", JVal::string(U(m.wnd ? Kind(m) : CString("нет окна"))));
        if(!m.name.IsEmpty()) o.set("name", JVal::string(U(m.name)));
        if(!m.title.IsEmpty()) o.set("title", JVal::string(U(m.title)));
        if(!m.label.IsEmpty()) o.set("label", JVal::string(U(m.label)));  // what the user reads next to the field
        if(!m.formula.IsEmpty()) o.set("formula", JVal::string(U(m.formula)));
        if(!m.layer.IsEmpty()) o.set("layer", JVal::string(U(m.layer)));
        if(m.wnd) {
            if(!IsWindowVisible(m.wnd)) o.set("visible", JVal::boolean(false));
            if(!IsWindowEnabled(m.wnd)) o.set("enabled", JVal::boolean(false));
            if(m.cls == "Button" && Kind(m) == "флажок")
                o.set("checked", JVal::boolean(SendMessage(m.wnd, BM_GETCHECK, 0, 0) == BST_CHECKED));
        }
        if(ctx && !m.name.IsEmpty()) {
            int n = ctx->FindProp(m.name);
            if(n >= 0) {
                CValue val;
                try {
                    if(ctx->GetPropVal(n, val)) {
                        CString s = val.Format();
                        if(s.GetLength() > 300) s = s.Left(300) + "...";
                        o.set("value", JVal::string(U(s)));
                        o.set("value_type", JVal::string(U(val.GetTypeString() ? val.GetTypeString() : "")));
                    }
                } catch(...) {
                }
            }
        }
        arr.push(o);
    }
    return arr;
}

static void Activate(const McpForm& f) {
    CMDIFrameWnd* mf = GetMainFrame();
    if(mf && mf->MDIGetActive() && mf->MDIGetActive()->m_hWnd != f.frame) {
        CWnd* w = CWnd::FromHandle(f.frame);
        if(w) mf->MDIActivate(w);
    }
}

// ---------------------------------------------------------------- highlight
// Shows the user where the agent acts:
//  frame - four thin popup windows around the target (owned by the 1C main window, no activation),
//          animated: it appears wider and closes in on the target (~0.2 s), the colour pulses between
//          two tones, at the end it fades out (layered windows). Touches nothing inside 1C, so it
//          works for any control and for whole forms, and follows the target if the form moves.
//  color - FormEx's way (AttribEx.cpp, ЦветФона): CControlID::SetBkColor + for 1C's own controls
//          (1CEDIT) the colour in the window's private data GetWindowLong(hwnd, 0)[0]. That private
//          data exists only in 1C's control classes - for "Button" and others it is NOT written
//          (FormEx itself throws there on a checkbox).
// One thread timer (30 ms, runs only while something is shown) drives all of it; it also fires
// inside modal loops. While 1C runs a long formula the frame simply stands still.
bool g_mcpHighlight = true;

#define CLEARTYPE_QUALITY_OR_DEFAULT 5  // CLEARTYPE_QUALITY
#ifndef SM_CXVIRTUALSCREEN
#define SM_XVIRTUALSCREEN 76
#define SM_YVIRTUALSCREEN 77
#define SM_CXVIRTUALSCREEN 78
#define SM_CYVIRTUALSCREEN 79
#endif
#ifndef WS_EX_NOACTIVATE
#define WS_EX_NOACTIVATE 0x08000000L
#endif
#ifndef WS_EX_LAYERED
#define WS_EX_LAYERED 0x00080000
#endif
#ifndef LWA_ALPHA
#define LWA_ALPHA 0x00000002
#endif

typedef BOOL(WINAPI* SetLayeredFn)(HWND, COLORREF, BYTE, DWORD);
static SetLayeredFn LayeredFn() {
    static SetLayeredFn fn = (SetLayeredFn)GetProcAddress(GetModuleHandleA("user32.dll"), "SetLayeredWindowAttributes");
    return fn;
}

struct HlStyle {
    COLORREF a, b;
    int thick;
};
static const HlStyle kStyles[] = {
    {RGB(255, 150, 0), RGB(225, 30, 30), 3},    // MCP_HL_ACTION: orange <-> red
    {RGB(120, 190, 255), RGB(20, 90, 220), 4},  // MCP_HL_FORM: light blue <-> blue
    {RGB(255, 210, 0), RGB(255, 120, 0), 3},    // MCP_HL_FIELD: yellow <-> orange
};

struct HlItem {
    int id;
    HWND target;
    HWND strips[4];
    int style;
    DWORD start;
    int ms;
    HWND frame;        // form frame: the colour is restored only while the form is alive
    CControlID* ctl;   // color mode
    HWND wnd;
    unsigned long oldBk;
    DWORD oldData0;
    bool data0;
    bool hasRel;       // rel: rectangle in the target's client coordinates (a toolbar button)
    RECT rel;
    bool hasAbs;       // abs: screen rectangle without a window (a menu item), drawn topmost
    RECT abs;
    HWND tip;          // callout with the agent's words next to the target (say)
};
static std::vector<HlItem> g_hl;
static UINT g_hlTimer = 0;
static int g_hlNextId = 1;

static LRESULT CALLBACK StripProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if(msg == WM_ERASEBKGND) {
        RECT r;
        GetClientRect(h, &r);
        HBRUSH b = CreateSolidBrush((COLORREF)GetWindowLong(h, GWL_USERDATA));
        FillRect((HDC)wp, &r, b);
        DeleteObject(b);
        return 1;
    }
    if(msg == WM_NCHITTEST) return HTTRANSPARENT;
    return DefWindowProc(h, msg, wp, lp);
}

static HWND Strip(HWND owner) {
    static bool reg = false;
    extern HINSTANCE g_hInstDll;
    if(!reg) {
        WNDCLASSA wc;
        memset(&wc, 0, sizeof(wc));
        wc.lpfnWndProc = StripProc;
        wc.hInstance = g_hInstDll;
        wc.lpszClassName = "1cmcpHighlight";
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        RegisterClassA(&wc);
        reg = true;
    }
    DWORD ex = WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | (LayeredFn() ? WS_EX_LAYERED : 0);
    HWND s = CreateWindowExA(ex, "1cmcpHighlight", "", WS_POPUP, 0, 0, 1, 1, owner, NULL, g_hInstDll, NULL);
    if(s && LayeredFn()) LayeredFn()(s, 0, 255, LWA_ALPHA);
    return s;
}

static COLORREF Mix(COLORREF a, COLORREF b, double f) {
    return RGB((int)(GetRValue(a) + (GetRValue(b) - GetRValue(a)) * f),
               (int)(GetGValue(a) + (GetGValue(b) - GetGValue(a)) * f),
               (int)(GetBValue(a) + (GetBValue(b) - GetBValue(a)) * f));
}

// ---- callout: a small note next to the target ("say"), text UTF-16, drawn by its own window
static std::string g_say;  // UTF-8; taken by the next highlight (McpSay)
static int g_sayPref = -1;  // side tried first for the next note (0 right, 1 left, 2 below, 3 above)
void McpSay(const std::string& utf8) { g_say = utf8; }
void McpSaySide(int side) { g_sayPref = side; }
std::string McpPendingSay() { return g_say; }

// The note is a rounded body with a tail (TIPT px) pointing at the target. The window is the body plus TIPT on
// every side; its region is the body united with the tail. side: 0 = body right of the target (tail on its
// left edge), 1 = left, 2 = below, 3 = above, 4 = no tail; tp = offset of the tail along that edge.
static const int TIPT = 10;
static void TipTail(int bw, int bh, int side, int tp, POINT* q) {
    const int T = TIPT, hw = 7;
    switch(side) {
    case 0: q[0].x = 0; q[0].y = T + tp; q[1].x = T; q[1].y = T + tp - hw; q[2].x = T; q[2].y = T + tp + hw; break;
    case 1: q[0].x = 2 * T + bw - 1; q[0].y = T + tp; q[1].x = T + bw; q[1].y = T + tp - hw; q[2].x = T + bw; q[2].y = T + tp + hw; break;
    case 2: q[0].x = T + tp; q[0].y = 0; q[1].x = T + tp - hw; q[1].y = T; q[2].x = T + tp + hw; q[2].y = T; break;
    case 4: q[0].x = q[1].x = q[2].x = T; q[0].y = q[1].y = q[2].y = T; break;  // no tail
    default: q[0].x = T + tp; q[0].y = 2 * T + bh - 1; q[1].x = T + tp - hw; q[1].y = T + bh; q[2].x = T + tp + hw; q[2].y = T + bh; break;
    }
}
static void TipShape(HWND h) {
    int bw = (int)GetProp(h, "bw"), bh = (int)GetProp(h, "bh");
    POINT q[3];
    TipTail(bw, bh, (int)GetProp(h, "side"), (int)GetProp(h, "tp"), q);
    HRGN body = CreateRoundRectRgn(TIPT, TIPT, TIPT + bw + 1, TIPT + bh + 1, 11, 11);
    if((int)GetProp(h, "side") != 4) {  // side 4: a note without a tail
        HRGN tri = CreatePolygonRgn(q, 3, ALTERNATE);
        CombineRgn(body, body, tri, RGN_OR);
        DeleteObject(tri);
    }
    SetWindowRgn(h, body, TRUE);  // the system owns the region now
}
static void TipSetSide(HWND h, int side, int tp) {
    if((int)GetProp(h, "side") == side && (int)GetProp(h, "tp") == tp && GetProp(h, "shaped")) return;
    SetProp(h, "side", (HANDLE)side);
    SetProp(h, "tp", (HANDLE)tp);
    SetProp(h, "shaped", (HANDLE)1);
    TipShape(h);
    InvalidateRect(h, NULL, TRUE);
}

static LRESULT CALLBACK TipProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if(msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        const int T = TIPT;
        int bw = (int)GetProp(h, "bw"), bh = (int)GetProp(h, "bh");
        int side = (int)GetProp(h, "side"), tp = (int)GetProp(h, "tp");
        RECT r = {T, T, T + bw, T + bh};
        HBRUSH bg = CreateSolidBrush(RGB(255, 249, 214));
        HPEN pen = CreatePen(PS_SOLID, 2, RGB(226, 120, 0));
        HGDIOBJ ob = SelectObject(dc, bg), op = SelectObject(dc, pen);
        RoundRect(dc, r.left + 1, r.top + 1, r.right, r.bottom, 10, 10);
        if(side != 4) {  // the tail: fill (hides the frame at its base), then only its two sides
            POINT q[3];
            TipTail(bw, bh, side, tp, q);
            HGDIOBJ np = SelectObject(dc, GetStockObject(NULL_PEN));
            Polygon(dc, q, 3);
            SelectObject(dc, pen);
            POINT l[3];
            l[0] = q[1];
            l[1] = q[0];
            l[2] = q[2];
            Polyline(dc, l, 3);
            SelectObject(dc, np);
        }
        SelectObject(dc, ob);
        SelectObject(dc, op);
        DeleteObject(bg);
        DeleteObject(pen);
        HFONT f = (HFONT)GetProp(h, "font");
        HGDIOBJ of = SelectObject(dc, f);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(40, 30, 0));
        InflateRect(&r, -9, -6);
        const wchar_t* t = (const wchar_t*)GetWindowLong(h, GWL_USERDATA);
        if(t) DrawTextW(dc, t, -1, &r, DT_WORDBREAK | DT_NOPREFIX);
        SelectObject(dc, of);
        EndPaint(h, &ps);
        return 0;
    }
    if(msg == WM_NCHITTEST) return HTTRANSPARENT;
    if(msg == WM_DESTROY) {
        delete[] (wchar_t*)GetWindowLong(h, GWL_USERDATA);
        HFONT f = (HFONT)RemoveProp(h, "font");
        if(f) DeleteObject(f);
        RemoveProp(h, "bw");
        RemoveProp(h, "bh");
        RemoveProp(h, "side");
        RemoveProp(h, "tp");
        RemoveProp(h, "shaped");
    }
    return DefWindowProc(h, msg, wp, lp);
}

static HWND Callout(const std::string& utf8, HWND owner) {
    static bool reg = false;
    extern HINSTANCE g_hInstDll;
    if(!reg) {
        WNDCLASSA wc;
        memset(&wc, 0, sizeof(wc));
        wc.lpfnWndProc = TipProc;
        wc.hInstance = g_hInstDll;
        wc.lpszClassName = "1cmcpCallout";
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        RegisterClassA(&wc);
        reg = true;
    }
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, NULL, 0);
    if(n <= 1) return NULL;
    wchar_t* w = new wchar_t[n];
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, w, n);
    DWORD ex = WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | (LayeredFn() ? WS_EX_LAYERED : 0);
    HWND h = CreateWindowExA(ex, "1cmcpCallout", "", WS_POPUP, 0, 0, 10, 10, owner, NULL, g_hInstDll, NULL);
    if(!h) {
        delete[] w;
        return NULL;
    }
    SetWindowLong(h, GWL_USERDATA, (LONG)w);
    HFONT f = CreateFontA(-15, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY_OR_DEFAULT, 0,
                          "Tahoma");
    SetProp(h, "font", f);
    // size by the text, at most 380 px wide
    HDC dc = GetDC(h);
    HGDIOBJ of = SelectObject(dc, f);
    RECT r = {0, 0, 380, 0};
    DrawTextW(dc, w, -1, &r, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
    SelectObject(dc, of);
    ReleaseDC(h, dc);
    int bw = r.right + 20, bh = r.bottom + 14;
    SetProp(h, "bw", (HANDLE)bw);
    SetProp(h, "bh", (HANDLE)bh);
    SetWindowPos(h, NULL, 0, 0, bw + 2 * TIPT, bh + 2 * TIPT, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    TipSetSide(h, 2, 20);
    if(LayeredFn()) LayeredFn()(h, 0, 0, LWA_ALPHA);
    return h;
}

static void HlUndo(HlItem& it) {
    if(it.tip && IsWindow(it.tip)) DestroyWindow(it.tip);
    for(int i = 0; i < 4; i++)
        if(it.strips[i] && IsWindow(it.strips[i])) DestroyWindow(it.strips[i]);
    if(it.ctl && it.frame && IsWindow(it.frame) && it.wnd && IsWindow(it.wnd)) {
        it.ctl->SetBkColor(it.oldBk);
        if(it.data0) {
            DWORD* ud = (DWORD*)GetWindowLong(it.wnd, 0);
            if(ud) ud[0] = it.oldData0;
        }
        RedrawWindow(it.wnd, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
    }
}

// A child window can be "visible" (WS_VISIBLE) and still lie outside the form: a control placed beyond the
// form's size. The visible part is the rectangle cut by the client areas of ALL its ancestors up to the
// main frame; the target counts as shown only when it fits in it entirely.
static bool FitsInAncestors(HWND start, const RECT& r) {
    RECT vis = r;
    HWND mainFrame = GetMainFrame() ? GetMainFrame()->m_hWnd : NULL;
    for(HWND w = start; w; w = GetParent(w)) {
        RECT cl;
        GetClientRect(w, &cl);
        POINT o = {0, 0};
        ClientToScreen(w, &o);
        OffsetRect(&cl, o.x, o.y);
        if(!IntersectRect(&vis, &vis, &cl)) return false;
        if(w == mainFrame) break;
    }
    return vis.left <= r.left + 2 && vis.top <= r.top + 2 && vis.right >= r.right - 2 && vis.bottom >= r.bottom - 2;
}

// the part of r (screen) that the ancestors' client areas leave in view, up to the main frame; false - none
static bool VisiblePart(HWND start, const RECT& r, RECT& vis) {
    vis = r;
    HWND mainFrame = GetMainFrame() ? GetMainFrame()->m_hWnd : NULL;
    for(HWND w = start; w; w = GetParent(w)) {
        RECT cl;
        GetClientRect(w, &cl);
        POINT o = {0, 0};
        ClientToScreen(w, &o);
        OffsetRect(&cl, o.x, o.y);
        if(!IntersectRect(&vis, &vis, &cl)) return false;
        if(w == mainFrame) break;
    }
    return true;
}

// a whole form (or the main window): its note goes under the title bar or, without a tail, into its visible part
static bool IsWholeWindow(const HlItem& it) { return !it.hasAbs && !it.hasRel && it.style == MCP_HL_FORM; }

// is a control of a form really in view
bool McpInView(HWND wnd) {
    if(!wnd || !IsWindow(wnd) || !IsWindowVisible(wnd)) return false;
    RECT r;
    GetWindowRect(wnd, &r);
    return FitsInAncestors(GetParent(wnd), r);
}

// The visible part of the title bar of a top-level-like window (a form), or false when it is not in view: no
// caption, maximized (the MDI title merges with the main window), minimized, pushed under the toolbars / off the
// work area (cut by the ancestors' client areas and the monitor), too narrow, or covered by another window.
static bool TitleVisible(HWND w, const RECT& scr, RECT& vis) {
    if(!w || !IsWindow(w)) return false;
    LONG st = GetWindowLong(w, GWL_STYLE), ex = GetWindowLong(w, GWL_EXSTYLE);
    if((st & WS_CAPTION) != WS_CAPTION || IsZoomed(w) || IsIconic(w)) return false;
    bool thick = (st & WS_THICKFRAME) != 0;
    int fx = GetSystemMetrics(thick ? SM_CXSIZEFRAME : SM_CXFIXEDFRAME);
    int fy = GetSystemMetrics(thick ? SM_CYSIZEFRAME : SM_CYFIXEDFRAME);
    int ch = GetSystemMetrics((ex & WS_EX_TOOLWINDOW) ? SM_CYSMCAPTION : SM_CYCAPTION);
    RECT wr;
    GetWindowRect(w, &wr);
    RECT t = {wr.left + fx, wr.top + fy, wr.right - fx, wr.top + fy + ch};
    if(st & WS_SYSMENU) {  // the tail points at the text of the title, not at the icon or the min/max/close buttons
        bool tool = (ex & WS_EX_TOOLWINDOW) != 0;
        int bwid = GetSystemMetrics(tool ? SM_CXSMSIZE : SM_CXSIZE);
        int nb = tool ? 1 : 1 + (((st & WS_MINIMIZEBOX) || (st & WS_MAXIMIZEBOX)) ? 2 : 0);
        t.right -= nb * bwid + 6;
        if(!tool) t.left += GetSystemMetrics(SM_CXSMICON) + 6;
    }
    if(t.right <= t.left || ch <= 0) return false;
    vis = t;
    HWND mainFrame = GetMainFrame() ? GetMainFrame()->m_hWnd : NULL;
    for(HWND a = GetParent(w); a; a = GetParent(a)) {
        RECT cl;
        GetClientRect(a, &cl);
        POINT o = {0, 0};
        ClientToScreen(a, &o);
        OffsetRect(&cl, o.x, o.y);
        if(!IntersectRect(&vis, &vis, &cl)) return false;
        if(a == mainFrame) break;
    }
    if(!IntersectRect(&vis, &vis, &scr)) return false;
    if(vis.top > t.top || vis.bottom < t.bottom || vis.right - vis.left < 80) return false;
    return true;
}

// The note under the title bar, its tail pointing into the visible part of the title. bx, by = the body's corner.
static bool PlaceUnderTitle(HWND w, const RECT& scr, int bw, int bh, int& bx, int& by, int& tp) {
    const int T = TIPT;
    RECT vis;
    if(!TitleVisible(w, scr, vis)) return false;
    int my = (vis.top + vis.bottom) / 2;
    for(int c = 0; c < 2; c++) {
        int want = c == 0 ? vis.right - 30 : (vis.left + vis.right) / 2;  // right part first, then the middle
        want = max((int)vis.left + 12, min(want, (int)vis.right - 12));
        int x0 = max((int)scr.left + T, min(want + 20 - bw, (int)scr.right - bw - T));
        int p = max(10, min(want - x0, bw - 10));
        int tipx = x0 + p;
        if(tipx < vis.left + 12 || tipx > vis.right - 12) continue;
        int y0 = vis.bottom + 2 + T;
        if(y0 - T < scr.top || y0 + bh + T > scr.bottom || x0 - T < scr.left || x0 + bw + T > scr.right) continue;
        POINT pt = {tipx, my};
        HWND hit = WindowFromPoint(pt);
        if(hit != w && !(hit && IsChild(w, hit))) continue;
        bx = x0;
        by = y0;
        tp = p;
        return true;
    }
    return false;
}

// Where the note goes: beside the target (right, below, left, above), inside the screen and clear of the notes
// of the earlier highlights; the tail then points at the target. x, y = the window's corner.
static void PlaceTip(HlItem& it, const RECT& tg, int& x, int& y) {
    const int T = TIPT;
    int bw = (int)GetProp(it.tip, "bw"), bh = (int)GetProp(it.tip, "bh");
    RECT scr = {GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN), 0, 0};
    scr.right = scr.left + GetSystemMetrics(SM_CXVIRTUALSCREEN);
    scr.bottom = scr.top + GetSystemMetrics(SM_CYVIRTUALSCREEN);
    RECT occ[16];
    int no = 0;
    for(size_t k = 0; k < g_hl.size() && no < 16; k++) {
        HlItem& o = g_hl[k];
        if(o.id >= it.id || !o.tip || !IsWindow(o.tip) || !IsWindowVisible(o.tip)) continue;
        GetWindowRect(o.tip, &occ[no]);
        InflateRect(&occ[no], -T + 4, -T + 4);
        no++;
    }
    int cx = (tg.left + tg.right) / 2, cy = (tg.top + tg.bottom) / 2;
    int order[4] = {0, 2, 1, 3};
    int pref = (int)GetProp(it.tip, "pref") - 1;
    if(pref >= 0 && pref < 4) {  // the preferred side first, the others in the usual order
        int o2[4] = {pref, 0, 0, 0}, m = 1;
        for(int q = 0; q < 4; q++) if(order[q] != pref) o2[m++] = order[q];
        memcpy(order, o2, sizeof(order));
    }
    // inside the monitor of the target, not the whole virtual screen: a note must not go to the next monitor
    {  // VC6 headers have no multimonitor API: by name from user32 (Windows 98/2000+)
        typedef HANDLE(WINAPI * FromRectFn)(LPCRECT, DWORD);
        typedef BOOL(WINAPI * InfoFn)(HANDLE, void*);
        struct MonInfo { DWORD cbSize; RECT rcMonitor, rcWork; DWORD dwFlags; };
        HMODULE u = GetModuleHandleA("user32.dll");
        FromRectFn fr = (FromRectFn)GetProcAddress(u, "MonitorFromRect");
        InfoFn gi = (InfoFn)GetProcAddress(u, "GetMonitorInfoA");
        HANDLE mon = fr ? fr(&tg, 2 /* MONITOR_DEFAULTTONEAREST */) : NULL;
        MonInfo mi;
        mi.cbSize = sizeof(mi);
        if(mon && gi && gi(mon, &mi)) scr = mi.rcWork;
    }
    int best = -1, bx = 0, by = 0, fit = -1, fx = 0, fy = 0;
    if(IsWholeWindow(it) ||
       ((tg.right - tg.left) * 2 > scr.right - scr.left && (tg.bottom - tg.top) * 2 > scr.bottom - scr.top)) {
        // a big target (a whole window): beside it is off the window or the screen. Under its title bar, the tail
        // at the title; if the title is not in view - inside, top right, without a tail
        int ttp = 0;
        if(!it.hasAbs && !it.hasRel && PlaceUnderTitle(it.target, scr, bw, bh, bx, by, ttp)) {
            TipSetSide(it.tip, 2, ttp);
            x = bx - T;
            y = by - T;
            return;
        }
        best = 4;  // tg: for a whole window - its visible part (HlStep)
        bx = max((int)tg.left + T, (int)tg.right - bw - 40);
        by = max((int)scr.top, (int)tg.top) + (IsWholeWindow(it) ? 30 : 70);
        if(bx + bw > scr.right - T) bx = scr.right - bw - T;
        if(bx < scr.left + T) bx = scr.left + T;
        if(by + bh > scr.bottom - T) by = scr.bottom - bh - T;
        TipSetSide(it.tip, best, 0);
        x = bx - T;
        y = by - T;
        return;
    }
    for(int n = 0; n < 4 && best < 0; n++) {
        int s = order[n], px, py;
        if(s == 0) { px = tg.right + 2 + T; py = cy - bh / 2; }
        else if(s == 1) { px = tg.left - 2 - T - bw; py = cy - bh / 2; }
        else if(s == 2) { px = cx - bw / 2; py = tg.bottom + 2 + T; }
        else { px = cx - bw / 2; py = tg.top - 2 - T - bh; }
        if(s < 2) {
            if(px < scr.left + T || px + bw > scr.right - T) continue;
            py = max((int)scr.top + T, min(py, (int)scr.bottom - bh - T));
        } else {
            if(py < scr.top + T || py + bh > scr.bottom - T) continue;
            px = max((int)scr.left + T, min(px, (int)scr.right - bw - T));
        }
        RECT b = {px, py, px + bw, py + bh}, t;
        bool hit = false;
        for(int k = 0; k < no; k++)
            if(IntersectRect(&t, &b, &occ[k])) hit = true;
        if(!hit) { best = s; bx = px; by = py; }
        else if(fit < 0) { fit = s; fx = px; fy = py; }
    }
    if(best < 0 && fit >= 0) { best = fit; bx = fx; by = fy; }
    if(best < 0) {  // nowhere beside it: below, kept on the screen
        best = 2;
        bx = max((int)scr.left + T, min(cx - bw / 2, (int)scr.right - bw - T));
        by = max((int)scr.top + T, min((int)tg.bottom + 2 + T, (int)scr.bottom - bh - T));
    }
    int tp = best < 2 ? max(10, min(cy - by, bh - 10)) : max(10, min(cx - bx, bw - 10));
    TipSetSide(it.tip, best, tp);
    x = bx - T;
    y = by - T;
}

// one frame of the animation; false = finished
static bool HlStep(HlItem& it, DWORD now) {
    int t = (int)(now - it.start);
    if(t >= it.ms || (!it.hasAbs && (!it.target || !IsWindow(it.target)))) return false;
    if(!it.strips[0] && !it.tip) return true;  // colour only
    const HlStyle& st = kStyles[it.style];
    if(!it.hasAbs && !IsWindowVisible(it.target)) {
        for(int i = 0; i < 4; i++) ShowWindow(it.strips[i], SW_HIDE);
        if(it.tip) ShowWindow(it.tip, SW_HIDE);
        return true;
    }
    // close in: 12 px wider at the start, on the target after 200 ms (ease-out)
    double k = t < 200 ? 1.0 - t / 200.0 : 0.0;
    int grow = (int)(12 * k * k);
    // pulse: a -> b -> a every 900 ms
    double f = (1.0 - cos(t * 2.0 * 3.14159265 / 900.0)) / 2.0;
    COLORREF col = Mix(st.a, st.b, f);
    // fade out during the last 300 ms
    int left = it.ms - t;
    BYTE alpha = (BYTE)(left < 300 ? 255 * left / 300 : 255);
    RECT r;
    if(it.hasAbs)
        r = it.abs;
    else if(it.hasRel) {
        POINT o = {0, 0};
        ClientToScreen(it.target, &o);
        r = it.rel;
        OffsetRect(&r, o.x, o.y);
    } else
        GetWindowRect(it.target, &r);
    if(!it.hasAbs && !FitsInAncestors(it.hasRel ? it.target : GetParent(it.target), r)) {
        // outside the visible part of the form: neither frame nor note (it would float over other windows).
        // A whole window partly in view (pushed under the toolbars, aside, below the MDI area): no frame, but
        // the note stays - under the title bar if that is in view, else without a tail in the visible part
        for(int i = 0; i < 4; i++) ShowWindow(it.strips[i], SW_HIDE);
        RECT vp;
        if(it.tip && IsWholeWindow(it) && VisiblePart(GetParent(it.target), r, vp) && vp.right - vp.left >= 60 &&
           vp.bottom - vp.top >= 30) {
            int x, y;
            PlaceTip(it, vp, x, y);
            BYTE ta = (BYTE)(t < 250 ? 255 * t / 250 : alpha);
            if(LayeredFn()) LayeredFn()(it.tip, 0, ta, LWA_ALPHA);
            SetWindowPos(it.tip, HWND_TOP, x, y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        } else if(it.tip)
            ShowWindow(it.tip, SW_HIDE);
        return true;
    }
    int d = st.thick + 1 + grow;
    InflateRect(&r, d, d);
    int w = r.right - r.left, h = r.bottom - r.top, th = st.thick;
    int pos[4][4] = {{r.left, r.top, w, th}, {r.left, r.bottom - th, w, th}, {r.left, r.top, th, h},
                     {r.right - th, r.top, th, h}};
    if(it.tip) {
        int x, y;
        PlaceTip(it, r, x, y);
        BYTE ta = (BYTE)(t < 250 ? 255 * t / 250 : alpha);  // fades in, then with the frame
        if(LayeredFn()) LayeredFn()(it.tip, 0, ta, LWA_ALPHA);
        SetWindowPos(it.tip, it.hasAbs ? HWND_TOPMOST : HWND_TOP, x, y, 0, 0,
                     SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
    for(int i = 0; i < 4; i++) {
        HWND s = it.strips[i];
        if(!s) break;  // a note without a frame
        SetWindowLong(s, GWL_USERDATA, (LONG)col);
        if(LayeredFn()) LayeredFn()(s, 0, alpha, LWA_ALPHA);
        SetWindowPos(s, it.hasAbs ? HWND_TOPMOST : HWND_TOP, pos[i][0], pos[i][1], pos[i][2], pos[i][3],
                     SWP_NOACTIVATE | SWP_SHOWWINDOW);
        InvalidateRect(s, NULL, TRUE);
        UpdateWindow(s);
    }
    return true;
}

static VOID CALLBACK HlTimer(HWND, UINT, UINT, DWORD) {
    DWORD now = GetTickCount();
    for(size_t i = 0; i < g_hl.size();) {
        if(HlStep(g_hl[i], now))
            i++;
        else {
            HlUndo(g_hl[i]);
            g_hl.erase(g_hl.begin() + i);
        }
    }
    if(g_hl.empty() && g_hlTimer) {
        KillTimer(NULL, g_hlTimer);
        g_hlTimer = 0;
    }
}

// the main thread waits (e.g. before the agent's code ends the session) but the frame and the note must keep drawing:
// step the highlights ourselves and let only the 1cmcp windows paint - no 1C messages, no other task meanwhile
static BOOL CALLBACK HlPumpOwn(HWND h, LPARAM) {
    char cls[32] = "";
    GetClassNameA(h, cls, sizeof(cls));
    if(!strcmp(cls, "1cmcpCallout") || !strcmp(cls, "1cmcpHighlight")) {
        MSG m;
        while(PeekMessageA(&m, h, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageA(&m); }
    }
    return TRUE;
}
void McpHighlightWait(int ms) {
    DWORD t0 = GetTickCount();
    while((int)(GetTickCount() - t0) < ms) {
        if(!g_hl.empty()) HlTimer(NULL, 0, 0, GetTickCount());
        EnumThreadWindows(GetCurrentThreadId(), HlPumpOwn, 0);
        Sleep(30);
    }
}

static int HlAdd(HlItem& it, int ms) {
    if(!g_say.empty()) {
        CMDIFrameWnd* mf = GetMainFrame();
        it.tip = Callout(g_say, it.hasAbs ? NULL : (mf ? mf->m_hWnd : NULL));
        if(it.tip && g_sayPref >= 0) SetProp(it.tip, "pref", (HANDLE)(g_sayPref + 1));
        g_sayPref = -1;
        g_say.erase();
        if(ms < 4000) ms = 4000;  // time to read
    }
    {  // where the frame goes (screen): a spot flies there from the badge, the eye follows it
        RECT to;
        bool ok = false;
        if(it.hasAbs) to = it.abs, ok = true;
        else if(it.target && IsWindow(it.target)) {
            if(it.hasRel) {
                to = it.rel;
                MapWindowPoints(it.target, NULL, (POINT*)&to, 2);
            } else
                GetWindowRect(it.target, &to);
            ok = true;
        }
        if(ok && (it.strips[0] || it.ctl)) McpFlyFromBadge(to);  // not for a note without a frame
    }
    it.id = g_hlNextId++;
    it.start = GetTickCount();
    it.ms = ms < 400 ? 400 : ms;
    g_hl.push_back(it);
    HlStep(g_hl.back(), it.start);  // first frame right away, before 1C gets busy
    if(!g_hlTimer) g_hlTimer = SetTimer(NULL, 0, 30, HlTimer);
    return it.id;
}

int McpFlash(HWND target, int style, int ms) {
    if(!g_mcpHighlight || !target || !IsWindow(target) || !IsWindowVisible(target)) return 0;
    CMDIFrameWnd* mf = GetMainFrame();
    HWND owner = mf ? mf->m_hWnd : NULL;
    HlItem it;
    memset(&it, 0, sizeof(it));
    it.target = target;
    it.style = style;
    for(int i = 0; i < 4; i++) it.strips[i] = Strip(owner);
    return HlAdd(it, ms);
}

// the agent's words at a window without a frame around it; nothing when there are no words
int McpNote(HWND target, int ms) {
    if(g_say.empty() || !target || !IsWindow(target) || !IsWindowVisible(target)) return 0;
    HlItem it;
    memset(&it, 0, sizeof(it));
    it.target = target;
    it.style = MCP_HL_FORM;
    return HlAdd(it, ms);
}

// A frame around a whole form only says "the agent works here": once per form, at the first action in it.
// Later actions show just their words (say); fields, buttons and tabs have frames of their own.
int McpFlashForm(HWND frame, int ms) {
    static std::vector<HWND> shown;
    for(size_t i = 0; i < shown.size();) {  // a closed form: its handle may be given to a new window
        if(!IsWindow(shown[i])) {
            shown.erase(shown.begin() + i);
            continue;
        }
        if(shown[i] == frame) return g_mcpHighlight ? McpNote(frame, ms) : 0;
        i++;
    }
    int id = McpFlash(frame, MCP_HL_FORM, ms);
    if(id) shown.push_back(frame);
    return id;
}

// a rectangle inside a window (client coordinates) - follows the window
int McpFlashRect(HWND target, const RECT& rel, int style, int ms) {
    if(!g_mcpHighlight || !target || !IsWindow(target) || !IsWindowVisible(target)) return 0;
    CMDIFrameWnd* mf = GetMainFrame();
    HlItem it;
    memset(&it, 0, sizeof(it));
    it.target = target;
    it.style = style;
    it.hasRel = true;
    it.rel = rel;
    for(int i = 0; i < 4; i++) it.strips[i] = Strip(mf ? mf->m_hWnd : NULL);
    return HlAdd(it, ms);
}

// a screen rectangle, above everything (an open menu is a topmost popup)
int McpFlashScreen(const RECT& abs, int style, int ms) {
    if(!g_mcpHighlight) return 0;
    HlItem it;
    memset(&it, 0, sizeof(it));
    it.style = style;
    it.hasAbs = true;
    it.abs = abs;
    for(int i = 0; i < 4; i++) it.strips[i] = Strip(NULL);
    return HlAdd(it, ms);
}

void McpFlashRestart(int id) {
    for(size_t i = 0; i < g_hl.size(); i++)
        if(g_hl[i].id == id) g_hl[i].start = GetTickCount() - 200;  // keep the frame on target, no close-in
}

static bool HlColor(const McpForm& f, const McpCtrl& m, COLORREF col, int ms) {
    if(!m.ctl || !m.wnd) return false;
    // the control is already coloured by an earlier call: its saved colour is the original one -
    // a second item would save the yellow as "old" and bring it back at the end
    for(size_t i = 0; i < g_hl.size(); i++) {
        if(g_hl[i].ctl == m.ctl && g_hl[i].wnd == m.wnd) {
            g_hl[i].start = GetTickCount();
            g_hl[i].ms = ms < 400 ? 400 : ms;
            return true;
        }
    }
    HlItem it;
    memset(&it, 0, sizeof(it));
    it.target = m.wnd;
    it.frame = f.frame;
    it.ctl = m.ctl;
    it.wnd = m.wnd;
    it.oldBk = m.ctl->GetBkColor();
    m.ctl->SetBkColor(col);
    if(m.cls == "1CEDIT") {  // FormEx: 1C's own control keeps its colours in the private data
        DWORD* ud = (DWORD*)GetWindowLong(m.wnd, 0);
        if(ud) {
            it.data0 = true;
            it.oldData0 = ud[0];
            ud[0] = col;
        }
    }
    RedrawWindow(m.wnd, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
    std::string keep = g_say;  // the callout goes with the frame, not with the colour
    g_say.erase();
    HlAdd(it, ms);
    g_say = keep;
    return true;
}

static const McpCtrl* FindControl(const std::vector<McpCtrl>& v, const std::string& button) {
    CString want = Fold(Utf8ToCp1251(button).c_str());
    UINT wantId = (UINT)atoi(button.c_str());
    const McpCtrl* hit = NULL;
    CString wantNoColon = want;
    wantNoColon.TrimRight();
    wantNoColon.TrimRight(":");
    // the caption beside a field (label) leads to the field itself, not to the caption: the user named the field
    for(int pass = 0; pass < 6 && !hit; pass++) {
        for(size_t i = 0; i < v.size() && !hit; i++) {
            const McpCtrl& m = v[i];
            if(pass == 0 && wantId && m.id == wantId) hit = &m;
            if(pass == 1 && !m.name.IsEmpty() && Fold(m.name) == want) hit = &m;
            if(pass == 2 && !m.label.IsEmpty() && Fold(m.label) == wantNoColon) hit = &m;
            if(pass == 3 && !m.title.IsEmpty() && Fold(m.title) == want) hit = &m;
            if(pass == 4 && want.GetLength() >= 4 && !m.label.IsEmpty() && Fold(m.label).Find(wantNoColon) >= 0) hit = &m;
            if(pass == 5 && want.GetLength() >= 4 && !m.title.IsEmpty() && Fold(m.title).Find(want) >= 0) hit = &m;  // a part of the caption
        }
    }
    return hit;
}

// ---------------------------------------------------------------- tabs of a form
bool (*g_mcpFormTabs)(const McpForm& f, std::vector<McpTab>& tabs) = NULL;

static CString TabText(HWND tab, int i) {
    char buf[256];
    buf[0] = 0;
    TCITEMA it;
    memset(&it, 0, sizeof(it));
    it.mask = TCIF_TEXT;
    it.pszText = buf;
    it.cchTextMax = sizeof(buf);
    SendMessage(tab, TCM_GETITEMA, i, (LPARAM)&it);
    return buf;
}

struct TabFind {
    const std::vector<McpTab>* tabs;
    HWND found;
};
// the tab control of Форма.Закладки: same number of items and the same captions
static BOOL CALLBACK FindTabs(HWND h, LPARAM lp) {
    TabFind* tf = (TabFind*)lp;
    if(ClassOf(h) != "SysTabControl32") return TRUE;
    int n = (int)SendMessage(h, TCM_GETITEMCOUNT, 0, 0);
    if(n != (int)tf->tabs->size()) return TRUE;
    for(int i = 0; i < n; i++)
        if(Fold(TabText(h, i)) != Fold((*tf->tabs)[i].caption)) return TRUE;
    tf->found = h;
    return FALSE;
}

static bool FormTabs(const McpForm& f, std::vector<McpTab>& tabs, HWND& tab, std::string& err) {
    tab = NULL;
    if(!g_mcpFormTabs || !g_mcpFormTabs(f, tabs) || tabs.empty()) {
        err = Cp1251ToUtf8("у формы нет закладок (Форма.Закладки пуст)");
        return false;
    }
    TabFind tf = {&tabs, NULL};
    EnumChildWindows(f.frame, FindTabs, (LPARAM)&tf);
    tab = tf.found;
    if(!tab) {
        err = Cp1251ToUtf8("не найдено окно закладок формы");
        return false;
    }
    return true;
}

// the tab whose value (layer list of ПриВыбореЗакладки) names this layer
static int TabOfLayer(const std::vector<McpTab>& tabs, const CString& layer) {
    CString want = Fold(layer);
    for(size_t i = 0; i < tabs.size(); i++) {
        CString v = tabs[i].value;
        while(!v.IsEmpty()) {
            int c = v.Find(',');
            CString one = c < 0 ? v : v.Left(c);
            v = c < 0 ? CString("") : v.Mid(c + 1);
            one.TrimLeft();
            one.TrimRight();
            if(Fold(one) == want) return (int)i;
        }
    }
    for(size_t j = 0; j < tabs.size(); j++)  // forms that name the layers by the captions
        if(Fold(tabs[j].caption) == want) return (int)j;
    return -1;
}

static bool SelectTabIdx(const McpForm& f, HWND tab, const std::vector<McpTab>& tabs, int idx, JVal& info,
                         std::string& err, bool noteOnTab) {
    info.set("number", JVal::number(idx + 1));
    info.set("caption", JVal::string(U(tabs[idx].caption)));
    info.set("value", JVal::string(U(tabs[idx].value)));
    if((int)SendMessage(tab, TCM_GETCURSEL, 0, 0) == idx) {
        info.set("already", JVal::boolean(true));
        return true;
    }
    if(!IsWindowVisible(tab) || !IsWindowEnabled(tab)) {
        err = Cp1251ToUtf8("закладки формы сейчас скрыты или недоступны");
        return false;
    }
    Activate(f);
    RECT r;
    int hl = 0;
    if(SendMessage(tab, TCM_GETITEMRECT, idx, (LPARAM)&r)) {  // the label: like a button press
        std::string keep = g_say;  // the agent's note goes with the control, not with the tab label
        if(!noteOnTab) g_say.erase();
        hl = McpFlashRect(tab, r, MCP_HL_ACTION, 1800);
        if(!noteOnTab) g_say = keep;
        // the user's mouse stays where it is: the frame shows the tab, TCM_SETCURFOCUS switches it
        McpHighlightWait(450);  // the frame closes in on the label before the switch
    }
    // without TCS_BUTTONS this also selects the tab and notifies the form (TCN_SELCHANGING/TCN_SELCHANGE):
    // 1C runs ПриВыбореЗакладки as for a click
    SendMessage(tab, TCM_SETCURFOCUS, idx, 0);
    if(hl) McpFlashRestart(hl);
    if((int)SendMessage(tab, TCM_GETCURSEL, 0, 0) != idx) {
        err = Cp1251ToUtf8("форма не переключила закладку");
        return false;
    }
    return true;
}

static bool SelectTabForLayer(const McpForm& f, const CString& layer, JVal& info, std::string& err) {
    std::vector<McpTab> tabs;
    HWND tab;
    if(!FormTabs(f, tabs, tab, err)) return false;
    int idx = TabOfLayer(tabs, layer);
    if(idx < 0) {
        err = Cp1251ToUtf8("нет закладки для слоя \"") + U(layer) + "\"";
        return false;
    }
    return SelectTabIdx(f, tab, tabs, idx, info, err, false);
}

bool McpSelectTab(const McpForm& f, const std::string& want, JVal& info, std::string& err) {
    std::vector<McpTab> tabs;
    HWND tab;
    if(!FormTabs(f, tabs, tab, err)) return false;
    JVal all = JVal::array();
    for(size_t k = 0; k < tabs.size(); k++) all.push(JVal::string(U(tabs[k].caption)));
    info.set("tabs", all);
    CString w = Fold(Utf8ToCp1251(want).c_str());
    int idx = -1;
    for(size_t i = 0; i < tabs.size() && idx < 0; i++)
        if(Fold(tabs[i].caption) == w) idx = (int)i;
    if(idx < 0) idx = TabOfLayer(tabs, Utf8ToCp1251(want).c_str());
    if(idx < 0) {
        int n = atoi(want.c_str());
        if(n >= 1 && n <= (int)tabs.size()) idx = n - 1;
    }
    if(idx < 0) {
        err = Cp1251ToUtf8("нет закладки \"") + want + Cp1251ToUtf8("\" (см. tabs)");
        return false;
    }
    return SelectTabIdx(f, tab, tabs, idx, info, err, true);
}

// ---- the current row of a list form (a catalog list, a journal): the grid is the window class "browse". It has no
// API for rows here, so the row is found by what the user sees: the current cell is painted in the system highlight
// colour, the band of that colour is the row (full grid width).
static BOOL CALLBACK BrowseEnum(HWND h, LPARAM lp) {
    char cls[32];
    GetClassNameA(h, cls, sizeof(cls));
    if(_stricmp(cls, "browse") != 0 || !IsWindowVisible(h)) return TRUE;
    HWND* best = (HWND*)lp;
    RECT a, b;
    GetWindowRect(h, &a);
    if(*best) GetWindowRect(*best, &b);
    if(!*best || (a.right - a.left) * (a.bottom - a.top) > (b.right - b.left) * (b.bottom - b.top)) *best = h;
    return TRUE;
}

static HWND FindBrowse(HWND frame) {
    HWND best = NULL;
    EnumChildWindows(frame, BrowseEnum, (LPARAM)&best);
    return best;
}

// a colour of the screen against the system one: a session over RDP with 15/16-bit colour rounds every channel
// (the row of the list was not found on a server base while it was found locally)
static bool NearColor(COLORREF a, COLORREF b) {
    if(a == CLR_INVALID) return false;
    return abs((int)GetRValue(a) - (int)GetRValue(b)) <= 12 && abs((int)GetGValue(a) - (int)GetGValue(b)) <= 12 &&
           abs((int)GetBValue(a) - (int)GetBValue(b)) <= 12;
}

// rel = the row in the grid's client coordinates. The grid is copied once into memory (GetPixel per pixel took
// minutes on a list with no selected row).
static bool CurrentRowRect(HWND br, RECT& rel) {
    RECT c;
    GetClientRect(br, &c);
    int w = c.right, h = c.bottom;
    if(w <= 0 || h <= 0) return false;
    HDC dc = GetDC(br);
    if(!dc) return false;
    HDC mem = CreateCompatibleDC(dc);
    BITMAPINFO bi;
    memset(&bi, 0, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;  // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = NULL;
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    bool ok = false;
    int first = -1, last = -1;
    if(bmp && bits) {
        HGDIOBJ old = SelectObject(mem, bmp);
        BitBlt(mem, 0, 0, w, h, dc, 0, 0, SRCCOPY);
        GdiFlush();
        COLORREF hi = GetSysColor(COLOR_HIGHLIGHT);
        const DWORD* px = (const DWORD*)bits;
        for(int y = 0; y < h; y++) {
            int n = 0;
            for(int x = 2; x < w; x += 3) {
                DWORD v = px[y * w + x];  // 0x00RRGGBB
                if(NearColor(RGB((v >> 16) & 255, (v >> 8) & 255, v & 255), hi)) n++;
            }
            if(n >= 4) {
                if(first < 0) first = y;
                last = y;
            } else if(first >= 0)
                break;
        }
        SelectObject(mem, old);
        ok = first >= 0;
    }
    if(bmp) DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(br, dc);
    if(!ok) return false;
    rel.left = 0;
    rel.right = c.right;
    rel.top = max(0, first - 1);
    rel.bottom = min((int)c.bottom, last + 2);
    return true;
}

bool McpHighlight(const McpForm& f, const std::string& control, const std::string& mode, int ms, JVal& info,
                  std::string& err) {
    // an explicit request shows even with the setting off
    bool saved = g_mcpHighlight;
    g_mcpHighlight = true;
    if(control.empty()) {  // the whole form
        McpFlash(f.frame, MCP_HL_FORM, ms);
        g_mcpHighlight = saved;
        info.set("target", JVal::string("form"));
        return true;
    }
    {   // "row" / "строка": the current row of the list of this form
        CString want = Fold(Utf8ToCp1251(control).c_str());
        if(want == Fold("row") || want == Fold("current row") || want == Fold("строка") || want == Fold("текущая строка")) {
            HWND br = FindBrowse(f.frame);
            RECT rel;
            bool got = br && CurrentRowRect(br, rel);
            if(br && !got) {  // a list just opened may not be painted yet, or its form is not active (no selection colour)
                HWND mdi = GetParent(f.frame);
                if(mdi) SendMessage(mdi, WM_MDIACTIVATE, (WPARAM)f.frame, 0);
                SetFocus(br);
                UpdateWindow(br);
                for(int i = 0; i < 5 && !got; i++) {
                    Sleep(100);
                    UpdateWindow(br);
                    got = CurrentRowRect(br, rel);
                }
            }
            if(!got) {
                g_mcpHighlight = saved;
                err = Cp1251ToUtf8("на форме нет списка с текущей строкой (или строка не видна)");
                return false;
            }
            McpFlashRect(br, rel, MCP_HL_FIELD, ms);
            g_mcpHighlight = saved;
            info.set("target", JVal::string("row"));
            return true;
        }
    }
    std::vector<McpCtrl> v;
    Controls(f, v);
    const McpCtrl* hit = FindControl(v, control);
    if(!hit || !hit->wnd) {
        g_mcpHighlight = saved;
        err = Cp1251ToUtf8("на форме нет элемента \"") + control + Cp1251ToUtf8("\" (см. form_controls)");
        return false;
    }
    info.set("id", JVal::number(hit->id));
    info.set("class", JVal::string(U(hit->cls)));
    if(!hit->layer.IsEmpty()) {  // the tab of the control's layer must be the selected one, like after a user's click
        // (also when the control is already visible: code may have switched the layer without the tab label)
        JVal ti = JVal::object();
        std::string te;
        bool hidden = !IsWindowVisible(hit->wnd);
        if(SelectTabForLayer(f, hit->layer, ti, te)) {
            if(!ti.get("already").asBool()) {
                info.set("tab", ti);
                McpHighlightWait(700);  // the frame on the tab label, then the control
            }
        } else if(hidden)
            info.set("tab_error", JVal::string(te));
    }
    if(!McpInView(hit->wnd)) {
        g_mcpHighlight = saved;
        err = Cp1251ToUtf8("элемент находится за пределами видимой части формы (или скрыт) - подсветка не показана");
        return false;
    }
    // input fields (1CEDIT): FormEx-style fill + frame, unless mode=frame; the colour is not visible on a
    // standard Button/checkbox (and its private data must not be written) - those get the frame only
    bool field = hit->cls == "1CEDIT";
    if(field && mode != "frame") {
        HlColor(f, *hit, RGB(255, 225, 90), ms);
        McpFlash(hit->wnd, MCP_HL_FIELD, ms);
        info.set("mode", JVal::string("color+frame"));
    } else {
        if(mode == "color")
            info.set("note", JVal::string(Cp1251ToUtf8("цвет виден только у полей ввода, показана рамка")));
        McpFlash(hit->wnd, field ? MCP_HL_FIELD : MCP_HL_ACTION, ms);
        info.set("mode", JVal::string("frame"));
    }
    g_mcpHighlight = saved;
    return true;
}

// a form control by identifier/title/id: its identifier (for code) and window class
bool McpFindField(const McpForm& f, const std::string& name, std::string& codeName, std::string& cls) {
    std::vector<McpCtrl> v;
    Controls(f, v);
    const McpCtrl* hit = FindControl(v, name);
    if(!hit || hit->name.IsEmpty()) return false;
    codeName = (LPCSTR)hit->name;
    cls = (LPCSTR)hit->cls;
    return true;
}

bool McpPressButton(const McpForm& f, const std::string& button, std::string& err, JVal& info) {
    std::vector<McpCtrl> v;
    Controls(f, v);
    if(v.empty()) {
        err = Cp1251ToUtf8("у этой формы нет элементов диалога 1С (таблица/текст?)");
        return false;
    }
    CString want = Fold(Utf8ToCp1251(button).c_str());
    UINT wantId = (UINT)atoi(button.c_str());
    const McpCtrl* hit = NULL;
    for(int pass = 0; pass < 3 && !hit; pass++) {
        for(size_t i = 0; i < v.size() && !hit; i++) {
            const McpCtrl& m = v[i];
            if(pass == 0 && wantId && m.id == wantId) hit = &m;
            if(pass == 1 && !m.name.IsEmpty() && Fold(m.name) == want) hit = &m;
            if(pass == 2 && !m.title.IsEmpty() && Fold(m.title) == want) hit = &m;
        }
    }
    if(!hit) {
        err = Cp1251ToUtf8("на форме нет элемента \"") + button +
              Cp1251ToUtf8("\" (ищется по id, идентификатору и надписи, см. form_controls)");
        return false;
    }
    info.set("id", JVal::number(hit->id));
    if(!hit->name.IsEmpty()) info.set("name", JVal::string(U(hit->name)));
    if(!hit->title.IsEmpty()) info.set("title", JVal::string(U(hit->title)));
    if(!hit->formula.IsEmpty()) info.set("formula", JVal::string(U(hit->formula)));
    bool afx = hit->wnd && hit->cls.Left(4) == "Afx:";
    if(!hit->wnd || (hit->cls != "Button" && !afx)) {
        err = Cp1251ToUtf8("элемент не кнопка и не флажок: нажимать можно только их");
        return false;
    }
    if(!IsWindowVisible(hit->wnd) || !IsWindowEnabled(hit->wnd)) {
        err = Cp1251ToUtf8("кнопка сейчас скрыта или недоступна (пользователь тоже не смог бы её нажать)");
        return false;
    }
    Activate(f);
    // the frame closes in on the button first, stands still while 1C runs the formula, then pulses
    int hl = McpFlash(hit->wnd, MCP_HL_ACTION, 1800);
    // BM_CLICK = mouse down/up on the button: 1C sees a real click (a checkbox toggles too)
    // and runs the formula right here, inside this call
    {   // the cursor goes onto the button like a user's: menus/lists that 1C shows "at the mouse" appear here,
        // not where the user's cursor happened to be (e.g. in the AI window)
        RECT br;
        if(GetWindowRect(hit->wnd, &br)) SetCursorPos((br.left + br.right) / 2, (br.top + br.bottom) / 2);
    }
    if(afx)  // not a Windows button: notify the dialog the way a button does, 1C runs the formula
        SendMessage(GetParent(hit->wnd), WM_COMMAND, MAKEWPARAM(hit->id, BN_CLICKED), (LPARAM)hit->wnd);
    else
        SendMessage(hit->wnd, BM_CLICK, 0, 0);
    if(Kind(*hit) == "флажок" && IsWindow(hit->wnd))
        info.set("checked", JVal::boolean(SendMessage(hit->wnd, BM_GETCHECK, 0, 0) == BST_CHECKED));
    McpFlashRestart(hl);  // full pulse after the formula, even if it took long
    info.set("form_closed", JVal::boolean(!IsWindow(f.frame)));
    return true;
}

bool McpCloseForm(const McpForm& f, std::string& err, JVal& info) {
    HWND fr = f.frame;
    if(!fr || !IsWindow(fr)) {
        err = Cp1251ToUtf8("окно формы уже закрыто");
        return false;
    }
    // WM_CLOSE = the X button of the window: a table/text/form is closed by 1C itself, with its own
    // question about saving when something was changed (a modal window then makes the task pending)
    SendMessage(fr, WM_CLOSE, 0, 0);
    bool closed = !IsWindow(fr);
    info.set("closed", JVal::boolean(closed));
    if(!closed) {
        err = Cp1251ToUtf8("форма не закрылась: 1С не дала закрыть окно (отказ от сохранения или вопрос; см. status)");
        return false;
    }
    return true;
}

bool McpSystemCommand(long code, const McpForm* f, std::string& err) {
    if(code >= 0x10000) code -= 0x10000;  // FormEx reports some commands with this bit set
    if(code <= 0 || code > 0xFFFF) {
        err = Cp1251ToUtf8("код команды должен быть от 1 до 65535 (список: docs/system_commands.md)");
        return false;
    }
    CMDIFrameWnd* mf = GetMainFrame();
    if(!mf) {
        err = "no main frame";
        return false;
    }
    if(f) Activate(*f);
    mf->SendMessage(WM_COMMAND, (WPARAM)code, 0);
    return true;
}

// ---------------------------------------------------------------- keyboard
// Keys as if the user pressed them in the active form: WM_KEYDOWN/WM_KEYUP go through the 1C message loop, so
// accelerators, form hotkeys and ПриНажатииКнопкиКлавиатуры (1C++/FormEx hooks) see them. Ctrl/Shift/Alt: the
// thread keyboard state says "pressed" (GetKeyState) until all posted keys are handled, then it is restored.
#define WM_MCP_KEYS_DONE (WM_APP + 81)
extern HINSTANCE g_hInstDll;
static BYTE g_keyState[256];
struct McpKeyCombo {
    bool ctrl, shift, alt;
    int vk;
};
static HWND g_keyWnd = NULL;

static LRESULT CALLBACK KeyWndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if(msg == WM_MCP_KEYS_DONE) {
        BYTE st[256];
        GetKeyboardState(st);
        st[VK_CONTROL] = g_keyState[VK_CONTROL];
        st[VK_LCONTROL] = g_keyState[VK_LCONTROL];
        st[VK_SHIFT] = g_keyState[VK_SHIFT];
        st[VK_LSHIFT] = g_keyState[VK_LSHIFT];
        st[VK_MENU] = g_keyState[VK_MENU];
        st[VK_LMENU] = g_keyState[VK_LMENU];
        SetKeyboardState(st);
        return 0;
    }
    return DefWindowProc(h, msg, wp, lp);
}

static HWND KeyWnd() {
    if(!g_keyWnd) {
        WNDCLASSA wc;
        memset(&wc, 0, sizeof(wc));
        wc.lpfnWndProc = KeyWndProc;
        wc.hInstance = g_hInstDll;
        wc.lpszClassName = "1cmcpKeys";
        RegisterClassA(&wc);
        g_keyWnd = CreateWindowA("1cmcpKeys", "", 0, 0, 0, 0, 0, (HWND)-3 /*HWND_MESSAGE*/, NULL, g_hInstDll, NULL);
    }
    return g_keyWnd;
}

static int KeyCode(const std::string& k0) {
    std::string k;
    for(size_t i = 0; i < k0.size(); i++) k += (char)toupper((unsigned char)k0[i]);
    if(k.size() == 1 && ((k[0] >= 'A' && k[0] <= 'Z') || (k[0] >= '0' && k[0] <= '9'))) return k[0];
    if(k.size() >= 2 && k[0] == 'F' && isdigit((unsigned char)k[1])) {
        int n = atoi(k.c_str() + 1);
        if(n >= 1 && n <= 24) return VK_F1 + n - 1;
    }
    static const struct { const char* n; int vk; } names[] = {
        {"ENTER", VK_RETURN}, {"RETURN", VK_RETURN}, {"ESC", VK_ESCAPE}, {"ESCAPE", VK_ESCAPE}, {"TAB", VK_TAB},
        {"SPACE", VK_SPACE}, {"BACKSPACE", VK_BACK}, {"BS", VK_BACK}, {"DEL", VK_DELETE}, {"DELETE", VK_DELETE},
        {"INS", VK_INSERT}, {"INSERT", VK_INSERT}, {"HOME", VK_HOME}, {"END", VK_END}, {"PGUP", VK_PRIOR},
        {"PAGEUP", VK_PRIOR}, {"PGDN", VK_NEXT}, {"PAGEDOWN", VK_NEXT}, {"UP", VK_UP}, {"DOWN", VK_DOWN},
        {"LEFT", VK_LEFT}, {"RIGHT", VK_RIGHT}, {"PLUS", VK_ADD}, {"MINUS", VK_SUBTRACT}, {"MULTIPLY", VK_MULTIPLY},
        {"DIVIDE", VK_DIVIDE}, {NULL, 0}};
    for(int ni = 0; names[ni].n; ni++)
        if(k == names[ni].n) return names[ni].vk;
    return 0;
}

static void InputKey(int vk, bool down) {
    BYTE sc = (BYTE)MapVirtualKeyA(vk, 0);
    DWORD fl = down ? 0 : KEYEVENTF_KEYUP;
    if(vk == VK_DELETE || vk == VK_INSERT || vk == VK_HOME || vk == VK_END || vk == VK_PRIOR || vk == VK_NEXT ||
       (vk >= VK_LEFT && vk <= VK_DOWN) || vk == VK_DIVIDE)
        fl |= KEYEVENTF_EXTENDEDKEY;
    keybd_event((BYTE)vk, sc, fl, 0);
}

// 1C to the front: SetForegroundWindow is refused to a background process unless it just got input - a released
// Alt counts as input (the usual trick)
static bool BringToFront(HWND mf) {
    if(GetForegroundWindow() == mf) return true;
    if(IsIconic(mf)) ShowWindow(mf, SW_RESTORE);
    keybd_event(VK_MENU, (BYTE)MapVirtualKeyA(VK_MENU, 0), 0, 0);
    keybd_event(VK_MENU, (BYTE)MapVirtualKeyA(VK_MENU, 0), KEYEVENTF_KEYUP, 0);
    SetForegroundWindow(mf);
    return GetForegroundWindow() == mf;
}

static void PostKey(HWND h, int vk, bool down, bool alt) {
    UINT sc = MapVirtualKeyA(vk, 0);
    LPARAM lp = 1 | (sc << 16) | (alt ? (1 << 29) : 0) | (down ? 0 : (3u << 30));
    UINT msg = alt || vk == VK_MENU ? (down ? WM_SYSKEYDOWN : WM_SYSKEYUP) : (down ? WM_KEYDOWN : WM_KEYUP);
    PostMessage(h, msg, vk, lp);
}

bool McpPressKeys(const std::string& keys, const McpForm* f, bool post, std::string& err, JVal& info) {
    CMDIFrameWnd* mf = GetMainFrame();
    if(!mf) {
        err = "no main frame";
        return false;
    }
    if(f) Activate(*f);
    // the control with the focus inside 1C; else the active form (its view) or the main window
    HWND target = GetFocus();
    if(!target || (target != mf->m_hWnd && !IsChild(mf->m_hWnd, target))) {
        CMDIChildWnd* ch = mf->MDIGetActive();
        CView* v = ch ? ch->GetActiveView() : NULL;
        target = v ? v->m_hWnd : ch ? ch->m_hWnd : mf->m_hWnd;
        SetFocus(target);
    }
    // parse: combos separated by spaces, parts by '+': "Ctrl+H", "Ctrl+Shift+F5 Enter"
    std::vector<McpKeyCombo> combos;
    std::string s = keys + " ";
    std::string cur;
    for(size_t si = 0; si < s.size(); si++) {
        if(s[si] != ' ' && s[si] != ',') { cur += s[si]; continue; }
        if(cur.empty()) continue;
        McpKeyCombo c = {false, false, false, 0};
        size_t a = 0;
        while(a <= cur.size()) {
            size_t b = cur.find('+', a);
            if(b == a && b + 1 == cur.size()) b = std::string::npos;  // "Ctrl++" = the plus key
            std::string part = cur.substr(a, b == std::string::npos ? std::string::npos : b - a);
            std::string up;
            for(size_t j = 0; j < part.size(); j++) up += (char)toupper((unsigned char)part[j]);
            if(up == "CTRL" || up == "CONTROL") c.ctrl = true;
            else if(up == "SHIFT") c.shift = true;
            else if(up == "ALT") c.alt = true;
            else if(up == "+") c.vk = VK_ADD;
            else {
                c.vk = KeyCode(part);
                if(!c.vk) {
                    err = "unknown key '" + part + "' (examples: Ctrl+H, F4, Ctrl+Shift+F5, Enter, Esc, Del, Up)";
                    return false;
                }
            }
            if(b == std::string::npos) break;
            a = b + 1;
        }
        if(!c.vk) {
            err = "no key in '" + cur + "'";
            return false;
        }
        combos.push_back(c);
        cur.erase();
    }
    if(combos.empty()) {
        err = "keys are empty";
        return false;
    }
    if(!post) {  // real input: 1C in front, the keys go through the system input queue
        if(!BringToFront(mf->m_hWnd)) {
            err = "1C could not be brought to the front (the desktop is locked or another window holds the focus); "
                  "keys not sent. method=post sends them as window messages (form hotkeys only, no keyboard hooks)";
            return false;
        }
        if(f) Activate(*f);
        JVal sent = JVal::array();
        for(size_t ci = 0; ci < combos.size(); ci++) {
            const McpKeyCombo& c = combos[ci];
            if(c.ctrl) InputKey(VK_CONTROL, true);
            if(c.shift) InputKey(VK_SHIFT, true);
            if(c.alt) InputKey(VK_MENU, true);
            InputKey(c.vk, true);
            InputKey(c.vk, false);
            if(c.alt) InputKey(VK_MENU, false);
            if(c.shift) InputKey(VK_SHIFT, false);
            if(c.ctrl) InputKey(VK_CONTROL, false);
            char b[64];
            sprintf(b, "%s%s%svk%d", c.ctrl ? "Ctrl+" : "", c.shift ? "Shift+" : "", c.alt ? "Alt+" : "", c.vk);
            sent.push(JVal::string(b));
        }
        info.set("method", JVal::string("input"));
        info.set("sent", sent);
        return true;
    }
    HWND kw = KeyWnd();
    GetKeyboardState(g_keyState);
    BYTE st[256];
    memcpy(st, g_keyState, 256);
    JVal sent = JVal::array();
    for(size_t ci = 0; ci < combos.size(); ci++) {
        const McpKeyCombo& c = combos[ci];
        // the state while this combo is handled: one state for all combos (they run after this call returns)
        if(c.ctrl) st[VK_CONTROL] = st[VK_LCONTROL] = 0x80;
        if(c.shift) st[VK_SHIFT] = st[VK_LSHIFT] = 0x80;
        if(c.alt) st[VK_MENU] = st[VK_LMENU] = 0x80;
        if(c.ctrl) PostKey(target, VK_CONTROL, true, false);
        if(c.shift) PostKey(target, VK_SHIFT, true, false);
        if(c.alt) PostKey(target, VK_MENU, true, true);
        PostKey(target, c.vk, true, c.alt);
        PostKey(target, c.vk, false, c.alt);
        if(c.alt) PostKey(target, VK_MENU, false, true);
        if(c.shift) PostKey(target, VK_SHIFT, false, false);
        if(c.ctrl) PostKey(target, VK_CONTROL, false, false);
        char b[64];
        sprintf(b, "%s%s%svk%d", c.ctrl ? "Ctrl+" : "", c.shift ? "Shift+" : "", c.alt ? "Alt+" : "", c.vk);
        sent.push(JVal::string(b));
    }
    SetKeyboardState(st);
    if(kw) PostMessage(kw, WM_MCP_KEYS_DONE, 0, 0);
    char hb[32];
    sprintf(hb, "0x%08lX", (unsigned long)target);
    info.set("method", JVal::string("post"));
    info.set("target_hwnd", JVal::string(hb));
    char cls[64] = "";
    GetClassNameA(target, cls, sizeof(cls));
    info.set("target_class", JVal::string(cls));
    info.set("sent", sent);
    return true;
}

// ---------------------------------------------------------------- table documents (moxel)
static bool IsClass(CObject* o, const char* name) {
    for(CRuntimeClass* rc = o ? o->GetRuntimeClass() : NULL; rc;) {
        if(!strcmp(rc->m_lpszClassName, name)) return true;
#ifdef _AFXDLL
        rc = rc->m_pfnGetBaseClass ? rc->m_pfnGetBaseClass() : NULL;
#else
        rc = rc->m_pBaseClass;
#endif
    }
    return false;
}

// Text of every cell straight from CSheetDoc::m_Sheet (what the user sees; formulas are already computed
// in a shown table). Rows/columns are 1-based in the answer, like R1C1 in 1C.
bool McpReadTable(const McpForm& f, int fromRow, int maxRows, int maxCols, JVal& out, std::string& err) {
    if(!IsClass(f.doc, "CSheetDoc")) {
        err = Cp1251ToUtf8("это окно не табличный документ (см. kind в forms: нужна Таблица)");
        return false;
    }
    CSheet& sh = ((CSheetDoc*)f.doc)->m_Sheet;
    int nRows = (int)sh.m_nRows, nCols = (int)sh.m_nCols;
    if(fromRow < 1) fromRow = 1;
    if(maxRows < 1) maxRows = 1;
    if(maxCols < 1) maxCols = 1;
    int lastCol = 0;
    JVal rows = JVal::array();
    for(int r = fromRow - 1; r < nRows && (int)rows.size() < maxRows; r++) {
        JVal row = JVal::array();
        int used = 0;
        for(int c = 0; c < nCols && c < maxCols; c++) {
            CSheetCell* cell = NULL;
            CString t;
            if(sh.LookupCell(r, c, cell) && cell) t = cell->GetText();
            t.TrimRight();
            row.push(JVal::string(U(t)));
            if(!t.IsEmpty()) used = c + 1;
        }
        // drop empty trailing cells; keep the row so row numbers stay aligned
        JVal trimmed = JVal::array();
        for(int k = 0; k < used; k++) trimmed.push(row.at(k));
        if(used > lastCol) lastCol = used;
        rows.push(trimmed);
    }
    out.set("rows_total", JVal::number(nRows));
    out.set("columns_total", JVal::number(nCols));
    out.set("from_row", JVal::number(fromRow));
    out.set("rows", rows);
    if(fromRow - 1 + (int)rows.size() < nRows)
        out.set("next_from_row", JVal::number(fromRow + (int)rows.size()));
    if(nCols > maxCols) out.set("columns_cut", JVal::number(maxCols));
    return true;
}

// ---------------------------------------------------------------- procedures of the form module
// Like 1C++ ВыполняемыйМодуль: find the procedure by name in the form's CBLModule and call it with
// CallAsFunc/CallAsProc - also procedures without Экспорт (the developer's own form). Missing
// arguments are passed empty; extra ones are an error.
bool McpCallFormProc(const McpForm& f, const std::string& name, const JVal& args, JVal& out, std::string& err) {
    CBLModule7* m = McpFormModule(f);
    if(!m) {
        err = Cp1251ToUtf8("у этого окна нет модуля формы");
        return false;
    }
    CString want = Utf8ToCp1251(name).c_str();
    int idx = -1;
    CBLProcInfo pi;
    for(int i = 0; i < m->GetNProcs(); i++) {
        CBLProcInfo cur;
        if(m->GetProcInfo(i, cur) && cur.GetName() && !want.CompareNoCase(cur.GetName())) {
            idx = i;
            pi = cur;
            break;
        }
    }
    if(idx < 0) {
        err = Cp1251ToUtf8("в модуле формы нет процедуры или функции \"") + name + "\"";
        return false;
    }
    int nParams = pi.GetNParams();
    int nArgs = args.isArr() ? (int)args.size() : 0;
    if(nArgs > nParams) {
        char buf[96];
        sprintf(buf, " takes %d parameter(s), %d given", nParams, nArgs);
        err = name + buf;
        return false;
    }
    std::vector<CValue*> vals;
    for(int k = 0; k < nParams; k++) {
        CValue* v = new CValue();
        if(k < nArgs) {
            const JVal& a = args.at(k);
            if(a.isNum()) {
                CNumeric n;
                n = a.asNum();
                *v = CValue(n);
            } else {
                v->Reset();
                v->type = 2;
                v->m_String = Utf8ToCp1251(a.asStr()).c_str();
            }
        }
        vals.push_back(v);
    }
    CValue** pp = nParams ? &vals[0] : NULL;
    CValue ret;
    int ok;
    if(pi.HasRetVal()) ok = m->CallAsFunc(idx, ret, nParams, pp);
    else ok = m->CallAsProc(idx, nParams, pp);
    for(size_t j = 0; j < vals.size(); j++) delete vals[j];
    out.set("procedure", JVal::string(U(pi.GetName())));
    out.set("exported", JVal::boolean(pi.IsExported() != 0));
    if(pi.HasRetVal()) {
        JVal r = JVal::object();
        r.set("type", JVal::string(U(ret.GetTypeString() ? ret.GetTypeString() : "")));
        r.set("value", JVal::string(U(ret.Format() ? ret.Format() : "")));
        out.set("result", r);
    }
    if(!ok) {
        err = Cp1251ToUtf8("1С вернула ошибку вызова (подробности - в messages/read_log)");
        return false;
    }
    return true;
}


void McpSheetForms(std::vector<McpForm>& out) {
    std::vector<McpForm> v;
    EnumForms(v);
    for(size_t i = 0; i < v.size(); i++)
        if(IsClass(v[i].doc, "CSheetDoc")) out.push_back(v[i]);
}

bool McpSaveSheet(const McpForm& f, const CString& path) {
    if(!IsClass(f.doc, "CSheetDoc")) return false;
    BOOL mod = f.doc->IsModified();
    BOOL ok = FALSE;
    TRY {
        ok = f.doc->OnSaveDocument(path);
    }
    CATCH_ALL(e) {
        ok = FALSE;
    }
    END_CATCH_ALL
    f.doc->SetModifiedFlag(mod);
    return ok && GetFileAttributesA(path) != ((DWORD)-1);
}
