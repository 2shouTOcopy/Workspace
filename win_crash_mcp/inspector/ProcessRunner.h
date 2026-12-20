#pragma once

#include "DumpTypes.h"

struct RunCaptureResult
{
	bool launched;
	bool crashed;
	bool timedOut;
	uint32_t exitCode;
	uint32_t exceptionCode;
	std::string exceptionName;
	std::string dumpPath;
	std::string errorMessage;
};

class ProcessRunner
{
public:
	static int RunAndCapture(const std::string &exePath,
	                         const std::string &arguments,
	                         const std::string &workingDir,
	                         const std::string &dumpOutputPath,
	                         uint32_t timeoutMs,
	                         RunCaptureResult &resultOut);

private:
	static std::wstring Utf8ToWide(const std::string &utf8);
	static bool WriteProcessDump(HANDLE hProcess,
	                             DWORD processId,
	                             DWORD threadId,
	                             const EXCEPTION_RECORD *pExceptionRecord,
	                             const std::string &dumpPath,
	                             std::string &errorOut);
};
