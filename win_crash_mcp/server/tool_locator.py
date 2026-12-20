"""Auto-discovery for Windows crash analysis & binary inspection tools."""

import os
import shutil
from pathlib import Path
from typing import Dict, List, Optional


def _first_existing(candidates: List[Path]) -> Optional[str]:
    for candidate in candidates:
        if candidate and candidate.is_file():
            return str(candidate.resolve())
    return None


def _vs_tool_candidates(tool_name: str) -> List[Path]:
    candidates: List[Path] = []
    from_path = shutil.which(tool_name)
    if from_path:
        candidates.append(Path(from_path))

    for env_key in ("VS120COMNTOOLS", "VS140COMNTOOLS", "VS110COMNTOOLS"):
        env_val = os.environ.get(env_key)
        if env_val:
            vc_root = Path(env_val).resolve().parent.parent / "VC"
            candidates.append(vc_root / "bin" / "amd64" / tool_name)
            candidates.append(vc_root / "bin" / tool_name)

    vs_roots = [
        Path(r"F:\VisualStudio2013\VC"),
        Path(r"C:\Program Files (x86)\Microsoft Visual Studio 12.0\VC"),
        Path(r"D:\Program Files (x86)\Microsoft Visual Studio 12.0\VC"),
        Path(r"C:\Program Files (x86)\Microsoft Visual Studio 14.0\VC"),
    ]
    for vc_root in vs_roots:
        candidates.append(vc_root / "bin" / "amd64" / tool_name)
        candidates.append(vc_root / "bin" / tool_name)

    # Also check modern VS2019/2022 MSVC layouts if present
    for vs_year in ("2022", "2019"):
        for edition in ("Enterprise", "Professional", "Community", "BuildTools"):
            msvc_base = Path(
                f"C:\\Program Files\\Microsoft Visual Studio\\{vs_year}\\{edition}\\VC\\Tools\\MSVC"
            )
            if msvc_base.is_dir():
                for ver_dir in sorted(msvc_base.iterdir(), reverse=True):
                    candidates.append(ver_dir / "bin" / "Hostx64" / "x64" / tool_name)

    return candidates


def _cdb_candidates() -> List[Path]:
    candidates: List[Path] = []
    env_cdb = os.environ.get("WIN_CRASH_MCP_CDB_PATH") or os.environ.get("CDB_PATH")
    if env_cdb:
        candidates.append(Path(env_cdb))

    from_path = shutil.which("cdb.exe")
    if from_path:
        candidates.append(Path(from_path))

    kits = [
        Path(r"C:\Program Files (x86)\Windows Kits\10\Debuggers\x64\cdb.exe"),
        Path(r"C:\Program Files\Windows Kits\10\Debuggers\x64\cdb.exe"),
        Path(r"C:\Program Files (x86)\Windows Kits\8.1\Debuggers\x64\cdb.exe"),
        Path(r"C:\Program Files (x86)\Windows Kits\8.0\Debuggers\x64\cdb.exe"),
        Path(r"C:\Program Files (x86)\Windows Kits\10\Debuggers\x86\cdb.exe"),
        Path(r"D:\Windows Kits\10\Debuggers\x64\cdb.exe"),
    ]
    candidates.extend(kits)
    return candidates


def locate_tools(server_dir: Optional[Path] = None) -> Dict[str, Optional[str]]:
    """Locate all supported native Windows analysis binaries without mutating global state."""
    base_dir = (server_dir or Path(__file__).resolve().parent).parent
    inspector_candidates = [
        base_dir / "bin" / "win_dump_inspector.exe",
        base_dir / "inspector" / "win_dump_inspector.exe",
    ]
    env_inspector = os.environ.get("WIN_CRASH_MCP_INSPECTOR")
    if env_inspector:
        inspector_candidates.insert(0, Path(env_inspector))

    return {
        "inspector": _first_existing(inspector_candidates),
        "cdb": _first_existing(_cdb_candidates()),
        "dumpbin": _first_existing(_vs_tool_candidates("dumpbin.exe")),
        "undname": _first_existing(_vs_tool_candidates("undname.exe")),
    }


def build_environment_report(server_dir: Optional[Path] = None) -> Dict[str, object]:
    """Return a structured capability report for check_environment."""
    tools = locate_tools(server_dir)
    return {
        "tools": tools,
        "capabilities": {
            "native_minidump_analysis": bool(tools["inspector"]),
            "live_crash_and_hang_capture": bool(tools["inspector"]),
            "cdb_deep_windbg_commands": bool(tools["cdb"]),
            "pe_exports_and_dependents": bool(tools["dumpbin"]),
            "msvc_symbol_demangle": bool(tools["undname"]),
        },
        "notes": (
            []
            if tools["cdb"]
            else [
                "cdb.exe not detected: native dbghelp engine is active and provides "
                "full exception info, PDB symbols, source file/line numbers, and multi-thread "
                "call stacks out of the box. Install Windows SDK Debugging Tools for optional "
                "!analyze -v / !locks / local-variable inspection."
            ]
        ),
    }
