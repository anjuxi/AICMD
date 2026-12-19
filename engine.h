#pragma once
#include <windows.h>
#include <string>
#include <vector>

// ---------- 配置 ----------
struct Config {
    std::wstring modelPath;      // GGUF 文件路径
    std::wstring modelAlias;     // 传给 llama-server 的 --alias
    std::wstring serverBinary;   // llama-server.exe 路径
    int context = 2048;
    std::wstring kvType = L"q8_0";
    int threads = 8;
    int gpuLayers = 999;
    int port = 8080;
    std::wstring host = L"127.0.0.1";
    int maxTokens = 96;
    int suggestDelayMs = 350;
};

// 读取 config.json（位于 exe 同目录），失败返回 false 并填 error
bool loadConfig(Config& cfg, std::wstring& error);
std::wstring exeDir();

// ---------- 内置引擎 ----------
struct EngineStatus {
    bool healthy = false;
    std::wstring deviceLabel;    // GPU (Vulkan) / CPU
    std::wstring backend;
    std::wstring model;
    int context = 0;
    std::wstring kvType;
    long long generatedTotal = 0;
};

class Engine {
public:
    explicit Engine(const Config& cfg);
    ~Engine();

    // 按配置启动 llama-server 并等待 /health 就绪。message 返回进度/错误。
    bool start(std::wstring& message);
    void stop();
    bool running() const;

    EngineStatus status();                       // 读 /health
    std::wstring complete(const std::wstring& input,
                          const std::wstring& cwd,
                          const std::vector<std::wstring>& history);

    const Config& config() const { return cfg_; }

private:
    Config cfg_;
    HANDLE proc_ = nullptr;      // llama-server 进程句柄
    std::wstring baseUrl() const;
};

// ---------- 目录上下文 / 本地兜底 ----------
// 扫描当前目录，返回「项目类型 + 顶层文件列表」摘要，供 AI 结合上下文补全
std::wstring scanCwd(const std::wstring& cwd);
// 不依赖 AI 的本地补全：结合 input 关键词与 cwd 目录特征给出命令
std::wstring localSuggest(const std::wstring& input, const std::wstring& cwd);

// ---------- 编码转换 ----------
std::wstring utf8ToWide(const std::string& s);
std::string wideToUtf8(const std::wstring& s);
std::wstring codepageToWide(const std::string& s, UINT cp);
