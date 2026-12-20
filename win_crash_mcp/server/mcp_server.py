"""Windows Crash & Binary Analysis MCP Server (zero-pip, dual-engine)."""

import sys
from pathlib import Path
from typing import Any, Dict, List

# Ensure local modules resolve regardless of CWD
_SERVER_DIR = Path(__file__).resolve().parent
if str(_SERVER_DIR) not in sys.path:
    sys.path.insert(0, str(_SERVER_DIR))

from dump_analyzer import analyze_crash_dump, run_and_capture_crash, run_cdb_command
from mcp_protocol import StdioMcpServer
from pe_inspector import demangle_msvc_symbol, inspect_pe_binary
from tool_locator import build_environment_report


def create_server() -> StdioMcpServer:
    server = StdioMcpServer(name="win-crash-mcp", version="1.0.0")

    server.register_tool(
        name="check_environment",
        description=(
            "Check available Windows crash & binary analysis engines on this host "
            "(native dbghelp win_dump_inspector, optional cdb.exe, VS dumpbin.exe, undname.exe)."
        ),
        input_schema={"type": "object", "properties": {}, "required": []},
        handler=lambda _args: {"success": True, **build_environment_report(_SERVER_DIR)},
    )

    server.register_tool(
        name="analyze_crash_dump",
        description=(
            "Analyze a Windows MiniDump (.dmp) file to extract exception code, human-readable "
            "root-cause hints, faulting registers, loaded modules, and call stacks resolved to "
            "exact C++ function names, source file paths, and line numbers via PDB symbols."
        ),
        input_schema={
            "type": "object",
            "properties": {
                "dump_path": {"type": "string", "description": "Absolute or workspace path to the .dmp file."},
                "symbol_paths": {
                    "type": "string",
                    "description": "Optional semicolon-separated directories containing .pdb files.",
                },
                "all_threads": {
                    "type": "boolean",
                    "description": "Set true to unwind call stacks for every thread (essential for deadlock/hang dumps).",
                },
                "max_frames": {
                    "type": "integer",
                    "description": "Maximum frames to walk per thread (default 48).",
                },
                "engine": {
                    "type": "string",
                    "enum": ["auto", "dbghelp", "cdb"],
                    "description": "Analysis backend: auto (default), dbghelp (built-in native), or cdb (WinDbg CLI).",
                },
            },
            "required": ["dump_path"],
        },
        handler=lambda args: analyze_crash_dump(
            dump_path=str(args.get("dump_path", "")),
            symbol_paths=str(args.get("symbol_paths", "")),
            all_threads=bool(args.get("all_threads", False)),
            max_frames=int(args.get("max_frames", 48)),
            engine=str(args.get("engine", "auto")),
        ),
    )

    server.register_tool(
        name="run_and_capture_crash",
        description=(
            "Launch a Windows executable under the Win32 Debug API without GUI crash popups. "
            "Automatically captures a MiniDump on unhandled crash or timeout (hang/deadlock) "
            "and immediately returns the resolved stack trace with PDB source lines."
        ),
        input_schema={
            "type": "object",
            "properties": {
                "exe_path": {"type": "string", "description": "Path to the Windows .exe to run."},
                "arguments": {"type": "string", "description": "Command-line arguments passed to the exe."},
                "working_dir": {"type": "string", "description": "Optional working directory (defaults to exe folder)."},
                "dump_output_path": {"type": "string", "description": "Optional path for the generated .dmp file."},
                "timeout_ms": {
                    "type": "integer",
                    "description": "Max run time in milliseconds before capturing a hang dump (default 15000).",
                },
                "symbol_paths": {"type": "string", "description": "Optional extra PDB symbol directories."},
                "all_threads": {"type": "boolean", "description": "Unwind all threads in the captured dump."},
            },
            "required": ["exe_path"],
        },
        handler=lambda args: run_and_capture_crash(
            exe_path=str(args.get("exe_path", "")),
            arguments=str(args.get("arguments", "")),
            working_dir=str(args.get("working_dir", "")),
            dump_output_path=str(args.get("dump_output_path", "")),
            timeout_ms=int(args.get("timeout_ms", 15000)),
            symbol_paths=str(args.get("symbol_paths", "")),
            all_threads=bool(args.get("all_threads", False)),
        ),
    )

    server.register_tool(
        name="run_cdb_command",
        description=(
            "Run a read-only WinDbg/cdb inspection preset (analyze_v, all_threads, locks, "
            "heap_summary, modules, frame_locals) or custom command on a .dmp file when cdb.exe is installed."
        ),
        input_schema={
            "type": "object",
            "properties": {
                "dump_path": {"type": "string", "description": "Path to the .dmp file."},
                "preset": {
                    "type": "string",
                    "enum": ["analyze_v", "all_threads", "locks", "heap_summary", "modules", "frame_locals"],
                    "description": "Predefined read-only WinDbg inspection command.",
                },
                "frame_index": {
                    "type": "integer",
                    "description": "Stack frame index for preset='frame_locals' (default 0).",
                },
                "custom_command": {
                    "type": "string",
                    "description": "Optional custom cdb command string (overrides preset).",
                },
                "symbol_paths": {"type": "string", "description": "Optional semicolon-separated PDB directories."},
            },
            "required": ["dump_path"],
        },
        handler=lambda args: run_cdb_command(
            dump_path=str(args.get("dump_path", "")),
            preset=str(args.get("preset", "analyze_v")),
            custom_command=str(args.get("custom_command", "")),
            symbol_paths=str(args.get("symbol_paths", "")),
            frame_index=args.get("frame_index"),
        ),
    )

    server.register_tool(
        name="inspect_pe_binary",
        description=(
            "Inspect a Windows .exe, .dll, or .lib with Visual Studio dumpbin to diagnose missing "
            "DLL dependencies, exported symbols, architecture mismatch (0xc000007b), or PDB debug info."
        ),
        input_schema={
            "type": "object",
            "properties": {
                "binary_path": {"type": "string", "description": "Path to .exe, .dll, or .lib file."},
                "mode": {
                    "type": "string",
                    "enum": ["dependents", "exports", "headers", "imports"],
                    "description": "Inspection mode (default 'dependents').",
                },
                "symbol_filter": {
                    "type": "string",
                    "description": "Optional case-insensitive substring filter for exports/imports.",
                },
                "max_items": {
                    "type": "integer",
                    "description": "Max export entries returned (default 120).",
                },
            },
            "required": ["binary_path"],
        },
        handler=lambda args: inspect_pe_binary(
            binary_path=str(args.get("binary_path", "")),
            mode=str(args.get("mode", "dependents")),
            symbol_filter=str(args.get("symbol_filter", "")),
            max_items=int(args.get("max_items", 120)),
        ),
    )

    server.register_tool(
        name="demangle_msvc_symbol",
        description=(
            "Demangle MSVC C++ decorated symbol names (from LNK2019 errors or dumpbin /EXPORTS) "
            "into readable C++ function signatures using undname.exe."
        ),
        input_schema={
            "type": "object",
            "properties": {
                "symbols": {
                    "type": "array",
                    "items": {"type": "string"},
                    "description": "List of mangled MSVC symbol names.",
                }
            },
            "required": ["symbols"],
        },
        handler=lambda args: demangle_msvc_symbol(
            symbols=[str(s) for s in (args.get("symbols") or [])]
        ),
    )

    return server


if __name__ == "__main__":
    create_server().serve_forever()
