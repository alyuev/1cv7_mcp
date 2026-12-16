// forms.h - open forms of the 1C session: list, controls, press a button, system commands.
// All functions run in the 1C main thread.
#ifndef MCP_FORMS_H
#define MCP_FORMS_H

#include <string>
#include "json.h"

class CBLContext;

struct McpForm {
    HWND frame;        // MDI child frame
    CDocument* doc;    // active document of the frame (may be NULL)
    int index;         // 1-based, in z-order (1 = active)
    CString title;     // window title
    CString kind;      // Р”РѕРєСѓРјРµРЅС‚ / РЎРїСЂР°РІРѕС‡РЅРёРє / Р’РЅРµС€РЅРёР№РћС‚С‡РµС‚ / РўР°Р±Р»РёС†Р° / РўРµРєСЃС‚ / ...
    CString fullType;  // e.g. РЎРїСЂР°РІРѕС‡РЅРёРє.РќРѕРјРµРЅРєР»Р°С‚СѓСЂР°.Р¤РѕСЂРјР°РЎРїРёСЃРєР°
    CString path;      // file of an external report / table / text
    BOOL choice;       // opened for choosing a value
    McpForm() : frame(NULL), doc(NULL), index(0), choice(FALSE) {}
};

// JSON array with every open form
JVal McpFormsJson();
// open table document windows (moxel, CSheetDoc), active first
#include <vector>
void McpSheetForms(std::vector<McpForm>& out);
// save the table of such a window to a .mxl file (the window keeps its own file and "modified" mark)
bool McpSaveSheet(const McpForm& f, const CString& path);
// "form" argument: number from forms, hwnd "0x...", or part of the title / type / file name
// (case-insensitive); empty = active form. err is UTF-8.
bool McpFindForm(const JVal& args, McpForm& f, std::string& err);
JVal McpFormJson(const McpForm& f);
// controls of a 1C form (identifier, title, formula, value, visible/enabled)
JVal McpFormControls(const McpForm& f, bool withValues);
// form context = the "РљРѕРЅС‚" of РћС‚РєСЂС‹С‚СЊР¤РѕСЂРјСѓ (NULL for tables/texts)
CBLContext* McpFormContext(const McpForm& f);
// the form's module: as the friend module of run_code its exported procedures are callable by name
class CBLModule7;
CBLModule7* McpFormModule(const McpForm& f);
// activate the form and click the control (Button class: BM_CLICK). Runs the formula synchronously.
bool McpPressButton(const McpForm& f, const std::string& button, std::string& err, JVal& info);
// WM_COMMAND to the main frame (optionally after activating a form)
bool McpSystemCommand(long code, const McpForm* f, std::string& err);
// keys as if the user pressed them in the active form (f activated first): "Ctrl+H", "F4", "Ctrl+Shift+F5 Enter".
// Handled by 1C after the call returns (the tool waits for that).
// post: window messages to the focused control (no 1C to the front, but keyboard hooks do not see them)
bool McpPressKeys(const std::string& keys, const McpForm* f, bool post, std::string& err, JVal& info);
// cells of a table document window (moxel, CSheetDoc): rows [from, from+max) as arrays of strings
// call a procedure/function of the form module by name (also without Р­РєСЃРїРѕСЂС‚); args: JSON array
bool McpCallFormProc(const McpForm& f, const std::string& name, const JVal& args, JVal& out, std::string& err);
// highlight: show the user where the agent acts (frame around a window / colour of a control)
extern bool g_mcpHighlight;  // setting: highlight agent actions
enum { MCP_HL_ACTION = 0, MCP_HL_FORM = 1, MCP_HL_FIELD = 2 };  // orange-red / blue / yellow-orange
// animated frame around a window (no-op when the setting is off); returns an id for McpFlashRestart
bool McpInView(HWND wnd);  // visible and entirely inside every ancestor's client area
int McpFlash(HWND target, int style, int ms);
int McpFlashForm(HWND frame, int ms);  // whole form: a frame at the first action only, then just the note (say)
int McpNote(HWND target, int ms);      // the note (say) without a frame
void McpFlashRestart(int id);  // start the pulse/fade again (after a long action)
// the agent's words (UTF-8) shown in a callout next to the NEXT highlight (frame) - the "say" argument
void McpSay(const std::string& utf8);
void McpSaySide(int side);  // the next note: try this side first (0 right, 1 left, 2 below, 3 above)
void McpHighlightWait(int ms);  // wait in the main thread while the frames and notes keep drawing
std::string McpPendingSay();
int McpFlashRect(HWND target, const RECT& rel, int style, int ms);  // client-coords rectangle of a window
int McpFlashScreen(const RECT& abs, int style, int ms);             // screen rectangle, topmost (menus)
// control "" = the whole form; mode "frame" (default) or "color" (FormEx way)
bool McpHighlight(const McpForm& f, const std::string& control, const std::string& mode, int ms, JVal& info,
                  std::string& err);
// control by identifier/title/id -> identifier (CP1251) and window class
bool McpFindField(const McpForm& f, const std::string& name, std::string& codeName, std::string& cls);
// close the form window the way the user does (the X button): 1C may ask about saving
bool McpCloseForm(const McpForm& f, std::string& err, JVal& info);
bool McpReadTable(const McpForm& f, int fromRow, int maxRows, int maxCols, JVal& out, std::string& err);

// tabs of a form (Форма.Закладки): value = layer names the form module switches to in ПриВыбореЗакладки
// (usually the layer name itself, or "Слой1,Слой2"), caption = text on the tab
struct McpTab { CString value, caption; };
// reads Форма.Закладки in the form's context (set by 1cmcp.cpp: needs the module runner)
extern bool (*g_mcpFormTabs)(const McpForm& f, std::vector<McpTab>& tabs);
// select a tab like a user's click (the form's ПриВыбореЗакладки runs), with the action frame on its label.
// tab: caption, value (layer) or 1-based number. err is UTF-8.
bool McpSelectTab(const McpForm& f, const std::string& tab, JVal& info, std::string& err);

#endif
