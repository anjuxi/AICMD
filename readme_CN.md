# AICMD

[English](readme.md) · 简体中文

Windows 上的 AI 命令行。用中文或大白话描述想干什么，本机模型给出一条 CMD 命令，以灰色幽灵文字显示在光标处。按 `Tab` 把推荐放进输入行修改，按 `Enter` 直接执行。

![平台](https://img.shields.io/badge/平台-Windows%2010%2F11%20x64-lightgrey)
![语言](https://img.shields.io/badge/语言-C%2B%2B17-blue)
![引擎](https://img.shields.io/badge/引擎-llama.cpp%20server-blue)
![版本](https://img.shields.io/badge/版本-v1.0-green)
![许可](https://img.shields.io/badge/许可-保留所有权利-inactive)

```mermaid
flowchart LR
    U["输入需求"] --> D["停顿 350 毫秒"]
    D --> E["AICMD 引擎"]
    E -->|"POST /v1/chat/completions"| L["llama-server + GGUF 模型"]
    L --> E
    E --> G["光标处灰色推荐命令"]
    G -->|"Tab"| I["填入输入行，可编辑"]
    G -->|"Enter"| C["cmd.exe /c 执行"]
    I -->|"Enter"| C
    C --> O["捕获输出并打印"]
    E -.->|"模型不可用"| R["关键词与目录特征本地兜底"]
    R --> G
```

## 项目介绍

AICMD 是一个用 C++17 写的 Windows 终端小程序。CMD 的日常用法都保留，只在输入行后面加了一条由本机大模型驱动的内联补全。

停止输入大约 350 毫秒后，AICMD 把当前输入、工作目录扫描结果和最近五条命令发给本机运行的 [llama.cpp](https://github.com/ggml-org/llama.cpp) `llama-server`，走 OpenAI 兼容的 `/v1/chat/completions` 接口，要求模型只返回一条完整的 CMD 命令，不解释、不用 Markdown。返回内容会经过清洗（去掉思考块、代码围栏和非命令文本），再以灰色文字渲染到输入内容后面。

`llama-server` 由 AICMD 自己作为子进程拉起和看管：按 `config.json` 拼启动参数，轮询 `/health` 等模型加载完成，服务输出写进 `llama-server.log`，退出 AICMD 时把子进程一起结束。不需要再单独开一个服务。

模型不可用、返回为空或者返回中文说明时，程序内置的规则兜底会接上。兜底逻辑把关键词和当前目录检测到的项目类型（Git、CMake、Visual Studio、Node、Python、Go、Java、Make）结合起来，常见需求断网也能给出命令。

能做什么：

- 把“查看 8080 端口占用”这类中文需求变成 `netstat -ano | findstr :8080`，并且会结合当前目录里的文件和项目类型。
- 补全直接显示在输入行内，不弹面板；请求在后台线程跑，打字不会卡住。
- 自动管理本机 `llama-server` 的生命周期，服务只监听 `127.0.0.1`。没有云端调用，没有埋点，也不需要 API 密钥。
- 通过管道捕获命令的 stdout 和 stderr，并按 OEM 代码页解码，中文 Windows 上的输出（CP936）不会花。
- 自带 `--render` 和 `--verify` 两个自检模式，方便做冒烟测试。

不做什么：

- 只支持 Windows。控制台 API、进程管道和 WinHTTP 都是 Windows 专有，没有 Linux/macOS 版本。
- 一条推荐就是一行命令，不做多步任务规划，也没有聊天窗口。
- 不是完整的终端模拟器。交互式或全屏程序（`vim`、需要读标准输入的程序、`ping -t`）支持不好；命令输出是在子进程结束后一次性打印，不是实时流式输出。
- 不捆绑 `llama-server` 和模型权重，这两样需要自己准备。
- 没有沙箱。屏幕上显示灰色推荐时按 `Enter` 会立刻以当前用户权限执行它，遇到删除类命令请先肉眼确认。

## 依赖说明

| 项目 | 要求 |
|---|---|
| 操作系统 | Windows 10 或 Windows 11，x86-64。真彩渲染在 Windows Terminal 下效果最好，新版控制台主机也可以。 |
| 推理服务 | llama.cpp 编译的 `llama-server.exe`，带 OpenAI 兼容 HTTP 接口。CPU、Vulkan、HIP、CUDA 构建都能用，设备标签根据 server 路径里的关键字推断。 |
| 模型 | GGUF 格式的 instruct/chat 模型。一行命令补全用 1B–4B 的 Q4/Q6 量化就够。开发阶段主要用 Qwen3 系列 2B/4B 的 GGUF。 |
| 构建工具（仅源码构建需要） | MinGW-w64 `g++`（在 15.2.0，x86_64-win32-seh 上验证过），或带 Windows SDK 的 MSVC 2022。 |
| 运行库 | 发布的 `AICMD.exe` 已静态链接 MinGW 的 C/C++ 和线程运行时，只依赖 Windows 系统 DLL：`KERNEL32`、UCRT、`SHELL32`、`WINHTTP`。UCRT 在 Win10 及以后系统自带。 |

项目没有使用任何第三方 C++ 库。HTTP 用 WinHTTP，JSON 解析是 `engine.cpp` 里手写的一个小解析器。

`llama-server.exe` 的获取途径：

- llama.cpp 官方 Windows 预编译版：<https://github.com/ggml-org/llama.cpp/releases>，按硬件选 CPU、Vulkan 或 CUDA 构建，解压到任意目录。
- 作者的 [llama-run](https://github.com/anjuxi/llama-run) 仓库在根目录直接放了 CPU 版 `llama-server.exe` 和配套的四个 MinGW 运行库 DLL。
- 任意捆绑的 llama.cpp 运行时都可以，比如作者另一个项目 [RunModel](https://github.com/anjuxi/RunModel) 里附带的 Vulkan 构建。

模型权重不由这些仓库分发，需要自己下载 GGUF 文件。

## 项目结构

公开仓库包含当前的 C++17 主线，以及 `_legacy` 目录里的早期实现留档：

```text
AICMD/
|-- main.cpp              控制台界面、行编辑、内建命令、命令输出捕获
|-- engine.cpp            配置读取、llama-server 看管、WinHTTP/JSON、
|                         目录扫描和本地规则兜底
|-- engine.h              Config 和 Engine 的接口声明
|-- config.example.json   配置模板，复制成 config.json 后填写本机路径
|-- readme.md             英文主文档
|-- readme_CN.md          本文件
|-- .gitignore
`-- _legacy/              早期实现，仅留档参考，不参与当前构建
    |-- main.go           最早的 Go 原型（module 名为 aicmd）
    |-- go.mod
    |-- aicmd.cpp         早期 C++ 版本，围绕 RunModel 包装层工作
    |-- aicmd.h
    `-- main_gui_backup.cpp   实验性 Win32 GUI 版本备份
```

有两样本地文件被 `.gitignore` 刻意排除：`config.json`（里面是本机绝对路径）和编译产物 `AICMD.exe`（通过 GitHub Release 发布）。运行日志 `*.log` 和 `logs/` 目录同样不入库。

## 使用说明

### 1. 准备推理后端

先在磁盘上放好一个 GGUF 模型，并确认 `llama-server.exe` 本身能跑、同目录的配套 DLL 齐全。排查问题时可以先单独验证 server：

```powershell
D:\llama-run\llama-server.exe --version
```

### 2. 获取 AICMD

从[最新 Release](https://github.com/anjuxi/AICMD/releases/latest) 下载 `AICMD.exe` 和 `config.example.json`，放在同一个文件夹里，然后复制模板：

```powershell
Copy-Item config.example.json config.json
```

想自己编译就看后面的“从源码构建”。

### 3. 编辑 config.json

`config.json` 必须和 `AICMD.exe` 放在同一目录，程序按 exe 所在目录而不是当前工作目录找它。其中两个字段必填，启动前会检查文件是否存在：

| 键 | 默认值 | 含义 |
|---|---|---|
| `model_path` | 无，必填 | GGUF 模型文件的绝对路径。 |
| `server_binary` | 无，必填 | `llama-server.exe` 的绝对路径。 |
| `model_alias` | `local-model` | 请求体里使用的模型名，也显示在 `status` 中。 |
| `host` | `127.0.0.1` | AICMD 连接的地址，同时作为 `--host` 传给 llama-server。 |
| `port` | `8080` | HTTP 客户端和拉起的 server 共同使用的端口（`--port`）。 |
| `context` | `2048` | 上下文长度（token 数），对应 `-c`。 |
| `threads` | `8` | CPU 线程数，对应 `-t`。 |
| `gpu_layers` | `999` | 卸载到显卡的层数（`-ngl`）。纯 CPU 构建填 `0`。 |
| `kv_type` | `q8_0` | K 和 V 的 KV 缓存类型（`--cache-type-k/v`）。填 `f16` 则沿用 llama.cpp 默认值。 |
| `max_tokens` | `96` | 一条推荐命令允许的最大生成 token 数。 |
| `suggest_delay_ms` | `350` | 最后一次按键后停顿多久发起请求，单位毫秒。 |

JSON 里的路径用正斜杠，或者写双反斜杠。一个最小可用示例：

```json
{
  "model_path": "D:/models/qwen3-2b-instruct-q4_k_m.gguf",
  "model_alias": "local-model",
  "server_binary": "D:/llama-run/llama-server.exe",
  "context": 2048,
  "kv_type": "q8_0",
  "threads": 8,
  "gpu_layers": 0,
  "port": 8080,
  "host": "127.0.0.1",
  "max_tokens": 96,
  "suggest_delay_ms": 350
}
```

### 4. 启动和操作

双击 `AICMD.exe`，或者在已有终端里运行。第一次启动要加载模型，可能需要等一阵；`/health` 返回正常后，横幅会显示检测到的设备、模型别名、上下文长度和 KV 类型。服务日志写在 exe 旁边的 `llama-server.log`，每次启动覆盖。

界面大致如下，输入内容后面的那行字以灰色显示：

```text
  AICMD    AI 智能命令行终端
  推荐命令由本机 llama-server 上的模型生成，服务随程序自动启停

  ● 引擎已就绪   CPU  ·  local-model  ·  ctx 2048  ·  KV q8_0
  提示: 输入中文需求直接回车；Tab 接受推荐；↑↓ 历史；Esc 清除；exit 退出

C:\demo> 查看端口占用 netstat -ano
```

按键说明：

| 按键 | 作用 |
|---|---|
| `Enter` | 屏幕上有灰色推荐时执行推荐命令；没有时执行自己输入的内容。 |
| `Tab` | 把推荐复制到输入行，可以继续编辑，然后再按回车。 |
| `↑` / `↓` | 翻看已经提交过的命令历史。 |
| `Esc` | 清掉当前推荐。 |
| `Backspace` | 删除最后一个字符，同时清掉推荐。 |
| `Ctrl+C` | 退出 AICMD，并结束拉起的 llama-server。 |

注意：只要灰色推荐还显示着，`Enter` 就优先执行推荐。想原样执行自己打的那行，先按 `Esc` 清掉推荐再回车。

内建命令由 AICMD 自己处理：

| 命令 | 作用 |
|---|---|
| `cd [/d] <路径>` | 切换工作目录，支持引号；后续外部命令继承该目录。不带参数的 `cd` 打印当前目录。 |
| `cls`、`clear` | 清屏。 |
| `history` | 显示最近执行过的命令。 |
| `status` | 显示引擎在线状态、设备和模型信息。 |
| `help`、`?` | 显示按键和命令速览。 |
| `exit`、`quit` | 退出程序并停止 server。 |

其他输入都会在当前工作目录下交给 `cmd.exe /c` 执行，所以普通 CMD 语法都能用，包括管道、`&&` 和 `findstr`。

### 从源码构建

用 MinGW-w64（确保 `g++` 在 PATH 中）：

```powershell
g++ -std=c++17 -O2 -municode -static -static-libgcc -static-libstdc++ main.cpp engine.cpp -o AICMD.exe -lwinhttp -lshell32
```

去掉三个 `-static*` 参数会得到更小的 exe，但运行时依赖 `libgcc_s_seh-1.dll`、`libstdc++-6.dll` 和 `libwinpthread-1.dll`。`engine.cpp` 里的 `#pragma comment(lib, "winhttp.lib")` 是 MSVC 专用的，GCC 会提示 `ignoring '#pragma comment'`，属于无害警告，因为已经显式传了 `-lwinhttp`。

用 MSVC 时，在 Developer Command Prompt 里执行：

```powershell
cl /EHsc /std:c++17 /O2 main.cpp engine.cpp /Fe:AICMD.exe /link winhttp.lib shell32.lib
```

### 自检

渲染冒烟测试，不需要配置文件，也不启动模型：

```powershell
.\AICMD.exe --render
```

它会打印一行固定的渲染结果（`C:\demo> 查看端口占用 netstat -ano`）并以退出码 0 结束。输出可以重定向到文件，用来检查原始转义序列。

完整链路验证需要有效的 `config.json`、配置端口空闲，以及足够加载模型的内存：

```powershell
.\AICMD.exe --verify
```

该模式会启动引擎，用“查看端口占用”在 `C:\` 下跑一次补全，再走输出捕获管道执行 `echo AICMD_OUTPUT_CAPTURE_OK`。留意 `VERIFY_ENGINE_OK`、`VERIFY_STATUS`、`VERIFY_AI`、`VERIFY_CMD_BEGIN`、`VERIFY_CMD_END` 几个标记。

### 常见问题

- `找不到配置文件` —— `config.json` 必须和 `AICMD.exe` 在同一目录，和当前工作目录无关。
- `模型文件不存在` / `llama-server 不存在` —— `config.json` 里两个必填路径写错了，用绝对路径和正斜杠再检查一遍。
- `llama-server 启动后退出` 或 `引擎 180 秒内未就绪` —— 打开 exe 旁边的 `llama-server.log`。常见原因：8080 端口已经被别的 server 占用、模型路径不对、`llama-server.exe` 同目录缺 DLL、纯 CPU 构建却把 `gpu_layers` 留成了 `999`（改成 `0`）。
- server 日志报 “unknown argument” —— llama.cpp 版本太旧，不认识 `Engine::start` 里用到的 `--reasoning-format`、`--reasoning-budget`、`--no-webui`。升级 llama-server，或者照着 `engine.cpp` 里的参数列表删掉不支持的项。
- 中文显示乱码 —— 推荐用 Windows Terminal，或确认控制台字体支持中文。AICMD 自己会把控制台输入输出代码页设成 UTF-8；捕获的子进程输出按 OEM 代码页解码。

## 贡献指南

提 Issue 时最好带上 Windows 版本号、打码后的 `config.json`（抹掉个人路径）、`llama-server.log` 的末尾内容，以及 `--render` 或 `--verify` 的输出（如果适用）。

提交 PR 时：

1. 先 Fork 仓库，再开一个聚焦单一改动的分支。
2. 用上面的 MinGW 或 MSVC 命令编译，推送前跑一遍 `AICMD.exe --render`；动了补全逻辑的改动还要用真实模型跑 `--verify`。
3. 一个提交只做一件事。不要提交 `config.json`、日志和 `*.exe`，`.gitignore` 已经忽略它们。
4. 注释沿用现在简洁的工程笔记风格，中文英文都可以，重点解释“为什么”。提交信息也按工程笔记来写，把改动和原因说清楚，不要套模板，也不要带生成工具的尾巴。
5. `_legacy/` 是留档目录，保持原样供参考，不参与构建；新功能请写在当前主线文件里。

## 联系作者

谙弆悕博士（Ailan Anjuxi）

📫 邮箱：anjuxi.ME@outlook.com
📞 SIP 电话：`sip:anjuxi@sip.linphone.org`

问题反馈和功能建议请发到 [GitHub Issues](https://github.com/anjuxi/AICMD/issues)。

> © 2026 谙弆悕博士（Ailan Anjuxi），All rights reserved.
