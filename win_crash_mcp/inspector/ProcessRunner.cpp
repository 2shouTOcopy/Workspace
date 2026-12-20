#include "ProcessRunner.h"
#include "DumpReader.h"

#include <vector>

std::wstring ProcessRunner::Utf8ToWide(const std::string &utf8)
{
	if (utf8.empty())
	{
		return std::wstring();
	}
	int len = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, nullptr, 0);
	if (len <= 0)
	{
		return std::wstring();
	}
	std::wstring result(static_cast<size_t>(len), L'\0');
	MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, &result[0], len);
	if (!result.empty() && result.back() == L'\0')
	{
		result.pop_back();
	}
	return result;
}

bool ProcessRunner::WriteProcessDump(HANDLE hProcess,
                                     DWORD processId,
                                     DWORD threadId,
                                     const EXCEPTION_RECORD *pExceptionRecord,
                                     const std::string &dumpPath,
                                     std::string &errorOut)
{
	std::wstring wDumpPath = Utf8ToWide(dumpPath);
	HANDLE hFile = CreateFileW(wDumpPath.c_str(),
	                           GENERIC_WRITE,
	                           FILE_SHARE_READ,
	                           nullptr,
	                           CREATE_ALWAYS,
	                           FILE_ATTRIBUTE_NORMAL,
	                           nullptr);
	if (hFile == INVALID_HANDLE_VALUE)
	{
		errorOut = "Failed to create dump file (Win32 error " + std::to_string(GetLastError()) + ")";
		return false;
	}

	MINIDUMP_EXCEPTION_INFORMATION mei = {};
	EXCEPTION_POINTERS exPtrs = {};
	EXCEPTION_RECORD exRecCopy = {};
	CONTEXT ctx = {};
	PMINIDUMP_EXCEPTION_INFORMATION pMei = nullptr;

	if (pExceptionRecord != nullptr && threadId != 0)
	{
		HANDLE hThread = OpenThread(THREAD_GET_CONTEXT | THREAD_SUSPEND_RESUME | THREAD_QUERY_INFORMATION,
		                            FALSE, threadId);
		if (hThread != nullptr)
		{
			ctx.ContextFlags = CONTEXT_ALL;
			if (GetThreadContext(hThread, &ctx))
			{
				exRecCopy = *pExceptionRecord;
				exPtrs.ExceptionRecord = &exRecCopy;
				exPtrs.ContextRecord = &ctx;
				mei.ThreadId = threadId;
				mei.ExceptionPointers = &exPtrs;
				mei.ClientPointers = FALSE;
				pMei = &mei;
			}
			CloseHandle(hThread);
		}
	}

	MINIDUMP_TYPE dumpType = static_cast<MINIDUMP_TYPE>(
		MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithThreadInfo);
	BOOL ok = MiniDumpWriteDump(hProcess, processId, hFile, dumpType, pMei, nullptr, nullptr);
	if (!ok)
	{
		errorOut = "MiniDumpWriteDump failed (Win32 error " + std::to_string(GetLastError()) + ")";
	}
	CloseHandle(hFile);
	return ok == TRUE;
}

int ProcessRunner::RunAndCapture(const std::string &exePath,
                                 const std::string &arguments,
                                 const std::string &workingDir,
                                 const std::string &dumpOutputPath,
                                 uint32_t timeoutMs,
                                 RunCaptureResult &resultOut)
{
	resultOut = RunCaptureResult();
	resultOut.launched = false;
	resultOut.crashed = false;
	resultOut.timedOut = false;
	resultOut.exitCode = 0;
	resultOut.exceptionCode = 0;

	SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);

	std::wstring cmdLine = L"\"" + Utf8ToWide(exePath) + L"\"";
	if (!arguments.empty())
	{
		cmdLine += L" " + Utf8ToWide(arguments);
	}
	std::vector<wchar_t> cmdBuf(cmdLine.begin(), cmdLine.end());
	cmdBuf.push_back(L'\0');

	std::wstring wWorkDir = Utf8ToWide(workingDir);
	SECURITY_ATTRIBUTES sa = {};
	sa.nLength = sizeof(sa);
	sa.bInheritHandle = TRUE;
	HANDLE hNullOut = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
	                              &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);

	STARTUPINFOW si = {};
	si.cb = sizeof(si);
	if (hNullOut != INVALID_HANDLE_VALUE)
	{
		si.dwFlags = STARTF_USESTDHANDLES;
		si.hStdInput = INVALID_HANDLE_VALUE;
		si.hStdOutput = hNullOut;
		si.hStdError = hNullOut;
	}
	PROCESS_INFORMATION pi = {};

	BOOL created = CreateProcessW(nullptr,
	                              &cmdBuf[0],
	                              nullptr,
	                              nullptr,
	                              hNullOut != INVALID_HANDLE_VALUE ? TRUE : FALSE,
	                              DEBUG_ONLY_THIS_PROCESS,
	                              nullptr,
	                              wWorkDir.empty() ? nullptr : wWorkDir.c_str(),
	                              &si,
	                              &pi);
	if (hNullOut != INVALID_HANDLE_VALUE)
	{
		CloseHandle(hNullOut);
	}
	if (!created)
	{
		resultOut.errorMessage = "CreateProcessW failed (Win32 error " + std::to_string(GetLastError()) + ")";
		return -1;
	}

	resultOut.launched = true;
	bool initialBreakpointSeen = false;
	bool running = true;
	ULONGLONG startMs = GetTickCount64();
	const ULONGLONG limitMs = timeoutMs > 0 ? timeoutMs : 15000;

	while (running)
	{
		if (GetTickCount64() - startMs > limitMs)
		{
			resultOut.timedOut = true;
			std::string dumpErr;
			if (WriteProcessDump(pi.hProcess, pi.dwProcessId, 0, nullptr, dumpOutputPath, dumpErr))
			{
				resultOut.dumpPath = dumpOutputPath;
			}
			else
			{
				resultOut.errorMessage = dumpErr;
			}
			TerminateProcess(pi.hProcess, 0xDEAD0001);
			break;
		}

		DEBUG_EVENT ev = {};
		if (!WaitForDebugEvent(&ev, 100))
		{
			continue;
		}

		DWORD continueStatus = DBG_CONTINUE;
		switch (ev.dwDebugEventCode)
		{
		case EXCEPTION_DEBUG_EVENT:
		{
			const EXCEPTION_DEBUG_INFO &exInfo = ev.u.Exception;
			DWORD exCode = exInfo.ExceptionRecord.ExceptionCode;
			if (!initialBreakpointSeen && exCode == EXCEPTION_BREAKPOINT)
			{
				initialBreakpointSeen = true;
				continueStatus = DBG_CONTINUE;
			}
			else if (exInfo.dwFirstChance != 0)
			{
				continueStatus = DBG_EXCEPTION_NOT_HANDLED;
			}
			else
			{
				resultOut.crashed = true;
				resultOut.exceptionCode = exCode;
				std::string dummyDesc;
				DumpReader::DescribeExceptionCode(exCode, resultOut.exceptionName, dummyDesc);

				std::string dumpErr;
				if (WriteProcessDump(pi.hProcess, pi.dwProcessId, ev.dwThreadId,
				                     &exInfo.ExceptionRecord, dumpOutputPath, dumpErr))
				{
					resultOut.dumpPath = dumpOutputPath;
				}
				else
				{
					resultOut.errorMessage = dumpErr;
				}
				TerminateProcess(pi.hProcess, exCode);
				running = false;
			}
			break;
		}
		case EXIT_PROCESS_DEBUG_EVENT:
			resultOut.exitCode = ev.u.ExitProcess.dwExitCode;
			running = false;
			break;
		case CREATE_PROCESS_DEBUG_EVENT:
			if (ev.u.CreateProcessInfo.hFile != nullptr)
			{
				CloseHandle(ev.u.CreateProcessInfo.hFile);
			}
			break;
		case LOAD_DLL_DEBUG_EVENT:
			if (ev.u.LoadDll.hFile != nullptr)
			{
				CloseHandle(ev.u.LoadDll.hFile);
			}
			break;
		default:
			break;
		}

		ContinueDebugEvent(ev.dwProcessId, ev.dwThreadId, continueStatus);
	}

	WaitForSingleObject(pi.hProcess, 3000);
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	return 0;
}
