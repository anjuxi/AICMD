#include "aicmd.h"
#include <winhttp.h>
#include <algorithm>
#include <cstdlib>
#include <cwctype>
#include <sstream>

#pragma comment(lib, "winhttp.lib")

static const std::wstring DEFAULT_ENDPOINT = L"http://127.0.0.1:8080/v1";
static const std::wstring DEFAULT_MODEL = L"Qwen3_4B";
static const std::wstring DEFAULT_KEY = L"dummy";

// ---------------- 配置 ----------------
std::wstring envOr(const wchar_t* key, const std::wstring& fallback) {
    DWORD len = GetEnvironmentVariableW(key, nullptr, 0);
    if (len > 1) {
        std::wstring v(len, L'\0');
        GetEnvironmentVariableW(key, &v[0], len);
        v.resize(len - 1);
        // trim
        size_t a = v.find_first_not_of(L" \t\r\n");
        size_t b = v.find_last_not_of(L" \t\r\n");
        if (a != std::wstring::npos) return v.substr(a, b - a + 1);
    }
    return fallback;
}

std::wstring baseUrl() {
    std::wstring u = envOr(L"AICMD_ENDPOINT", DEFAULT_ENDPOINT);
    while (!u.empty() && u.back() == L'/') u.pop_back();
    return u;
}

std::wstring modelName() {
    return envOr(L"AICMD_MODEL", DEFAULT_MODEL);
}

// ---------------- 编码转换 ----------------
std::wstring utf8ToWide(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring out(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &out[0], n);
    return out;
}

std::string wideToUtf8(const std::wstring& s) {
    if (s.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    std::string out(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), &out[0], n, nullptr, nullptr);
    return out;
}

std::wstring codepageToWide(const std::string& s, UINT cp) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(cp, 0, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0) {
        n = MultiByteToWideChar(CP_ACP, 0, s.data(), (int)s.size(), nullptr, 0);
        std::wstring out(n, L'\0');
        if (n > 0) MultiByteToWideChar(CP_ACP, 0, s.data(), (int)s.size(), &out[0], n);
        return out;
    }
    std::wstring out(n, L'\0');
    MultiByteToWideChar(cp, 0, s.data(), (int)s.size(), &out[0], n);
    return out;
}

// ---------------- 轻量 JSON 工具 ----------------
static size_t findKey(const std::string& j, const std::string& key, size_t from = 0) {
    std::string needle = "\"" + key + "\"";
    return j.find(needle, from);
}

// 提取 key 后紧跟的字符串值（处理转义）
static std::string jsonString(const std::string& j, const std::string& key, size_t from = 0) {
    size_t k = findKey(j, key, from);
    if (k == std::string::npos) return "";
    size_t colon = j.find(':', k + key.size() + 2);
    if (colon == std::string::npos) return "";
    size_t q = j.find('"', colon + 1);
    if (q == std::string::npos || q > colon + 40) return "";
    std::string out;
    for (size_t i = q + 1; i < j.size(); ++i) {
        char c = j[i];
        if (c == '"') break;
        if (c == '\\' && i + 1 < j.size()) {
            char n = j[++i];
            switch (n) {
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case '"': out += '"'; break;
                case '\\': out += '\\'; break;
                case '/': out += '/'; break;
                case 'u': {
                    if (i + 4 < j.size()) {
                        std::string hex = j.substr(i + 1, 4);
                        unsigned cp = strtoul(hex.c_str(), nullptr, 16);
                        i += 4;
                        // BMP -> utf8
                        if (cp < 0x80) out += (char)cp;
                        else if (cp < 0x800) {
                            out += (char)(0xC0 | (cp >> 6));
                            out += (char)(0x80 | (cp & 0x3F));
                        } else {
                            out += (char)(0xE0 | (cp >> 12));
                            out += (char)(0x80 | ((cp >> 6) & 0x3F));
                            out += (char)(0x80 | (cp & 0x3F));
                        }
                    }
                    break;
                }
                default: out += n;
            }
        } else {
            out += c;
        }
    }
    return out;
}

static long long jsonInt(const std::string& j, const std::string& key, size_t from = 0) {
    size_t k = findKey(j, key, from);
    if (k == std::string::npos) return 0;
    size_t colon = j.find(':', k + key.size() + 2);
    if (colon == std::string::npos) return 0;
    size_t p = colon + 1;
    while (p < j.size() && (j[p] == ' ' || j[p] == '\t')) ++p;
    size_t s = p;
    if (p < j.size() && (j[p] == '-' || j[p] == '+')) ++p;
    while (p < j.size() && j[p] >= '0' && j[p] <= '9') ++p;
    if (p == s) return 0;
    return strtoll(j.substr(s, p - s).c_str(), nullptr, 10);
}

// ---------------- WinHTTP 请求 ----------------
// 解析 baseUrl -> host, port, path
static void splitUrl(const std::wstring& url, std::wstring& host, INTERNET_PORT& port, std::wstring& path) {
    host = L"127.0.0.1"; port = 8080; path = L"/";
    std::wstring u = url;
    size_t scheme = u.find(L"://");
    size_t start = (scheme == std::wstring::npos) ? 0 : scheme + 3;
    size_t slash = u.find(L'/', start);
    std::wstring authority = (slash == std::wstring::npos) ? u.substr(start) : u.substr(start, slash - start);
    path = (slash == std::wstring::npos) ? L"/" : u.substr(slash);
    size_t colon = authority.find(L':');
    if (colon == std::wstring::npos) {
        host = authority;
        port = INTERNET_DEFAULT_HTTP_PORT;
    } else {
        host = authority.substr(0, colon);
        port = (INTERNET_PORT)wcstoul(authority.substr(colon + 1).c_str(), nullptr, 10);
    }
}

static bool httpRequest(const std::wstring& method,
                        const std::wstring& endpoint,
                        const std::string& body,
                        std::string& outBody,
                        int timeoutMs = 60000) {
    std::wstring host, path;
    INTERNET_PORT port;
    splitUrl(baseUrl(), host, port, path);
    // path 形如 "/v1"，拼接具体端点 "/health" -> "/v1/health"
    if (path.empty() || path == L"/") path = endpoint;
    else if (path.back() == L'/') path += endpoint.substr(1);
    else path += endpoint;

    HINTERNET hSession = WinHttpOpen(L"AICMD/1.0",
        WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return false;
    WinHttpSetTimeouts(hSession, timeoutMs, timeoutMs, timeoutMs, timeoutMs);

    HINTERNET hConnect = WinHttpConnect(hSession, host.c_str(), port, 0);
    if (!hConnect) { WinHttpCloseHandle(hSession); return false; }

    HINTERNET hRequest = WinHttpOpenRequest(hConnect, method.c_str(), path.c_str(),
        nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
    if (!hRequest) {
        WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession); return false;
    }

    LPCWSTR headers = L"Content-Type: application/json\r\nAccept: application/json\r\n";
    std::string keyUtf8 = wideToUtf8(envOr(L"AICMD_KEY", DEFAULT_KEY));
    std::wstring auth = L"Authorization: Bearer " + utf8ToWide(keyUtf8) + L"\r\n";

    BOOL ok;
    if (body.empty()) {
        ok = WinHttpSendRequest(hRequest, headers, (DWORD)-1, nullptr, 0, 0, 0);
    } else {
        WinHttpAddRequestHeaders(hRequest, auth.c_str(), (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD);
        ok = WinHttpSendRequest(hRequest, headers, (DWORD)-1,
            (LPVOID)body.data(), (DWORD)body.size(), (DWORD)body.size(), 0);
    }
#ifdef AICMD_DEBUG
    if (!ok) fwprintf(stderr, L"[http] SendRequest failed err=%lu\n", GetLastError());
#endif
    bool success = false;
    if (ok && WinHttpReceiveResponse(hRequest, nullptr)) {
        DWORD status = 0, size = sizeof(status);
        WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX);
        outBody.clear();
        char buf[8192];
        DWORD bytes = 0;
        while (WinHttpReadData(hRequest, buf, sizeof(buf), &bytes) && bytes > 0) {
            outBody.append(buf, bytes);
        }
#ifdef AICMD_DEBUG
        fwprintf(stderr, L"[http] %ls %ls status=%lu bodyLen=%lu\n", method.c_str(), path.c_str(), status, (unsigned long)outBody.size());
        if (status >= 400) fwprintf(stderr, L"[http] resp=%hs\n", outBody.c_str());
#endif
        success = (status >= 200 && status < 300);
    }
#ifdef AICMD_DEBUG
    else fwprintf(stderr, L"[http] ReceiveResponse failed err=%lu\n", GetLastError());
#endif
    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return success;
}

// ---------------- 健康检查 ----------------
Health getHealth() {
    Health h;
    std::string body;
    if (!httpRequest(L"GET", L"/health", "", body, 4000)) return h;
    h.status = utf8ToWide(jsonString(body, "status"));
    h.device = utf8ToWide(jsonString(body, "device"));
    h.backend = utf8ToWide(jsonString(body, "backend"));
    h.deviceLabel = utf8ToWide(jsonString(body, "device_label"));
    h.model = utf8ToWide(jsonString(body, "model"));
    h.kvType = utf8ToWide(jsonString(body, "kv_type"));
    h.contextSize = (int)jsonInt(body, "size");
    h.contextUsed = (int)jsonInt(body, "used");
    h.generatedTotal = jsonInt(body, "generated_total");
    h.ok = (h.status == L"ok" || h.status == L"OK" || h.status.empty());
    if (h.model.empty()) h.model = modelName();
    return h;
}

bool startRunModel() {
    std::wstring python = envOr(L"AICMD_PYTHON", L"D:\\Python311\\python.exe");
    std::wstring defMain = L"C:\\Users\\anjuxi\\OneDrive\\\u26CF\uFE0F \u5DE5\u4F5C\u5340\\\u57FA\u4E8EAMD\u7684\u81EA\u7814\u8BA1\u7B97-AI\u6846\u67B6\\RunModel\\main.py";
    std::wstring mainPy = envOr(L"AICMD_RUNMODEL", defMain);

    std::wstring args = L"\"" + python + L"\" \"" + mainPy + L"\" serve "
        L"--port 8080 --model Qwen3_4B --device gpu --context 2048 --kv q8_0";
    STARTUPINFOW si = {}; si.cb = sizeof(si); si.dwFlags = STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi = {};
    std::vector<wchar_t> buf(args.begin(), args.end()); buf.push_back(L'\0');
    BOOL ok = CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE,
        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    if (ok) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
    return ok != FALSE;
}

Health ensureConnected(std::wstring& message) {
    Health h = getHealth();
    if (h.ok) { message = L"ok"; return h; }
    message = L"未检测到 RunModel，正在自动启动 AMD 加速服务...";
    if (!startRunModel()) {
        message = L"自动启动 RunModel 失败，请检查 Python 与 RunModel 路径。";
        return h;
    }
    for (int i = 0; i < 45; ++i) {
        Sleep(2000);
        h = getHealth();
        if (h.ok) { message = L"ok"; return h; }
    }
    message = L"服务已启动，但 90 秒内未就绪。";
    return h;
}

// ---------------- 命令知识 ----------------
const std::vector<CmdEntry>& commandKnowledge() {
    static const std::vector<CmdEntry> kb = {
        {L"dir", L"列出当前目录文件和文件夹"},
        {L"cd ..", L"返回上一级目录"},
        {L"cd \\", L"切换到当前盘根目录"},
        {L"tree", L"以树形显示目录结构"},
        {L"mkdir 目录名", L"新建目录"},
        {L"rmdir /s 目录名", L"删除目录及其内容"},
        {L"copy 源文件 目标文件", L"复制文件"},
        {L"xcopy 源 目标 /e", L"复制目录及子目录"},
        {L"robocopy 源 目标 /e", L"可靠复制目录树"},
        {L"move 源文件 目标", L"移动或重命名"},
        {L"del 文件名", L"删除文件"},
        {L"ren 旧名 新名", L"重命名文件"},
        {L"type 文件名", L"查看文本文件内容"},
        {L"findstr \"关键词\" 文件名", L"在文件中搜索文本"},
        {L"echo 文本", L"显示文本"},
        {L"set", L"查看所有环境变量"},
        {L"where 程序名", L"查找可执行文件位置"},
        {L"tasklist", L"列出正在运行的进程"},
        {L"taskkill /im 进程名 /f", L"强制结束进程"},
        {L"netstat -ano", L"查看所有连接和监听端口"},
        {L"netstat -ano | findstr :8080", L"查找占用 8080 端口的进程"},
        {L"ipconfig", L"查看网络配置"},
        {L"ipconfig /all", L"查看完整网络配置"},
        {L"ping 地址", L"测试网络连通性"},
        {L"systeminfo", L"查看系统详细信息"},
        {L"ver", L"查看 Windows 版本"},
        {L"whoami", L"查看当前用户"},
        {L"hostname", L"查看计算机名"},
        {L"cls", L"清屏"},
        {L"attrib 文件名", L"查看或修改文件属性"},
        {L"fc 文件1 文件2", L"比较两个文件"},
        {L"date /t", L"显示当前日期"},
        {L"time /t", L"显示当前时间"},
        {L"start 程序名", L"启动程序或打开文件"},
        {L"chcp 65001", L"设置 UTF-8 编码"},
    };
    return kb;
}

std::wstring buildSystemPromptUtf8() {
    static std::wstring prompt = []() {
        std::wstring p = L"你是 Windows CMD 的智能命令行补全引擎。\n"
            L"用户会给出当前目录、最近执行过的命令和当前输入。\n"
            L"任务：返回一条最可能、完整、安全的 Windows CMD 命令，直接补全当前输入。\n"
            L"严格：只输出命令本身一行，不要解释、不要 markdown、不要代码块、不要引号包裹。\n"
            L"当前输入是中文时，把它翻译成对应的 Windows 命令。当前输入为空时，根据上下文给出最有用的下一条命令。\n"
            L"内置命令知识：\n";
        for (auto& e : commandKnowledge())
            p += L"- " + e.cmd + L" : " + e.desc + L"\n";
        return p;
    }();
    return prompt;
}

static std::wstring jsonEscape(const std::wstring& s) {
    std::wstring out;
    for (wchar_t c : s) {
        switch (c) {
            case L'\\': out += L"\\\\"; break;
            case L'"': out += L"\\\""; break;
            case L'\n': out += L"\\n"; break;
            case L'\r': out += L"\\r"; break;
            case L'\t': out += L"\\t"; break;
            default: out += c;
        }
    }
    return out;
}

std::wstring cleanCommand(std::wstring raw) {
    std::wstring s = raw;
    size_t p = s.find(L"</think>");
    if (p != std::wstring::npos) s = s.substr(p + 8);
    // trim
    size_t a = s.find_first_not_of(L" \t\r\n`");
    size_t b = s.find_last_not_of(L" \t\r\n`");
    if (a == std::wstring::npos) return L"";
    s = s.substr(a, b - a + 1);
    std::wstringstream ss(s);
    std::wstring line;
    while (std::getline(ss, line)) {
        std::wstring t = line;
        size_t ta = t.find_first_not_of(L" \t\r");
        size_t tb = t.find_last_not_of(L" \t\r");
        if (ta == std::wstring::npos) continue;
        t = t.substr(ta, tb - ta + 1);
        if (t.rfind(L"```", 0) == 0) continue;
        if (t.rfind(L"说明:", 0) == 0 || t.rfind(L"CMD:", 0) == 0) continue;
        return t;
    }
    return L"";
}

static std::wstring lower(std::wstring s) {
    for (auto& c : s) c = (wchar_t)towlower(c);
    return s;
}

std::wstring localSuggest(const std::wstring& input) {
    std::wstring in = lower(input);
    if (in.empty()) return L"dir";
    for (auto& e : commandKnowledge()) {
        std::wstring name = e.cmd;
        size_t sp = name.find(L' ');
        if (sp != std::wstring::npos) name = name.substr(0, sp);
        if (lower(name).rfind(in, 0) == 0) return e.cmd;
    }
    struct Pair { const wchar_t* kw; const wchar_t* cmd; };
    static const Pair map[] = {
        {L"端口", L"netstat -ano"}, {L"占用", L"netstat -ano | findstr :8080"},
        {L"进程", L"tasklist"}, {L"文件", L"dir"}, {L"目录", L"dir"},
        {L"ip", L"ipconfig"}, {L"网络", L"ipconfig /all"},
        {L"环境变量", L"set"}, {L"系统信息", L"systeminfo"},
        {L"清屏", L"cls"}, {L"查找", L"where 程序名"}, {L"时间", L"time /t"},
        {L"日期", L"date /t"},
    };
    for (auto& p : map) if (in.find(lower(p.kw)) != std::wstring::npos) return p.cmd;
    return L"";
}

std::wstring complete(const std::wstring& input,
                      const std::wstring& cwd,
                      const std::vector<std::wstring>& history,
                      const std::wstring& model) {
    std::wstring hist;
    int start = (int)history.size() - 5; if (start < 0) start = 0;
    for (int i = start; i < (int)history.size(); ++i)
        hist += std::to_wstring(i + 1) + L". " + history[i] + L"\n";
    if (hist.empty()) hist = L"（无）";

    std::wstring user = L"当前目录: " + cwd + L"\n最近命令:\n" + hist +
        L"\n当前输入: " + input + L"\n请只返回一条完整命令：";

    std::string body = "{\"model\":\"" + wideToUtf8(model) + "\","
        "\"messages\":["
        "{\"role\":\"system\",\"content\":\"" + wideToUtf8(jsonEscape(buildSystemPromptUtf8())) + "\"},"
        "{\"role\":\"user\",\"content\":\"" + wideToUtf8(jsonEscape(user)) + "\"}],"
        "\"temperature\":0.1,\"max_tokens\":96,\"stream\":false}";

    std::string resp;
    if (!httpRequest(L"POST", L"/chat/completions", body, resp, 60000)) return L"";
    // choices[0].message.content —— 取第一个 content 字段
    std::string content = jsonString(resp, "content");
    std::wstring cmd = cleanCommand(utf8ToWide(content));
    return cmd;
}
