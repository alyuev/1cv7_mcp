// mcp_page.h - settings (1cmcp.ini in the user folder of the infobase), server control and the
// options page shown in Сервис -> Параметры. Source encoding: CP1251.
#ifndef MCP_PAGE_H
#define MCP_PAGE_H

struct McpSettings {
    int port;
    CString addr;
    CString token;  // required, see McpTokenProblem
    BOOL allowCode;
    BOOL autoStart;
    BOOL highlight;  // frame around the controls/forms the agent acts on
    CString language;  // ru / en / bg for the agent's notes on screen; empty = from Windows
    CString logFile;   // call log file; empty = SYSLOG\1cmcp.log of the infobase; a folder = 1cmcp.log in it
    BOOL actionWindow; // show what the server does in a separate message window
    BOOL badge;        // the badge at the toolbar row: agent connected / busy
    BOOL banner;       // the banner under the toolbars with the agent's current action
    BOOL bannerMenu;   // the banner in the menu bar left of the badge (else centred under the toolbars)
    BOOL confirmExit;  // before the agent closes 1C: 5 s countdown with Cancel
    CString product;   // how the users call the program (the agent never names the platform); empty = McpDefaultProduct()
    BOOL dockChat;     // the AI window may be docked to the edges of the 1C window (else a plain floating window)
    BOOL listen;       // local entry for agents on this computer (address, port, token); off: only through the MCP broker
};
CString McpDefaultProduct();                // the configuration synonym without the version: "Trade v4.5" -> "Trade"
CString McpProduct(const McpSettings& s);   // the effective one
CString McpLanguage(const McpSettings& s);  // the effective one
// language of the component's own windows (options tab, AI window, notes): the saved setting, else Windows
CString McpUiLang();
// the text in the language of the component's windows; all three are CP1251
const char* McpTr(const char* ru, const char* en, const char* bg);
CString McpLogPath(const McpSettings& s);   // the effective call log file (relative = to the infobase folder)
CString McpDefaultLogPath();
BOOL McpServerSetLogPath(const CString& path, BOOL save);  // while running too; save = write to 1cmcp.ini
void McpApplyActionWindow(BOOL on);  // show/hide the window of the server's actions
BOOL McpActionWindowVisible();

extern HINSTANCE g_hInstDll;

// implemented in 1cmcp.cpp (main thread only)
CString McpSettingsPath();
BOOL McpSettingsExist();
void McpLoadSettings(McpSettings& s);
BOOL McpSaveSettings(const McpSettings& s);
BOOL McpServerStart(const McpSettings& s, CString& err);  // restarts a running server
void McpServerStop();
BOOL McpServerRunning();
CString McpServerUrl();
CString McpServerName();  // name for "claude mcp add": 1c-<infobase folder>, Latin letters/digits only
BOOL McpRunningSettings(McpSettings& s);  // what the running server was started with
long McpServerRequests();
CString McpNewToken();
CString McpTokenProblem(const CString& token);  // empty = ok, else reason

// technical trace of the options page (1cmcp_trace.log next to 1cmcp.ini), implemented in 1cmcp.cpp
void McpTrace(const char* fmt, ...);
long McpTraceExc(const char* where, void* exceptionPointers);  // logs an SEH exception, returns EXCEPTION_EXECUTE_HANDLER

// MCP broker: outgoing connection of this base to the broker server ([Broker] in 1cmcp.ini)
struct McpBrokerSettings {
    BOOL enabled;
    CString url;   // https://broker
    CString name;  // wanted base name on the broker
    CString key;   // agent key (secret), generated
    CString code;  // pairing code, generated with the key
    CString folder;  // infobase folder the key was made for (a copy of the base keeps the ini, not the folder)
};
// key / pairing code / wanted ID really used here: the saved ones, or - in a copy of the base (other folder than
// Folder) - derived from the saved key and this folder, the same every time the base is copied again
void McpBrokerEffective(McpBrokerSettings& b);
BOOL McpBrokerIsCopy(const McpBrokerSettings& b);
void McpLoadBroker(McpBrokerSettings& b);
BOOL McpSaveBroker(const McpBrokerSettings& b);
void McpBrokerNewKey(McpBrokerSettings& b);  // new key + pairing code (the base registers again)
CString McpBrokerApply();                     // (re)connect per saved settings; "" or error
void McpBrokerStop();
CString McpBrokerStatus();
long McpBrokerCalls();
CString McpBrokerBaseTitle();  // the base ID the broker gave (else the one in the ini)
CString McpBrokerModel();     // the AI model the broker answers with ("" = not known)
CString McpBrokerLinkText();  // "Связь с брокером: ..."
CString McpBrokerRegText();
int McpBrokerLinkState();  // 0 off, 1 ok, 2 no link
int McpBrokerRegState();   // 0 -, 1 approved, 2 waiting, 3 blocked   // "Регистрация: ..."

// implemented in optpage.cpp
void McpRegisterOptionsPage();
void McpUnregisterOptionsPage();

#endif
