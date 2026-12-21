// mcp_broker.cpp - see mcp_broker.h. Source is ASCII; the Russian status texts are UTF-8 escapes.
#include "mcp_broker.h"
#include "mcp_core.h"
#include "json.h"
#include <wininet.h>
#include <process.h>
#include <ctype.h>
#include <stdlib.h>

#pragma comment(lib, "wininet.lib")

// Russian texts as UTF-8 (this file stays ASCII for VC6)
#define RU_OFF "\xD0\x9E\xD1\x82\xD0\xBA\xD0\xBB\xD1\x8E\xD1\x87\xD0\xB5\xD0\xBD\xD0\xBE"  // Отключено
#define RU_CONN "\xD0\x9F\xD0\xBE\xD0\xB4\xD0\xBA\xD0\xBB\xD1\x8E\xD1\x87\xD0\xB5\xD0\xBD\xD0\xB8\xD0\xB5 \xD0\xBA \xD0\xB1\xD1\x80\xD0\xBE\xD0\xBA\xD0\xB5\xD1\x80\xD1\x83..."  // Подключение к брокеру...
#define RU_PEND "\xD0\x9E\xD0\xB6\xD0\xB8\xD0\xB4\xD0\xB0\xD0\xB5\xD1\x82 \xD0\xBF\xD0\xBE\xD0\xB4\xD1\x82\xD0\xB2\xD0\xB5\xD1\x80\xD0\xB6\xD0\xB4\xD0\xB5\xD0\xBD\xD0\xB8\xD1\x8F \xD0\xB0\xD0\xB4\xD0\xBC\xD0\xB8\xD0\xBD\xD0\xB8\xD1\x81\xD1\x82\xD1\x80\xD0\xB0\xD1\x82\xD0\xBE\xD1\x80\xD0\xBE\xD0\xBC \xD0\xB1\xD1\x80\xD0\xBE\xD0\xBA\xD0\xB5\xD1\x80\xD0\xB0"  // Ожидает подтверждения администратором брокера
#define RU_ONLINE "\xD0\x9F\xD0\xBE\xD0\xB4\xD0\xBA\xD0\xBB\xD1\x8E\xD1\x87\xD0\xB5\xD0\xBD\xD0\xBE \xD0\xBA \xD0\xB1\xD1\x80\xD0\xBE\xD0\xBA\xD0\xB5\xD1\x80\xD1\x83"  // Подключено к брокеру
#define RU_BLOCK "\xD0\x97\xD0\xB0\xD0\xB1\xD0\xBB\xD0\xBE\xD0\xBA\xD0\xB8\xD1\x80\xD0\xBE\xD0\xB2\xD0\xB0\xD0\xBD\xD0\xBE \xD0\xB0\xD0\xB4\xD0\xBC\xD0\xB8\xD0\xBD\xD0\xB8\xD1\x81\xD1\x82\xD1\x80\xD0\xB0\xD1\x82\xD0\xBE\xD1\x80\xD0\xBE\xD0\xBC \xD0\xB1\xD1\x80\xD0\xBE\xD0\xBA\xD0\xB5\xD1\x80\xD0\xB0"  // Заблокировано администратором брокера
#define RU_TAKEN "ID \xD0\xB1\xD0\xB0\xD0\xB7\xD1\x8B \xD1\x83\xD0\xB6\xD0\xB5 \xD0\xB7\xD0\xB0\xD0\xBD\xD1\x8F\xD1\x82 \xD0\xBD\xD0\xB0 \xD0\xB1\xD1\x80\xD0\xBE\xD0\xBA\xD0\xB5\xD1\x80\xD0\xB5 - \xD1\x83\xD0\xBA\xD0\xB0\xD0\xB6\xD0\xB8\xD1\x82\xD0\xB5 \xD0\xB4\xD1\x80\xD1\x83\xD0\xB3\xD0\xBE\xD0\xB9 ID"  // ID базы уже занят на брокере - укажите другой ID

McpBroker::McpBroker()
    : m_server(NULL), m_thread(NULL), m_stop(NULL), m_state(MCPB_OFF), m_calls(0), m_linkOk(0), m_reg(REG_UNKNOWN), m_lastAnswer(0), m_inet(NULL), m_port(0), m_https(true) {
    m_foreign = 0;
    InitializeCriticalSection(&m_cs);
}

McpBroker::~McpBroker() {
    Stop();
    DeleteCriticalSection(&m_cs);
}

static bool ParseUrl(const std::string& url, std::string& host, int& port, bool& https) {
    std::string u = url;
    https = true;
    if(_strnicmp(u.c_str(), "https://", 8) == 0)
        u = u.substr(8);
    else if(_strnicmp(u.c_str(), "http://", 7) == 0) {
        u = u.substr(7);
        https = false;
    }
    size_t sl = u.find('/');
    if(sl != std::string::npos) u = u.substr(0, sl);
    size_t c = u.find(':');
    port = https ? 443 : 80;
    if(c != std::string::npos) {
        port = atoi(u.substr(c + 1).c_str());
        u = u.substr(0, c);
    }
    host = u;
    return !host.empty() && port > 0 && port < 65536;
}

bool McpBrokerProbe(const std::string& url, std::string& err) {
    std::string host;
    int port = 0;
    bool https = true;
    if(!ParseUrl(url, host, port, https)) {
        err = "bad url";
        return false;
    }
    HINTERNET inet = InternetOpenA("1cmcp-agent", INTERNET_OPEN_TYPE_PRECONFIG, NULL, NULL, 0);
    if(!inet) {
        err = "InternetOpen failed";
        return false;
    }
    bool ok = false;
    HINTERNET con = InternetConnectA(inet, host.c_str(), (INTERNET_PORT)port, NULL, NULL, INTERNET_SERVICE_HTTP, 0, 0);
    if(con) {
        DWORD flags = INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE | INTERNET_FLAG_NO_COOKIES | INTERNET_FLAG_NO_UI |
                      INTERNET_FLAG_PRAGMA_NOCACHE;
        if(https) flags |= INTERNET_FLAG_SECURE;
        HINTERNET req = HttpOpenRequestA(con, "GET", "/agent/ping", NULL, NULL, NULL, flags, 0);
        if(req) {
            DWORD t = 8000;
            InternetSetOptionA(req, INTERNET_OPTION_RECEIVE_TIMEOUT, &t, sizeof(t));
            InternetSetOptionA(req, INTERNET_OPTION_SEND_TIMEOUT, &t, sizeof(t));
            InternetSetOptionA(req, INTERNET_OPTION_CONNECT_TIMEOUT, &t, sizeof(t));
            if(!HttpSendRequestA(req, NULL, 0, NULL, 0)) {
                char b[64];
                sprintf(b, "send error %lu", GetLastError());
                err = b;
            } else {
                DWORD st = 0, sl = sizeof(st);
                HttpQueryInfoA(req, HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER, &st, &sl, NULL);
                std::string resp;
                char buf[2048];
                DWORD n = 0;
                while(InternetReadFile(req, buf, sizeof(buf), &n) && n > 0 && resp.size() < 8192) resp.append(buf, n);
                ok = st == 200 && resp.find("1cmcp-broker") != std::string::npos;
                if(!ok) {
                    char b[64];
                    sprintf(b, st == 200 ? "not a 1cmcp broker" : "HTTP %lu", st);
                    err = b;
                }
            }
            InternetCloseHandle(req);
        } else
            err = "open request failed";
        InternetCloseHandle(con);
    } else {
        char b[64];
        sprintf(b, "connect error %lu", GetLastError());
        err = b;
    }
    InternetCloseHandle(inet);
    return ok;
}

bool McpBroker::Start(const McpBrokerConfig& cfg, McpServer* server) {
    Stop();
    m_cfg = cfg;
    m_server = server;
    if(!ParseUrl(cfg.url, m_host, m_port, m_https) || cfg.key.size() < 24) {
        SetError("bad broker url or agent key");
        return false;
    }
    m_inet = InternetOpenA("1cmcp-agent", INTERNET_OPEN_TYPE_PRECONFIG, NULL, NULL, 0);
    if(!m_inet) {
        SetError("InternetOpen failed");
        return false;
    }
    m_stop = CreateEvent(NULL, TRUE, FALSE, NULL);
    InterlockedExchange(&m_state, MCPB_CONNECTING);
    InterlockedExchange(&m_linkOk, 0);
    InterlockedExchange(&m_reg, REG_UNKNOWN);
    InterlockedExchange(&m_lastAnswer, 0);
    SetError(std::string());
    unsigned tid;
    m_thread = (HANDLE)_beginthreadex(NULL, 0, Thread, this, 0, &tid);
    return m_thread != NULL;
}

void McpBroker::Stop() {
    if(!m_thread) return;
    SetEvent(m_stop);
    // closing the session handle aborts a request hanging in a long poll
    HINTERNET h = (HINTERNET)m_inet;
    m_inet = NULL;
    if(h) InternetCloseHandle(h);
    WaitForSingleObject(m_thread, 5000);
    CloseHandle(m_thread);
    m_thread = NULL;
    CloseHandle(m_stop);
    m_stop = NULL;
    InterlockedExchange(&m_state, MCPB_OFF);
}

void McpBroker::SetError(const std::string& e) {
    EnterCriticalSection(&m_cs);
    m_err = e;
    LeaveCriticalSection(&m_cs);
}

long McpBroker::SecondsSinceAnswer() const {
    DWORD t = (DWORD)m_lastAnswer;
    if(!t) return -1;
    return (long)((GetTickCount() - t) / 1000);
}

std::string McpBroker::LastError() {
    EnterCriticalSection(&m_cs);
    std::string e = m_err;
    LeaveCriticalSection(&m_cs);
    return e;
}

std::string McpBroker::BaseName() {
    EnterCriticalSection(&m_cs);
    std::string n = m_name;
    LeaveCriticalSection(&m_cs);
    return n;
}

std::string McpBroker::Model() {
    EnterCriticalSection(&m_cs);
    std::string n = m_model;
    LeaveCriticalSection(&m_cs);
    return n;
}

void McpBroker::TakeModel(const std::string& json) {
    JVal v;
    std::string pe;
    if(!JVal::parse(json, v, pe) || !v.isObj() || !v.get("model").isStr()) return;
    EnterCriticalSection(&m_cs);
    m_model = v.get("model").asStr();
    LeaveCriticalSection(&m_cs);
}

std::string McpBroker::StateText() {
    EnterCriticalSection(&m_cs);
    std::string err = m_err, name = m_name;
    LeaveCriticalSection(&m_cs);
    std::string s;
    switch(m_state) {
        case MCPB_OFF: s = RU_OFF; break;
        case MCPB_CONNECTING: s = RU_CONN; if(!err.empty()) s += " (" + err + ")"; break;
        case MCPB_PENDING: s = RU_PEND; break;
        case MCPB_ONLINE: s = RU_ONLINE; break;
        case MCPB_BLOCKED: s = m_reg == REG_TAKEN ? RU_TAKEN : RU_BLOCK; break;
    }
    if(!name.empty() && m_state != MCPB_OFF) s += ": " + name;
    return s;
}

int McpBroker::Http(const char* verb, const std::string& path, const std::string& body, std::string& resp,
                    std::string& err, DWORD timeoutMs) {
    resp.erase();
    HINTERNET inet = (HINTERNET)m_inet;
    if(!inet) { err = "stopped"; return 0; }
    HINTERNET con = InternetConnectA(inet, m_host.c_str(), (INTERNET_PORT)m_port, NULL, NULL, INTERNET_SERVICE_HTTP, 0, 0);
    if(!con) { char b[64]; sprintf(b, "connect error %lu", GetLastError()); err = b; return 0; }
    DWORD flags = INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE | INTERNET_FLAG_NO_COOKIES | INTERNET_FLAG_NO_UI |
                  INTERNET_FLAG_PRAGMA_NOCACHE | INTERNET_FLAG_KEEP_CONNECTION;
    if(m_https) flags |= INTERNET_FLAG_SECURE;
    HINTERNET req = HttpOpenRequestA(con, verb, path.c_str(), NULL, NULL, NULL, flags, 0);
    if(!req) { InternetCloseHandle(con); err = "open request failed"; return 0; }
    InternetSetOptionA(req, INTERNET_OPTION_RECEIVE_TIMEOUT, &timeoutMs, sizeof(timeoutMs));
    InternetSetOptionA(req, INTERNET_OPTION_SEND_TIMEOUT, &timeoutMs, sizeof(timeoutMs));
    DWORD ct = 15000;
    InternetSetOptionA(req, INTERNET_OPTION_CONNECT_TIMEOUT, &ct, sizeof(ct));
    std::string hdr = "Authorization: Bearer " + m_cfg.key + "\r\nContent-Type: application/json; charset=utf-8\r\n";
    BOOL ok = HttpSendRequestA(req, hdr.c_str(), (DWORD)hdr.size(), body.empty() ? NULL : (LPVOID)body.data(),
                               (DWORD)body.size());
    int status = 0;
    if(!ok) {
        char b[64];
        sprintf(b, "send error %lu", GetLastError());
        err = b;
    } else {
        DWORD st = 0, sl = sizeof(st);
        HttpQueryInfoA(req, HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER, &st, &sl, NULL);
        status = (int)st;
        {   // X-Agent-Model: who answers the AI window of this base (percent-encoded UTF-8), for the options page
            char hv[512] = "X-Agent-Model";
            DWORD hl = sizeof(hv) - 1;
            if(HttpQueryInfoA(req, HTTP_QUERY_CUSTOM, hv, &hl, NULL)) {
                hv[hl] = 0;
                std::string m;
                for(const char* p = hv; *p; p++) {
                    if(*p == '%' && isxdigit((unsigned char)p[1]) && isxdigit((unsigned char)p[2])) {
                        char x[3] = {p[1], p[2], 0};
                        m += (char)strtol(x, NULL, 16);
                        p += 2;
                    } else
                        m += *p;
                }
                EnterCriticalSection(&m_cs);
                m_model = m;
                LeaveCriticalSection(&m_cs);
            }
        }
        char buf[8192];
        DWORD n = 0;
        while(InternetReadFile(req, buf, sizeof(buf), &n) && n > 0) resp.append(buf, n);
    }
    InternetCloseHandle(req);
    InternetCloseHandle(con);
    if(status > 0) {  // the broker answered: the link works, whatever the answer was
        InterlockedExchange(&m_lastAnswer, (LONG)(GetTickCount() | 1));
        InterlockedExchange(&m_linkOk, 1);
    } else if(m_inet) {
        InterlockedExchange(&m_linkOk, 0);
        SetError(err);
    }
    return status;
}

static std::string StatusOf(const std::string& resp) {
    JVal v;
    std::string e;
    if(!JVal::parse(resp, v, e)) return std::string();
    return v.get("status").asStr();
}

McpBrokerChatFn McpBroker::s_chat = NULL;

std::string McpBroker::OwnerFolder() {
    EnterCriticalSection(&m_cs);
    std::string r = m_owner;
    LeaveCriticalSection(&m_cs);
    return r;
}

bool McpBroker::Ask(const std::string& text, const std::string& user, std::string& resp, std::string& err,
                    const std::string& stopId, const std::string& screenJson) {
    if(!m_thread) {
        err = "not running";
        return false;
    }
    JVal r = JVal::object();
    r.set("text", JVal::string(text));
    r.set("user", JVal::string(user));
    if(!stopId.empty()) r.set("stop", JVal::string(stopId));
    if(!screenJson.empty()) {  // the active form, its current object, recent errors: the agent sees the screen at once
        JVal sv;
        std::string se;
        if(JVal::parse(screenJson, sv, se) && sv.isObj()) r.set("screen", sv);
    }
    int st = Http("POST", "/agent/ask", r.dump(), resp, err, 20000);
    if(st == 200) TakeModel(resp);
    if(st != 200 && st) {
        char b[32];
        sprintf(b, "HTTP %d", st);
        err = b;
    }
    return st == 200;
}

unsigned __stdcall McpBroker::Thread(void* p) {
    ((McpBroker*)p)->Run();
    return 0;
}

struct BrokerCall {
    McpBroker* self;
    McpServer* server;
    JVal item;
};

void McpBroker::Run() {
    bool registered = false;
    DWORD wait = 0;
    while(WaitForSingleObject(m_stop, wait) == WAIT_TIMEOUT) {
        std::string resp, err;
        if(!registered) {
            JVal r = JVal::object();
            r.set("name", JVal::string(m_cfg.name));
            r.set("title", JVal::string(m_cfg.title));
            r.set("computer", JVal::string(m_cfg.computer));
            r.set("code", JVal::string(m_cfg.code));
            r.set("info", JVal::string(m_cfg.info));
            r.set("version", JVal::string(m_cfg.version));
            r.set("folder", JVal::string(m_cfg.folder));
            r.set("user", JVal::string(m_cfg.user));
            if(!m_cfg.machineId.empty()) r.set("machine_id", JVal::string(m_cfg.machineId));
            if(!m_cfg.started.empty()) r.set("started", JVal::string(m_cfg.started));
            if(!m_cfg.parentKey.empty()) r.set("parent_key", JVal::string(m_cfg.parentKey));
            r.set("auto_name", JVal::boolean(true));  // the ID is the broker's: a taken one gets a free one, no refusal
            int st = Http("POST", "/agent/register", r.dump(), resp, err, 20000);
            if(st == 409) {  // the key of another base folder: this base is a copy (the main thread switches the key)
                JVal fv;
                std::string fe;
                JVal::parse(resp, fv, fe);
                EnterCriticalSection(&m_cs);
                m_owner = fv.get("folder").asStr();
                m_err = "key of another base folder";
                LeaveCriticalSection(&m_cs);
                InterlockedExchange(&m_foreign, 1);
                InterlockedExchange(&m_state, MCPB_BLOCKED);
                InterlockedExchange(&m_reg, REG_BLOCKED);
                wait = 30000;
                continue;
            }
            if(st == 422) {  // the wanted base ID is taken on the broker: wait for another ID (Register again)
                JVal fv;
                std::string fe;
                if(JVal::parse(resp, fv, fe) && fv.get("status").asStr() == "name_taken") {
                    SetError("base ID is taken on the broker");
                    InterlockedExchange(&m_state, MCPB_BLOCKED);
                    InterlockedExchange(&m_reg, REG_TAKEN);
                    wait = 60000;
                    continue;
                }
            }
            if(st != 200) {
                InterlockedExchange(&m_state, MCPB_CONNECTING);
                if(st) { char b[32]; sprintf(b, "HTTP %d", st); err = b; }
                SetError(err);
                wait = 10000;
                continue;
            }
            JVal v;
            std::string pe;
            JVal::parse(resp, v, pe);
            EnterCriticalSection(&m_cs);
            m_name = v.get("name").asStr();
            if(v.get("model").isStr()) m_model = v.get("model").asStr();
            m_owner = v.get("folder").asStr();
            m_err.erase();
            LeaveCriticalSection(&m_cs);
            std::string rs = v.get("status").asStr();
            InterlockedExchange(&m_reg, rs == "active" ? REG_ACTIVE : rs == "pending" ? REG_PENDING
                                        : rs == "blocked" ? REG_BLOCKED : REG_UNKNOWN);
            registered = true;
            if(rs == "active") InterlockedExchange(&m_state, MCPB_ONLINE);  // the AI window is usable at once
        }
        int st = Http("GET", "/agent/poll", std::string(), resp, err, 40000);
        if(st == 204 || st == 200) InterlockedExchange(&m_reg, REG_ACTIVE);
        if(st == 204) { InterlockedExchange(&m_state, MCPB_ONLINE); wait = 0; continue; }
        if(st == 200) {
            InterlockedExchange(&m_state, MCPB_ONLINE);
            TakeModel(resp);
            BrokerCall* c = new BrokerCall;
            c->self = this;
            c->server = m_server;
            std::string pe;
            if(JVal::parse(resp, c->item, pe) && c->item.get("chat").isObj()) {  // for the AI window, not an MCP call
                if(s_chat) s_chat(c->item.get("chat").dump());
                delete c;
            } else if(c->item.isObj()) {
                unsigned tid;
                HANDLE h = (HANDLE)_beginthreadex(NULL, 0, CallThread, c, 0, &tid);
                if(h) CloseHandle(h); else delete c;
            } else
                delete c;
            wait = 0;
            continue;
        }
        std::string s = StatusOf(resp);
        if(st == 401) { registered = false; InterlockedExchange(&m_reg, REG_UNKNOWN); wait = 2000; continue; }        // the broker forgot us: register again
        if(st == 403 && s == "pending") {
            InterlockedExchange(&m_state, MCPB_PENDING);
            InterlockedExchange(&m_reg, REG_PENDING);
            wait = 5000;
            continue;
        }
        if(st == 403) {
            InterlockedExchange(&m_state, MCPB_BLOCKED);
            InterlockedExchange(&m_reg, REG_BLOCKED);
            wait = 30000;
            continue;
        }
        InterlockedExchange(&m_state, MCPB_CONNECTING);
        if(st) { char b[32]; sprintf(b, "HTTP %d", st); err = b; }
        SetError(err);
        wait = 10000;
    }
}

unsigned __stdcall McpBroker::CallThread(void* p) {
    BrokerCall* c = (BrokerCall*)p;
    McpBroker* self = c->self;
    JVal out = JVal::object();
    out.set("id", c->item.get("id"));
    int status = 200;
    std::string body, newSession;
    if(c->server && c->server->IsRunning()) {
        McpReqCtx ctx;
        ctx.session = c->item.get("session").asStr();
        ctx.ip = "broker";
        ctx.ua = "broker-user:" + c->item.get("user").asStr();
        body = c->server->HandleRpc(c->item.get("body").asStr(), status, &ctx, &newSession);
    } else {
        status = 200;
        body = "{\"jsonrpc\":\"2.0\",\"id\":null,\"error\":{\"code\":-32004,\"message\":\"MCP server in 1C is stopped\"}}";
    }
    InterlockedIncrement(&self->m_calls);
    out.set("status", JVal::number(status));
    out.set("session", JVal::string(newSession));
    out.set("body", JVal::string(body));
    std::string resp, err;
    self->Http("POST", "/agent/reply", out.dump(), resp, err, 30000);
    delete c;
    return 0;
}
