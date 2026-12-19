// AICMD - Windows 智能 CMD。
// 光标处给出 AI 推荐命令，回车直接执行；内置常用命令知识；本地 RunModel 加速。
package main

import (
	"bufio"
	"bytes"
	"encoding/json"
	"fmt"
	"io"
	"net/http"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strings"
	"syscall"
	"time"
	"unicode/utf16"
	"unicode/utf8"
	"unsafe"
)

const (
	defaultEndpoint = "http://127.0.0.1:8080/v1"
	defaultModel    = "Qwen3_4B"
	defaultKey      = "dummy"
)

type cmdEntry struct {
	Cmd  string
	Desc string
}

// 内置命令行知识：作为 AI 的上下文，也是 AI 不可用时的本地兜底。
var commandKnowledge = []cmdEntry{
	{"dir", "列出当前目录文件和文件夹"},
	{"cd ..", "返回上一级目录"},
	{"cd \\", "切换到当前盘根目录"},
	{"tree", "以树形显示目录结构"},
	{"mkdir 目录名", "新建目录"},
	{"rmdir /s 目录名", "删除目录及其内容"},
	{"copy 源文件 目标文件", "复制文件"},
	{"xcopy 源 目标 /e", "复制目录及子目录"},
	{"robocopy 源 目标 /e", "可靠复制目录树"},
	{"move 源文件 目标", "移动或重命名"},
	{"del 文件名", "删除文件"},
	{"ren 旧名 新名", "重命名文件"},
	{"type 文件名", "查看文本文件内容"},
	{"more 文件名", "分页查看文本文件"},
	{"findstr \"关键词\" 文件名", "在文件中搜索文本"},
	{"echo 文本", "显示文本"},
	{"set", "查看所有环境变量"},
	{"set 变量名", "查看单个环境变量"},
	{"where 程序名", "查找可执行文件位置"},
	{"tasklist", "列出正在运行的进程"},
	{"taskkill /im 进程名 /f", "强制结束进程"},
	{"netstat -ano", "查看所有连接和监听端口"},
	{"netstat -ano | findstr :8080", "查找占用 8080 端口的进程"},
	{"ipconfig", "查看网络配置"},
	{"ipconfig /all", "查看完整网络配置"},
	{"ping 地址", "测试网络连通性"},
	{"tracert 地址", "跟踪路由路径"},
	{"nslookup 域名", "查询 DNS 解析"},
	{"systeminfo", "查看系统详细信息"},
	{"ver", "查看 Windows 版本"},
	{"whoami", "查看当前用户"},
	{"hostname", "查看计算机名"},
	{"cls", "清屏"},
	{"help", "查看 CMD 帮助"},
	{"exit", "退出 CMD"},
	{"attrib 文件名", "查看或修改文件属性"},
	{"fc 文件1 文件2", "比较两个文件"},
	{"sort 文件名", "对文件内容排序"},
	{"date /t", "显示当前日期"},
	{"time /t", "显示当前时间"},
	{"start 程序名", "启动程序或打开文件"},
	{"assoc .后缀", "查看文件关联"},
	{"chcp 65001", "设置 UTF-8 编码"},
}

var localKeywordMap = []struct {
	keyword string
	command string
}{
	{"端口", "netstat -ano"},
	{"占用", "netstat -ano | findstr :8080"},
	{"进程", "tasklist"},
	{"结束进程", "taskkill /im 进程名 /f"},
	{"文件", "dir"},
	{"目录", "dir"},
	{"ip", "ipconfig"},
	{"网络", "ipconfig /all"},
	{"ping", "ping www.baidu.com"},
	{"环境变量", "set"},
	{"系统信息", "systeminfo"},
	{"清屏", "cls"},
	{"查找", "where 程序名"},
	{"搜索", "findstr \"关键词\" 文件名"},
	{"新建文件夹", "mkdir 新文件夹"},
	{"删除文件夹", "rmdir /s 目录名"},
	{"时间", "time /t"},
	{"日期", "date /t"},
}

const inlineSystemPrompt = `你是 Windows CMD 的智能命令行补全引擎。
用户会给出当前目录、最近执行过的命令和当前输入。
你的任务：返回一条最可能的、完整的 Windows CMD 命令，直接补全当前输入。

严格要求：
- 只输出命令本身，一行，不要解释、不要 markdown、不要代码块、不要引号包裹。
- 命令必须安全、常用、可在 Windows CMD 中运行。
- 优先使用下面内置命令知识中的语法；不确定时优先给出查询类命令。
- 当前输入是中文描述时，把它翻译成对应的 Windows 命令。
- 当前输入为空时，根据当前目录和最近命令给出最有用的下一条命令。

内置命令知识：
`

func buildSystemPrompt() string {
	var b strings.Builder
	b.WriteString(inlineSystemPrompt)
	for _, e := range commandKnowledge {
		fmt.Fprintf(&b, "- %s : %s\n", e.Cmd, e.Desc)
	}
	return b.String()
}

type healthResponse struct {
	Status      string `json:"status"`
	Device      string `json:"device"`
	Backend     string `json:"backend"`
	DeviceLabel string `json:"device_label"`
	Model       string `json:"model"`
	KVType      string `json:"kv_type"`
	Context     struct {
		Size int `json:"size"`
		Used int `json:"used"`
	} `json:"context"`
	Tokens struct {
		GeneratedTotal int `json:"generated_total"`
	} `json:"tokens"`
	Idle struct {
		TimeoutS    int  `json:"timeout_s"`
		ModelLoaded bool `json:"model_loaded"`
	} `json:"idle"`
}

type chatMessage struct {
	Role    string `json:"role"`
	Content string `json:"content"`
}

type chatRequest struct {
	Model       string        `json:"model"`
	Messages    []chatMessage `json:"messages"`
	Temperature float64       `json:"temperature"`
	MaxTokens   int           `json:"max_tokens"`
	Stream      bool          `json:"stream"`
}

type chatResponse struct {
	Choices []struct {
		Message chatMessage `json:"message"`
	} `json:"choices"`
}

type shell struct {
	cwd         string
	model       string
	history     []string
	lastSuggest string
}

func envOr(key, fallback string) string {
	if v := strings.TrimSpace(os.Getenv(key)); v != "" {
		return v
	}
	return fallback
}

func baseURL() string {
	return strings.TrimRight(envOr("AICMD_ENDPOINT", defaultEndpoint), "/")
}

func httpClient() *http.Client {
	return &http.Client{Timeout: 60 * time.Second}
}

func getHealth() (healthResponse, error) {
	var h healthResponse
	resp, err := httpClient().Get(baseURL() + "/health")
	if err != nil {
		return h, err
	}
	defer resp.Body.Close()
	body, err := io.ReadAll(resp.Body)
	if err != nil {
		return h, err
	}
	if resp.StatusCode != http.StatusOK {
		return h, fmt.Errorf("HTTP %d: %s", resp.StatusCode, strings.TrimSpace(string(body)))
	}
	if err := json.Unmarshal(body, &h); err != nil {
		return h, fmt.Errorf("解析 /health 失败: %w", err)
	}
	return h, nil
}

func recentHistory(history []string) string {
	start := len(history) - 5
	if start < 0 {
		start = 0
	}
	var b strings.Builder
	for i := start; i < len(history); i++ {
		fmt.Fprintf(&b, "%d. %s\n", i+1, history[i])
	}
	if b.Len() == 0 {
		return "（无）"
	}
	return b.String()
}

func complete(model, input, cwd, history string) (string, error) {
	userContent := fmt.Sprintf("当前目录: %s\n最近命令:\n%s\n当前输入: %s\n请只返回一条完整命令：", cwd, history, input)
	data, err := json.Marshal(chatRequest{
		Model: model,
		Messages: []chatMessage{
			{Role: "system", Content: buildSystemPrompt()},
			{Role: "user", Content: userContent},
		},
		Temperature: 0.1,
		MaxTokens:   96,
		Stream:      false,
	})
	if err != nil {
		return "", err
	}
	req, err := http.NewRequest(http.MethodPost, baseURL()+"/chat/completions", bytes.NewReader(data))
	if err != nil {
		return "", err
	}
	req.Header.Set("Content-Type", "application/json")
	req.Header.Set("Authorization", "Bearer "+envOr("AICMD_KEY", defaultKey))
	resp, err := httpClient().Do(req)
	if err != nil {
		return "", err
	}
	defer resp.Body.Close()
	body, err := io.ReadAll(resp.Body)
	if err != nil {
		return "", err
	}
	if resp.StatusCode != http.StatusOK {
		return "", fmt.Errorf("HTTP %d: %s", resp.StatusCode, strings.TrimSpace(string(body)))
	}
	var parsed chatResponse
	if err := json.Unmarshal(body, &parsed); err != nil {
		return "", err
	}
	if len(parsed.Choices) == 0 {
		return "", fmt.Errorf("AI 未返回内容")
	}
	return cleanCommand(parsed.Choices[0].Message.Content), nil
}

func cleanCommand(raw string) string {
	s := strings.TrimSpace(raw)
	if i := strings.Index(s, "</think>"); i >= 0 {
		s = strings.TrimSpace(s[i+len("</think>"):])
	}
	s = strings.Trim(s, "`")
	for _, line := range strings.Split(s, "\n") {
		t := strings.TrimSpace(line)
		if t == "" || strings.HasPrefix(t, "```") || strings.HasPrefix(t, "说明:") || strings.HasPrefix(t, "CMD:") {
			continue
		}
		return t
	}
	return ""
}

func localSuggest(input string) string {
	lower := strings.ToLower(strings.TrimSpace(input))
	if lower == "" {
		return "dir"
	}
	for _, e := range commandKnowledge {
		name := strings.Fields(e.Cmd)[0]
		if strings.HasPrefix(strings.ToLower(name), lower) {
			return e.Cmd
		}
	}
	for _, pair := range localKeywordMap {
		if strings.Contains(lower, pair.keyword) {
			return pair.command
		}
	}
	return ""
}

func (s *shell) prompt() string {
	return s.cwd + "> "
}

func (s *shell) execute(command string) bool {
	command = strings.TrimSpace(command)
	if command == "" {
		return false
	}
	s.history = append(s.history, command)
	s.lastSuggest = command
	low := strings.ToLower(command)

	switch {
	case low == "exit" || low == "quit":
		fmt.Println("  已退出 AICMD。")
		return true
	case low == "help" || low == "?":
		printHelp()
		return false
	case low == "cls" || low == "clear":
		clearScreen()
		return false
	case low == "history":
		fmt.Println(recentHistory(s.history))
		return false
	case low == "status":
		h, err := getHealth()
		if err != nil {
			fmt.Println("  连接失败:", err)
		} else {
			showStatus(h)
		}
		return false
	case low == "cd" || strings.HasPrefix(low, "cd "):
		target := strings.TrimSpace(command[2:])
		target = strings.TrimSpace(strings.TrimPrefix(target, "/d"))
		target = strings.Trim(target, "\"")
		if target == "" {
			fmt.Println(s.cwd)
			return false
		}
		if err := os.Chdir(target); err != nil {
			fmt.Printf("  切换目录失败: %v\n", err)
			return false
		}
		abs, err := filepath.Abs(".")
		if err == nil {
			s.cwd = abs
		}
		return false
	}

	fmt.Print("\r\x1b[K")
	fmt.Println()
	cmd := exec.Command("cmd", "/c", command)
	cmd.Dir = s.cwd
	cmd.Stdin = os.Stdin
	cmd.Stdout = os.Stdout
	cmd.Stderr = os.Stderr
	if err := cmd.Run(); err != nil {
		fmt.Printf("  [错误] %v\n", err)
	}
	return false
}

func printHelp() {
	fmt.Println()
	fmt.Println("  AICMD 智能 CMD 用法：")
	fmt.Println("    · 直接输入需求或命令前缀，光标处会显示灰色 AI 推荐")
	fmt.Println("    · 回车      执行推荐命令（若已输入内容则执行输入内容）")
	fmt.Println("    · Tab       接受推荐命令，可继续编辑")
	fmt.Println("    · ↑ / ↓     浏览历史命令")
	fmt.Println("    · Esc       清除当前推荐")
	fmt.Println("    · Ctrl+C    退出")
	fmt.Println()
	fmt.Println("  内置命令：cd、cls、history、status、help、exit")
	fmt.Println("  示例：查看端口占用 / 列出进程 / netstat -ano | findstr :80")
	fmt.Println()
}

func showBanner() {
	fmt.Println()
	fmt.Println("  ╔══════════════════════════════════════════════════╗")
	fmt.Println("  ║  AICMD  ·  智能 CMD                              ║")
	fmt.Println("  ║  光标处 AI 推荐命令，回车直接执行                ║")
	fmt.Println("  ╚══════════════════════════════════════════════════╝")
	fmt.Println()
}

func showStatus(h healthResponse) {
	fmt.Printf("  已连接  %s\n", baseURL())
	fmt.Printf("  设备    %s (%s)\n", h.DeviceLabel, h.Backend)
	fmt.Printf("  模型    %s    上下文 %d    KV %s\n", h.Model, h.Context.Size, h.KVType)
	fmt.Printf("  状态    %s    累计生成 %d tokens\n", h.Status, h.Tokens.GeneratedTotal)
	fmt.Println()
}

func clearScreen() {
	fmt.Print("\x1b[2J\x1b[H")
}

func startRunModel() error {
	python := envOr("AICMD_PYTHON", `D:\Python311\python.exe`)
	mainPy := envOr("AICMD_RUNMODEL", `C:\Users\anjuxi\OneDrive\⛏️ 工作區\基于AMD的自研计算-AI框架\RunModel\main.py`)
	cmd := exec.Command(python, mainPy, "serve",
		"--port", "8080",
		"--model", "Qwen3_4B",
		"--device", "gpu",
		"--context", "2048",
		"--kv", "q8_0",
	)
	cmd.Stdout = io.Discard
	cmd.Stderr = io.Discard
	if runtime.GOOS == "windows" {
		cmd.SysProcAttr = &syscall.SysProcAttr{CreationFlags: 0x08000000}
	}
	return cmd.Start()
}

func ensureConnected() (healthResponse, error) {
	h, err := getHealth()
	if err == nil {
		return h, nil
	}
	fmt.Println("  未检测到 RunModel 服务，正在自动启动 AMD 加速服务...")
	if err := startRunModel(); err != nil {
		return h, fmt.Errorf("自动启动失败: %w", err)
	}
	deadline := time.Now().Add(90 * time.Second)
	for time.Now().Before(deadline) {
		time.Sleep(2 * time.Second)
		h, err = getHealth()
		if err == nil {
			fmt.Println("  已自动连接 RunModel。")
			return h, nil
		}
	}
	return h, fmt.Errorf("服务已启动，但 90 秒内未就绪")
}

// ---- Windows 控制台原始输入与行内渲染 ----

var (
	kernel32           = syscall.NewLazyDLL("kernel32.dll")
	procGetStdHandle   = kernel32.NewProc("GetStdHandle")
	procGetConsoleMode = kernel32.NewProc("GetConsoleMode")
	procSetConsoleMode = kernel32.NewProc("SetConsoleMode")
	procReadConsole    = kernel32.NewProc("ReadConsoleInputW")
)

const (
	stdInputHandle       = ^uintptr(9)  // -10
	stdOutputHandle      = ^uintptr(10) // -11
	enableProcessedInput = 0x0001
	enableLineInput      = 0x0002
	enableEchoInput      = 0x0004
	enableVTProcessing   = 0x0004
)

type keyEventRecord struct {
	KeyDown         int32
	RepeatCount     uint16
	VirtualKeyCode  uint16
	VirtualScanCode uint16
	UnicodeChar     uint16
	ControlKeyState uint32
}

type inputRecord struct {
	EventType uint16
	Padding   uint16
	Event     [16]byte
}

func stdHandle(which uintptr) uintptr {
	h, _, _ := procGetStdHandle.Call(which)
	return h
}

func consoleMode(h uintptr) (uint32, error) {
	var mode uint32
	r, _, e := procGetConsoleMode.Call(h, uintptr(unsafe.Pointer(&mode)))
	if r == 0 {
		return 0, e
	}
	return mode, nil
}

func setConsoleMode(h uintptr, mode uint32) error {
	r, _, e := procSetConsoleMode.Call(h, uintptr(mode))
	if r == 0 {
		return e
	}
	return nil
}

func isConsole() bool {
	in := stdHandle(stdInputHandle)
	if in == 0 || in == ^uintptr(0) {
		return false
	}
	_, err := consoleMode(in)
	return err == nil
}

type suggestionResult struct {
	line string
	text string
}

func runRaw(s *shell) {
	in := stdHandle(stdInputHandle)
	out := stdHandle(stdOutputHandle)
	if in == 0 || in == ^uintptr(0) {
		runSimple(s)
		return
	}
	oldIn, err := consoleMode(in)
	if err != nil {
		runSimple(s)
		return
	}
	oldOut, errOut := consoleMode(out)
	if errOut == nil {
		_ = setConsoleMode(out, oldOut|enableVTProcessing)
	}
	_ = setConsoleMode(in, oldIn &^ (enableProcessedInput | enableLineInput | enableEchoInput))
	defer func() {
		_ = setConsoleMode(in, oldIn)
		if errOut == nil {
			_ = setConsoleMode(out, oldOut)
		}
	}()

	line := ""
	ghost := ""
	histIdx := len(s.history)
	lastEdit := time.Now()
	lastSuggestFor := ""
	inFlight := false
	suggestCh := make(chan suggestionResult, 4)

	render := func() {
		fmt.Printf("\r\x1b[K%s%s\x1b[90m%s\x1b[0m", s.prompt(), line, ghost)
		n := utf8.RuneCountInString(ghost)
		if n > 0 {
			fmt.Printf("\x1b[%dD", n)
		}
	}
	render()

	for {
		var rec inputRecord
		var n uint32
		r, _, e := procReadConsole.Call(in, uintptr(unsafe.Pointer(&rec)), 1, uintptr(unsafe.Pointer(&n)))
		if r == 0 {
			fmt.Println("读取输入失败:", e)
			return
		}
		if n == 0 || rec.EventType != 1 {
			continue
		}
		key := (*keyEventRecord)(unsafe.Pointer(&rec.Event[0]))
		if key.KeyDown == 0 || key.RepeatCount == 0 {
			continue
		}

		if key.VirtualKeyCode == 0x43 && key.ControlKeyState&(0x0001|0x0002) != 0 {
			fmt.Println("^C")
			return
		}

		switch key.VirtualKeyCode {
		case 0x0D: // Enter
			cmd := strings.TrimSpace(line)
			if cmd == "" && ghost != "" {
				cmd = ghost
			}
			fmt.Print("\r\x1b[K")
			fmt.Println()
			if s.execute(cmd) {
				return
			}
			line, ghost = "", ""
			histIdx = len(s.history)
			lastSuggestFor = ""
			lastEdit = time.Now()
			render()

		case 0x08: // Backspace
			runes := []rune(line)
			if len(runes) > 0 {
				line = string(runes[:len(runes)-1])
			}
			ghost = ""
			lastEdit = time.Now()
			render()

		case 0x09: // Tab
			if ghost != "" {
				line, ghost = ghost, ""
			}
			render()

		case 0x1B: // Esc
			ghost = ""
			render()

		case 0x26: // Up
			if len(s.history) > 0 {
				if histIdx > 0 {
					histIdx--
				}
				line = s.history[histIdx]
				ghost = ""
				render()
			}

		case 0x28: // Down
			if histIdx < len(s.history)-1 {
				histIdx++
				line = s.history[histIdx]
			} else {
				histIdx = len(s.history)
				line = ""
			}
			ghost = ""
			render()

		default:
			if key.UnicodeChar != 0 {
				runes := utf16.Decode([]uint16{key.UnicodeChar})
				for _, r := range runes {
					if r >= 32 && r != 127 {
						line += string(r)
					}
				}
				ghost = ""
				lastEdit = time.Now()
				render()
			}
		}

		select {
		case res := <-suggestCh:
			inFlight = false
			if res.line == line && res.text != "" {
				ghost = res.text
				render()
			}
		default:
		}

		snapshot := line
		if !inFlight && snapshot != lastSuggestFor && ghost == "" && time.Since(lastEdit) > 350*time.Millisecond {
			lastSuggestFor = snapshot
			inFlight = true
			cwd := s.cwd
			hist := recentHistory(s.history)
			model := s.model
			go func() {
				text, err := complete(model, snapshot, cwd, hist)
				if err != nil || text == "" {
					text = localSuggest(snapshot)
				}
				suggestCh <- suggestionResult{line: snapshot, text: text}
			}()
		}
	}
}

// 非控制台环境（管道、测试）下的简化模式：空回车执行推荐命令。
func runSimple(s *shell) {
	reader := bufio.NewReader(os.Stdin)
	for {
		fmt.Printf("%s", s.prompt())
		input, err := reader.ReadString('\n')
		if err != nil {
			return
		}
		cmd := strings.TrimSpace(input)
		if cmd == "" {
			text, err := complete(s.model, "", s.cwd, recentHistory(s.history))
			if err != nil || text == "" {
				text = localSuggest("")
			}
			cmd = text
			fmt.Printf("  推荐并执行: %s\n", cmd)
		}
		if s.execute(cmd) {
			return
		}
	}
}

func oneShot(s *shell, prompt string) {
	text, err := complete(s.model, prompt, s.cwd, recentHistory(s.history))
	if err != nil || text == "" {
		text = localSuggest(prompt)
	}
	fmt.Println()
	fmt.Println("  ┌─ 推荐命令 ──────────────────────────────────────")
	fmt.Println("  │  " + text)
	fmt.Println("  └───────────────────────────────────────────────")
	fmt.Println()
}

func main() {
	if runtime.GOOS == "windows" {
		_ = exec.Command("cmd", "/c", "chcp 65001 >nul").Run()
	}

	showBanner()
	h, err := ensureConnected()
	if err != nil {
		fmt.Println("  自动连接失败:", err)
		fmt.Println()
		fmt.Println("  请先启动 RunModel：")
		fmt.Println(`  D:\Python311\python.exe "C:\Users\anjuxi\OneDrive\⛏️ 工作區\基于AMD的自研计算-AI框架\RunModel\main.py" serve --port 8080 --model Qwen3_4B --device gpu --context 2048 --kv q8_0`)
		fmt.Println()
		fmt.Print("  按回车键退出...")
		_, _ = bufio.NewReader(os.Stdin).ReadString('\n')
		return
	}
	showStatus(h)

	cwd, _ := os.Getwd()
	s := &shell{cwd: cwd, model: envOr("AICMD_MODEL", h.Model)}
	fmt.Println("  输入 help 查看用法，回车执行光标处的推荐命令。")
	fmt.Println()

	if len(os.Args) > 1 {
		oneShot(s, strings.Join(os.Args[1:], " "))
		return
	}
	if isConsole() {
		runRaw(s)
	} else {
		runSimple(s)
	}
}
