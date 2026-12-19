#include "engine.h"
#include <windows.h>
#include <shellapi.h>
#include <conio.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cwchar>
#include <cwctype>
#include <sstream>
#include <thread>
#include <vector>

// ---------------- 控制台颜色（ANSI 256/真彩，浅色主题） ----------------
// 使用 truecolor 序列，兼容 Windows Terminal / 新版 conhost
#define C_RESET  "\x1b[0m"
#define C_BOLD   "\x1b[1m"
#define C_DIM    "\x1b[2m"
#define C_PURPLE "\x1b[38;2;108;99;211m"   /* 品牌紫 */
#define C_GREEN  "\x1b[38;2;22;163;106m"   /* 提示符绿 */
#define C_GRAY   "\x1b[38;2;150;156;170m"  /* 幽灵灰 */
#define C_INK    "\x1b[38;2;40;46;60m"     /* 正文深墨 */
#define C_RED    "\x1b[38;2;214;64;64m"
#define C_CYAN   "\x1b[38;2;32;132;160m"
#define C_BG_TITLE "\x1b[48;2;108;99;211m"
#define C_WHITE  "\x1b[38;2;255;255;255m"

static void enableVT() {
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD mode = 0;
    if (GetConsoleMode(h, &mode)) SetConsoleMode(h, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
    HANDLE hi = GetStdHandle(STD_INPUT_HANDLE);
    if (GetConsoleMode(hi, &mode)) SetConsoleMode(hi, mode & ~ENABLE_LINE_INPUT & ~ENABLE_ECHO_INPUT);
}

static void put(const char* s) { fputs(s, stdout); fflush(stdout); }
static void putw(const std::wstring& s) {
    // 用 UTF-8 输出，配合 VT
    std::string u;
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    u.resize(n);
    WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), &u[0], n, nullptr, nullptr);
    fwrite(u.data(), 1, u.size(), stdout);
    fflush(stdout);
}

// ---------------- 全局状态 ----------------
static std::wstring g_input, g_ghost;
static std::vector<std::wstring> g_history;
static int g_histIdx = 0;
static std::wstring g_cwd;
static std::atomic<bool> g_suggesting{false};
static std::wstring g_pendingGhost;
static std::atomic<unsigned long long> g_ghostVer{0};
static unsigned long long g_shownVer = 0;
static std::atomic<bool> g_exit{false};
static Engine* g_engine = nullptr;
static Config g_cfg;
static DWORD g_lastEdit = 0;
static bool g_dirty = false;   // 输入已改变，等待停顿后补全

static std::wstring trim(const std::wstring& s) {
    size_t a = s.find_first_not_of(L" \t\r\n"), b = s.find_last_not_of(L" \t\r\n");
    return a == std::wstring::npos ? L"" : s.substr(a, b - a + 1);
}
static std::wstring lower(std::wstring s) { for (auto& c : s) c = (wchar_t)towlower(c); return s; }

static void banner(const EngineStatus& st) {
    put("\n");
    put(C_BG_TITLE C_WHITE C_BOLD "  AICMD  " C_RESET "  " C_PURPLE C_BOLD "AI 智能命令行终端" C_RESET "\n");
    put(C_DIM "  推荐命令由本机 llama-server 上的模型生成，服务随程序自动启停" C_RESET "\n\n");
    put(C_GREEN "  ● 引擎已就绪" C_RESET C_INK "   ");
    putw(st.deviceLabel + L"  ·  " + st.model + L"  ·  ctx " + std::to_wstring(st.context) + L"  ·  KV " + st.kvType);
    put("\n");
    put(C_DIM C_CYAN "  提示:" C_RESET C_DIM " 输入中文需求直接回车；Tab 接受推荐；↑↓ 历史；Esc 清除；exit 退出" C_RESET "\n\n");
}

// ---------------- 渲染当前输入行 ----------------
static void renderLine() {
    put("\r\x1b[2K");                 // 清整行
    put(C_GREEN C_BOLD);
    putw(g_cwd + L"> ");
    put(C_RESET);
    putw(g_input);
    if (!g_ghost.empty()) {
        put(" ");              // 中文指令与推荐之间默认空一格
        put(C_GRAY);
        putw(g_ghost);
        put(C_RESET);
        // 光标移回输入末尾（含分隔空格占的 1 列）
        int n = 1;
        for (wchar_t c : g_ghost) n += (c >= 0x2E80) ? 2 : 1;
        if (n > 0) printf("\x1b[%dD", n);
    }
    fflush(stdout);
}

// ---------------- 异步补全 ----------------
static void requestSuggest() {
    if (g_suggesting.load()) return;
    g_suggesting.store(true);
    std::wstring snapshot = g_input;
    std::wstring cwd = g_cwd;
    std::vector<std::wstring> hist(g_history.end() - std::min((size_t)5, g_history.size()), g_history.end());
    std::thread([snapshot, cwd, hist]() {
        std::wstring r;
        try { r = g_engine->complete(snapshot, cwd, hist); } catch (...) { r = L""; }
        if (r.empty()) r = localSuggest(snapshot, cwd);   // 本地兜底（结合当前工作目录）
        g_pendingGhost = r;
        g_ghostVer.fetch_add(1);
        g_suggesting.store(false);
    }).detach();
}

// ---------------- 命令执行（同步捕获输出） ----------------
static void runCommand(const std::wstring& raw) {
    std::wstring cmd = trim(raw);
    if (cmd.empty()) return;
    g_history.push_back(cmd);
    g_histIdx = (int)g_history.size();

    put("\n");
    std::wstring low = lower(cmd);
    if (low == L"exit" || low == L"quit") { g_exit.store(true); return; }
    if (low == L"help" || low == L"?") {
        put(C_CYAN "  AICMD 命令:" C_RESET "\n");
        put("    cd / cls / history / status / help / exit\n");
        put("    Enter 执行推荐  Tab 接受  ↑↓ 历史  Esc 清除\n\n");
        return;
    }
    if (low == L"cls" || low == L"clear") { put("\x1b[2J\x1b[H"); return; }
    if (low == L"history") {
        int s = std::max(0, (int)g_history.size() - 15);
        for (int i = s; i < (int)g_history.size(); ++i) {
            put(C_DIM "  "); put(std::to_string(i+1).c_str()); put("  " C_RESET);
            putw(g_history[i]); put("\n");
        }
        put("\n"); return;
    }
    if (low == L"status") {
        EngineStatus st = g_engine->status();
        put(C_GREEN "  ● 引擎" C_RESET C_INK "  ");
        putw(st.healthy ? L"在线" : L"离线"); put("\n");
        put(C_INK "  设备  "); putw(st.deviceLabel); put("\n");
        put(C_INK "  模型  "); putw(st.model); put("\n\n");
        return;
    }
    if (low == L"cd" || low.rfind(L"cd ", 0) == 0) {
        std::wstring t = trim(cmd.substr(2));
        if (t.rfind(L"/d", 0) == 0) t = trim(t.substr(2));
        if (!t.empty() && t.front() == L'"') t.erase(0, 1);
        if (!t.empty() && t.back() == L'"') t.pop_back();
        if (t.empty()) { putw(g_cwd); put("\n\n"); return; }
        wchar_t b[MAX_PATH] = {};
        if (SetCurrentDirectoryW(t.c_str())) { GetCurrentDirectoryW(MAX_PATH, b); g_cwd = b; }
        else { put(C_RED "  切换目录失败: " C_RESET); putw(t); put("\n"); }
        put("\n"); return;
    }

    // 外部命令：cmd /c，管道捕获输出（同步，避免丢输出）
    HANDLE hRead, hWrite;
    SECURITY_ATTRIBUTES sa = { sizeof(sa), nullptr, TRUE };
    if (!CreatePipe(&hRead, &hWrite, &sa, 0)) { put(C_RED "  无法创建管道\n" C_RESET); return; }
    SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);
    std::wstring line = L"cmd.exe /c " + cmd;
    std::vector<wchar_t> buf(line.begin(), line.end()); buf.push_back(L'\0');
    STARTUPINFOW si = {}; si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.hStdOutput = hWrite; si.hStdError = hWrite; si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi = {};
    BOOL ok = CreateProcessW(nullptr, buf.data(), nullptr, nullptr, TRUE,
        CREATE_NO_WINDOW, nullptr, g_cwd.c_str(), &si, &pi);
    CloseHandle(hWrite);
    if (!ok) { put(C_RED "  命令执行失败\n" C_RESET); CloseHandle(hRead); return; }
    CloseHandle(pi.hThread);
    std::string rawOut; char chunk[8192]; DWORD n = 0;
    while (ReadFile(hRead, chunk, sizeof(chunk), &n, nullptr) && n > 0) rawOut.append(chunk, n);
    CloseHandle(hRead);
    WaitForSingleObject(pi.hProcess, 5000);
    CloseHandle(pi.hProcess);

    std::wstring out = codepageToWide(rawOut, CP_OEMCP);
    if (!out.empty()) {
        std::wstringstream ss(out); std::wstring l;
        while (std::getline(ss, l)) {
            if (!l.empty() && l.back() == L'\r') l.pop_back();
            put(C_INK); putw(l); put(C_RESET "\n");
        }
    }
    put("\n");
}

// 自检：验证引擎拉起、补全返回和命令输出捕获整条链路
static int verifyMode() {
    Config cfg; std::wstring err;
    if (!loadConfig(cfg, err)) { putw(L"config fail: " + err + L"\n"); return 1; }
    Engine e(cfg); std::wstring msg;
    if (!e.start(msg)) { putw(L"engine fail: " + msg + L"\n"); return 1; }
    put("VERIFY_ENGINE_OK\n");
    EngineStatus st = e.status();
    putw(L"VERIFY_STATUS " + st.deviceLabel + L" | " + st.model + L" | ctx " + std::to_wstring(st.context) + L"\n");
    std::wstring ai = e.complete(L"查看端口占用", L"C:\\", {});
    putw(L"VERIFY_AI " + ai + L"\n");
    put("VERIFY_CMD_BEGIN\n");
    g_engine = &e;
    wchar_t cb[MAX_PATH] = {}; GetCurrentDirectoryW(MAX_PATH, cb); g_cwd = cb;
    runCommand(L"echo AICMD_OUTPUT_CAPTURE_OK");
    put("VERIFY_CMD_END\n");
    e.stop();
    return 0;
}

int wmain() {
    enableVT();
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);

    int argc = 0; LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argc > 1 && argv && wcscmp(argv[1], L"--render") == 0) {
        // 渲染自检：验证中文指令与推荐之间空一格（输出可重定向到文件检查）
        g_cwd = L"C:\\demo";
        g_input = L"查看端口占用";
        g_ghost = L"netstat -ano";
        renderLine();
        put("\n");
        if (argv) LocalFree(argv);
        return 0;
    }
    if (argc > 1 && argv && wcscmp(argv[1], L"--verify") == 0) {
        int r = verifyMode();
        if (argv) LocalFree(argv);
        return r;
    }
    if (argv) LocalFree(argv);

    // 加载配置
    Config cfg; std::wstring err;
    if (!loadConfig(cfg, err)) {
        put(C_RED "  [AICMD 配置错误] " C_RESET); putw(err); put("\n");
        put(C_DIM "  请编辑 AICMD 目录下的 config.json\n" C_RESET);
        system("pause");
        return 1;
    }
    g_cfg = cfg;

    // 启动引擎
    put(C_PURPLE "  AICMD 正在按配置加载模型...\n" C_RESET);
    put(C_DIM "  模型: " C_RESET); putw(cfg.modelPath); put("\n");
    Engine engine(cfg);
    g_engine = &engine;
    std::wstring msg;
    if (!engine.start(msg)) {
        put(C_RED "  [引擎启动失败] " C_RESET); putw(msg); put("\n");
        put(C_DIM "  详见 llama-server.log\n" C_RESET);
        system("pause");
        return 1;
    }

    EngineStatus st = engine.status();
    banner(st);

    wchar_t b[MAX_PATH] = {};
    GetCurrentDirectoryW(MAX_PATH, b);
    g_cwd = b;
    g_histIdx = 0;

    renderLine();
    while (!g_exit.load()) {
        // 检查并刷新异步补全
        if (g_ghostVer.load() != g_shownVer) {
            g_shownVer = g_ghostVer.load();
            g_ghost = g_pendingGhost;
            renderLine();
        }

        // 输入停顿超过延迟后触发补全
        if (g_dirty && !g_suggesting.load() &&
            GetTickCount() - g_lastEdit >= (DWORD)g_cfg.suggestDelayMs) {
            g_dirty = false;
            requestSuggest();
        }

        HANDLE hin = GetStdHandle(STD_INPUT_HANDLE);
        if (WaitForSingleObject(hin, 40) != WAIT_OBJECT_0) continue;  // 40ms 轮询刷新补全

        INPUT_RECORD rec; DWORD cnt = 0;
        if (!ReadConsoleInputW(hin, &rec, 1, &cnt) || cnt == 0) continue;
        if (rec.EventType != KEY_EVENT || !rec.Event.KeyEvent.bKeyDown) continue;

        WORD vk = rec.Event.KeyEvent.wVirtualKeyCode;
        WCHAR ch = rec.Event.KeyEvent.uChar.UnicodeChar;
        DWORD ctrl = rec.Event.KeyEvent.dwControlKeyState;

        if (vk == 'C' && (ctrl & (LEFT_CTRL_PRESSED | RIGHT_CTRL_PRESSED))) {
            put("^C\n"); g_exit.store(true); break;
        }
        if (vk == VK_RETURN) {
            std::wstring cmd = g_ghost.empty() ? trim(g_input) : g_ghost;
            g_input.clear(); g_ghost.clear(); g_pendingGhost.clear();
            g_ghostVer.fetch_add(1); g_shownVer = g_ghostVer.load();
            g_suggesting.store(false);
            renderLine();
            runCommand(cmd);
            if (g_exit.load()) break;
            renderLine();
            continue;
        }
        if (vk == VK_BACK) {
            if (!g_input.empty()) g_input.pop_back();
            g_ghost.clear(); g_pendingGhost.clear(); g_suggesting.store(false);
            renderLine(); continue;
        }
        if (vk == VK_TAB) {
            if (!g_ghost.empty()) { g_input = g_ghost; g_ghost.clear(); g_suggesting.store(false); }
            renderLine(); continue;
        }
        if (vk == VK_ESCAPE) { g_ghost.clear(); g_suggesting.store(false); renderLine(); continue; }
        if (vk == VK_UP) {
            if (!g_history.empty()) {
                if (g_histIdx > 0) --g_histIdx;
                g_input = g_history[g_histIdx]; g_ghost.clear(); g_suggesting.store(false);
                renderLine();
            }
            continue;
        }
        if (vk == VK_DOWN) {
            if (g_histIdx < (int)g_history.size() - 1) { ++g_histIdx; g_input = g_history[g_histIdx]; }
            else { g_histIdx = (int)g_history.size(); g_input.clear(); }
            g_ghost.clear(); g_suggesting.store(false); renderLine(); continue;
        }
        if (ch >= 32 && ch != 127) {
            g_input += ch;
            g_ghost.clear(); g_pendingGhost.clear();
            renderLine();
            g_lastEdit = GetTickCount();
            g_dirty = true;
        }
    }

    put("\n" C_PURPLE "  已退出 AICMD。\n" C_RESET);
    engine.stop();
    return 0;
}
