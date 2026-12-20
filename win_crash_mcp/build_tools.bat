@echo off
setlocal enabledelayedexpansion

set "SCRIPT_DIR=%~dp0"
set "BIN_DIR=%SCRIPT_DIR%bin"
set "OBJ_DIR=%SCRIPT_DIR%build_obj"

if not exist "%BIN_DIR%" mkdir "%BIN_DIR%"
if not exist "%OBJ_DIR%" mkdir "%OBJ_DIR%"

rem ---- Auto-detect VS2013 (v120) or newer Visual Studio ----
set "VCVARS="
if defined VS120COMNTOOLS (
    if exist "%VS120COMNTOOLS%..\..\VC\vcvarsall.bat" (
        set "VCVARS=%VS120COMNTOOLS%..\..\VC\vcvarsall.bat"
    )
)
if not defined VCVARS (
    for %%P in (
        "F:\VisualStudio2013\VC\vcvarsall.bat"
        "C:\Program Files (x86)\Microsoft Visual Studio 12.0\VC\vcvarsall.bat"
        "D:\Program Files (x86)\Microsoft Visual Studio 12.0\VC\vcvarsall.bat"
        "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvarsall.bat"
        "C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvarsall.bat"
    ) do (
        if not defined VCVARS if exist %%~P set "VCVARS=%%~P"
    )
)

if not defined VCVARS (
    echo [ERROR] Could not locate vcvarsall.bat. Please set VS120COMNTOOLS or edit build_tools.bat.
    exit /b 1
)

echo [build_tools] Using: "%VCVARS%"
call "%VCVARS%" amd64 >nul
if errorlevel 1 (
    echo [ERROR] vcvarsall.bat amd64 failed.
    exit /b 1
)

echo [build_tools] Building win_dump_inspector.exe ...
cl.exe /nologo /W4 /EHsc /O2 /Zi /MD ^
    /Fo"%OBJ_DIR%\\" ^
    /Fd"%BIN_DIR%\win_dump_inspector.pdb" ^
    /Fe"%BIN_DIR%\win_dump_inspector.exe" ^
    "%SCRIPT_DIR%inspector\DumpReader.cpp" ^
    "%SCRIPT_DIR%inspector\StackResolver.cpp" ^
    "%SCRIPT_DIR%inspector\ProcessRunner.cpp" ^
    "%SCRIPT_DIR%inspector\main.cpp" ^
    /link dbghelp.lib
if errorlevel 1 (
    echo [ERROR] Failed to build win_dump_inspector.exe
    exit /b 2
)

if exist "%SCRIPT_DIR%demo\crash_demo_dll.cpp" (
    echo [build_tools] Building crash_demo_dll.dll ...
    cl.exe /nologo /W4 /EHsc /Od /Zi /MDd /DCRASH_DEMO_DLL_EXPORTS ^
        /I"%SCRIPT_DIR%demo" ^
        /Fo"%OBJ_DIR%\\" ^
        /Fd"%BIN_DIR%\crash_demo_dll.pdb" ^
        /Fe"%BIN_DIR%\crash_demo_dll.dll" ^
        "%SCRIPT_DIR%demo\crash_demo_dll.cpp" ^
        /link /DLL /IMPLIB:"%BIN_DIR%\crash_demo_dll.lib"
    if errorlevel 1 (
        echo [ERROR] Failed to build crash_demo_dll.dll
        exit /b 3
    )
)

if exist "%SCRIPT_DIR%demo\crash_demo.cpp" (
    echo [build_tools] Building crash_demo.exe ...
    cl.exe /nologo /W4 /EHsc /Od /Zi /MDd ^
        /I"%SCRIPT_DIR%include" ^
        /I"%SCRIPT_DIR%demo" ^
        /Fo"%OBJ_DIR%\\" ^
        /Fd"%BIN_DIR%\crash_demo.pdb" ^
        /Fe"%BIN_DIR%\crash_demo.exe" ^
        "%SCRIPT_DIR%demo\crash_demo.cpp" ^
        /link "%BIN_DIR%\crash_demo_dll.lib" dbghelp.lib
    if errorlevel 1 (
        echo [ERROR] Failed to build crash_demo.exe
        exit /b 4
    )
)

echo [build_tools] Build succeeded. Binaries in: %BIN_DIR%
exit /b 0
