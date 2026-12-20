#pragma once

#ifdef _WIN32

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <dbghelp.h>
#include <cstdlib>
#include <cstdio>
#include <string>

#pragma comment(lib, "dbghelp.lib")

class WinMiniDump
{
public:
	static void Install(const std::string &dumpDir = "dumps",
	                    const std::string &appPrefix = "crash",
	                    MINIDUMP_TYPE dumpType = MiniDumpWithIndirectlyReferencedMemory)
	{
		WinMiniDump &inst = Instance();
		inst.m_dumpDir = dumpDir.empty() ? "." : dumpDir;
		inst.m_appPrefix = appPrefix.empty() ? "crash" : appPrefix;
		inst.m_dumpType = dumpType;

		SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
#ifdef _MSC_VER
		_set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
		SetUnhandledExceptionFilter(&WinMiniDump::UnhandledExceptionCallback);
	}

	static std::string GetLastDumpPath()
	{
		return Instance().m_lastDumpPath;
	}

private:
	struct DumpWorkerArgs
	{
		EXCEPTION_POINTERS *pExceptionPtrs;
		DWORD faultingThreadId;
		MINIDUMP_TYPE dumpType;
		std::string dumpPath;
		BOOL succeeded;
	};

	WinMiniDump()
		: m_dumpDir("dumps")
		, m_appPrefix("crash")
		, m_dumpType(MiniDumpNormal)
	{
	}

	static WinMiniDump& Instance()
	{
		static WinMiniDump s_instance;
		return s_instance;
	}

	static std::string BuildDumpFilePath(const std::string &dir, const std::string &prefix)
	{
		CreateDirectoryA(dir.c_str(), nullptr);
		SYSTEMTIME st = {};
		GetLocalTime(&st);
		char buf[512] = {};
		_snprintf_s(buf, sizeof(buf), _TRUNCATE,
		            "%s\\%s_%04u%02u%02u_%02u%02u%02u_pid%lu.dmp",
		            dir.c_str(), prefix.c_str(),
		            st.wYear, st.wMonth, st.wDay,
		            st.wHour, st.wMinute, st.wSecond,
		            GetCurrentProcessId());
		return std::string(buf);
	}

	static DWORD WINAPI WriteDumpThreadProc(LPVOID pParam)
	{
		DumpWorkerArgs *pArgs = static_cast<DumpWorkerArgs*>(pParam);
		if (pArgs == nullptr)
		{
			return 1;
		}

		HANDLE hFile = CreateFileA(pArgs->dumpPath.c_str(),
		                           GENERIC_WRITE,
		                           FILE_SHARE_READ,
		                           nullptr,
		                           CREATE_ALWAYS,
		                           FILE_ATTRIBUTE_NORMAL,
		                           nullptr);
		if (hFile == INVALID_HANDLE_VALUE)
		{
			pArgs->succeeded = FALSE;
			return 2;
		}

		MINIDUMP_EXCEPTION_INFORMATION mei = {};
		mei.ThreadId = pArgs->faultingThreadId;
		mei.ExceptionPointers = pArgs->pExceptionPtrs;
		mei.ClientPointers = FALSE;

		pArgs->succeeded = MiniDumpWriteDump(GetCurrentProcess(),
		                                     GetCurrentProcessId(),
		                                     hFile,
		                                     pArgs->dumpType,
		                                     pArgs->pExceptionPtrs != nullptr ? &mei : nullptr,
		                                     nullptr,
		                                     nullptr);
		CloseHandle(hFile);
		return pArgs->succeeded ? 0 : 3;
	}

	static LONG WINAPI UnhandledExceptionCallback(EXCEPTION_POINTERS *pExceptionPtrs)
	{
		WinMiniDump &inst = Instance();
		DumpWorkerArgs args = {};
		args.pExceptionPtrs = pExceptionPtrs;
		args.faultingThreadId = GetCurrentThreadId();
		args.dumpType = inst.m_dumpType;
		args.dumpPath = BuildDumpFilePath(inst.m_dumpDir, inst.m_appPrefix);
		args.succeeded = FALSE;

		// Write dump on a dedicated thread so even stack-overflow crashes (0xC00000FD) succeed.
		HANDLE hThread = CreateThread(nullptr, 0, &WinMiniDump::WriteDumpThreadProc, &args, 0, nullptr);
		if (hThread != nullptr)
		{
			WaitForSingleObject(hThread, 15000);
			CloseHandle(hThread);
		}
		else
		{
			WriteDumpThreadProc(&args);
		}

		if (args.succeeded)
		{
			inst.m_lastDumpPath = args.dumpPath;
			std::fprintf(stderr, "[WinMiniDump] Crash dump written to: %s\n", args.dumpPath.c_str());
		}
		else
		{
			std::fprintf(stderr, "[WinMiniDump] Failed to write crash dump (err=%lu)\n", GetLastError());
		}
		std::fflush(stderr);
		return EXCEPTION_EXECUTE_HANDLER;
	}

private:
	std::string m_dumpDir;
	std::string m_appPrefix;
	std::string m_lastDumpPath;
	MINIDUMP_TYPE m_dumpType;
};

#endif // _WIN32
