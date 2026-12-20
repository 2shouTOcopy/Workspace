# `win-crash-mcp` — Windows C++ 崩溃分析与二进制诊断 MCP 工具包

面向 Windows C++ / VS2013 / CMake / DLL 跨平台开发团队的**零外部 Python 依赖、双引擎** MCP 服务。

## 核心特点

1. **零 `pip install`**：纯 Python 3 标准库实现标准 Stdio MCP Server，公司内网/离线机器开箱即用。
2. **双引擎分析**：
   - **内置原生 `dbghelp` 引擎**（`bin/win_dump_inspector.exe`）：仅依赖 Windows 自带的 `dbghelp.dll`，**无需安装 WinDbg/CDB** 即可解析 `.dmp` 的异常码、寄存器、加载模块、多/单线程调用栈以及 **PDB 精确源码文件与行号**。
   - **可选 `cdb.exe` 增强引擎**：若本机安装了 Windows SDK Debugging Tools，自动解锁 `!analyze -v`、`!locks`、`!heap -s`、栈帧局部变量 `dv /t /v` 等深度 WinDbg 命令。
3. **无弹窗活体抓崩 / 抓死锁**：通过 Win32 Debug API 托管启动 `.exe`，崩溃或超时死锁时自动落盘 `.dmp` 并立即返回源码级调用栈。
4. **DLL / 链接排查**：内置 Visual Studio `dumpbin.exe` 与 `undname.exe` 封装，3 秒定位缺失 DLL、导出符号缺失、x86/x64 混链（`0xc000007b`）与 `LNK2019` 符号修饰差异。
5. **一键集成 MiniDump**：`include/WinMiniDump.h` 为单头文件实现（独立工作线程写 Dump，连栈溢出 `0xC00000FD` 也能成功落盘）。

## 快速上手（团队成员 3 步接入）

1. **编译原生分析器（VS2013~VS2022 均支持）**
   ```bat
   tools\win_crash_mcp\build_tools.bat
   ```
2. **写入本机路径到 MCP 配置**
   ```bat
   python tools\win_crash_mcp\setup_plugin_paths.py
   ```
   - Antigravity 会自动发现工作区插件 `.agents/plugins/win-crash-analyzer/`。
   - 如使用 Claude Code / Cursor / 全局 Antigravity，直接复制脚本输出的 JSON 片段即可。
3. **运行端到端自检**
   ```bat
   python tools\win_crash_mcp\tests\test_mcp_e2e.py
   ```

## 在业务程序（如 `vcam`）中接入自动 Dump

```cpp
#include "WinMiniDump.h"

int main(int argc, char **argv)
{
    WinMiniDump::Install("dumps", "vcam");
    // ... 正常业务逻辑 ...
}
```
