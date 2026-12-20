"""Dual-engine Windows MiniDump crash analysis & live crash capture."""

import json
import os
import subprocess
import tempfile
from pathlib import Path
from typing import Any, Dict, List, Optional

from tool_locator import locate_tools


CDB_PRESETS: Dict[str, str] = {
    "analyze_v": "!analyze -v",
    "all_threads": "~*kb",
    "locks": "!locks",
    "heap_summary": "!heap -s",
    "modules": "lmv",
    "exception_context": ".ecxr; r; kb",
}


def _build_diagnostic_hints(report: Dict[str, Any]) -> List[str]:
    """Generate Windows-specific diagnostic hints from exception code and frames."""
    hints: List[str] = []
    exc = report.get("exception") or {}
    if not exc.get("present"):
        threads = report.get("threads") or []
        if len(threads) > 1:
            hints.append(
                "No exception stream found (likely a hang/deadlock dump). "
                "Compare wait frames across all threads to identify circular lock acquisition."
            )
        return hints

    code = str(exc.get("code", "")).lower()
    params = exc.get("parameters") or []

    if code == "0xc0000005":
        if len(params) >= 2:
            access_type = "read" if params[0].endswith("0") else "write/execute"
            try:
                fault_addr = int(params[1], 16)
                if fault_addr < 0x10000:
                    hints.append(
                        f"Access violation ({access_type}) at near-null address {params[1]}: "
                        "strong indicator of dereferencing a NULL pointer (offset is likely a struct/class field)."
                    )
                else:
                    hints.append(
                        f"Access violation ({access_type}) at address {params[1]}: "
                        "check for dangling/freed pointer, uninitialized pointer, or out-of-bounds access."
                    )
            except ValueError:
                pass
    elif code == "0xc0000374":
        hints.append(
            "STATUS_HEAP_CORRUPTION: on Windows/VS2013, check (1) double-free or heap buffer overrun, "
            "and (2) allocating in one DLL and freeing in another DLL built with mismatched CRT (/MD vs /MT or Debug vs Release)."
        )
    elif code == "0xc00000fd":
        hints.append(
            "STATUS_STACK_OVERFLOW: check the top repeated frames for unbounded recursion or large stack-allocated arrays."
        )
    elif code == "0xc0000409":
        hints.append(
            "STATUS_STACK_BUFFER_OVERRUN: check /GS stack smash, CRT invalid parameter handler, or abort()."
        )
    elif code == "0xe06d7363":
        hints.append(
            "Unhandled MSVC C++ exception: inspect the throwing frame below _CxxThrowException."
        )

    # Highlight first frame with resolved source file & line
    for thread in report.get("threads") or []:
        if thread.get("is_faulting_thread"):
            for frame in thread.get("frames") or []:
                src = frame.get("source_file") or ""
                line = frame.get("source_line") or 0
                if src and line > 0 and "vctools" not in src.lower():
                    hints.append(
                        f"First user source frame: {frame.get('module')}!{frame.get('symbol')} "
                        f"at {src}:{line}"
                    )
                    break
            break

    return hints


def _run_native_inspector(
    inspector_path: str,
    dump_path: str,
    symbol_paths: str,
    all_threads: bool,
    max_frames: int,
) -> Dict[str, Any]:
    cmd = [
        inspector_path,
        "--analyze",
        "--dump",
        dump_path,
        "--max-frames",
        str(max(1, min(max_frames, 200))),
    ]
    if symbol_paths:
        cmd.extend(["--symbols", symbol_paths])
    if all_threads:
        cmd.append("--all-threads")

    proc = subprocess.run(
        cmd,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=60,
    )
    stdout = proc.stdout.strip()
    if not stdout:
        return {
            "success": False,
            "engine": "dbghelp_native",
            "error": f"win_dump_inspector produced no output (rc={proc.returncode}): {proc.stderr.strip()}",
        }

    parsed = json.loads(stdout)
    parsed["engine"] = "dbghelp_native"
    parsed["diagnostic_hints"] = _build_diagnostic_hints(parsed)
    return parsed


def run_cdb_command(
    dump_path: str,
    preset: str = "analyze_v",
    custom_command: str = "",
    symbol_paths: str = "",
    frame_index: Optional[int] = None,
) -> Dict[str, Any]:
    """Execute a non-interactive read-only WinDbg command via cdb.exe."""
    dump_file = Path(dump_path)
    if not dump_file.is_file():
        return {"success": False, "error": f"Dump file not found: {dump_path}"}

    tools = locate_tools()
    cdb_path = tools.get("cdb")
    if not cdb_path:
        return {
            "success": False,
            "error": (
                "cdb.exe is not installed on this machine. "
                "Use analyze_crash_dump (which uses the built-in native dbghelp engine) "
                "or install Windows SDK 'Debugging Tools for Windows' to enable cdb commands."
            ),
        }

    if custom_command.strip():
        cdb_cmd = custom_command.strip()
    elif preset == "frame_locals":
        idx = 0 if frame_index is None else max(0, int(frame_index))
        cdb_cmd = f".ecxr; .frame {idx}; dv /t /v"
    else:
        cdb_cmd = CDB_PRESETS.get(preset, "")
        if not cdb_cmd:
            return {
                "success": False,
                "error": f"Unknown preset '{preset}'. Valid presets: {sorted(list(CDB_PRESETS.keys()) + ['frame_locals'])}",
            }

    sym_dirs = [str(dump_file.resolve().parent)]
    if symbol_paths:
        sym_dirs.insert(0, symbol_paths)
    joined_syms = ";".join(sym_dirs)

    cmd = [cdb_path, "-z", str(dump_file.resolve()), "-y", joined_syms, "-c", f"{cdb_cmd}; q"]
    proc = subprocess.run(
        cmd,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=90,
    )
    output = proc.stdout
    if len(output) > 24000:
        output = output[:24000] + "\n... [output truncated at 24000 chars]"

    return {
        "success": proc.returncode == 0 or bool(output.strip()),
        "engine": "cdb",
        "command": cdb_cmd,
        "return_code": proc.returncode,
        "output": output,
        "stderr": proc.stderr.strip(),
    }


def analyze_crash_dump(
    dump_path: str,
    symbol_paths: str = "",
    all_threads: bool = False,
    max_frames: int = 48,
    engine: str = "auto",
) -> Dict[str, Any]:
    """Analyze a Windows MiniDump (.dmp) using native dbghelp and/or cdb.exe."""
    dump_file = Path(dump_path)
    if not dump_file.is_file():
        return {"success": False, "error": f"Dump file not found: {dump_path}"}

    tools = locate_tools()
    resolved_dump = str(dump_file.resolve())

    if engine == "cdb":
        return run_cdb_command(resolved_dump, preset="analyze_v", symbol_paths=symbol_paths)

    inspector_path = tools.get("inspector")
    if not inspector_path:
        if engine == "auto" and tools.get("cdb"):
            return run_cdb_command(resolved_dump, preset="analyze_v", symbol_paths=symbol_paths)
        return {
            "success": False,
            "error": (
                "win_dump_inspector.exe not found. Run tools\\win_crash_mcp\\build_tools.bat "
                "to compile the native inspector."
            ),
        }

    report = _run_native_inspector(
        inspector_path, resolved_dump, symbol_paths, all_threads, max_frames
    )

    if engine == "auto" and tools.get("cdb") and report.get("success"):
        cdb_extra = run_cdb_command(resolved_dump, preset="analyze_v", symbol_paths=symbol_paths)
        if cdb_extra.get("success"):
            report["cdb_analyze_v"] = cdb_extra.get("output", "")
            report["engine"] = "dbghelp_native+cdb"

    return report


def run_and_capture_crash(
    exe_path: str,
    arguments: str = "",
    working_dir: str = "",
    dump_output_path: str = "",
    timeout_ms: int = 15000,
    symbol_paths: str = "",
    all_threads: bool = False,
) -> Dict[str, Any]:
    """Run an executable under Win32 Debug API, capture crash/hang dump, and analyze it."""
    exe_file = Path(exe_path)
    if not exe_file.is_file():
        return {"success": False, "error": f"Executable not found: {exe_path}"}

    tools = locate_tools()
    inspector_path = tools.get("inspector")
    if not inspector_path:
        return {
            "success": False,
            "error": "win_dump_inspector.exe not found. Run tools\\win_crash_mcp\\build_tools.bat first.",
        }

    if dump_output_path.strip():
        out_dump = Path(dump_output_path).resolve()
        out_dump.parent.mkdir(parents=True, exist_ok=True)
    else:
        dump_dir = Path(tempfile.gettempdir()) / "win_crash_mcp_dumps"
        dump_dir.mkdir(parents=True, exist_ok=True)
        out_dump = dump_dir / f"{exe_file.stem}_captured.dmp"

    cwd = working_dir.strip() or str(exe_file.resolve().parent)
    cmd = [
        inspector_path,
        "--run",
        "--exe",
        str(exe_file.resolve()),
        "--dump-out",
        str(out_dump),
        "--cwd",
        cwd,
        "--timeout-ms",
        str(max(500, min(int(timeout_ms), 120000))),
    ]
    if arguments.strip():
        cmd.extend(["--args", arguments.strip()])

    proc = subprocess.run(
        cmd,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=max(10, int(timeout_ms / 1000) + 15),
    )

    if not proc.stdout.strip():
        return {
            "success": False,
            "error": f"Process runner returned no output (rc={proc.returncode}): {proc.stderr.strip()}",
        }

    run_result = json.loads(proc.stdout.strip())
    combined: Dict[str, Any] = {
        "success": True,
        "execution": run_result,
        "analysis": None,
    }

    captured_dump = run_result.get("dump_path") or ""
    if captured_dump and Path(captured_dump).is_file():
        analyze_all = all_threads or bool(run_result.get("timed_out"))
        sym_search = symbol_paths or str(exe_file.resolve().parent)
        combined["analysis"] = analyze_crash_dump(
            captured_dump,
            symbol_paths=sym_search,
            all_threads=analyze_all,
        )

    return combined
