#include "aicmd.h"
#include <windows.h>
#include <shellapi.h>
#include <algorithm>
#include <cstdio>
#include <cwchar>
#include <cwctype>
#include <sstream>
#include <thread>
#include <vector>

#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "user32.lib")

// ================= 自定义消息 =================
#define WM_SUGGEST   (WM_APP + 1)   // 补全结果
#define WM_OUTPUT    (WM_APP + 2)   // 命令输出块
#define WM_CMD_DONE  (WM_APP + 3)   // 命令执行结束
#define WM_CONNECTED (WM_APP + 4)   // 连接状态就绪
#define IDT_SUGGEST  1
#define IDT_CARET    2

// ================= 主题 =================
struct Theme {
    COLORREF bg, title1, title2, titleText, infoBg, infoText;
    COLORREF outBg, prompt, cmdText, ghost, outText, outErr, outOk;
    COLORREF inputBg, statusBg, statusText, caret, pillBg, pillText;
    COLORREF badgeOk, badgeBad;
};
static const Theme LIGHT = {
    RGB(255,255,255), RGB(88,86,214), RGB(139,126,238), RGB(255,255,255),
    RGB(243,244,248), RGB(90,96,120),
    RGB(250,251,253), RGB(5,150,105), RGB(24,32,48), RGB(160,166,180),
    RGB(50,58,74), RGB(200,52,52), RGB(5,150,105),
    RGB(255,255,255), RGB(238,240,246), RGB(120,126,144), RGB(88,86,214),
    RGB(232,230,250), RGB(88,86,214),
    RGB(16,185,129), RGB(220,60,60)
};
static const Theme DARK = {
    RGB(22,24,34), RGB(60,58,140), RGB(96,86,170), RGB(240,242,255),
    RGB(32,35,50), RGB(170,176,200),
    RGB(26,29,42), RGB(80,220,160), RGB(226,232,255), RGB(110,118,140),
    RGB(198,205,235), RGB(255,120,120), RGB(80,220,160),
    RGB(28,31,45), RGB(18,20,30), RGB(120,128,155), RGB(130,120,240),
    RGB(46,44,84), RGB(170,165,255),
    RGB(16,185,129), RGB(220,60,60)
};

// ================= 全局状态 =================
static HWND g_hwnd = nullptr;
static HFONT g_fontUI = nullptr, g_fontBold = nullptr, g_fontMono = nullptr;
static const Theme* g_theme = &LIGHT;
static bool g_caretOn = true;

struct Line { std::wstring text; COLORREF color; };
static std::vector<Line> g_lines;
static int g_scroll = 0;              // 像素滚动偏移（0=顶，越大越向下）
static bool g_follow = true;          // 自动跟随底部

static std::wstring g_input;
static std::wstring g_ghost;
static std::vector<std::wstring> g_history;
static int g_histIdx = 0;
static std::wstring g_cwd;
static std::wstring g_model = L"Qwen3_4B";
static Health g_health;
static std::wstring g_statusLine = L"正在连接 AMD 加速服务...";
static bool g_busy = false;
static std::wstring g_suggestFor;     // 当前补全对应的输入快照

// 布局常量
static const int TITLE_H = 58, INFO_H = 44, INPUT_H = 48, STATUS_H = 30, LINE_H = 22, PAD = 18;

// ================= 工具 =================
static std::wstring trim(const std::wstring& s) {
    size_t a = s.find_first_not_of(L" \t\r\n");
    size_t b = s.find_last_not_of(L" \t\r\n");
    if (a == std::wstring::npos) return L"";
    return s.substr(a, b - a + 1);
}
static std::wstring lower(std::wstring s) {
    for (auto& c : s) c = (wchar_t)towlower(c);
    return s;
}
static void addLine(const std::wstring& text, COLORREF color) {
    g_lines.push_back({ text, color });
    if (g_lines.size() > 3000) g_lines.erase(g_lines.begin(), g_lines.begin() + 1500);
}
static void addSystem(const std::wstring& text) { addLine(L"  " + text, g_theme->infoText); }
static RECT clientRect() { RECT r; GetClientRect(g_hwnd, &r); return r; }
static int outputHeight() {
    RECT r = clientRect();
    return r.bottom - TITLE_H - INFO_H - INPUT_H - STATUS_H;
}

static void makeFonts() {
    if (g_fontUI) DeleteObject(g_fontUI);
    if (g_fontBold) DeleteObject(g_fontBold);
    if (g_fontMono) DeleteObject(g_fontMono);
    g_fontUI = CreateFontW(-16, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
        OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
    g_fontBold = CreateFontW(-18, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET,
        OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
    g_fontMono = CreateFontW(-16, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
        OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, FIXED_PITCH, L"Consolas");
}

// ================= 绘制 =================
static void fill(HDC dc, const RECT& r, COLORREF c) {
    HBRUSH b = CreateSolidBrush(c);
    FillRect(dc, &r, b);
    DeleteObject(b);
}
static void textOut(HDC dc, int x, int y, const std::wstring& s, HFONT f, COLORREF c) {
    HFONT old = (HFONT)SelectObject(dc, f);
    SetTextColor(dc, c);
    SetBkMode(dc, TRANSPARENT);
    TextOutW(dc, x, y, s.c_str(), (int)s.size());
    SelectObject(dc, old);
}
static int textWidth(HDC dc, const std::wstring& s, HFONT f) {
    HFONT old = (HFONT)SelectObject(dc, f);
    SIZE sz = { 0, 0 };
    GetTextExtentPoint32W(dc, s.c_str(), (int)s.size(), &sz);
    SelectObject(dc, old);
    return sz.cx;
}
static void roundRect(HDC dc, int x1, int y1, int x2, int y2, int r, COLORREF c) {
    HBRUSH b = CreateSolidBrush(c);
    HPEN p = CreatePen(PS_SOLID, 1, c);
    HBRUSH ob = (HBRUSH)SelectObject(dc, b);
    HPEN op = (HPEN)SelectObject(dc, p);
    RoundRect(dc, x1, y1, x2, y2, r, r);
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(b); DeleteObject(p);
}

static void draw(HDC dest) {
    RECT rc = clientRect();
    const Theme& t = *g_theme;

    // 双缓冲
    HDC dc = CreateCompatibleDC(dest);
    HBITMAP bmp = CreateCompatibleBitmap(dest, rc.right, rc.bottom);
    HBITMAP ob = (HBITMAP)SelectObject(dc, bmp);

    fill(dc, rc, t.bg);

    // 标题栏渐变
    for (int x = 0; x < rc.right; ++x) {
        double k = (double)x / (rc.right > 1 ? rc.right - 1 : 1);
        int r = (int)(GetRValue(t.title1) * (1 - k) + GetRValue(t.title2) * k);
        int g = (int)(GetGValue(t.title1) * (1 - k) + GetGValue(t.title2) * k);
        int b = (int)(GetBValue(t.title1) * (1 - k) + GetBValue(t.title2) * k);
        RECT col = { x, 0, x + 1, TITLE_H };
        fill(dc, col, RGB(r, g, b));
    }
    // Logo 圆角块 + 文字
    roundRect(dc, PAD, 13, PAD + 34, 45, 8, RGB(255, 255, 255));
    textOut(dc, PAD + 8, 17, L"A", g_fontBold, t.title1);
    textOut(dc, PAD + 46, 15, L"AICMD", g_fontBold, t.titleText);
    textOut(dc, PAD + 122, 20, L"AI 智能终端  ·  光标处推荐，回车即执行", g_fontUI,
        RGB(235, 233, 255));

    // 状态胶囊
    std::wstring pill = g_health.ok ? L"● 已连接 · " + g_health.deviceLabel : L"● 连接中";
    int pw = textWidth(dc, pill, g_fontUI) + 26;
    int px = rc.right - PAD - pw;
    roundRect(dc, px, 16, px + pw, 42, 12, RGB(255, 255, 255));
    textOut(dc, px + 13, 20, pill, g_fontUI,
        g_health.ok ? t.badgeOk : t.badgeBad);

    // 信息条
    RECT info = { 0, TITLE_H, rc.right, TITLE_H + INFO_H };
    fill(dc, info, t.infoBg);
    std::wstring infoText = L"模型  " + g_health.model +
        L"    上下文  " + std::to_wstring(g_health.contextSize) +
        L"    KV  " + g_health.kvType +
        L"    累计生成  " + std::to_wstring(g_health.generatedTotal) + L" tok";
    textOut(dc, PAD, TITLE_H + 12, infoText, g_fontUI, t.infoText);

    // 输出区
    int outTop = TITLE_H + INFO_H;
    int outH = outputHeight();
    RECT outRect = { 0, outTop, rc.right, outTop + outH };
    fill(dc, outRect, t.outBg);

    int total = (int)g_lines.size() * LINE_H;
    int maxScroll = std::max(0, total - outH + LINE_H);
    if (g_follow) g_scroll = maxScroll;
    else g_scroll = std::min(g_scroll, maxScroll);

    IntersectClipRect(dc, outRect.left, outRect.top, outRect.right, outRect.bottom);
    int first = std::max(0, g_scroll / LINE_H - 1);
    for (size_t i = first; i < g_lines.size(); ++i) {
        int y = outTop + PAD / 2 + (int)i * LINE_H - g_scroll;
        if (y > outTop + outH) break;
        if (y < outTop - LINE_H) continue;
        textOut(dc, PAD, y, g_lines[i].text, g_fontUI, g_lines[i].color);
    }
    SelectClipRgn(dc, nullptr);

    // 输入区
    int inTop = outTop + outH;
    RECT inRect = { 0, inTop, rc.right, inTop + INPUT_H };
    fill(dc, inRect, t.inputBg);
    RECT line = { 0, inTop, rc.right, inTop + 1 };
    fill(dc, line, t.pillBg);

    std::wstring prompt = g_cwd + L">";
    textOut(dc, PAD, inTop + 14, prompt, g_fontMono, t.prompt);
    int px2 = PAD + textWidth(dc, prompt, g_fontMono) + 8;
    textOut(dc, px2, inTop + 14, g_input, g_fontUI, t.cmdText);
    int caretX = px2 + textWidth(dc, g_input, g_fontUI);
    textOut(dc, caretX, inTop + 14, g_ghost, g_fontUI, t.ghost);
    if (g_caretOn && !g_busy) {
        RECT c = { caretX, inTop + 13, caretX + 2, inTop + 34 };
        fill(dc, c, t.caret);
    }
    if (g_busy) textOut(dc, rc.right - 120, inTop + 14, L"执行中...", g_fontUI, t.ghost);

    // 状态栏
    int stTop = inTop + INPUT_H;
    RECT st = { 0, stTop, rc.right, stTop + STATUS_H };
    fill(dc, st, t.statusBg);
    textOut(dc, PAD, stTop + 6, g_statusLine, g_fontUI, t.statusText);
    std::wstring keys = L"Enter 执行   Tab 接受   ↑↓ 历史   Esc 清除   F2 主题   Exit 退出";
    int kw = textWidth(dc, keys, g_fontUI);
    textOut(dc, rc.right - PAD - kw, stTop + 6, keys, g_fontUI, t.statusText);

    BitBlt(dest, 0, 0, rc.right, rc.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, ob);
    DeleteObject(bmp);
    DeleteObject(dc);
}

static void redraw() { InvalidateRect(g_hwnd, nullptr, FALSE); }

// ================= 命令执行 =================
struct OutCtx { std::wstring text; COLORREF color; };

static DWORD WINAPI cmdThread(LPVOID param) {
    std::wstring command = *(std::wstring*)param;
    delete (std::wstring*)param;

    HANDLE hRead, hWrite;
    SECURITY_ATTRIBUTES sa = { sizeof(sa), nullptr, TRUE };
    if (!CreatePipe(&hRead, &hWrite, &sa, 0)) {
        PostMessage(g_hwnd, WM_OUTPUT, 0, (LPARAM)new OutCtx{ L"[错误] 无法创建管道", RGB(200,52,52) });
        PostMessage(g_hwnd, WM_CMD_DONE, 0, 0);
        return 0;
    }
    SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);

    std::wstring cmdline = L"cmd.exe /c " + command;
    std::vector<wchar_t> buf(cmdline.begin(), cmdline.end()); buf.push_back(L'\0');
    STARTUPINFOW si = {}; si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.hStdOutput = hWrite; si.hStdError = hWrite; si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi = {};
    BOOL ok = CreateProcessW(nullptr, buf.data(), nullptr, nullptr, TRUE,
        CREATE_NO_WINDOW, nullptr, g_cwd.empty() ? nullptr : g_cwd.c_str(), &si, &pi);
    CloseHandle(hWrite);
    if (!ok) {
        CloseHandle(hRead);
        PostMessage(g_hwnd, WM_OUTPUT, 0, (LPARAM)new OutCtx{ L"[错误] 命令执行失败", RGB(200,52,52) });
        PostMessage(g_hwnd, WM_CMD_DONE, 0, 0);
        return 0;
    }
    CloseHandle(pi.hThread);

    std::string raw;
    char chunk[4096];
    DWORD n = 0;
    while (ReadFile(hRead, chunk, sizeof(chunk), &n, nullptr) && n > 0) {
        raw.append(chunk, n);
    }
    CloseHandle(hRead);
    WaitForSingleObject(pi.hProcess, 3000);
    CloseHandle(pi.hProcess);

    // cmd 输出按 OEM 代码页解码；若含 UTF-8 中文标记则按 UTF-8
    std::wstring out = codepageToWide(raw, CP_OEMCP);
    if (raw.find("\xe4") != std::string::npos && out.find(L"\ufffd") != std::wstring::npos)
        out = utf8ToWide(raw);

    if (!out.empty()) {
        std::wstringstream ss(out);
        std::wstring line;
        while (std::getline(ss, line)) {
            if (!line.empty() && line.back() == L'\r') line.pop_back();
            PostMessage(g_hwnd, WM_OUTPUT, 0, (LPARAM)new OutCtx{ line, g_theme->outText });
        }
    }
    PostMessage(g_hwnd, WM_CMD_DONE, 0, 0);
    return 0;
}

// ================= 补全线程 =================
struct SugCtx {
    std::wstring input, cwd, model;
    std::vector<std::wstring> history;
};
struct SugResult { std::wstring forInput, text; };
static DWORD WINAPI sugThread(LPVOID param) {
    SugCtx* c = (SugCtx*)param;
    std::wstring result;
    try {
        result = complete(c->input, c->cwd, c->history, c->model);
    } catch (...) { result = L""; }
    if (result.empty()) result = localSuggest(c->input);
    SugResult* r = new SugResult;
    r->forInput = c->input;
    r->text = result;
    PostMessage(g_hwnd, WM_SUGGEST, 0, (LPARAM)r);
    delete c;
    return 0;
}

// ================= 连接线程 =================
static DWORD WINAPI connectThread(LPVOID) {
    std::wstring msg;
    Health h = ensureConnected(msg);
    PostMessage(g_hwnd, WM_CONNECTED, 0, (LPARAM)new Health(h));
    return 0;
}

// ================= 执行命令（UI 线程） =================
static void runCommand(const std::wstring& raw) {
    std::wstring cmd = trim(raw);
    if (cmd.empty()) return;
    g_history.push_back(cmd);
    g_histIdx = (int)g_history.size();
    addLine(g_cwd + L"> " + cmd, g_theme->cmdText);

    std::wstring low = lower(cmd);
    if (low == L"exit" || low == L"quit") { PostMessage(g_hwnd, WM_CLOSE, 0, 0); return; }
    if (low == L"help" || low == L"?") {
        addSystem(L"AICMD 智能终端 —— 输入需求或命令，光标处显示灰色推荐，回车执行。");
        addSystem(L"快捷键：Enter 执行  Tab 接受推荐  ↑↓ 历史  Esc 清除  F2 切换主题");
        addSystem(L"内置命令：cd  cls  history  status  help  exit");
        addSystem(L"示例：查看端口占用 / 列出进程 / netstat -ano | findstr :8080");
        return;
    }
    if (low == L"cls" || low == L"clear") { g_lines.clear(); g_scroll = 0; g_follow = true; return; }
    if (low == L"history") {
        for (size_t i = 0; i < g_history.size(); ++i)
            addSystem(std::to_wstring(i + 1) + L". " + g_history[i]);
        return;
    }
    if (low == L"status") {
        addSystem(g_health.ok ? L"已连接 " + baseUrl() : L"未连接");
        addSystem(L"设备  " + g_health.deviceLabel + L" (" + g_health.backend + L")");
        addSystem(L"模型  " + g_health.model + L"   上下文 " + std::to_wstring(g_health.contextSize));
        return;
    }
    if (low == L"cd" || low.rfind(L"cd ", 0) == 0) {
        std::wstring target = trim(cmd.substr(2));
        if (target.rfind(L"/d", 0) == 0) target = trim(target.substr(2));
        if (!target.empty() && target.front() == L'"') target = trim(target.substr(1));
        if (!target.empty() && target.back() == L'"') target.pop_back();
        if (target.empty()) { addSystem(g_cwd); return; }
        wchar_t buf[MAX_PATH] = {};
        if (SetCurrentDirectoryW(target.c_str())) {
            GetCurrentDirectoryW(MAX_PATH, buf);
            g_cwd = buf;
            addSystem(L"当前目录 " + g_cwd);
        } else {
            addLine(L"  切换目录失败: " + target, g_theme->outErr);
        }
        return;
    }

    g_busy = true;
    g_statusLine = L"执行中: " + cmd;
    redraw();
    std::wstring* p = new std::wstring(cmd);
    HANDLE h = CreateThread(nullptr, 0, cmdThread, p, 0, nullptr);
    if (h) CloseHandle(h);
    else { g_busy = false; }
}

static void triggerSuggest() {
    KillTimer(g_hwnd, IDT_SUGGEST);
    SetTimer(g_hwnd, IDT_SUGGEST, 350, nullptr);
}

static void doSuggest() {
    if (g_busy || g_input == g_suggestFor) return;
    g_suggestFor = g_input;
    SugCtx* c = new SugCtx;
    c->input = g_input; c->cwd = g_cwd; c->model = g_model;
    int start = std::max(0, (int)g_history.size() - 5);
    for (int i = start; i < (int)g_history.size(); ++i) c->history.push_back(g_history[i]);
    HANDLE h = CreateThread(nullptr, 0, sugThread, c, 0, nullptr);
    if (h) CloseHandle(h);
}

// ================= 窗口过程 =================
static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        RECT r; GetWindowRect(hwnd, &r);
        int w = r.right - r.left, wh = r.bottom - r.top;
        SetWindowPos(hwnd, nullptr,
            (GetSystemMetrics(SM_CXSCREEN) - w) / 2,
            (GetSystemMetrics(SM_CYSCREEN) - wh) / 2, w, wh, SWP_NOSIZE);
        wchar_t buf[MAX_PATH] = {};
        GetCurrentDirectoryW(MAX_PATH, buf); g_cwd = buf;
        g_model = modelName();
        makeFonts();
        SetTimer(hwnd, IDT_CARET, 500, nullptr);
        addSystem(L"AICMD 已启动 · 正在连接本机 AMD 加速服务");
        HANDLE h = CreateThread(nullptr, 0, connectThread, nullptr, 0, nullptr);
        if (h) CloseHandle(h);
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc = BeginPaint(hwnd, &ps);
        draw(dc); EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_SIZE: redraw(); return 0;
    case WM_SETFOCUS: return 0;
    case WM_TIMER:
        if (wp == IDT_SUGGEST) { KillTimer(hwnd, IDT_SUGGEST); doSuggest(); }
        else if (wp == IDT_CARET) { g_caretOn = !g_caretOn; redraw(); }
        return 0;
    case WM_CHAR: {
        if (g_busy) return 0;
        wchar_t ch = (wchar_t)wp;
        if (ch == L'\r' || ch == L'\n') {
            // 有灰色推荐时回车优先执行推荐命令；否则执行输入内容
            std::wstring cmd = g_ghost.empty() ? trim(g_input) : g_ghost;
            g_input.clear(); g_ghost.clear(); g_suggestFor = L"";
            redraw();
            if (!cmd.empty()) runCommand(cmd);
        } else if (ch == L'\b') {
            if (!g_input.empty()) g_input.pop_back();
            g_ghost.clear(); g_suggestFor = L"";
            triggerSuggest(); redraw();
        } else if (ch == L'\t') {
            if (!g_ghost.empty()) { g_input = g_ghost; g_ghost.clear(); g_suggestFor = g_input; }
            redraw();
        } else if (ch == 0x1B) {
            g_ghost.clear(); g_suggestFor = L""; redraw();
        } else if (ch >= 32) {
            g_input += ch;
            g_ghost.clear();
            triggerSuggest(); redraw();
        }
        return 0;
    }
    case WM_KEYDOWN: {
        if (wp == VK_UP) {
            if (!g_history.empty()) {
                if (g_histIdx > 0) --g_histIdx;
                g_input = g_history[g_histIdx]; g_ghost.clear(); g_suggestFor = L""; redraw();
            }
            return 0;
        }
        if (wp == VK_DOWN) {
            if (g_histIdx < (int)g_history.size() - 1) {
                ++g_histIdx; g_input = g_history[g_histIdx];
            } else { g_histIdx = (int)g_history.size(); g_input.clear(); }
            g_ghost.clear(); g_suggestFor = L""; redraw();
            return 0;
        }
        if (wp == VK_F2) {
            g_theme = (g_theme == &LIGHT) ? &DARK : &LIGHT;
            redraw(); return 0;
        }
        if (wp == 'C' && (GetKeyState(VK_CONTROL) & 0x8000)) {
            std::wstring copy = g_ghost.empty() ? g_input : g_ghost;
            if (!copy.empty() && OpenClipboard(hwnd)) {
                EmptyClipboard();
                HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, (copy.size() + 1) * sizeof(wchar_t));
                wchar_t* p = (wchar_t*)GlobalLock(hg);
                wcscpy(p, copy.c_str()); GlobalUnlock(hg);
                SetClipboardData(CF_UNICODETEXT, hg); CloseClipboard();
                addSystem(L"已复制: " + copy);
            }
            return 0;
        }
        return 0;
    }
    case WM_MOUSEWHEEL: {
        int delta = GET_WHEEL_DELTA_WPARAM(wp);
        int total = (int)g_lines.size() * LINE_H;
        int maxScroll = std::max(0, total - outputHeight() + LINE_H);
        g_scroll -= delta / 3;
        g_scroll = std::max(0, std::min(g_scroll, maxScroll));
        g_follow = (g_scroll >= maxScroll - 4);
        redraw(); return 0;
    }
    case WM_SUGGEST: {
        SugResult* r = (SugResult*)lp;
        if (r && r->forInput == g_input && !r->text.empty() && !g_busy)
            g_ghost = r->text;
        delete r; redraw(); return 0;
    }
    case WM_OUTPUT: {
        OutCtx* o = (OutCtx*)lp;
        if (o) { addLine(o->text, o->color); delete o; }
        redraw(); return 0;
    }
    case WM_CMD_DONE: {
        g_busy = false;
        g_statusLine = g_health.ok ? L"就绪 · AMD 加速中" : L"未连接 AI 服务";
        addSystem(L"—— 完成 ——");
        redraw(); return 0;
    }
    case WM_CONNECTED: {
        Health* h = (Health*)lp;
        if (h) { g_health = *h; g_model = g_health.model.empty() ? g_model : g_health.model; delete h; }
        g_statusLine = g_health.ok ? L"就绪 · 已连接本机 AMD 加速服务" : L"未连接 AI 服务（本地兜底可用）";
        addSystem(g_health.ok ? L"已连接 " + baseUrl() : L"AI 服务连接失败，将使用本地命令知识兜底");
        if (g_health.ok)
            addSystem(L"设备 " + g_health.deviceLabel + L" · 模型 " + g_health.model);
        redraw(); return 0;
    }
    case WM_DESTROY:
        KillTimer(hwnd, IDT_CARET);
        PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ================= 自检（控制台） =================
static void selfTest() {
    std::wprintf(L"== AICMD 引擎自检 ==\n");
    Health h = getHealth();
    std::wprintf(L"health.ok=%d model=%ls device=%ls ctx=%d\n", h.ok,
        h.model.c_str(), h.deviceLabel.c_str(), h.contextSize);
    std::wstring l1 = localSuggest(L"端口");
    std::wstring l2 = localSuggest(L"net");
    std::wprintf(L"local_port=%ls\n", l1.c_str());
    std::wprintf(L"local_net=%ls\n", l2.c_str());
    std::wstring model = h.model.empty() ? L"Qwen3_4B" : h.model;
    std::wstring r = complete(L"查看端口占用", L"C:\\Users\\anjuxi", {}, model);
    std::wprintf(L"AI complete=%ls\n", r.c_str());
}

// ================= 入口 =================
int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
    int argc = 0; LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argc > 1 && argv && wcscmp(argv[1], L"--selftest") == 0) {
        selfTest();
        if (argv) LocalFree(argv);
        return 0;
    }
    if (argv) LocalFree(argv);

    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = wndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = L"AICMDWindow";
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    if (!RegisterClassExW(&wc)) return 1;

    g_hwnd = CreateWindowExW(0, L"AICMDWindow", L"AICMD - AI 智能终端",
        WS_OVERLAPPEDWINDOW | WS_VISIBLE,
        100, 100, 960, 640, nullptr, nullptr, hInst, nullptr);
    if (!g_hwnd) return 1;
    ShowWindow(g_hwnd, SW_SHOW);
    UpdateWindow(g_hwnd);
    SetFocus(g_hwnd);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (g_fontUI) DeleteObject(g_fontUI);
    if (g_fontBold) DeleteObject(g_fontBold);
    if (g_fontMono) DeleteObject(g_fontMono);
    return 0;
}
