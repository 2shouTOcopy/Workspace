---
name: win-crash-analysis
description: >-
  Standard operating procedure for diagnosing Windows C++/VS2013 crashes (.dmp),
  deadlocks/hangs, missing DLLs (0xc000007b), and MSVC link/export errors using
  the win-crash-mcp server. Activate whenever the user reports a Windows crash,
  MiniDump file, startup failure, DLL loading error, or LNK2019 symbol issue.
---

# Windows Crash & Binary Analysis Runbook

Use the `win-crash-mcp` MCP tools to diagnose Windows C++ crashes and DLL issues
systematically instead of guessing from error codes.

## Workflow 1: Analyzing a `.dmp` Crash File

1. Call `check_environment` once if unsure which backends (`dbghelp`, `cdb`, `dumpbin`) are active.
2. Call `analyze_crash_dump(dump_path=..., symbol_paths=..., all_threads=False)`:
   - Always include directories containing matching `.pdb` files in `symbol_paths` if they are not beside the `.exe`/`.dll`.
   - If the report shows `exception.present == false` (a hang/deadlock dump), re-run with `all_threads=True`.
3. Inspect the returned `exception`, `diagnostic_hints`, and top user frames of the faulting thread:
   - Locate the first frame inside project code (`source_file` and `source_line`).
   - Use `read_file` to inspect the exact faulting lines and surrounding callers.
4. Apply Windows/VS2013 root-cause heuristics:
   - `0xC0000005` (`STATUS_ACCESS_VIOLATION`): check `parameters[1]`; `< 0x10000` means NULL pointer + struct field offset; large invalid address means dangling/uninitialized pointer.
   - `0xC0000374` (`STATUS_HEAP_CORRUPTION`): suspect double-free, heap overrun, or allocating in one DLL and freeing in another DLL with mismatched CRT (`/MD` vs `/MT`, Debug vs Release).
   - `0xC00000FD` (`STATUS_STACK_OVERFLOW`): look for repeated recursive frames or large stack buffers.
   - `0xC0000094`: integer divide-by-zero; trace divisor origin.
5. If `cdb.exe` is available and deeper state is required, call `run_cdb_command` with presets:
   - `frame_locals` (inspect local variable values at `frame_index`)
   - `locks` (inspect Win32 critical section ownership for deadlocks)
   - `heap_summary` (inspect heap corruption details)
6. Propose a minimal, clean fix and verify it by re-running the target via `run_and_capture_crash`.

## Workflow 2: Capturing a Reproducible Crash or Deadlock Live

1. Call `run_and_capture_crash(exe_path=..., arguments=..., timeout_ms=...)`:
   - Runs under Win32 Debug API with GUI error popups disabled.
   - Automatically captures a `.dmp` on unhandled crash OR on timeout (deadlock/hang) and returns the resolved stack trace immediately.
2. For hangs/deadlocks, compare all threads' frames to pinpoint circular lock order (e.g., Thread A holds Lock 1 waiting on Lock 2; Thread B holds Lock 2 waiting on Lock 1).

## Workflow 3: Startup Failures, Missing DLLs & `LNK2019` Errors

1. For "missing DLL" or `0xc000007b` startup crashes:
   - Call `inspect_pe_binary(binary_path=..., mode="dependents")` to see `missing_dlls` vs `resolved_dlls`.
   - Call `inspect_pe_binary(binary_path=..., mode="headers")` to confirm x64 vs x86 (`machine`) and PDB match.
2. For `GetProcAddress` failures or `LNK2019` unresolved externals:
   - Call `inspect_pe_binary(binary_path=<dll>, mode="exports", symbol_filter=<name>)`.
   - Pass mangled MSVC names (`?...`) to `demangle_msvc_symbol` to compare exact signatures, calling conventions, and `const`/pointer qualifiers.
