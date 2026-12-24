# `win_crash_mcp` 使用经验与实战案例手册

> 本文档面向 Windows C++ / VS2013 / CMake / 多 DLL 架构研发团队，系统总结 `win_crash_mcp`（配套 Antigravity 插件 `win-crash-analyzer`）的建设背景、设计目标、架构思路、详细使用方法，以及在**智能相机虚拟相机（`vcam`）Windows x64 移植排障**中的 4 个真实实战案例与经验沉淀。

---

## 一、背景与痛点

在将智能相机主程序（`smart_camera` / `vcam`）从 ARM/Linux 生态移植到 Windows（VS2013 / x64 / 50+ 个动态库）的过程中，运行期排查存在以下典型痛点：

1. **跨平台隐蔽缺陷频发**：
   - Linux 64 位（LP64，`long` 为 8 字节）与 Windows 64 位（LLP64，`long` 为 4 字节）的数据模型差异，容易在底层内存管理中引发高 32 位指针截断崩溃（`0xC0000005`）；
   - Windows 与 Linux 线程调度时序差异，会放大原本在 ARM 上掩盖的多线程初始化竞态（如除零 `0xC0000094`、死锁）；
   - 部分底层预编译三方 DLL（无源码、无 PDB）在 Windows x64 环境下存在兼容性缺陷，仅凭报错地址难以判断是调用方传参错误还是预编译库自身 Bug。
2. **多 DLL 传递依赖排查成本高**：
   - 主程序与算法算子拆分出数十个 `.dll`（`algo_runtime`、`algo_utils`、`plugin`、`mask`、`classify`、`image` 等），`LoadLibraryA` 失败时 Windows 只返回一句笼统的 `ERROR_MOD_NOT_FOUND（找不到指定的模块）`，并不告知究竟是目标 DLL 不存在，还是三层传递依赖里的某个运行时库缺失。
3. **传统人工调试效率低且难与 AI 协作**：
   - 依赖人工在 VS2013 里反复按 F5、点崩溃弹窗、截图发堆栈，AI 无法直接获取寄存器、全线程栈、局部内存和反汇编上下文，只能“盲猜”；
   - 公司研发环境常处于内网/离线状态，重型 Python 第三方包（`pip install`）难以统一部署，且团队成员机器未必安装了完整版 Windows SDK / WinDbg。

基于上述痛点，团队构建了零外部依赖、双引擎驱动的 **`win_crash_mcp`** 工具包与 **`win-crash-analyzer`** 插件，让 AI 与开发者能够以标准化、自动化的方式定位 Windows C++ 崩溃、死锁和 DLL 依赖问题。

---

## 二、设计目标

1. **零外部 Python 依赖，内网开箱即用**：MCP Server 严格使用 Python 3 标准库实现（零 `pip install`），跨开发机一键配置即可运行。
2. **双引擎自适应，兼顾“轻量可用”与“深度取证”**：
   - **基础档（零额外安装）**：仅依赖 Windows 自带 `dbghelp.dll`，通过自研原生 C++ 工具 `win_dump_inspector.exe` 即可完成 70%~80% 的崩溃/死锁定位（异常码、寄存器、多/单线程堆栈 + PDB 精确源码文件与行号）。
   - **增强档（自动识别 `cdb.exe`）**：本机安装微软 `Debugging Tools for Windows` 后自动升级为 `dbghelp + cdb` 双引擎，无需修改一行代码即可解锁 `!analyze -v`、栈帧局部变量 `dv /t /v`、内存/字符串查看、多线程序列对照、`!locks` 死锁锁归属、`!heap -s` 堆破坏以及无 PDB 反汇编。
3. **无弹窗全自动抓崩 / 抓卡死**：通过 Win32 Debug API 外部托管启动目标 `.exe`，屏蔽 GUI 崩溃弹窗，异常崩溃或超时卡死时自动落盘 `.dmp` 并立即返回源码级分析报告。
4. **PE 静态与符号诊断一体化**：集成 VS 自带 `dumpbin.exe` 与 `undname.exe`，3 秒定位缺失 DLL、架构混链（`0xc000007b`）、导出符号与 `LNK2019` 修饰名差异。
5. **覆盖脱离调试器的独立运行场景**：提供单头文件 `WinMiniDump.h`，业务程序 2 行代码接入即可在崩溃（含栈溢出 `0xC00000FD`）时自动落盘 `.dmp`。

---

## 三、架构设计与核心思路

### 3.1 总体分层架构

```text
+-------------------------------------------------------------------+
|  AI 交互与工作流层：Antigravity 插件 (win-crash-analyzer)           |
|  ├── plugin.json         插件清单                                   |
|  ├── mcp_config.json     绑定本机 Python 与 mcp_server.py           |
|  └── skills/win-crash-analysis/SKILL.md  标准排障 SOP (Runbook)     |
+---------------------------------+---------------------------------+
                                  | Stdio JSON-RPC (MCP)
+---------------------------------v---------------------------------+
|  MCP 服务层：tools/win_crash_mcp/server/（纯 Python 3 标准库）      |
|  ├── mcp_protocol.py     标准 Stdio MCP 协议实现                    |
|  ├── mcp_server.py       注册 6 个诊断工具                          |
|  ├── tool_locator.py     自动探测 inspector / cdb / dumpbin / undname|
|  ├── dump_analyzer.py    双引擎调度 + 异常启发式诊断提示             |
|  └── pe_inspector.py     DLL 依赖解析 / 导出过滤 / 符号反修饰        |
+----------------+--------------------------------+-----------------+
                 |                                |
+----------------v----------------+  +------------v-----------------+
|  原生动态捕获与解析引擎          |  |  外部增强与二进制检查引擎     |
|  bin/win_dump_inspector.exe     |  |  ├── cdb.exe (WinDbg CLI)    |
|  ├── ProcessRunner (Debug API)  |  |  ├── dumpbin.exe (VS 工具链)  |
|  ├── DumpReader (dbghelp)       |  |  └── undname.exe (VS 工具链)  |
|  └── StackResolver (PDB 源码行)  |  +------------------------------+
+---------------------------------+
                                  
[可选业务内嵌] include/WinMiniDump.h（独立线程写 MiniDump，防栈溢出写盘失败）
```

### 3.2 关键设计思路

1. **工具 + SOP（Skill）绑定，避免 AI 盲目调用**：  
   单纯暴露 MCP 工具时，AI 容易遗漏 `.pdb` 搜索路径、在死锁 dump 中忘记展开全线程，或在遇到无符号模块时止步不前。通过插件内嵌 `SKILL.md`，固化了 3 套标准排障流程（已有 `.dmp` 分析、活体抓崩/死锁、DLL 缺失与 `LNK2019`）及 Windows 常见异常码启发式规则。
2. **结构化 JSON 优先，原始文本按需补全**：  
   `win_dump_inspector.exe` 将异常码、寄存器、模块列表与每帧 `module / symbol / source_file / source_line` 规范化输出为 JSON，让 AI 无需解析杂乱日志即可直奔第一帧项目源码；只有需要局部变量、特定内存或反汇编时，才由 `run_cdb_command` 执行定向只读 WinDbg 命令（强制追加 `; q` 退出，并对输出做 24KB 截断防上下文膨胀）。
3. **无弹窗托管抓崩与超时抓死锁统一**：  
   `ProcessRunner` 在子进程启动前关闭系统错误弹窗，监听 `EXCEPTION_DEBUG_EVENT`；若目标在 `timeout_ms` 内未退出且未崩溃（典型死锁/主循环常驻），自动挂起并写出全线程快照 `.dmp`，随后以 `all_threads=True` 展开全线程堆栈。
4. **独立工作线程写 Dump（`WinMiniDump.h`）**：  
   发生 `0xC00000FD`（栈溢出）时，崩溃线程自身栈空间已耗尽，直接调用 `MiniDumpWriteDump` 会二次崩溃。`WinMiniDump.h` 在 `UnhandledExceptionCallback` 中拉起一个独立新线程专门负责写 `.dmp`，大幅提升极端崩溃场景的落盘成功率。

---

## 四、详细使用方法

### 4.1 首次部署与环境配置（团队成员通用）

#### 步骤 1：编译原生分析器（已有 `bin\win_dump_inspector.exe` 可跳过）

支持 VS2013 ~ VS2022，脚本会自动寻找 MSVC 环境并编译 `win_dump_inspector.exe` 及测试用 `crash_demo`：

```bat
tools\win_crash_mcp\build_tools.bat
```

#### 步骤 2：写入本机绝对路径到插件配置

每次切换代码目录（如从 `smart_camera261218` 升级到 `smart_camera261223`）后，**必须运行一次**以刷新 `mcp_config.json` 中的脚本路径：

```bat
python tools\win_crash_mcp\setup_plugin_paths.py
```

#### 步骤 3（强烈推荐）：安装微软官方 `Debugging Tools for Windows` 解锁 `cdb.exe` 双引擎

不安装也能用基础 `dbghelp` 引擎，但装上 `cdb.exe` 后可解锁**局部变量、内存/字符串读取、双线程对照、无 PDB 反汇编、`!locks` 死锁分析**，排障效率提升一个量级：

1. 下载微软官方 Windows SDK 安装引导程序 `winsdksetup.exe`（仅约 1.3 MB）。
2. 若只想精简下载调试工具（不装整套数 GB 的 SDK），可用官方 `/layout` 命令离线拉取：
   ```powershell
   winsdksetup.exe /layout ".\debuggers_offline" /features OptionId.WindowsDesktopDebuggers /quiet /norestart
   ```
3. 双击 `debuggers_offline\Installers\X64 Debuggers And Tools-x64_en-us.msi`（约 38 MB，如需 32 位一并安装 `X86` 版），默认安装到：
   - `C:\Program Files\Windows Kits\10\Debuggers\x64\cdb.exe`（或 `C:\Program Files (x86)\Windows Kits\10\Debuggers\x64\cdb.exe`）
4. `tool_locator.py` 会**自动探测**上述路径；若使用绿色解压版，只需设置环境变量 `WIN_CRASH_MCP_CDB_PATH` 指向 `cdb.exe` 即可。

#### 步骤 4：将插件接入 Antigravity（推荐全局安装）

- **方式 A：全局插件（推荐，切换不同日期工作区也能持续生效）**  
  将 `.agents\plugins\win-crash-analyzer\` 复制到：
  ```text
  %USERPROFILE%\.gemini\config\plugins\win-crash-analyzer\
  ├── plugin.json
  ├── mcp_config.json    (确认 args 指向有效的 mcp_server.py 绝对路径)
  └── skills\win-crash-analysis\SKILL.md
  ```
  > 提示：若后续计划删除某个日期目录，建议将 `tools\win_crash_mcp` 复制到固定位置（如 `F:\tools\win_crash_mcp`）并更新 `mcp_config.json` 中的路径。
- **方式 B：工作区插件**  
  打开包含 `.agents\plugins\win-crash-analyzer` 的上层目录作为工作区根目录（注意：若只打开内层子目录 `smart_camera`，上层的 `.agents` 不会被加载）。

#### 步骤 5：端到端自检（验证双引擎全部就绪）

```bat
python tools\win_crash_mcp\tests\test_mcp_e2e.py
```

看到 `ALL 8 E2E TESTS PASSED` 且 `check_environment` 的 5 项能力均为 `true`，即表示环境完全就绪：
- `native_minidump_analysis: true`
- `live_crash_and_hang_capture: true`
- `cdb_deep_windbg_commands: true`
- `pe_exports_and_dependents: true`
- `msvc_symbol_demangle: true`

---

### 4.2 六大 MCP 工具速查表

启用插件后，在 Antigravity 对话中无需手动敲底层命令，AI 会按需自动调用以下 6 个工具：

| 工具名 | 核心用途 | 关键参数说明 |
| :--- | :--- | :--- |
| `check_environment` | 检查本机 `win_dump_inspector` / `cdb` / `dumpbin` / `undname` 就绪情况 | 无参数 |
| `run_and_capture_crash` | **活体抓崩 / 抓卡死**：无弹窗启动 `.exe`，崩溃或超时自动生成 `.dmp` 并返回源码级调用栈 | `exe_path`（必填）、`arguments`（启动参数）、`working_dir`（工作目录）、`dump_output_path`（指定 `.dmp` 路径）、`timeout_ms`（超时毫秒，默认 15000）、`symbol_paths`（分号分隔的 `.pdb` 目录）、`all_threads` |
| `analyze_crash_dump` | **离线分析已有 `.dmp`**：解析异常码、寄存器、模块清单、源码行调用栈与启发式诊断提示 | `dump_path`（必填）、`symbol_paths`、`all_threads`（死锁/卡死设 `true`）、`max_frames`（默认 48）、`engine`（`auto` / `dbghelp` / `cdb`） |
| `run_cdb_command` | **WinDbg 深度取证**（需 `cdb.exe`）：查局部变量、死锁锁、堆状态、反汇编、特定线程或内存 | `dump_path`（必填）、`preset`（`analyze_v` / `all_threads` / `locks` / `heap_summary` / `modules` / `frame_locals`）、`frame_index`（配合 `frame_locals`）、`custom_command`（任意只读 WinDbg 命令，覆盖 `preset`）、`symbol_paths` |
| `inspect_pe_binary` | **DLL 依赖 / 导出 / PE 头检查**（封装 `dumpbin`） | `binary_path`（必填，`.exe`/`.dll`/`.lib`）、`mode`（`dependents` / `exports` / `headers` / `imports`）、`symbol_filter`（过滤符号关键字）、`max_items` |
| `demangle_msvc_symbol` | **MSVC 修饰名还原**（封装 `undname`），解决 `LNK2019` 签名核对 | `symbols`（修饰名字符串列表，如 `["?Foo@Bar@@..."]`） |

---

### 4.3 四种核心使用场景详解

#### 场景 A：AI 自动活体抓崩 / 抓卡死（日常最高频）

**1. 对话方式（推荐，一句指令闭环）**

确保 VS 调试已停止，直接在对话中告诉 AI 目标程序、启动参数和 PDB 目录（或在项目内直接说）：

> “用 `win-crash-mcp` 运行 `product\app_src\app\package\vcam_image_content\app.exe`，参数 `mv_sc3016m_xxm_wbn`，工作目录设为 `vcam_image_content`，超时 20 秒，抓一下崩溃或卡死堆栈；如果崩了顺便用 `cdb` 看一下崩溃帧的局部变量并定位源码原因。”

**2. 手动在 PowerShell 终端里分步执行（用于理解原理或脱离 AI 独立排障）**

在 `smart_camera` 目录下依次执行 3 条命令：

```powershell
# 第 1 步：无弹窗运行并抓崩溃/超时 Dump
..\tools\win_crash_mcp\bin\win_dump_inspector.exe `
  --run `
  --exe "product\app_src\app\package\vcam_image_content\app.exe" `
  --args "mv_sc3016m_xxm_wbn" `
  --cwd "product\app_src\app\package\vcam_image_content" `
  --dump-out "build\win_x64\vcam_crash.dmp" `
  --timeout-ms 20000

# 第 2 步：原生 dbghelp 引擎解析 Dump（带 PDB 源码行；查死锁加 --all-threads）
..\tools\win_crash_mcp\bin\win_dump_inspector.exe `
  --analyze `
  --dump "build\win_x64\vcam_crash.dmp" `
  --symbols "product\app_src\app\output\win_x64\Debug;build\win_x64\bin\Debug;product\app_src\app\package\vcam_image_content"

# 第 3 步：WinDbg cdb.exe 读取崩溃帧局部变量
& "C:\Program Files\Windows Kits\10\Debuggers\x64\cdb.exe" `
  -z "build\win_x64\vcam_crash.dmp" `
  -y "product\app_src\app\output\win_x64\Debug;build\win_x64\bin\Debug" `
  -c ".ecxr; .frame 0; dv /t /v; q"
```

#### 场景 B：分析已有 `.dmp` 文件（VS 手动转储 / 测试机回传）

1. **从 VS2013 保存 Dump**：按 F5 遇到崩溃弹窗时，点 **中断（Break）** → 菜单 **`调试 → 将转储另存为（Save Dump As...）`**，保存为 `.dmp`。
2. **交给 AI 分析**：
   - 普通崩溃：“帮我分析 `build\win_x64\xxx.dmp`，PDB 在 `output\win_x64\Debug` 和 `build\win_x64\bin\Debug`。”
   - 卡死/死锁：“这是一个卡死转储 `xxx.dmp`，开 `all_threads=True` 并用 `cdb` 跑 `!locks` 看看线程死锁链。”
3. **图形界面备选**：也可用刚安装的 `C:\Program Files\Windows Kits\10\Debuggers\x64\windbg.exe` → `File → Open Crash Dump...` 打开同一个 `.dmp`，在 `File → Symbol File Path...` 填入 PDB 目录即可交互查看。

#### 场景 C：排查启动失败 / `LoadLibrary` 失败 / `0xc000007b` / `LNK2019`

- **查 `LoadLibrary` 报“找不到指定模块”**：  
  让 AI 调用 `inspect_pe_binary(binary_path="...\image.dll", mode="dependents")`。如果顶层 DLL 的直接依赖都在，**一定要顺着依赖的业务 DLL 递归再查一层**（详见下文案例 4）。
- **查 `0xc000007b`（x86/x64 混链）或 PDB 匹配**：  
  调用 `inspect_pe_binary(binary_path="...", mode="headers")`，核对 `machine`（x64 vs x86）和 `.pdb` 路径。
- **查 `GetProcAddress` 失败或 `LNK2019`**：  
  先用 `inspect_pe_binary(binary_path="xxx.dll", mode="exports", symbol_filter="FuncName")` 查实际导出名，再把修饰名交给 `demangle_msvc_symbol` 逐字比对 `const`、指针宽度、调用约定（`__cdecl` / `__stdcall`）。

#### 场景 D：脱离调试器独立运行时集成 `WinMiniDump.h`

如果虚拟相机需要脱离 VS 与 MCP、直接挂客户端长时间联调或交给测试跑，可在 `main()` 入口加入 2 行代码自动落盘 `.dmp`：

```cpp
#include "WinMiniDump.h"

int main(int argc, char **argv)
{
	WinMiniDump::Install("dumps", "vcam");
	// ... 原有逻辑 ...
}
```

> 说明：在 VS 里按 F5 或使用 `run_and_capture_crash` 时**不需要**加 `WinMiniDump.h`（外部调试器会优先接管异常）。

---

### 4.4 常用 `cdb.exe` 只读命令速查（配合 `run_cdb_command`）

| 命令 | 作用 | 典型场景 |
| :--- | :--- | :--- |
| `.ecxr` | 切换到异常发生瞬间的寄存器与上下文 | 所有崩溃 dump 的前置命令 |
| `.frame N; dv /t /v` | 切到第 `N` 帧并打印所有局部变量的类型、地址与值 | 确认空指针、截断指针、数组下标越界 |
| `dt <变量名>` | 按结构体字段展开变量成员 | 查看结构体内部成员状态 |
| `da <地址>` / `du <地址>` | 按 ASCII / Unicode 字符串读取内存 | 查看日志字符串、文件路径、模块名 |
| `u rip-18 L12` | 反汇编崩溃指令前后汇编 | **无 PDB 的预编译三方 DLL 崩溃定位神器** |
| `~0kb` | 查看主线程调用栈 | 对比主线程与子线程的初始化竞态 |
| `~*kb` | 查看全部线程调用栈 | 死锁/卡死全景排查 |
| `!locks` | 列出所有 Win32 `CRITICAL_SECTION` 持有线程与等待计数 | 精确定位多线程死锁环 |
| `!heap -s` | 打印进程堆摘要与损坏状态 | `0xC0000374` 堆破坏 / 跨 CRT 释放排查 |
| `!analyze -v` | WinDbg 自动归因报告 | 复杂异常的综合辅助诊断 |

---

### 4.5 与 `vcam`（VS2013 + `build_vcam.py`）的日常协同闭环

```bat
REM 1. 首次准备工程与运行包（在 smart_camera 根目录执行）
py -3 build_vcam.py sln win_x64
REM    → 用 VS2013 打开 build\win_x64\smart_camera.sln，选 Debug | x64 生成解决方案
py -3 build_vcam.py pack win_x64 --config Debug
py -3 build_vcam.py vsdebug win_x64 mv_sc3016m_xxm_wbn
REM    → 若 VS 已打开，务必右键 mwin_x64_app → 卸载项目 → 重新加载项目，再设为启动项目

REM 2. 排查与修复循环（改完代码后）
py -3 build_vcam.py sync win_x64 --config Debug
REM    （若已在 VS 里点过生成，可加 --no-build 跳过命令行编译，仅快速覆盖 exe 与 DLL）
REM    → 调用 win-crash-mcp run_and_capture_crash 实跑验证，确认无崩并查看运行日志
```

---

## 五、虚拟相机（`vcam`）真实排障实战案例

以下 4 个案例均来自 `smart_camera261223` Windows x64 虚拟相机启动打通实战，完整展示了双引擎工具链从“启动即闪退”到“主循环稳定运行 + 网络全通 + 依赖链彻底厘清”的排查过程。

### 案例 1：`algo_runtime.dll!MVBHISI_alloc_buf` 写入冲突 `0xC0000005`（Win64 指针截断）

- **初始现象**：启动 `app.exe mv_sc3016m_xxm_wbn` 约 3 秒即崩，报错 `0xC0000005: Access violation writing location 0x000000004979E050`（高 32 位全 0）。
- **工具链排查过程**：
  1. `run_and_capture_crash` 自动捕获 `vcam_crash.dmp`，`dbghelp` 直接将第 0 帧定格在 `algo_runtime.dll!MVBHISI_alloc_buf` @ `modules/dsp_utils/dsp_utils.c:42`。
  2. `run_cdb_command(preset="frame_locals", frame_index=0)` 拉出崩溃帧局部变量与寄存器：
     ```text
     void * raw_malloc_ptr = 0x00000234`6c771040   ← malloc 返回正常 64 位地址
     rdx = 0x00000234`6c771040
     rcx = 0x00000000`6c771058                     ← 高 32 位 0x00000234 被截断为 0！
     指令: mov qword ptr [rax+rcx], rdx            ← 写入 0x00000000`6c771050 触发崩溃
     ```
- **根因定位**：`dsp_utils.c:39-40` 使用 `(unsigned long)raw_malloc_ptr` 做指针地址对齐计算。Linux x64 下 `unsigned long` 为 64 位，Windows x64（LLP64）下仅为 32 位，直接截断了高 32 位。
- **修复与验证**：补 `#include <stdint.h>` 并将两处 `(unsigned long)` 改为 `(uintptr_t)`；重编同步后原崩溃消失。归档补丁：`0013-fix-win64-dsp-utils-pointer-truncation.patch`。

---

### 案例 2：`app.exe!sfifo_len` 整数除零 `0xC0000094`（多线程启动初始化竞态）

- **初始现象**：修复案例 1 后重跑 `run_and_capture_crash`，程序突破 `algoMemPoolInit` 进入默认方案加载阶段，随即触发 `0xC0000094 (STATUS_INTEGER_DIVIDE_BY_ZERO)`。
- **工具链排查过程**：
  1. `dbghelp` 解析 `vcam_verify.dmp` 调用栈：  
     `sfifo_len (simple_fifo.h:41) ← sfifo_is_full ← sfifo_in ← db_oplog_list_add (oplog_list.cpp:231) ← LogControl::addLogToDb ← CModuleMgr::createFix ← project_init_thread_init`
  2. `run_cdb_command(custom_command="~0kb; .ecxr; .frame 3; da @@c++(((DB_OPLOG_INFO*)oplog)->info)")` 同时拉出主线程与崩溃现场数据：
     - **主线程（`~0`）**：仍停在 `app_init → db_img_list_init → sqlite3_exec → FlushFileBuffers`，**尚未执行到 `db_oplog_list_init`**；
     - **崩溃线程（`project_init_thread_init`）**：正在写入操作日志 `"create_module_fail"`，访问未初始化的静态全局 `db_log_queue`（`cnt == 0`），导致 `(in + cnt - out) % cnt` 除零。
- **根因定位**：`main.cpp` 中 `project_init` 排在 `db_oplog` 之前且异步起线程，构成启动竞态；同时能力集关闭 `SupportDbOplogList` 时 `db_oplog_list_init` 根本不会执行，`db_oplog_list_add` 缺乏初始化守卫。
- **修复与验证**：在 `oplog_list.cpp` 中增加 `std::atomic<bool> s_db_log_queue_ready`（release/acquire 内存序）及入参判空保护；重编后 `run_and_capture_crash` 实测持续运行 12 秒**零崩溃**，完整进入 `main_loop()`。归档补丁：`0014-fix-oplog-fifo-uninit-divide-by-zero.patch`。

---

### 案例 3：无 PDB 预编译库 `libhprlib.dll` 内部越界 `0xC0000005 @ +0x24`

- **初始现象**：主循环跑通后，从业务日志发现 `SC_GVCP` / `SC_GVMP` 全部报 `socket failed`（根因是 `main.cpp:620` 误调 `Capa_GetEffectivePlatform()` 导致 Windows 下 `HPR_Init()` 从未调用）。修复 `HPR_Init()` 后重跑 `run_and_capture_crash`，程序却在 `bsp_init → get_mac (net_win.c:96)` 内部崩溃于无 PDB 的 `libhprlib.dll`（读取非法地址 `0x0000000000000024`）。
- **工具链排查过程**：
  1. `dbghelp` 将调用源头定在 `net_win.c:96` 的 `HPR_GetAdapterInfo(&pAdapter)`；
  2. 由于 `libhprlib.dll` 没有 PDB，用 `run_cdb_command(custom_command=".ecxr; u rip-18 L12; .frame 2; dv /t /v")` 直接反汇编崩溃点：
     ```asm
     mov rcx, qword ptr [rsi+18h]   ; rcx = 0x000000000000001c (= 28 = sizeof(SOCKADDR_IN6))
     movups xmm0, xmmword ptr [rcx+8] ; 试图从 0x1c + 8 = 0x24 读取 16 字节 IPv6 地址 → 崩溃！
     ```
     - 结合 Win32 `IP_ADAPTER_UNICAST_ADDRESS` 内存布局（`+0x10` 为 `lpSockaddr`，`+0x18` 为 `iSockaddrLength`），10 秒内坐实：**预编译 `libhprlib.dll` 在 Win64 下解析 IPv6 网卡地址时偏移错位**，把长度字段 `0x1c` 当成了指针解引用（此前 `HPR_Init` 未调时直接返回 `-1` 掩盖了该 Bug）。
- **修复与验证**：将 `source/misc/net/windows/net_win.c` 改为直接调用原生 Win32 `GetAdaptersInfo()`（`iphlpapi.lib`）。重编后 12 秒实跑零崩溃：`bsp` 获取真实宿主机 MAC，`net` 正常就绪（`link=1 speed=1000`），`SC_GVCP` 报 `IP_CONFIG_DONE`，`SC_GVMP` 启动 2 路 GVSP 与 3 路 TCP Worker（0 条 `socket failed`）。归档补丁：`0015-fix-win-hpr-init-net-and-algo-dll-staging.patch`。

---

### 案例 4：`OptLibLoader` 加载算子 `image.dll` 失败（路径拼写错误 + 多层 DLL 依赖缺失）

- **初始现象**：运行日志报错 `OptLibLoader: dlopen app/vms_so/opt_libs\image\.dll failed.`。
- **工具链排查过程**：
  1. 根据日志迅速锁定 `APP` 仓 `business_layer/scheduler/src/loader/DynamicLibrary.cpp:25` 存在拼写错误 `"%s\\%s\\.dll"`（多了一个反斜杠），修正为 `"%s\\%s.dll"`（归档补丁：`0016-app-fix-scheduler-win-dll-path-typo.patch`）。
  2. 路径正确后，`LoadLibraryA("app/vms_so/opt_libs\\image.dll")` 依然报 `找不到指定的模块`。立即调用 `win-crash-mcp` 的 `inspect_pe_binary(mode="dependents")` 逐层追踪依赖树：
     - 第 1 层：`image.dll` 依赖 `classify.dll`、`mask.dll`、`threadpool.dll` 等（均已存在）；
     - 第 2 层：检查 `classify.dll`、`mask.dll`、`threadpool.dll` → 发现缺失 `libmvb_x64.dll`、`mvb_cnn_x64_cpu.dll`、`mvb_threadpool_x64.dll`（仓库 `source/algos/plugins/*/lib/win_x64/` 里已有，但 `pack_vcam.py` 漏打包）；
     - 第 3 层：继续对 `libmvb_x64.dll` 与 `mvb_cnn_x64_cpu.dll` 跑 `inspect_pe_binary` → 精准定位还缺 6 个外部 Intel IPP / OpenVINO 运行库（`ippi.dll`、`ippcc.dll`、`svml_dispmd.dll`、`libmmd.dll`、`openvino_c.dll`、`dnnl.dll`）。
- **修复与验证**：修复 `pack_vcam.py` 的 `_stage_win_runtime()` 自动归位算法预编译 DLL（纳入补丁 `0015`，归位 DLL 数由 55 增至 60），并给出明确的 6 个外部运行库清单供直接补齐。

---

## 六、实战经验总结与避坑指南

1. **先判退出码，区分“真崩溃”与“逻辑主动退出”**：
   - 退出码为 `-1 (0xffffffff)` 且无 `Unhandled exception` 日志时，程序并未崩溃，而是代码主动 `return -1`（如 `vcam` 缺少型号入参）。此时应先检查命令行参数、工作目录或 `.vcxproj.user` 是否重载生效，不必走 Dump 分析。
2. **多 DLL 工程务必配全 `symbol_paths`**：
   - `vcam` 的主程序 PDB 在 `output\win_x64\Debug`，而自建 DLL（`algo_runtime.dll`、各算子 DLL）的 PDB 在 `build\win_x64\bin\Debug`。调用 `analyze_crash_dump` / `run_and_capture_crash` / `run_cdb_command` 时，用分号 `;` 把全部 PDB 目录传全，才能保证跨模块调用栈每一帧都解析到源码行。
3. **强烈建议配齐 `cdb.exe` 双引擎**：
   - 仅靠原生 `dbghelp` 能看到“崩在哪一行”，但遇到指针截断（案例 1）、多线程竞态（案例 2）、无 PDB 第三方库越界（案例 3）时，`cdb.exe` 的 `dv /t /v`、`~0kb`、`u rip-18 L12` 能把猜测时间从半天压缩到 10 秒。
4. **`LoadLibrary` 报“找不到指定模块”时，务必多层递归查 `dependents`**：
   - Windows 不会提示是哪一层子依赖缺失。用 `inspect_pe_binary(mode="dependents")` 对目标 DLL 及其业务子 DLL 逐层扫一遍，比盲目重编或拷贝 DLL 高效得多。
5. **“MCP 抓崩 + 运行日志”双管齐下**：
   - 推荐排障节奏：**先用 `run_and_capture_crash` 逐个清除所有启动崩溃**，直到主循环稳定跑满 `timeout_ms` 且 `crashed: false`；**再读业务运行日志**清理非崩溃功能错误（如网络/加载失败），遇到新暴露的崩溃或 DLL 缺失立刻切回 `win-crash-mcp` 闭环。
6. **避免插件配置失效的两个小习惯**：
   - 推荐将 `win-crash-analyzer` 安装为全局插件（`%USERPROFILE%\.gemini\config\plugins\win-crash-analyzer`），避免打开子目录工作区时发现不到上层 `.agents/`；
   - 切换代码根目录后，记得跑一次 `python tools\win_crash_mcp\setup_plugin_paths.py` 并确认全局 `mcp_config.json` 指向有效的 `mcp_server.py`。
