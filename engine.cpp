#include "engine.h"
#include <winhttp.h>
#include <cstdlib>
#include <cwctype>
#include <sstream>

#pragma comment(lib, "winhttp.lib")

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

// ---------------- 轻量 JSON ----------------
static size_t findKey(const std::string& j, const std::string& key, size_t from = 0) {
    return j.find("\"" + key + "\"", from);
}
// 解析 key 的字符串值，支持 \uXXXX（含代理对）与常规转义
static std::string jsonString(const std::string& j, const std::string& key) {
    size_t k = findKey(j, key);
    if (k == std::string::npos) return "";
    size_t colon = j.find(':', k + key.size() + 2);
    if (colon == std::string::npos) return "";
    size_t q = j.find('"', colon + 1);
    if (q == std::string::npos) return "";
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
                    if (i + 4 >= j.size()) break;
                    unsigned cp = strtoul(j.substr(i + 1, 4).c_str(), nullptr, 16);
                    i += 4;
                    if (cp >= 0xD800 && cp <= 0xDBFF && i + 6 < j.size() && j[i+1] == '\\' && j[i+2] == 'u') {
                        unsigned lo = strtoul(j.substr(i + 3, 4).c_str(), nullptr, 16);
                        i += 6;
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    }
                    if (cp < 0x80) out += (char)cp;
                    else if (cp < 0x800) { out += (char)(0xC0|(cp>>6)); out += (char)(0x80|(cp&0x3F)); }
                    else if (cp < 0x10000) { out += (char)(0xE0|(cp>>12)); out += (char)(0x80|((cp>>6)&0x3F)); out += (char)(0x80|(cp&0x3F)); }
                    else { out += (char)(0xF0|(cp>>18)); out += (char)(0x80|((cp>>12)&0x3F)); out += (char)(0x80|((cp>>6)&0x3F)); out += (char)(0x80|(cp&0x3F)); }
                    break;
                }
                default: out += n;
            }
        } else out += c;
    }
    return out;
}
static long long jsonInt(const std::string& j, const std::string& key, long long def = 0) {
    size_t k = findKey(j, key);
    if (k == std::string::npos) return def;
    size_t colon = j.find(':', k + key.size() + 2);
    if (colon == std::string::npos) return def;
    size_t p = colon + 1;
    while (p < j.size() && (j[p] == ' ' || j[p] == '\t')) ++p;
    size_t s = p;
    if (p < j.size() && (j[p] == '-' || j[p] == '+')) ++p;
    while (p < j.size() && j[p] >= '0' && j[p] <= '9') ++p;
    if (p == s) return def;
    return strtoll(j.substr(s, p - s).c_str(), nullptr, 10);
}
static bool fileExists(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

// ---------------- 配置 ----------------
std::wstring exeDir() {
    wchar_t buf[MAX_PATH] = {};
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    std::wstring full(buf, n);
    size_t p = full.find_last_of(L"\\/");
    return p == std::wstring::npos ? full : full.substr(0, p);
}

bool loadConfig(Config& cfg, std::wstring& error) {
    std::wstring path = exeDir() + L"\\config.json";
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        error = L"找不到配置文件: " + path;
        return false;
    }
    DWORD size = GetFileSize(h, nullptr);
    std::string raw(size, '\0');
    DWORD read = 0;
    ReadFile(h, &raw[0], size, &read, nullptr);
    CloseHandle(h);
    raw.resize(read);

    cfg.modelPath = utf8ToWide(jsonString(raw, "model_path"));
    cfg.modelAlias = utf8ToWide(jsonString(raw, "model_alias"));
    cfg.serverBinary = utf8ToWide(jsonString(raw, "server_binary"));
    cfg.kvType = utf8ToWide(jsonString(raw, "kv_type"));
    cfg.host = utf8ToWide(jsonString(raw, "host"));
    cfg.context = (int)jsonInt(raw, "context", 2048);
    cfg.threads = (int)jsonInt(raw, "threads", 8);
    cfg.gpuLayers = (int)jsonInt(raw, "gpu_layers", 999);
    cfg.port = (int)jsonInt(raw, "port", 8080);
    cfg.maxTokens = (int)jsonInt(raw, "max_tokens", 96);
    cfg.suggestDelayMs = (int)jsonInt(raw, "suggest_delay_ms", 350);

    if (cfg.modelPath.empty() || cfg.serverBinary.empty()) {
        error = L"config.json 缺少 model_path 或 server_binary";
        return false;
    }
    if (!fileExists(cfg.modelPath)) {
        error = L"模型文件不存在: " + cfg.modelPath;
        return false;
    }
    if (!fileExists(cfg.serverBinary)) {
        error = L"llama-server 不存在: " + cfg.serverBinary;
        return false;
    }
    if (cfg.modelAlias.empty()) cfg.modelAlias = L"local-model";
    return true;
}

// ---------------- HTTP ----------------
static void splitHost(const std::wstring& url, std::wstring& host, INTERNET_PORT& port) {
    size_t s = url.find(L"://");
    size_t start = s == std::wstring::npos ? 0 : s + 3;
    size_t slash = url.find(L'/', start);
    std::wstring auth = url.substr(start, slash == std::wstring::npos ? std::wstring::npos : slash - start);
    size_t colon = auth.find(L':');
    if (colon == std::wstring::npos) { host = auth; port = 80; }
    else { host = auth.substr(0, colon); port = (INTERNET_PORT)wcstoul(auth.substr(colon+1).c_str(), nullptr, 10); }
}

static bool httpRequest(const std::wstring& base, const std::wstring& endpoint,
                        const std::string& body, std::string& out, int timeoutMs) {
    std::wstring host; INTERNET_PORT port;
    splitHost(base, host, port);
    HINTERNET sess = WinHttpOpen(L"AICMD/2.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!sess) return false;
    WinHttpSetTimeouts(sess, timeoutMs, timeoutMs, timeoutMs, timeoutMs);
    HINTERNET conn = WinHttpConnect(sess, host.c_str(), port, 0);
    if (!conn) { WinHttpCloseHandle(sess); return false; }
    HINTERNET req = WinHttpOpenRequest(conn, body.empty() ? L"GET" : L"POST",
        endpoint.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
    if (!req) { WinHttpCloseHandle(conn); WinHttpCloseHandle(sess); return false; }
    LPCWSTR headers = L"Content-Type: application/json\r\nAccept: application/json\r\n";
    BOOL ok = body.empty()
        ? WinHttpSendRequest(req, headers, (DWORD)-1, nullptr, 0, 0, 0)
        : WinHttpSendRequest(req, headers, (DWORD)-1, (LPVOID)body.data(), (DWORD)body.size(), (DWORD)body.size(), 0);
    bool success = false;
    if (ok && WinHttpReceiveResponse(req, nullptr)) {
        DWORD status = 0, sz = sizeof(status);
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);
        out.clear();
        char buf[8192]; DWORD n = 0;
        while (WinHttpReadData(req, buf, sizeof(buf), &n) && n > 0) out.append(buf, n);
        success = status >= 200 && status < 300;
    }
    WinHttpCloseHandle(req); WinHttpCloseHandle(conn); WinHttpCloseHandle(sess);
    return success;
}

// ---------------- 引擎 ----------------
Engine::Engine(const Config& cfg) : cfg_(cfg) {}
Engine::~Engine() { stop(); }

std::wstring Engine::baseUrl() const {
    return L"http://" + cfg_.host + L":" + std::to_wstring(cfg_.port);
}

bool Engine::running() const {
    if (!proc_) return false;
    return WaitForSingleObject(proc_, 0) == WAIT_TIMEOUT;
}

bool Engine::start(std::wstring& message) {
    // 拼接 llama-server 启动参数，参数名以 llama.cpp 当前版本的 --help 为准
    std::wstring args = L"\"" + cfg_.serverBinary + L"\""
        + L" -m \"" + cfg_.modelPath + L"\""
        + L" -c " + std::to_wstring(cfg_.context)
        + L" -t " + std::to_wstring(cfg_.threads)
        + L" --parallel 1"
        + L" --host " + cfg_.host
        + L" --port " + std::to_wstring(cfg_.port)
        + L" --no-webui"
        + L" --alias " + cfg_.modelAlias;
    if (cfg_.gpuLayers > 0) args += L" -ngl " + std::to_wstring(cfg_.gpuLayers);
    if (!cfg_.kvType.empty() && cfg_.kvType != L"f16")
        args += L" --cache-type-k " + cfg_.kvType + L" --cache-type-v " + cfg_.kvType;
    // 关闭思考过程：把 <think> 内容移到 reasoning_content，避免占用 max_tokens
    args += L" --reasoning-format deepseek";
    args += L" --reasoning-budget 0";

    std::wstring logPath = exeDir() + L"\\llama-server.log";
    STARTUPINFOW si = {}; si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    HANDLE hLog = CreateFileW(logPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
        nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    si.hStdOutput = hLog; si.hStdError = hLog; si.hStdInput = nullptr;
    PROCESS_INFORMATION pi = {};
    std::vector<wchar_t> buf(args.begin(), args.end()); buf.push_back(L'\0');
    BOOL ok = CreateProcessW(nullptr, buf.data(), nullptr, nullptr, TRUE,
        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    if (hLog != INVALID_HANDLE_VALUE) CloseHandle(hLog);
    if (!ok) {
        message = L"启动 llama-server 失败，错误码 " + std::to_wstring(GetLastError());
        return false;
    }
    CloseHandle(pi.hThread);
    proc_ = pi.hProcess;

    // 轮询 /health，最多 180 秒
    std::string body;
    for (int i = 0; i < 180; ++i) {
        if (!running()) {
            message = L"llama-server 启动后退出，请查看 llama-server.log";
            stop();
            return false;
        }
        if (httpRequest(baseUrl(), L"/health", "", body, 2000)) {
            message = L"ok";
            return true;
        }
        Sleep(1000);
    }
    message = L"引擎 180 秒内未就绪，请查看 llama-server.log";
    stop();
    return false;
}

void Engine::stop() {
    if (proc_) {
        TerminateProcess(proc_, 0);
        CloseHandle(proc_);
        proc_ = nullptr;
    }
}

EngineStatus Engine::status() {
    EngineStatus st;
    std::string body;
    if (!httpRequest(baseUrl(), L"/health", "", body, 3000)) return st;
    st.healthy = true;

    // llama-server 原生 /health 只返回 {"status":"ok"}，
    // 设备、模型和上下文只能从本地配置推断。
    std::wstring bin = cfg_.serverBinary;
    std::wstring low = bin;
    for (auto& c : low) c = (wchar_t)towlower(c);
    if (low.find(L"vulkan") != std::wstring::npos) {
        st.backend = L"vulkan";
        st.deviceLabel = L"GPU (Vulkan)";
    } else if (low.find(L"hip") != std::wstring::npos) {
        st.backend = L"hip";
        st.deviceLabel = L"GPU (HIP)";
    } else if (low.find(L"cuda") != std::wstring::npos) {
        st.backend = L"cuda";
        st.deviceLabel = L"GPU (CUDA)";
    } else {
        st.backend = L"cpu";
        st.deviceLabel = L"CPU";
    }
    st.model = cfg_.modelAlias;
    st.context = cfg_.context;
    st.kvType = cfg_.kvType;
    // 个别服务端会在 health 里额外返回这些字段，有的话优先采用
    std::wstring label = utf8ToWide(jsonString(body, "device_label"));
    if (!label.empty()) st.deviceLabel = label;
    std::wstring model = utf8ToWide(jsonString(body, "model"));
    if (!model.empty()) st.model = model;
    long long ctx = jsonInt(body, "size", 0);
    if (ctx > 0) st.context = (int)ctx;
    st.generatedTotal = jsonInt(body, "generated_total", 0);
    return st;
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
static std::wstring cleanCommand(std::wstring raw) {
    size_t p = raw.find(L"</think>");
    if (p != std::wstring::npos) raw = raw.substr(p + 8);
    size_t a = raw.find_first_not_of(L" \t\r\n`");
    size_t b = raw.find_last_not_of(L" \t\r\n`");
    if (a == std::wstring::npos) return L"";
    raw = raw.substr(a, b - a + 1);
    std::wstringstream ss(raw);
    std::wstring line;
    while (std::getline(ss, line)) {
        size_t ta = line.find_first_not_of(L" \t\r");
        size_t tb = line.find_last_not_of(L" \t\r");
        if (ta == std::wstring::npos) continue;
        line = line.substr(ta, tb - ta + 1);
        if (line.rfind(L"```", 0) == 0) continue;
        if (line.rfind(L"说明:", 0) == 0 || line.rfind(L"CMD:", 0) == 0) continue;
        return line;
    }
    return L"";
}
static std::wstring lower(std::wstring s) {
    for (auto& c : s) c = (wchar_t)towlower(c);
    return s;
}

// ---------------- 目录上下文扫描 ----------------
// 逻辑放在 engine.cpp，AI 提示词与本地兜底共用同一套目录特征判断
static bool dirEntryExists(const std::wstring& dir, const std::wstring& name) {
    std::wstring p = dir;
    if (!p.empty() && p.back() != L'\\') p += L'\\';
    p += name;
    return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES;
}
static bool dirHasExt(const std::wstring& dir, const std::wstring& ext) {
    std::wstring pattern = dir;
    if (!pattern.empty() && pattern.back() != L'\\') pattern += L'\\';
    pattern += L"*" + ext;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    FindClose(h);
    return true;
}

// 返回形如：项目类型: Git仓库 CMake项目；顶层: src/ main.cpp CMakeLists.txt
std::wstring scanCwd(const std::wstring& cwd) {
    if (cwd.empty()) return L"";
    std::wstring feats;
    if (dirEntryExists(cwd, L".git")) feats += L"Git仓库 ";
    if (dirEntryExists(cwd, L"CMakeLists.txt")) feats += L"CMake项目 ";
    if (dirHasExt(cwd, L".sln") || dirHasExt(cwd, L".vcxproj")) feats += L"VisualStudio项目 ";
    if (dirEntryExists(cwd, L"package.json")) feats += L"Node项目 ";
    if (dirEntryExists(cwd, L"requirements.txt") || dirEntryExists(cwd, L"pyproject.toml")) feats += L"Python项目 ";
    if (dirEntryExists(cwd, L"go.mod")) feats += L"Go项目 ";
    if (dirEntryExists(cwd, L"pom.xml") || dirEntryExists(cwd, L"build.gradle")) feats += L"Java项目 ";
    if (dirEntryExists(cwd, L"Makefile") || dirEntryExists(cwd, L"makefile")) feats += L"Make项目 ";

    std::wstring pattern = cwd;
    if (!pattern.empty() && pattern.back() != L'\\') pattern += L'\\';
    pattern += L"*";
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
    std::wstring dirs, files;
    int dc = 0, fc = 0;
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            if (isDir) { if (dc++ < 12) dirs += std::wstring(fd.cFileName) + L"/ "; }
            else       { if (fc++ < 16) files += std::wstring(fd.cFileName) + L" "; }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    std::wstring out = L"项目类型: " + (feats.empty() ? L"普通目录" : feats) + L"\n";
    out += L"当前目录内容: " + dirs + files;
    return out;
}

// 本地兜底：结合目录特征与关键词
std::wstring localSuggest(const std::wstring& input, const std::wstring& cwd) {
    std::wstring in = lower(input);
    std::wstring ctx = lower(scanCwd(cwd));

    struct Rule { const wchar_t* kw; const wchar_t* feat; const wchar_t* cmd; };
    static const Rule rules[] = {
        {L"提交", L"git仓库", L"git add . && git commit -m \"update\""},
        {L"状态", L"git仓库", L"git status"},
        {L"拉取", L"git仓库", L"git pull"},
        {L"推送", L"git仓库", L"git push"},
        {L"克隆", L"git仓库", L"git clone "},
        {L"构建", L"cmake项目", L"cmake -B build && cmake --build build"},
        {L"编译", L"cmake项目", L"cmake --build build"},
        {L"构建", L"visualstudio项目", L"msbuild"},
        {L"编译", L"visualstudio项目", L"msbuild"},
        {L"安装依赖", L"node项目", L"npm install"},
        {L"运行", L"node项目", L"npm start"},
        {L"安装依赖", L"python项目", L"pip install -r requirements.txt"},
        {L"运行", L"python项目", L"python main.py"},
        {L"构建", L"go项目", L"go build ./..."},
        {L"测试", L"go项目", L"go test ./..."},
    };
    for (const auto& r : rules)
        if (in.find(r.kw) != std::wstring::npos && ctx.find(r.feat) != std::wstring::npos)
            return r.cmd;

    struct P { const wchar_t* k; const wchar_t* c; };
    static const P map[] = {
        {L"端口", L"netstat -ano"}, {L"占用", L"netstat -ano | findstr :8080"},
        {L"进程", L"tasklist"}, {L"文件", L"dir"}, {L"目录", L"dir"},
        {L"ip", L"ipconfig"}, {L"网络", L"ipconfig /all"}, {L"环境变量", L"set"},
        {L"系统信息", L"systeminfo"}, {L"清屏", L"cls"}, {L"查找", L"where 程序名"},
        {L"时间", L"time /t"}, {L"日期", L"date /t"},
    };
    if (in.empty()) return L"dir";
    for (const auto& p : map) if (in.find(lower(p.k)) != std::wstring::npos) return p.c;
    return L"";
}

std::wstring Engine::complete(const std::wstring& input,
                              const std::wstring& cwd,
                              const std::vector<std::wstring>& history) {
    std::wstring sys =
        L"你是 Windows CMD 命令行补全引擎。只输出一条安全、常用的完整 CMD 命令，"
        L"不要解释、不要 markdown、不要代码块。中文需求翻译成对应命令。\n"
        L"必须结合【当前目录】的项目类型与文件来推荐：Git仓库用 git；"
        L"Node项目(package.json)用 npm；CMake/VS项目用 cmake/msbuild；"
        L"Python项目用 pip/python；Go项目用 go build/test；"
        L"查看/列出内容时优先针对当前目录里的实际文件给出命令。\n"
        L"常用命令: dir, cd, tree, mkdir, copy, robocopy, move, del, type, findstr, "
        L"set, where, tasklist, taskkill, netstat, ipconfig, ping, systeminfo, "
        L"ver, whoami, hostname, attrib, fc, date /t, time /t, start, chcp 65001, "
        L"git status, npm install, cmake --build build, go build";

    std::wstring hist;
    int start = std::max(0, (int)history.size() - 5);
    for (int i = start; i < (int)history.size(); ++i)
        hist += std::to_wstring(i + 1) + L". " + history[i] + L"\n";
    if (hist.empty()) hist = L"（无）";
    std::wstring user = L"当前目录路径: " + cwd + L"\n" + scanCwd(cwd) +
        L"\n最近命令:\n" + hist +
        L"\n当前输入: " + input + L"\n只返回一条结合当前目录的完整命令：";

    std::string body = "{\"model\":\"" + wideToUtf8(cfg_.modelAlias) + "\","
        "\"messages\":["
        "{\"role\":\"system\",\"content\":\"" + wideToUtf8(jsonEscape(sys)) + "\"},"
        "{\"role\":\"user\",\"content\":\"" + wideToUtf8(jsonEscape(user)) + "\"}],"
        "\"temperature\":0.1,\"max_tokens\":" + std::to_string(cfg_.maxTokens) +
        ",\"stream\":false}";

    std::string resp;
    if (!httpRequest(baseUrl(), L"/v1/chat/completions", body, resp, 60000)) return L"";
    std::string content = jsonString(resp, "content");
    std::wstring cmd = cleanCommand(utf8ToWide(content));
    // 小模型偶尔把中文需求里的占位词原样塞进命令（如 :端口），
    // 含中文字符的结果视为无效，交给上层本地映射兜底。
    for (wchar_t c : cmd) if (c >= 0x4E00 && c <= 0x9FFF) return L"";
    return cmd;
}
