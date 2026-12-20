# 项目进展记录

## 2026-12-19：修复 VS2013 算子模块 `CreateModule` / `DestroyModule` C2375 编译报错

### 已完成任务
- 定位 VS2013（`v120`，`win_x64`）编译算子模块时 `error C2375: 'CreateModule' / 'DestroyModule' : redefinition; different linkage` 的根因：算子头文件提前声明了不带 `__declspec(dllexport)` 的 `extern "C"` 函数，而 `.cpp` 末尾的 `ALGO_MODULE_FACTORY_FUNC` 宏在 Windows 下展开带 `ALGO_FACTORY_EXPORT`（`__declspec(dllexport)`），MSVC 拒绝先无后有 `dllexport` 的重声明。
- 按方案 1 一次性清理 `smart_camera/product/app_src/app/source/algos/modules/` 下全部 **85 个**算子头文件中多余的 `CreateModule` / `DestroyModule`（含 `image.h` 中的拼写错误 `reateModule`）声明，保持原有编码、换行符与 `#endif` 头文件保护宏不变。
- 使用 VS2013 MSBuild（`Debug|x64`）对原报错的 7 个算子 `.cpp` 进行编译验证，所有 14 处 `C2375` 报错已全部消除。

### 新增/修改文件清单
- 修改 `smart_camera/product/app_src/app/source/algos/modules/` 下全部 85 个算子模块 `.h` 文件（包含 `algo.h`、`baseimage.h`、`format.h`、`image.h`、`iomodule.h`、`logic.h`、`saveimage.h` 等全部算子头文件）。
- 新增 `doc/progress.md`。

### 关键设计决策
- **Single Source of Truth**：`CreateModule` / `DestroyModule` 为调度框架在运行时通过 `dlsym` / `GetProcAddress` 动态查找的 C 入口，全工程无任何编译期直接调用方；统一仅由 `algo_common.h` 的 `ALGO_MODULE_FACTORY_FUNC` 在各 `.cpp` 末尾定义并导出，消除基类头文件（如 `algo.h`）向子模块泄露工厂声明的隐患。

### 下一步待办
- 如需继续推进 `win_x64` 全量编译，可处理验证过程中看到的另外两处与本次无关的既有 MSVC 兼容报错：
  - `format/format.h(189, 207)`：`std::isspace` / `std::isdigit` 缺少 `<cctype>`（报 `C2780`）。
  - `iomodule/iomodule.cpp(392, 393, 1294, 1367, 1439, 1570)`：GCC 变长数组 VLA 语法（报 `C2057` / `C2466`）。

---

## 2026-12-19：`storage::FileOps` 跨平台改造（优先复用 OSAL，消除重复造轮子）

### 已完成任务
- 重构 `smart_camera/product/app_src/app/source/middleware/storage/FileOps.cpp`，移除全部 Linux 原生 POSIX 头文件与系统调用（`access`/`stat`/`lstat`/`mkdir`/`statfs`/`opendir`/`readdir`/`open`/`write`/`fsync`/`sync`/`mkstemp`/`unlink`）及手写重复逻辑（递归建目录、递归统计目录大小、循环写满），统一复用 `osal_file.h`、`osal_dir.h` 与 `osal_misc.h`，零 `#ifdef _WIN32` 分支。
- 发现并直接复用 `osal/osal_misc.h` 中的 `osal_get_partition_avai_size` / `osal_get_partition_total_size` 实现 `FileOps::statFs`，避免 `osal_dir_stat_info` 的全目录递归扫描开销，并前置 `pathExists(root)` 统一不存在路径返回 `STORAGE_E_NOT_FOUND` 的双平台语义。
- 在 VS2013（`v120`，`Debug|x64`）下零错误零警告编译 `FileOps.cpp`，并链接 `win_x64/libosal.lib` 实跑覆盖全部 9 个方法的冒烟测试全部通过。
- 生成标准 `git diff` 补丁 `smart_camera/product/app_src/app/patch/0008-fileops-cross-platform-osal.patch`，并通过 `git apply --check` / `git apply` + SHA256 逐字节一致验真。

### 新增/修改文件清单
- 修改 `smart_camera/product/app_src/app/source/middleware/storage/FileOps.cpp`（保持 `FileOps.h` 对外签名 100% 不变，保留 UTF-8 BOM 与 LF 换行符）。
- 新增 `smart_camera/product/app_src/app/patch/0008-fileops-cross-platform-osal.patch`。
- 更新 `doc/progress.md`。

### 关键设计决策
- `statFs` 优先复用 `osal_misc.h` 的 `osal_get_partition_avai_size`/`osal_get_partition_total_size`（O(1) 分区查询），避免递归遍历根目录。
- `syncPath` 在 OSAL 返回 `OSAL_NOT_SUPPORTED`（如 Windows 下只读句柄/目录不支持 `FlushFileBuffers` 或 `osal_sync`）时降级视为 `STORAGE_OK`，避免 Windows 业务层误报写失败。
- `writeFileAtomic` 使用 `steady_clock` + `std::atomic<uint64_t>` 生成唯一临时路径并配合 `osal_fopen(OVERWRITE)` + 分块 `osal_fwrite` + `osal_file_fsync` + `osal_fclose` + `osal_rename` 完成跨平台原子落盘。

---

## 2026-12-19：落地 Windows 崩溃分析与 DLL 诊断 MCP 工具体系（`win-crash-mcp`）

### 已完成任务
- 探测本机 Windows 工具链环境（VS2013 `v120` 位于 `F:\VisualStudio2013`，含 `cl.exe`/`dumpbin.exe`/`undname.exe`；Windows 8.1 SDK 含 `DbgHelp.h`/`DbgHelp.Lib`；本机无 `cdb.exe` 且无 `pip` 依赖 `mcp` 包），据此确定**零外部依赖、双引擎自适应**架构。
- 实现原生 C++ MiniDump 分析器与活体捕获器 `tools/win_crash_mcp/inspector/`（`DumpTypes.h`、`DumpReader`、`StackResolver`、`ProcessRunner`、`main.cpp`）及可一键嵌入业务程序的单头文件 `tools/win_crash_mcp/include/WinMiniDump.h`；在 VS2013 x64 `/W4` 下零错误零警告编译通过生成 `tools/win_crash_mcp/bin/win_dump_inspector.exe`。
- 解决离线 x64 `StackWalk64` 无法跨模块回溯的关键底层问题：在 `DumpReader` 中实现 PE 镜像按节表映射回退及 `.pdata`（`IMAGE_DIRECTORY_ENTRY_EXCEPTION`）`RUNTIME_FUNCTION` 查找，配合虚拟进程句柄实现 100% 精准跨 DLL 栈帧与 PDB 源码行号还原；并在 `ProcessRunner` 中将子进程 stdout/stderr 重定向至 `NUL` 防止污染 JSON 输出。
- 实现零 `pip` 依赖的纯 Python 3 标准库 Stdio MCP Server（`tools/win_crash_mcp/server/`），暴露 6 个工具：`check_environment`、`analyze_crash_dump`、`run_and_capture_crash`、`run_cdb_command`、`inspect_pe_binary`、`demangle_msvc_symbol`。
- 编写覆盖空指针、除零、栈溢出、双线程死锁与健康退出的跨 DLL 演示程序（`tools/win_crash_mcp/demo/`）及真实 JSON-RPC Stdio 端到端测试 `tools/win_crash_mcp/tests/test_mcp_e2e.py`，8 项测试全部通过（12.36s），并对项目真实产物 `algo_runtime.dll` 实测检出 4 个未同目录部署的依赖 DLL。
- 封装为团队可共享的工作区 Plugin `.agents/plugins/win-crash-analyzer/`（含 `plugin.json`、`mcp_config.json`、`skills/win-crash-analysis/SKILL.md`）与路径配置脚本 `setup_plugin_paths.py`，并编写面向团队分享的实战指南 `doc/win_crash_mcp_guide.md`。

### 新增/修改文件清单
- 新增 `tools/win_crash_mcp/include/WinMiniDump.h`、`build_tools.bat`、`setup_plugin_paths.py`、`README.md`。
- 新增 `tools/win_crash_mcp/inspector/`：`DumpTypes.h`、`DumpReader.h/.cpp`、`StackResolver.h/.cpp`、`ProcessRunner.h/.cpp`、`main.cpp`。
- 新增 `tools/win_crash_mcp/server/`：`tool_locator.py`、`dump_analyzer.py`、`pe_inspector.py`、`mcp_protocol.py`、`mcp_server.py`。
- 新增 `tools/win_crash_mcp/demo/`：`crash_demo_dll.h/.cpp`、`crash_demo.cpp`。
- 新增 `tools/win_crash_mcp/tests/test_mcp_e2e.py`。
- 新增 `.agents/plugins/win-crash-analyzer/`：`plugin.json`、`mcp_config.json`、`skills/win-crash-analysis/SKILL.md`。
- 新增 `doc/win_crash_mcp_guide.md`；更新 `doc/progress.md`。

### 关键设计决策
- **零外部依赖双引擎**：不强依赖 `pip install mcp` 或 `cdb.exe`，内置 Windows 原生 `dbghelp.dll` 引擎保证全团队 100% 开箱即用；若机器装有 `cdb.exe` 则自动解锁深度 WinDbg 命令。
- **栈溢出安全 Dump**：`WinMiniDump.h` 在独立工作线程执行 `MiniDumpWriteDump`，保证 `0xC00000FD` 也能完整落盘。
- **团队一键分发**：通过 Antigravity 工作区 Plugin + `setup_plugin_paths.py` 同时支持 Antigravity、Claude Code 与 Cursor 客户端。

### 下一步待办
- 将 `WinMiniDump.h` 按需接入 `vcam` 等真实 Windows 可执行目标，在后续实机联调中持续积累崩溃分析实战案例。
- 推进阶段 1（Windows/VS2013 兼容性规则与 Linux→Windows/OSAL 语义对照 Skills）与阶段 2（VS2013 单文件快编与报错聚类工具链），完善整套 Windows AI 提效体系与团队分享案例集。

---

## 2026-12-20：`vcam_gvcp_app.exe` 实机接入 `WinMiniDump.h` 与 `win-crash-mcp` 演练

### 已完成任务
- 使用 `win-crash-mcp` 对 `vcam_gvcp_app.exe` 做启动前 PE 体检，发现旧 Release 产物未生成 PDB，且 Layer0 DLL 化后 `vcam_gvcp_bringup` 漏拷 `libosal.dll`、`liblog.dll`、`libinfra.dll`、`libsafefunc.dll`。
- 将 `WinMiniDump.h` 放入 `source/app/vcam_gvcp_bringup/win_compat/WinMiniDump.h` 并在 `bringup_main.cpp` 中接入 `WinMiniDump::Install("dumps", "vcam_gvcp")`（附带仅显式传 `--test-crash` 才触发的崩溃自检开关）；顺手修复 `vcam_gvcp_bringup` 因近期头文件改名导致的 `utils.h`→`app_utils.h`、`safefunc/include` 路径及 `MAC_LEN`/`ARRAY_SIZE` 兼容问题，并在 `CMakeLists.txt` 补齐 4 个 Layer0 DLL 的自动拷贝。
- 本地使用 VS2013 x64 编译出带完整 PDB 的 `vcam_gvcp_app.exe`，完成两项实机 MCP 演练：
  - **崩溃分析**：`vcam_gvcp_app.exe --test-crash` 无弹窗自动落盘 `.dmp`，MCP `analyze_crash_dump` 精确指向 `bringup_main.cpp:52`（`0xc0000005` 近空指针）。
  - **运行态多并发快照**：`run_and_capture_crash(timeout_ms=2500, all_threads=True)` 捕获正常运行的 21 条真实线程，精准还原主循环（`bringup_main.cpp:91`）、SC-GVCP 线程（`sc_gvcp.c:1109`）、心跳线程（`sc_gvcp.c:1194`）与私有 TCP 线程（`bringup_env.c:497`）。

### 新增/修改文件清单
- 新增 `smart_camera/product/app_src/app/source/app/vcam_gvcp_bringup/win_compat/WinMiniDump.h`。
- 修改 `smart_camera/product/app_src/app/source/app/vcam_gvcp_bringup/bringup_main.cpp`、`CMakeLists.txt`、`bringup_env.c`、`bringup_register_table.c`。
- 更新 `doc/win_crash_mcp_guide.md`、`doc/progress.md`。

### 下一步待办
- 如不需要保留 `--test-crash` 演练开关，联调完随时可删掉 `bringup_main.cpp` 中那 8 行参数判断，仅保留 `WinMiniDump::Install(...)`。
- 推进阶段 1（Windows/VS2013 兼容性规则与 Linux→Windows/OSAL 语义对照 Skills）与阶段 2（VS2013 单文件快编与报错聚类工具链）。



