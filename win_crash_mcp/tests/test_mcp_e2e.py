"""End-to-end verification of win-crash-mcp over authentic Stdio JSON-RPC 2.0."""

import json
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from typing import Any, Dict


TOOL_ROOT = Path(__file__).resolve().parent.parent
SERVER_SCRIPT = TOOL_ROOT / "server" / "mcp_server.py"
BIN_DIR = TOOL_ROOT / "bin"
DEMO_EXE = BIN_DIR / "crash_demo.exe"
DEMO_DLL = BIN_DIR / "crash_demo_dll.dll"


class McpStdioClient:
    def __init__(self) -> None:
        self._next_id = 1
        self._proc = subprocess.Popen(
            [sys.executable, str(SERVER_SCRIPT)],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )

    def send(self, method: str, params: Dict[str, Any], expect_reply: bool = True) -> Dict[str, Any]:
        assert self._proc.stdin and self._proc.stdout
        msg: Dict[str, Any] = {"jsonrpc": "2.0", "method": method, "params": params}
        if expect_reply:
            msg["id"] = self._next_id
            self._next_id += 1
        line = (json.dumps(msg) + "\n").encode("utf-8")
        self._proc.stdin.write(line)
        self._proc.stdin.flush()
        if not expect_reply:
            return {}
        resp_line = self._proc.stdout.readline().decode("utf-8")
        if not resp_line:
            stderr_txt = self._proc.stderr.read().decode("utf-8", errors="replace") if self._proc.stderr else ""
            raise RuntimeError(f"MCP server closed stdout unexpectedly. stderr:\n{stderr_txt}")
        return json.loads(resp_line)

    def call_tool(self, name: str, arguments: Dict[str, Any]) -> Dict[str, Any]:
        resp = self.send("tools/call", {"name": name, "arguments": arguments})
        assert "result" in resp, f"Unexpected RPC response for {name}: {resp}"
        content = resp["result"]["content"]
        return json.loads(content[0]["text"])

    def close(self) -> None:
        if self._proc.stdin:
            self._proc.stdin.close()
        self._proc.wait(timeout=5)


def _find_frame(analysis: Dict[str, Any], symbol_substr: str) -> Dict[str, Any]:
    for thread in analysis.get("threads") or []:
        for frame in thread.get("frames") or []:
            if symbol_substr in (frame.get("symbol") or ""):
                return frame
    return {}


def main() -> int:
    assert DEMO_EXE.is_file(), f"Missing {DEMO_EXE}; run build_tools.bat first."
    assert DEMO_DLL.is_file(), f"Missing {DEMO_DLL}; run build_tools.bat first."

    tmp_dir = Path(tempfile.mkdtemp(prefix="win_crash_mcp_e2e_"))
    client = McpStdioClient()
    t0 = time.perf_counter()

    try:
        # 1. MCP Handshake & tool discovery
        init_resp = client.send(
            "initialize",
            {"protocolVersion": "2024-11-05", "capabilities": {}, "clientInfo": {"name": "e2e", "version": "1.0"}},
        )
        assert init_resp["result"]["serverInfo"]["name"] == "win-crash-mcp"
        client.send("notifications/initialized", {}, expect_reply=False)

        tools_resp = client.send("tools/list", {})
        tool_names = sorted(t["name"] for t in tools_resp["result"]["tools"])
        expected_tools = sorted([
            "check_environment",
            "analyze_crash_dump",
            "run_and_capture_crash",
            "run_cdb_command",
            "inspect_pe_binary",
            "demangle_msvc_symbol",
        ])
        assert tool_names == expected_tools, f"Mismatch tools: {tool_names}"
        print(f"[PASS] 1. MCP handshake & tools/list ({len(tool_names)} tools)")

        # 2. Environment check
        env_res = client.call_tool("check_environment", {})
        assert env_res["success"] is True
        assert env_res["capabilities"]["native_minidump_analysis"] is True
        assert env_res["capabilities"]["pe_exports_and_dependents"] is True
        assert env_res["capabilities"]["msvc_symbol_demangle"] is True
        print(f"[PASS] 2. check_environment: {json.dumps(env_res['capabilities'])}")

        # 3. Standalone WinMiniDump capture (null_deref inside DLL) -> analyze_crash_dump
        standalone_dumps = tmp_dir / "standalone_dumps"
        standalone_dumps.mkdir()
        proc = subprocess.run(
            [str(DEMO_EXE), "null_deref", str(standalone_dumps)],
            cwd=str(BIN_DIR),
            capture_output=True,
            text=True,
            timeout=15,
        )
        dump_files = list(standalone_dumps.glob("*.dmp"))
        assert dump_files, f"Expected WinMiniDump .dmp file; rc={proc.returncode}, stderr={proc.stderr}"

        null_res = client.call_tool("analyze_crash_dump", {"dump_path": str(dump_files[0])})
        assert null_res["success"] is True, null_res
        assert null_res["exception"]["code"] == "0xc0000005", null_res["exception"]
        frame_dll = _find_frame(null_res, "ProcessCameraFrame")
        frame_caller = _find_frame(null_res, "RunPipelineWithNullFrame")
        assert frame_dll and frame_dll["source_file"].lower().endswith("crash_demo_dll.cpp"), frame_dll
        assert frame_dll["source_line"] > 0, frame_dll
        assert frame_caller and frame_caller["source_file"].lower().endswith("crash_demo.cpp"), frame_caller
        print(
            f"[PASS] 3. Standalone WinMiniDump + analyze_crash_dump (null_deref): "
            f"{frame_dll['module']}!{frame_dll['symbol']} @ {Path(frame_dll['source_file']).name}:{frame_dll['source_line']} "
            f"<- {frame_caller['symbol']}:{frame_caller['source_line']}"
        )

        # 4. Live capture: integer divide by zero
        div_res = client.call_tool(
            "run_and_capture_crash",
            {
                "exe_path": str(DEMO_EXE),
                "arguments": "div_zero",
                "dump_output_path": str(tmp_dir / "div_zero.dmp"),
                "timeout_ms": 10000,
            },
        )
        assert div_res["execution"]["crashed"] is True, div_res
        assert div_res["execution"]["exception_code"] == "0xc0000094", div_res["execution"]
        div_frame = _find_frame(div_res["analysis"], "ComputeRoiBlocks")
        assert div_frame and div_frame["source_file"].lower().endswith("crash_demo_dll.cpp"), div_frame
        print(
            f"[PASS] 4. Live capture (div_zero): {div_frame['module']}!{div_frame['symbol']} "
            f"@ {Path(div_frame['source_file']).name}:{div_frame['source_line']}"
        )

        # 5. Live capture: stack overflow (0xC00000FD)
        so_res = client.call_tool(
            "run_and_capture_crash",
            {
                "exe_path": str(DEMO_EXE),
                "arguments": "stack_overflow",
                "dump_output_path": str(tmp_dir / "stack_overflow.dmp"),
                "timeout_ms": 10000,
            },
        )
        assert so_res["execution"]["crashed"] is True, so_res
        assert so_res["execution"]["exception_code"] == "0xc00000fd", so_res["execution"]
        so_frame = _find_frame(so_res["analysis"], "RecursiveAlgoPass")
        assert so_frame and so_frame["source_file"].lower().endswith("crash_demo_dll.cpp"), so_frame
        print(
            f"[PASS] 5. Live capture (stack_overflow): {so_frame['module']}!{so_frame['symbol']} "
            f"@ {Path(so_frame['source_file']).name}:{so_frame['source_line']}"
        )

        # 6. Live capture: two-thread deadlock -> timeout hang dump -> multi-thread stacks
        dl_res = client.call_tool(
            "run_and_capture_crash",
            {
                "exe_path": str(DEMO_EXE),
                "arguments": "deadlock",
                "dump_output_path": str(tmp_dir / "deadlock.dmp"),
                "timeout_ms": 1500,
                "all_threads": True,
            },
        )
        assert dl_res["execution"]["timed_out"] is True, dl_res
        dl_analysis = dl_res["analysis"]
        assert dl_analysis and len(dl_analysis.get("threads", [])) >= 2, dl_analysis
        main_dl_frame = _find_frame(dl_analysis, "TriggerDeadlockScenario")
        worker_dl_frame = _find_frame(dl_analysis, "WorkerLockBThenA")
        assert main_dl_frame and worker_dl_frame, dl_analysis["threads"]
        print(
            f"[PASS] 6. Live deadlock capture ({len(dl_analysis['threads'])} threads): "
            f"main @ {Path(main_dl_frame['source_file']).name}:{main_dl_frame['source_line']} <-> "
            f"worker @ {Path(worker_dl_frame['source_file']).name}:{worker_dl_frame['source_line']}"
        )

        # 7. Healthy run (ok)
        ok_res = client.call_tool(
            "run_and_capture_crash",
            {"exe_path": str(DEMO_EXE), "arguments": "ok", "timeout_ms": 5000},
        )
        assert ok_res["execution"]["crashed"] is False
        assert ok_res["execution"]["timed_out"] is False
        assert ok_res["execution"]["exit_code"] == "0x00000000"
        print("[PASS] 7. Healthy run verified (no false positive)")

        # 8. PE binary inspection (dependents + exports + headers) & MSVC demangling
        dep_res = client.call_tool("inspect_pe_binary", {"binary_path": str(DEMO_EXE), "mode": "dependents"})
        assert dep_res["success"] is True and not dep_res["missing_dlls"], dep_res
        resolved_names = [item["dll"].lower() for item in dep_res["resolved_dlls"]]
        assert "crash_demo_dll.dll" in resolved_names, resolved_names

        exp_res = client.call_tool(
            "inspect_pe_binary",
            {"binary_path": str(DEMO_DLL), "mode": "exports", "symbol_filter": "RunStage"},
        )
        assert exp_res["success"] is True and exp_res["matched_count"] >= 1, exp_res
        mangled_name = exp_res["exports"][0]["name"]

        dem_res = client.call_tool("demangle_msvc_symbol", {"symbols": [mangled_name]})
        assert dem_res["success"] is True
        demangled = dem_res["results"][0]["demangled"]
        assert "FramePipelineDemo::RunStage" in demangled and "CameraFrameHeader" in demangled, dem_res
        print(f"[PASS] 8. dumpbin + undname: {mangled_name} -> {demangled}")

        elapsed = time.perf_counter() - t0
        print(f"\nALL 8 E2E TESTS PASSED in {elapsed:.2f}s!")
        return 0
    finally:
        client.close()
        shutil.rmtree(tmp_dir, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
