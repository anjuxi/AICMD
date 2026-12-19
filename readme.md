# AICMD

English · [简体中文](readme_CN.md)

An AI-assisted command line for Windows. Type what you want in Chinese or plain English, and a local model suggests one CMD command shown as gray ghost text at the cursor. `Tab` puts the suggestion into the input line for editing, `Enter` runs it directly.

![platform](https://img.shields.io/badge/platform-Windows%2010%2F11%20x64-lightgrey)
![language](https://img.shields.io/badge/language-C%2B%2B17-blue)
![engine](https://img.shields.io/badge/engine-llama.cpp%20server-blue)
![release](https://img.shields.io/badge/release-v1.0-green)
![license](https://img.shields.io/badge/license-All%20rights%20reserved-inactive)

```mermaid
flowchart LR
    U["Type a request"] --> D["Idle for 350 ms"]
    D --> E["AICMD engine"]
    E -->|"POST /v1/chat/completions"| L["llama-server + GGUF"]
    L --> E
    E --> G["Gray ghost suggestion"]
    G -->|"Tab"| I["Editable input line"]
    G -->|"Enter"| C["cmd.exe /c"]
    I -->|"Enter"| C
    C --> O["Captured output"]
    E -.->|"model unavailable"| R["Keyword and directory fallback"]
    R --> G
```

## Introduction

AICMD is a small Windows terminal program written in C++17. It keeps the ordinary CMD workflow, but adds an inline completion line driven by a local large language model.

After typing stops for about 350 ms, AICMD sends the current input, a scan of the working directory and the last five commands to a [llama.cpp](https://github.com/ggml-org/llama.cpp) `llama-server` running on this machine through its OpenAI-compatible `/v1/chat/completions` endpoint. The model is asked for exactly one complete CMD command, with no explanation or Markdown. The reply is cleaned (thinking blocks and code fences stripped, non-command text discarded) and rendered as gray text after the input.

AICMD starts and supervises `llama-server` as a child process itself: it builds the command line from `config.json`, polls `/health` until the model is loaded, writes server output to `llama-server.log`, and terminates the child on exit. There is no separate service to start.

When the model is unavailable, returns nothing usable, or answers with Chinese prose, a built-in rule-based fallback takes over. It combines keywords with the detected project type in the current directory (Git, CMake, Visual Studio, Node, Python, Go, Java, Make), so common requests still produce a command offline.

What it does:

- Turns Chinese requests such as “查看 8080 端口占用” into `netstat -ano | findstr :8080`, grounded in the files and project type of the current directory.
- Shows suggestions inline without opening a panel; the typing loop stays responsive because requests run on a background thread.
- Manages the local `llama-server` lifecycle and binds it to `127.0.0.1`. No cloud calls, no telemetry, no API key.
- Captures stdout and stderr of executed commands through pipes and decodes the OEM code page, so Chinese Windows output (CP936) is shown correctly.
- Provides `--render` and `--verify` self-check modes for smoke testing.

What it does not do:

- Windows only. It uses the Win32 console API, process pipes and WinHTTP; there is no Linux or macOS build.
- One suggestion is a single one-line command. There is no multi-step planning and no chat window.
- It is not a full terminal emulator. Interactive or full-screen programs (`vim`, prompts that read stdin, `ping -t`) are not supported, and command output is printed after the child process exits rather than streamed.
- It does not bundle `llama-server` or model weights. Both must be supplied by the user.
- There is no sandbox. When a ghost suggestion is visible, `Enter` executes it immediately under the current user's privileges. Read the command before confirming anything destructive.

## Dependencies

| Component | Requirement |
|---|---|
| Operating system | Windows 10 or Windows 11, x86-64. Windows Terminal gives the best true-color rendering; the modern console host works too. |
| Inference server | A `llama-server.exe` from llama.cpp with an OpenAI-compatible HTTP endpoint. CPU, Vulkan, HIP and CUDA builds all work; the device label is inferred from the server binary path. |
| Model | A GGUF instruct/chat model. A 1B–4B Q4/Q6 quantization is enough for one-line command completion. Development was done with Qwen3-series 2B/4B GGUF files. |
| Build tools (source builds only) | MinGW-w64 `g++` (verified with 15.2.0, x86_64-win32-seh) or MSVC 2022 with the Windows SDK. |
| Runtime libraries | The published `AICMD.exe` is statically linked against the MinGW C/C++ and thread runtimes. It only depends on Windows system DLLs: `KERNEL32`, UCRT, `SHELL32` and `WINHTTP`. UCRT ships with Windows 10 and later. |

There are no third-party C++ libraries. HTTP is handled with WinHTTP, and the JSON parsing is a small hand-written parser living in `engine.cpp`.

Ways to obtain `llama-server.exe`:

- Official llama.cpp Windows binaries from <https://github.com/ggml-org/llama.cpp/releases> (pick a CPU, Vulkan or CUDA build), unzipped to any folder.
- The author's [llama-run](https://github.com/anjuxi/llama-run) repository vendors a CPU `llama-server.exe` together with its four MinGW runtime DLLs in the repository root.
- Any bundled llama.cpp runtime, for example the Vulkan build shipped with the author's [RunModel](https://github.com/anjuxi/RunModel) project.

Model weights are not distributed by any of these repositories; download a GGUF file yourself.

## Project Structure

The published repository contains the current C++17 mainline and an `_legacy` archive of earlier implementations:

```text
AICMD/
|-- main.cpp              Console UI, line editor, built-in commands, output capture
|-- engine.cpp            Config loading, llama-server supervision, WinHTTP/JSON,
|                         directory scan and local rule fallback
|-- engine.h              Config and Engine interfaces
|-- config.example.json   Configuration template; copy to config.json and edit paths
|-- readme.md             This document (English, main documentation)
|-- readme_CN.md          Chinese version
|-- .gitignore
`-- _legacy/              Earlier implementations, kept for reference; not built
    |-- main.go           First Go prototype (module aicmd)
    |-- go.mod
    |-- aicmd.cpp         Earlier C++ version driven by the RunModel wrapper
    |-- aicmd.h
    `-- main_gui_backup.cpp   Experimental Win32 GUI version backup
```

Two local items are deliberately excluded from Git by `.gitignore`: `config.json` (machine-specific absolute paths) and the compiled `AICMD.exe` (published through GitHub Releases instead). Runtime `*.log` files and the `logs/` directory are ignored as well.

## Usage

### 1. Prepare the inference backend

Put a GGUF model somewhere on disk and make sure you have a working `llama-server.exe` with its companion DLLs in the same folder. Verify the server binary starts before blaming AICMD:

```powershell
D:\llama-run\llama-server.exe --version
```

### 2. Get AICMD

Download `AICMD.exe` and `config.example.json` from the [latest release](https://github.com/anjuxi/AICMD/releases/latest), put them in the same folder, and copy the template:

```powershell
Copy-Item config.example.json config.json
```

Alternatively build from source as described below.

### 3. Edit config.json

`config.json` must sit next to `AICMD.exe`; its path is resolved from the executable directory, not from the current working directory. Two fields are mandatory and are checked for existence before startup:

| Key | Default | Meaning |
|---|---|---|
| `model_path` | none, required | Absolute path to the GGUF model file. |
| `server_binary` | none, required | Absolute path to `llama-server.exe`. |
| `model_alias` | `local-model` | Model name sent in request bodies and shown in `status`. |
| `host` | `127.0.0.1` | Address AICMD connects to; also passed to llama-server `--host`. |
| `port` | `8080` | Port for both the HTTP client and the spawned server (`--port`). |
| `context` | `2048` | Context size in tokens, passed as `-c`. |
| `threads` | `8` | CPU threads, passed as `-t`. |
| `gpu_layers` | `999` | Layers offloaded to the GPU (`-ngl`). Use `0` for a CPU-only build. |
| `kv_type` | `q8_0` | KV cache type for K and V (`--cache-type-k/v`). Set `f16` to keep llama.cpp defaults. |
| `max_tokens` | `96` | Maximum completion tokens for one suggested command. |
| `suggest_delay_ms` | `350` | Idle time after the last keystroke before a request is fired. |

Paths use forward slashes or escaped backslashes in JSON. A minimal working example:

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

### 4. Start and operate

Run `AICMD.exe` by double-clicking or from an existing terminal. The first start loads the model and can take a while; once `/health` answers, the banner shows the detected device, model alias, context and KV cache type. Server logs are written to `llama-server.log` next to the executable and overwritten on every start.

The interface looks roughly like this; the part after your typed text is printed in gray:

```text
  AICMD    AI 智能命令行终端
  推荐命令由本机 llama-server 上的模型生成，服务随程序自动启停

  ● 引擎已就绪   CPU  ·  local-model  ·  ctx 2048  ·  KV q8_0
  提示: 输入中文需求直接回车；Tab 接受推荐；↑↓ 历史；Esc 清除；exit 退出

C:\demo> 查看端口占用 netstat -ano
```

Keys:

| Key | Action |
|---|---|
| `Enter` | If a gray suggestion is visible, run that suggestion; otherwise run the typed line. |
| `Tab` | Copy the suggestion into the input line for editing, then press `Enter`. |
| `↑` / `↓` | Walk through submitted command history. |
| `Esc` | Dismiss the current suggestion. |
| `Backspace` | Delete the last character and clear the suggestion. |
| `Ctrl+C` | Exit AICMD and stop the spawned llama-server. |

Because `Enter` prefers the ghost whenever one is shown, press `Esc` first if you want to execute exactly what you typed while a suggestion is on screen.

Built-in commands are handled inside AICMD:

| Command | Effect |
|---|---|
| `cd [/d] <path>` | Change the working directory; quotes are accepted. Child commands inherit it. `cd` alone prints the current directory. |
| `cls`, `clear` | Clear the screen. |
| `history` | Print the most recent commands. |
| `status` | Show engine health, device and model information. |
| `help`, `?` | Show the key and command summary. |
| `exit`, `quit` | Quit and stop the server. |

Anything else is passed to `cmd.exe /c` in the current working directory, so ordinary CMD syntax works, including pipes, `&&` and `findstr`.

### Build from source

With MinGW-w64 (`g++` on PATH):

```powershell
g++ -std=c++17 -O2 -municode -static -static-libgcc -static-libstdc++ main.cpp engine.cpp -o AICMD.exe -lwinhttp -lshell32
```

Dropping the three `-static*` flags produces a smaller binary that depends on `libgcc_s_seh-1.dll`, `libstdc++-6.dll` and `libwinpthread-1.dll`. The `#pragma comment(lib, "winhttp.lib")` line in `engine.cpp` is MSVC-specific; GCC prints an `ignoring '#pragma comment'` warning, which is harmless because `-lwinhttp` is passed explicitly.

With MSVC from a Developer Command Prompt:

```powershell
cl /EHsc /std:c++17 /O2 main.cpp engine.cpp /Fe:AICMD.exe /link winhttp.lib shell32.lib
```

### Self-check

Rendering smoke test, no configuration or model required:

```powershell
.\AICMD.exe --render
```

It prints one fixed rendered line (`C:\demo> 查看端口占用 netstat -ano`) and exits with code 0. Output can be redirected to a file to inspect the raw escape sequences.

Full-chain verification requires a valid `config.json`, a free configured port and enough memory to load the model:

```powershell
.\AICMD.exe --verify
```

It starts the engine, runs one test completion for `查看端口占用` against `C:\`, and executes `echo AICMD_OUTPUT_CAPTURE_OK` through the output capture path. Look for the `VERIFY_ENGINE_OK`, `VERIFY_STATUS`, `VERIFY_AI`, `VERIFY_CMD_BEGIN` and `VERIFY_CMD_END` markers.

### Troubleshooting

- `找不到配置文件` — `config.json` must be in the same directory as `AICMD.exe`, not necessarily the current working directory.
- `模型文件不存在` / `llama-server 不存在` — the two required paths in `config.json` are wrong, use forward slashes and absolute paths.
- `llama-server 启动后退出` or `引擎 180 秒内未就绪` — open `llama-server.log` next to `AICMD.exe`. Common causes: port 8080 already in use by another server, a bad model path, missing DLLs next to `llama-server.exe`, or `gpu_layers` left at `999` with a CPU-only build (set it to `0`).
- Server exits with an “unknown argument” error — the llama.cpp build is older than the flags used by `Engine::start` (`--reasoning-format`, `--reasoning-budget`, `--no-webui`). Upgrade llama-server or adjust the argument list in `engine.cpp`.
- Chinese output is garbled — use Windows Terminal, or make sure the console font supports Chinese. AICMD sets the console input/output code pages to UTF-8 itself; captured child output is decoded from the OEM code page.

## Contributing

Issues are useful with the Windows build number, a masked copy of `config.json` (remove personal paths), the tail of `llama-server.log`, and the output of `--render` or `--verify` where relevant.

For pull requests:

1. Fork the repository and create a focused branch.
2. Build with the MinGW or MSVC command above and run `AICMD.exe --render` before pushing; completion changes should additionally be checked with `--verify` against a real model.
3. Keep one concern per commit. Do not commit `config.json`, logs or `*.exe`; they are covered by `.gitignore`.
4. Match the existing comment style: short engineering notes that explain why, written in Chinese or English. Commit messages should read like engineering notes as well — state what changed and why, without template boilerplate or generated trailers.
5. `_legacy/` is an archive. It is kept as-is for reference and is not built; new work belongs in the current mainline files.

## Contact

谙弆悕博士（Ailan Anjuxi）

📫 邮箱：anjuxi.ME@outlook.com
📞 SIP 电话：`sip:anjuxi@sip.linphone.org`

Bug reports and feature requests go to [GitHub Issues](https://github.com/anjuxi/AICMD/issues).

> © 2026 谙弆悕博士（Ailan Anjuxi），All rights reserved.
