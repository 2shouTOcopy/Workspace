"""PE binary inspection (dumpbin) and MSVC symbol demangling (undname)."""

import os
import re
import subprocess
from pathlib import Path
from typing import Any, Dict, List

from tool_locator import locate_tools


def _resolve_dll_location(dll_name: str, search_dirs: List[Path]) -> str:
    for d in search_dirs:
        candidate = d / dll_name
        if candidate.is_file():
            return str(candidate)
    return ""


def _build_dll_search_dirs(binary_file: Path) -> List[Path]:
    dirs: List[Path] = [binary_file.resolve().parent]
    win_dir = Path(os.environ.get("WINDIR", r"C:\Windows"))
    dirs.extend([win_dir / "System32", win_dir / "SysWOW64", win_dir])
    for part in os.environ.get("PATH", "").split(";"):
        if part.strip():
            dirs.append(Path(part.strip()))
    return dirs


def _parse_dependents(raw_output: str, binary_file: Path) -> Dict[str, Any]:
    dlls: List[str] = []
    in_section = False
    for line in raw_output.splitlines():
        stripped = line.strip()
        if "Image has the following dependencies:" in stripped:
            in_section = True
            continue
        if in_section:
            if not stripped:
                continue
            if stripped.startswith("Summary"):
                break
            if stripped.lower().endswith(".dll"):
                dlls.append(stripped)

    search_dirs = _build_dll_search_dirs(binary_file)
    resolved: List[Dict[str, str]] = []
    missing: List[str] = []
    for dll in dlls:
        found = _resolve_dll_location(dll, search_dirs)
        if found:
            resolved.append({"dll": dll, "path": found})
        else:
            missing.append(dll)

    return {
        "total_dependencies": len(dlls),
        "missing_dlls": missing,
        "resolved_dlls": resolved,
    }


def _parse_exports(raw_output: str, symbol_filter: str, max_items: int) -> Dict[str, Any]:
    exports: List[Dict[str, str]] = []
    pattern = re.compile(r"^\s*(\d+)\s+[0-9A-Fa-f]+\s+([0-9A-Fa-f]+|\s+)\s+(\S+)")
    filter_lower = symbol_filter.lower().strip()

    for line in raw_output.splitlines():
        match = pattern.match(line)
        if not match:
            continue
        ordinal, rva, name = match.group(1), match.group(2).strip(), match.group(3)
        if filter_lower and filter_lower not in name.lower():
            continue
        exports.append({"ordinal": ordinal, "rva": rva, "name": name})

    truncated = len(exports) > max_items
    return {
        "matched_count": len(exports),
        "truncated": truncated,
        "exports": exports[:max_items],
    }


def _parse_headers_summary(raw_output: str) -> Dict[str, Any]:
    interesting: List[str] = []
    keywords = (
        "machine (",
        "number of sections",
        "time date stamp",
        "characteristics",
        "DLL",
        "magic #",
        "subsystem",
        "Debug Directories",
        "cv",
        ".pdb",
    )
    for line in raw_output.splitlines():
        if any(k in line for k in keywords):
            interesting.append(line.strip())
    return {"summary_lines": interesting[:60]}


def inspect_pe_binary(
    binary_path: str,
    mode: str = "dependents",
    symbol_filter: str = "",
    max_items: int = 120,
) -> Dict[str, Any]:
    """Run VS dumpbin on a Windows .exe/.dll/.lib to inspect dependents, exports, or headers."""
    target = Path(binary_path)
    if not target.is_file():
        return {"success": False, "error": f"Binary file not found: {binary_path}"}

    tools = locate_tools()
    dumpbin_path = tools.get("dumpbin")
    if not dumpbin_path:
        return {
            "success": False,
            "error": "dumpbin.exe not found. Ensure Visual Studio C++ tools are installed.",
        }

    mode_flags = {
        "dependents": "/DEPENDENTS",
        "exports": "/EXPORTS",
        "headers": "/HEADERS",
        "imports": "/IMPORTS",
    }
    flag = mode_flags.get(mode.lower().strip())
    if not flag:
        return {
            "success": False,
            "error": f"Invalid mode '{mode}'. Supported modes: {sorted(mode_flags.keys())}",
        }

    proc = subprocess.run(
        [dumpbin_path, "/NOLOGO", flag, str(target.resolve())],
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=45,
    )
    if proc.returncode != 0 and not proc.stdout.strip():
        return {
            "success": False,
            "error": f"dumpbin failed (rc={proc.returncode}): {proc.stderr.strip()}",
        }

    result: Dict[str, Any] = {
        "success": True,
        "binary_path": str(target.resolve()),
        "mode": mode,
    }
    if mode == "dependents":
        result.update(_parse_dependents(proc.stdout, target))
    elif mode == "exports":
        result.update(_parse_exports(proc.stdout, symbol_filter, max(1, min(max_items, 500))))
    elif mode == "headers":
        result.update(_parse_headers_summary(proc.stdout))
    else:
        raw = proc.stdout
        if symbol_filter.strip():
            flt = symbol_filter.lower().strip()
            lines = [ln for ln in raw.splitlines() if flt in ln.lower() or ln.strip().lower().endswith(".dll")]
            raw = "\n".join(lines)
        result["output"] = raw[:20000]

    return result


def demangle_msvc_symbol(symbols: List[str]) -> Dict[str, Any]:
    """Demangle one or more MSVC decorated symbol names via undname.exe."""
    if not symbols:
        return {"success": False, "error": "symbols list must not be empty"}

    tools = locate_tools()
    undname_path = tools.get("undname")
    if not undname_path:
        return {"success": False, "error": "undname.exe not found in Visual Studio installation."}

    results: List[Dict[str, str]] = []
    for sym in symbols[:50]:
        cleaned = sym.strip()
        if not cleaned:
            continue
        proc = subprocess.run(
            [undname_path, cleaned],
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=15,
        )
        demangled = cleaned
        for line in proc.stdout.splitlines():
            if line.startswith("is :-"):
                demangled = line.split("is :-", 1)[1].strip().strip('"')
                break
        results.append({"mangled": cleaned, "demangled": demangled})

    return {"success": True, "results": results}
