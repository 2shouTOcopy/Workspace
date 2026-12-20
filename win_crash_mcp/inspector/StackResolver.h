#pragma once

#include "DumpReader.h"

class StackResolver
{
public:
	StackResolver();
	~StackResolver();

	StackResolver(const StackResolver&) = delete;
	StackResolver& operator=(const StackResolver&) = delete;

	int Analyze(const DumpReader &reader,
	            const std::string &dumpPath,
	            const std::string &extraSymbolPaths,
	            bool includeAllThreads,
	            uint32_t maxFrames,
	            DumpAnalysisReport &reportOut);

private:
	static BOOL CALLBACK ReadMemoryCallback(HANDLE hProcess,
	                                        DWORD64 qwBaseAddress,
	                                        PVOID lpBuffer,
	                                        DWORD nSize,
	                                        LPDWORD lpNumberOfBytesRead);
	static PVOID CALLBACK FunctionTableAccessCallback(HANDLE hProcess, DWORD64 addrBase);
	static DWORD64 CALLBACK GetModuleBaseCallback(HANDLE hProcess, DWORD64 address);

	static std::wstring Utf8ToWide(const std::string &utf8);
	static std::string BuildSymbolSearchPath(const DumpReader &reader,
	                                         const std::string &dumpPath,
	                                         const std::string &extraSymbolPaths);
	static std::string ExtractDirectory(const std::string &filePath);
	static void AppendUniquePath(std::vector<std::string> &paths, const std::string &dir);

	void LoadDumpModules(HANDLE hSymProcess, const DumpReader &reader);
	std::vector<StackFrameInfo> WalkThreadStack(HANDLE hSymProcess,
	                                            uint16_t processorArch,
	                                            const CONTEXT &context,
	                                            const DumpReader &reader,
	                                            uint32_t maxFrames);
	std::string FindModuleName(const DumpReader &reader, uint64_t address) const;
	static RegisterSnapshot ExtractRegisters(const CONTEXT *pCtx);

private:
	static const DumpReader *s_pActiveReader;
};
