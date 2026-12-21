// mcp_broker.h - outgoing connection of the component to an MCP broker (1cmcp-broker).
// The component connects OUT (HTTPS/HTTP via WinINet), registers with its agent key, long-polls
// for MCP requests of broker users, runs them through McpServer::HandleRpc and posts the answers.
// No listening sockets are opened for this. No MFC and no 1C here. Strings are UTF-8.
#ifndef MCP_BROKER_H
#define MCP_BROKER_H

#include <windows.h>
#include <string>

class McpServer;

// a message of the broker for the AI window (UTF-8 JSON {"id","kind","text"}); called in the poll thread
typedef void (*McpBrokerChatFn)(const std::string& json);

struct McpBrokerConfig {
    std::string url;       // https://broker-host[:port]  (no path)
    std::string key;       // agent key: secret of this base, >= 24 chars
    std::string code;      // pairing code shown to the admin of the broker
    std::string name;      // wanted base name on the broker (latin, digits, - _)
    std::string title;     // human name of the base
    std::string computer;
    std::string info;      // free text: folder, configuration
    std::string version;
    std::string folder;    // folder of the infobase: the broker binds the key to it
    std::string user;      // 1C user of the session (UTF-8): the broker groups and names bases by it
    std::string machineId; // MachineGuid of Windows: tells apart computers with the same name
    std::string started;   // start time of this 1C process: the broker reads the code version only after a restart
    std::string parentKey; // a copy of the base folder: the key its own key is derived from (the broker links the copy)
};

enum McpBrokerState {
    MCPB_OFF = 0,      // not started
    MCPB_CONNECTING,   // no answer from the broker yet / connection error, retrying
    MCPB_PENDING,      // registered, waiting for the admin's approval
    MCPB_ONLINE,       // approved, polling
    MCPB_BLOCKED       // blocked or rejected by the admin
};

// Quick check of a broker address before it is saved: GET <url>/agent/ping (no key needed). Any thread, up to ~10 s.
// true = a 1cmcp broker answers there; else err (English / WinINet error code).
bool McpBrokerProbe(const std::string& url, std::string& err);

class McpBroker {
  public:
    McpBroker();
    ~McpBroker();
    bool Start(const McpBrokerConfig& cfg, McpServer* server);
    void Stop();
    bool IsRunning() const { return m_thread != NULL; }
    McpBrokerState State() const { return (McpBrokerState)m_state; }
    std::string StateText();  // UTF-8, Russian, for the options page
    std::string BaseName();   // the name the broker gave the base
    std::string Model();      // the AI model (LLM) the broker answers with for this base, "" = not told
    void TakeModel(const std::string& json);  // "model" of a broker answer, if there is one
    long Calls() const { return m_calls; }

    // Two separate things for the user: is there a link to the broker, and did the admin approve the base.
    bool LinkOk() const { return m_linkOk != 0; }  // the last request got an HTTP answer
    long SecondsSinceAnswer() const;               // -1 = no answer yet
    enum { REG_UNKNOWN = 0, REG_PENDING, REG_ACTIVE, REG_BLOCKED, REG_TAKEN };  // REG_TAKEN: the wanted base ID is taken on the broker
    int Reg() const { return (int)m_reg; }         // what the broker said about this base
    std::string LastError();                       // network/HTTP error of the last failed request (English)

    // AI window: send a request typed by the 1C user (any thread, blocks up to 20 s). resp = broker JSON answer.
    bool Ask(const std::string& textUtf8, const std::string& userUtf8, std::string& resp, std::string& err,
             const std::string& stopId = std::string(),  // stopId: stop that request of the AI window
             const std::string& screenJson = std::string());  // what the user sees (McpScreenBrief), goes as "screen"
    static void SetChatHandler(McpBrokerChatFn fn) { s_chat = fn; }

    // folder the key belongs to, as the broker said at the registration (UTF-8; "" = not known yet);
    // Foreign(): the broker refused the key - it belongs to another folder (this base is a copy)
    std::string OwnerFolder();
    bool Foreign() const { return m_foreign != 0; }

  private:
    static unsigned __stdcall Thread(void* p);
    static unsigned __stdcall CallThread(void* p);
    void Run();
    // one HTTP request; returns HTTP status (0 = network error, text in err)
    int Http(const char* verb, const std::string& path, const std::string& body, std::string& resp, std::string& err,
             DWORD timeoutMs);
    void SetError(const std::string& e);

    static McpBrokerChatFn s_chat;
    McpBrokerConfig m_cfg;
    McpServer* m_server;
    HANDLE m_thread;
    HANDLE m_stop;  // event
    LONG m_state;
    LONG m_calls;
    LONG m_linkOk;
    LONG m_reg;
    LONG m_lastAnswer;
    LONG m_foreign;
    std::string m_owner;  // GetTickCount() of the last HTTP answer, 0 = none
    void* m_inet;   // HINTERNET
    CRITICAL_SECTION m_cs;
    std::string m_err, m_name, m_model;
    // parsed url
    std::string m_host;
    int m_port;
    bool m_https;
};

#endif
