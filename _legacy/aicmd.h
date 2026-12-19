#pragma once
#include <windows.h>
#include <string>
#include <vector>

// ---------- 配置 ----------
std::wstring envOr(const wchar_t* key, const std::wstring& fallback);
std::wstring baseUrl();          // http://127.0.0.1:8080/v1
std::wstring modelName();

// ---------- 编码转换 ----------
std::wstring utf8ToWide(const std::string& s);
std::string wideToUtf8(const std::wstring& s);
std::wstring codepageToWide(const std::string& s, UINT cp); // cmd 输出

// ---------- 服务健康 ----------
struct Health {
    bool ok = false;
    std::wstring status, device, backend, deviceLabel, model, kvType;
    int contextSize = 0, contextUsed = 0;
    long long generatedTotal = 0;
};
Health getHealth();
bool startRunModel();
Health ensureConnected(std::wstring& message); // 自动拉起 + 轮询

// ---------- 命令知识 ----------
struct CmdEntry { std::wstring cmd, desc; };
const std::vector<CmdEntry>& commandKnowledge();
std::wstring buildSystemPromptUtf8();
std::wstring localSuggest(const std::wstring& input);
std::wstring cleanCommand(std::wstring raw);

// ---------- AI 补全 ----------
std::wstring complete(const std::wstring& input,
                      const std::wstring& cwd,
                      const std::vector<std::wstring>& history,
                      const std::wstring& model);
