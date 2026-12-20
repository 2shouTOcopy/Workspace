# AI + MCP 赋能 Windows C++ 崩溃分析与 DLL 诊断实战指南

> 面向 **Linux/嵌入式背景转向 Windows（VS2013 / CMake / DLL）** 的研发团队：如何通过本地 MCP Server + Agent 闭环，将 Windows 崩溃分析、死锁排查与 DLL 依赖诊断从“小时级黑盒摸索”压缩到“秒级源码定位”。

---

## 1. 背景与痛点

在 `smart_camera` / `APP` 向 Windows (`win_x64`, VS2013 `v120`, DLL 化) 移植与开发过程中，高频痛点集中在：

1. **崩溃分析门槛高**：不熟悉 WinDbg 命令，现场只拿到 `.dmp` 文件或程序直接闪退，难以定位到跨 DLL 的源码行号。
2. **环境门槛阻碍团队推广**：大多数同事电脑只装了 VS2013，没有单独安装 Windows SDK Debugging Tools（`cdb.exe` / WinDbg），且内网环境下 Python `pip install` 受限。
3. **DLL 与链接报错黑盒**：程序启动直接失败（`ERROR_MOD_NOT_FOUND` / `0xc000007b`）、`GetProcAddress` 失败、或 `LNK2019` 符号找不到，需要反复手工查 `dumpbin` 与 `undname`。
4. **多并发死锁与弹窗卡死**：测试程序崩溃时 Windows 弹出“程序已停止工作”阻塞自动化；发生死锁时无从抓取全线程调用栈。

---

## 2. 架构设计：零依赖双引擎 MCP (`win-crash-mcp`)

为了让**全团队 100% 零门槛开箱即用**，我们没有采用“强依赖 `pip install mcp` + 强依赖 `cdb.exe`”的脆弱方案，而是设计了**零外部依赖、双引擎自适应**架构：

```mermaid
flowchart LR
    U["开发者 / 现场 .dmp / .exe / .dll"] --> A["AI Agent (Antigravity / Claude Code / Cursor)"]
    A <-->|"Stdio JSON-RPC 2.0 (纯 Python 标准库)"| M["win-crash-mcp (server/mcp_server.py)"]
    M --> E1["引擎 1: 原生 dbghelp 分析器 (win_dump_inspector.exe)"]
    M --> E2["引擎 2: 可选 WinDbg CLI (cdb.exe 自动探测)"]
    M --> E3["PE 二进制诊断 (VS dumpbin.exe + undname.exe)"]
    E1 -->|"离线 PE .pdata + PDB 解析"| R["异常码 + 源码文件:行号 + 全线程栈 + 诊断提示"]
    E1 -->|"Win32 Debug API 托管运行"| L["无弹窗抓崩溃 / 超时抓死锁 .dmp"]
    E3 -->|"依赖解析 + 导出过滤 + 符号还原"| P["缺失 DLL 清单 / C++ 真实签名"]
    R --> A
    P --> A
    A -->|"read_file 读取出错源码行 -> 生成修复方案"| F["精准定位根因并验证修复"]
```

### 暴露的 6 个 MCP 工具

| MCP 工具名 | 解决的痛点 | 底层机制 |
| :--- | :--- | :--- |
| `check_environment` | 快速确认本机可用后端与工具路径 | 自动扫描 `win_dump_inspector.exe`、`cdb.exe`、`dumpbin.exe`、`undname.exe` |
| `analyze_crash_dump` | 拿到 `.dmp` 秒级定位源码行号 | 双引擎：内置 `dbghelp` 原生解析 + 自动附加 `cdb`（若已安装） |
| `run_and_capture_crash` | 复现崩溃/死锁且不弹 Windows 错误框 | Win32 Debug API 托管启动，抓二机会未处理异常或超时挂起 Dump 并立即分析 |
| `run_cdb_command` | 深度查局部变量/堆/锁（可选增强） | 封装 `!analyze -v`、`~*kb`、`!locks`、`!heap -s`、`.frame N; dv /t /v` |
| `inspect_pe_binary` | 排查缺 DLL、缺导出、32/64 位混链 | 封装 `dumpbin /DEPENDENTS /EXPORTS /HEADERS /IMPORTS`，并自动核验本机缺失 DLL |
| `demangle_msvc_symbol` | 读懂 `LNK2019` / 导出表里的 MSVC 修饰名 | 封装 VS `undname.exe`，还原完整 C++ 签名与调用约定 |

---

## 3. 落地过程中攻克的 4 个典型 Windows 底层工程坑（经验分享干货）

这些踩坑本身就是极佳的 Windows 内部机制案例，适合团队技术分享：

### 坑位 1：离线解析 x64 MiniDump 时 `StackWalk64` 只能走 1 帧
- **现象**：首次实测 `null_deref` 时，帧 0 能精确解析到 `crash_demo_dll.dll!ProcessCameraFrame @ crash_demo_dll.cpp:8`，但帧 1 开始就出现垃圾栈地址，无法回溯到 `crash_demo.exe` 的调用方。
- **根因**：Windows x64 栈回溯依赖 PE 文件的 `.pdata`（`IMAGE_DIRECTORY_ENTRY_EXCEPTION`）和 `.rdata` 中的 `UNWIND_INFO`。离线分析 `.dmp` 时，`MiniDumpNormal` 不包含完整 PE 代码段，且使用 `GetCurrentProcess()` 调用 `SymFunctionTableAccess64` 会误去读取分析器自身进程内存。
- **解法**：
  1. `SymInitializeW` 使用虚拟进程句柄（如 `0x0000CAFE`）而非 `GetCurrentProcess()`；
  2. 在 `DumpReader` 中实现 **PE 磁盘映射回退**：当 `StackWalk64` 需要读取模块内地址时按 PE 节表（RVA → FileOffset）读取，同时自定义 `FunctionTableAccessCallback` 直接解析 PE `.pdata` 异常目录。
- **效果**：跨 `.dll` → `.exe` → CRT → 系统库的全链路栈帧 100% 精准还原。

### 坑位 2：栈溢出（`0xC00000FD`）时在当前线程写 Dump 容易失败
- **根因**：栈溢出触发 `SetUnhandledExceptionFilter` 时，当前线程栈空间已耗尽，直接调 `MiniDumpWriteDump` 极易二次崩溃。
- **解法**：`include/WinMiniDump.h` 在异常回调中**新起一个独立工作线程**执行 `MiniDumpWriteDump`，实测 `0xC00000FD` 稳定落盘并完整回溯递归帧。

### 坑位 3：被测程序打印 stdout 污染分析器 JSON 输出
- **根因**：`CreateProcessW(..., DEBUG_ONLY_THIS_PROCESS)` 默认继承父进程 stdout，当被测程序（如 `vcam.exe`）打印业务日志时，会与分析器输出的 JSON 混在同一流中导致解析失败。
- **解法**：在 `ProcessRunner` 中通过 `STARTF_USESTDHANDLES` 将子进程 stdout/stderr 定向到 `NUL`，保证分析器输出始终为纯净 UTF-8 JSON。

### 坑位 4：中文路径与 Windows 编码陷阱
- **解法**：分析器入口采用 `wmain(int argc, wchar_t **wargv)` 并在内部统一转为 UTF-8，与 DbgHelp 的宽字符 API（`SymInitializeW` / `SymLoadModuleExW` / `SymFromAddrW` / `SymGetLineFromAddrW64`）配合，确保中文用户名路径（如 `C:\Users\周丰\...`）下零乱码。

---

## 4. 实测验证案例与提效对比

已通过 `tools/win_crash_mcp/tests/test_mcp_e2e.py`（真实 JSON-RPC Stdio 通信）一次性验证全部 8 项场景（总耗时 **12.36 秒**）：

| 编号 | 验证场景 | 实测结果（无 WinDbg 环境） |
| :--- | :--- | :--- |
| 1 | 跨 DLL 空指针解引用（独立进程 `WinMiniDump.h` 吐 Dump） | 精准定位 `0xc0000005`（近空指针偏移 `+0x10`），回溯 `crash_demo_dll.dll!ProcessCameraFrame @ crash_demo_dll.cpp:8` ← `RunPipelineWithNullFrame @ crash_demo.cpp:55` |
| 2 | 整数除零（活体托管抓崩） | 捕获 `0xc0000094`，定位 `crash_demo_dll.dll!ComputeRoiBlocks @ crash_demo_dll.cpp:15` |
| 3 | 无限递归栈溢出（活体托管抓崩） | 捕获 `0xc00000fd`，定位 `crash_demo_dll.dll!RecursiveAlgoPass @ crash_demo_dll.cpp:19` |
| 4 | 双线程 `CRITICAL_SECTION` 死锁（1.5s 超时抓挂起 Dump） | 自动拉起全线程栈（5 线程），同时定位主线程 `crash_demo.cpp:41` 与工作线程 `crash_demo.cpp:22` 互锁位置 |
| 5 | 正常退出程序 | 返回 `crashed=false, timed_out=false, exit_code=0x00000000`，零误报 |
| 6 | DLL 导出与 MSVC 符号还原 | 识别 `?RunStage@FramePipelineDemo@@SAHPEBUCameraFrameHeader@@@Z` → 还原为 `public: static int __cdecl FramePipelineDemo::RunStage(struct CameraFrameHeader const * __ptr64)` |
| 7 | **真实项目产物检测（`algo_runtime.dll`）** | 0.2 秒检出 8 个依赖 DLL，立刻标红 `libinfra.dll`、`libosal.dll`、`liblog.dll`、`libsafefunc.dll` 尚未部署到同目录，同时确认链接的是 Release CRT (`MSVCR120.dll`) |

### 传统人工排查 vs Agent + `win-crash-mcp` 对比

| 排查任务 | 传统手工方式（不熟 Windows） | Agent + `win-crash-mcp` |
| :--- | :--- | :--- |
| 现场 `.dmp` 定位出错源码行 | 找/装 WinDbg → 配符号路径 → 查 `!analyze -v` → 人工翻代码（20~60 分钟） | 丢给 Agent 一句话 → 自动调 MCP 解析 PDB 并 `read_file` 定位源码给出修法（**5~15 秒**） |
| 偶发死锁/卡死定位 | 手工挂 VS 调试器中断 → 逐线程切换查看调用栈（15~40 分钟） | `run_and_capture_crash(timeout_ms=...)` 自动超时抓全线程栈并交叉比对锁顺序（**~5 秒**） |
| DLL 缺失 / `0xc000007b` | 下载第三方 Dependencies 工具或手敲 `dumpbin` 逐个核对 PATH（10~30 分钟） | `inspect_pe_binary(mode="dependents")` 自动比对系统与同目录输出缺失清单（**< 1 秒**） |
| `LNK2019` 符号不匹配 | 肉眼猜 `const`/调用约定/修饰名差异（10~20 分钟） | `inspect_pe_binary(exports)` + `demangle_msvc_symbol` 直接对照双方完整 C++ 签名（**< 2 秒**） |

---

## 5. 团队成员 3 分钟接入步骤

1. **拉取仓库后编译本地分析器**（VS2013~VS2022 自动探测）：
   ```bat
   tools\win_crash_mcp\build_tools.bat
   ```
2. **自动写入本机路径到 MCP 配置**：
   ```bat
   python tools\win_crash_mcp\setup_plugin_paths.py
   ```
   - **Antigravity 用户**：工作区插件 `.agents/plugins/win-crash-analyzer/` 会被自动发现，包含 MCP Server 与配套诊断 Skill（`win-crash-analysis`）。
   - **Claude Code / Cursor 用户**：直接复制该脚本终端打印出的 `mcpServers` JSON 片段粘贴到 `.mcp.json` 或客户端 MCP 设置即可。
3. **运行端到端自检验证本机环境**：
   ```bat
   python tools\win_crash_mcp\tests\test_mcp_e2e.py
   ```
4. **在 `vcam` 或业务测试程序里加一行接入自动 Dump**：
   ```cpp
   #include "WinMiniDump.h"
   // main() 入口最前面：
   WinMiniDump::Install("dumps", "vcam");
   ```

> **可选进阶**：若需要查看栈帧局部变量（`dv /t /v`）、临界区锁表（`!locks`）或堆损坏细节（`!heap -s`），只需安装 Windows SDK 中的 *Debugging Tools for Windows*（包含 `cdb.exe`），`win-crash-mcp` 会自动探测并解锁全部 `run_cdb_command` 能力，无需改任何配置。

---

## 6. 真实业务目标实战：`vcam_gvcp_app.exe` 接入与现场透视

已将 `WinMiniDump.h` 接入真实虚拟相机联调程序 `vcam_gvcp_app.exe`（`source/app/vcam_gvcp_bringup/bringup_main.cpp`），并完成 3 项真实演练：

1. **启动前 DLL 依赖体检（`inspect_pe_binary`）**：
   - 秒级检出 Layer0 DLL 化后新增的 4 个缺失运行库（`libosal.dll`、`liblog.dll`、`libinfra.dll`、`libsafefunc.dll`），避免直接启动报 `0xc0000135`；并同步补齐 `CMakeLists.txt` 的 POST_BUILD 自动拷贝。
   - 同时发现旧 Release 产物缺少 `Debug Directories`（未生成 `.pdb`），明确后续 Release 构建建议加 `/Zi` + `/DEBUG /OPT:REF /OPT:ICF` 以保留崩溃分析能力。
2. **真实崩溃自动 Dump 与定位（`vcam_gvcp_app.exe --test-crash` → `analyze_crash_dump`）**：
   - 无弹窗自动落盘 103 KB `.dmp`；MCP 立即输出 `0xc0000005` 近空指针诊断，并精确指向 `vcam_gvcp_app.exe!main` @ `bringup_main.cpp:52`。
3. **运行态 21 线程 X 光透视（`run_and_capture_crash(timeout_ms=2500, all_threads=True)`）**：
   - 直接抓出正常运行中 `vcam_gvcp_app.exe` 的全部 21 条线程并还原每条业务线程的实时源码行号：
     - 主线程：`vcam_gvcp_app.exe!main` (`bringup_main.cpp:91`) ← `libinfra.dll!thread_sleep_ms`
     - SC-GVCP 控制线程：`vcam_gvcp_app.exe!gvcp_thread` (`sc_gvcp.c:1109`)
     - SC-GVCP 心跳线程：`vcam_gvcp_app.exe!gvcp_heart_thread` (`sc_gvcp.c:1194`)
     - 私有 TCP 监听线程：`vcam_gvcp_app.exe!BringupPrivTcpThread` (`bringup_env.c:497`)

