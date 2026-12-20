#include "StackResolver.h"

#include <algorithm>
#include <cstring>

const DumpReader *StackResolver::s_pActiveReader = nullptr;

StackResolver::StackResolver()
{
}

StackResolver::~StackResolver()
{
}

std::wstring StackResolver::Utf8ToWide(const std::string &utf8)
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

std::string StackResolver::ExtractDirectory(const std::string &filePath)
{
	size_t pos = filePath.find_last_of("\\/");
	if (pos == std::string::npos)
	{
		return std::string();
	}
	return filePath.substr(0, pos);
}

void StackResolver::AppendUniquePath(std::vector<std::string> &paths, const std::string &dir)
{
	if (dir.empty())
	{
		return;
	}
	for (size_t i = 0; i < paths.size(); ++i)
	{
		if (_stricmp(paths[i].c_str(), dir.c_str()) == 0)
		{
			return;
		}
	}
	paths.push_back(dir);
}

std::string StackResolver::BuildSymbolSearchPath(const DumpReader &reader,
                                                 const std::string &dumpPath,
                                                 const std::string &extraSymbolPaths)
{
	std::vector<std::string> dirs;
	if (!extraSymbolPaths.empty())
	{
		size_t start = 0;
		while (start < extraSymbolPaths.size())
		{
			size_t sep = extraSymbolPaths.find(';', start);
			std::string item = (sep == std::string::npos)
				? extraSymbolPaths.substr(start)
				: extraSymbolPaths.substr(start, sep - start);
			AppendUniquePath(dirs, item);
			if (sep == std::string::npos)
			{
				break;
			}
			start = sep + 1;
		}
	}

	AppendUniquePath(dirs, ExtractDirectory(dumpPath));

	const std::vector<ModuleEntry> &mods = reader.GetModules();
	for (size_t i = 0; i < mods.size(); ++i)
	{
		std::string modDir = ExtractDirectory(mods[i].path);
		if (!modDir.empty() &&
		    _strnicmp(modDir.c_str(), "C:\\Windows", 10) != 0 &&
		    _strnicmp(modDir.c_str(), "C:\\WINDOWS", 10) != 0)
		{
			AppendUniquePath(dirs, modDir);
		}
	}

	std::string joined;
	for (size_t i = 0; i < dirs.size(); ++i)
	{
		if (i > 0)
		{
			joined += ";";
		}
		joined += dirs[i];
	}
	return joined;
}

BOOL CALLBACK StackResolver::ReadMemoryCallback(HANDLE hProcess,
                                                DWORD64 qwBaseAddress,
                                                PVOID lpBuffer,
                                                DWORD nSize,
                                                LPDWORD lpNumberOfBytesRead)
{
	(void)hProcess;
	if (lpNumberOfBytesRead != nullptr)
	{
		*lpNumberOfBytesRead = 0;
	}
	if (s_pActiveReader == nullptr)
	{
		return FALSE;
	}
	uint32_t readBytes = 0;
	bool ok = s_pActiveReader->ReadMemory(qwBaseAddress, lpBuffer, nSize, readBytes);
	if (lpNumberOfBytesRead != nullptr)
	{
		*lpNumberOfBytesRead = readBytes;
	}
	return ok ? TRUE : FALSE;
}

PVOID CALLBACK StackResolver::FunctionTableAccessCallback(HANDLE hProcess, DWORD64 addrBase)
{
	(void)hProcess;
	if (s_pActiveReader == nullptr)
	{
		return nullptr;
	}
	return s_pActiveReader->FindRuntimeFunction(addrBase);
}

DWORD64 CALLBACK StackResolver::GetModuleBaseCallback(HANDLE hProcess, DWORD64 address)
{
	(void)hProcess;
	if (s_pActiveReader == nullptr)
	{
		return 0;
	}
	return s_pActiveReader->FindModuleBase(address);
}

void StackResolver::LoadDumpModules(HANDLE hSymProcess, const DumpReader &reader)
{
	const std::vector<ModuleEntry> &mods = reader.GetModules();
	for (size_t i = 0; i < mods.size(); ++i)
	{
		std::wstring wPath = Utf8ToWide(mods[i].path);
		std::wstring wName = Utf8ToWide(mods[i].name);
		SymLoadModuleExW(hSymProcess,
		                 nullptr,
		                 wPath.empty() ? nullptr : wPath.c_str(),
		                 wName.empty() ? nullptr : wName.c_str(),
		                 mods[i].baseAddress,
		                 mods[i].sizeOfImage,
		                 nullptr,
		                 0);
	}
}

std::string StackResolver::FindModuleName(const DumpReader &reader, uint64_t address) const
{
	const std::vector<ModuleEntry> &mods = reader.GetModules();
	for (size_t i = 0; i < mods.size(); ++i)
	{
		if (address >= mods[i].baseAddress &&
		    address < mods[i].baseAddress + mods[i].sizeOfImage)
		{
			return mods[i].name;
		}
	}
	return std::string();
}

RegisterSnapshot StackResolver::ExtractRegisters(const CONTEXT *pCtx)
{
	RegisterSnapshot snap = {};
	snap.valid = false;
	if (pCtx == nullptr)
	{
		return snap;
	}
#ifdef _M_AMD64
	snap.valid = true;
	snap.rip = pCtx->Rip;
	snap.rsp = pCtx->Rsp;
	snap.rbp = pCtx->Rbp;
	snap.rax = pCtx->Rax;
	snap.rbx = pCtx->Rbx;
	snap.rcx = pCtx->Rcx;
	snap.rdx = pCtx->Rdx;
	snap.rsi = pCtx->Rsi;
	snap.rdi = pCtx->Rdi;
	snap.r8 = pCtx->R8;
	snap.r9 = pCtx->R9;
#endif
	return snap;
}

std::vector<StackFrameInfo> StackResolver::WalkThreadStack(HANDLE hSymProcess,
                                                           uint16_t processorArch,
                                                           const CONTEXT &context,
                                                           const DumpReader &reader,
                                                           uint32_t maxFrames)
{
	std::vector<StackFrameInfo> frames;
	CONTEXT ctxCopy = context;
	STACKFRAME64 stackFrame = {};
	DWORD machineType = IMAGE_FILE_MACHINE_AMD64;

#ifdef _M_AMD64
	(void)processorArch;
	machineType = IMAGE_FILE_MACHINE_AMD64;
	stackFrame.AddrPC.Offset = ctxCopy.Rip;
	stackFrame.AddrPC.Mode = AddrModeFlat;
	stackFrame.AddrFrame.Offset = ctxCopy.Rbp;
	stackFrame.AddrFrame.Mode = AddrModeFlat;
	stackFrame.AddrStack.Offset = ctxCopy.Rsp;
	stackFrame.AddrStack.Mode = AddrModeFlat;
#else
	machineType = IMAGE_FILE_MACHINE_I386;
	stackFrame.AddrPC.Offset = ctxCopy.Eip;
	stackFrame.AddrPC.Mode = AddrModeFlat;
	stackFrame.AddrFrame.Offset = ctxCopy.Ebp;
	stackFrame.AddrFrame.Mode = AddrModeFlat;
	stackFrame.AddrStack.Offset = ctxCopy.Esp;
	stackFrame.AddrStack.Mode = AddrModeFlat;
#endif

	const uint32_t limit = maxFrames > 0 ? maxFrames : 64;
	for (uint32_t i = 0; i < limit; ++i)
	{
		BOOL walked = StackWalk64(machineType,
		                          hSymProcess,
		                          nullptr,
		                          &stackFrame,
		                          &ctxCopy,
		                          &StackResolver::ReadMemoryCallback,
		                          &StackResolver::FunctionTableAccessCallback,
		                          &StackResolver::GetModuleBaseCallback,
		                          nullptr);
		if (!walked || stackFrame.AddrPC.Offset == 0)
		{
			break;
		}

		StackFrameInfo frame = {};
		frame.index = i;
		frame.address = stackFrame.AddrPC.Offset;
		frame.moduleName = FindModuleName(reader, frame.address);
		frame.symbolOffset = 0;
		frame.sourceLine = 0;

		std::vector<uint8_t> symBuf(sizeof(SYMBOL_INFOW) + MAX_SYM_NAME * sizeof(wchar_t), 0);
		SYMBOL_INFOW *pSym = reinterpret_cast<SYMBOL_INFOW*>(&symBuf[0]);
		pSym->SizeOfStruct = sizeof(SYMBOL_INFOW);
		pSym->MaxNameLen = MAX_SYM_NAME;

		DWORD64 displacement = 0;
		if (SymFromAddrW(hSymProcess, frame.address, &displacement, pSym))
		{
			frame.symbolName = WideToUtf8(pSym->Name, -1);
			frame.symbolOffset = displacement;
		}

		IMAGEHLP_LINEW64 lineInfo = {};
		lineInfo.SizeOfStruct = sizeof(IMAGEHLP_LINEW64);
		DWORD lineDisp = 0;
		if (SymGetLineFromAddrW64(hSymProcess, frame.address, &lineDisp, &lineInfo) &&
		    lineInfo.FileName != nullptr)
		{
			frame.sourceFile = WideToUtf8(lineInfo.FileName, -1);
			frame.sourceLine = lineInfo.LineNumber;
		}

		frames.push_back(frame);
	}

	return frames;
}

int StackResolver::Analyze(const DumpReader &reader,
                           const std::string &dumpPath,
                           const std::string &extraSymbolPaths,
                           bool includeAllThreads,
                           uint32_t maxFrames,
                           DumpAnalysisReport &reportOut)
{
	reportOut = DumpAnalysisReport();
	reportOut.dumpPath = dumpPath;
	reportOut.architecture = reader.GetArchitecture();
	reportOut.exception = reader.GetException();
	reportOut.modules = reader.GetModules();
	reportOut.symbolSearchPath = BuildSymbolSearchPath(reader, dumpPath, extraSymbolPaths);

	HANDLE hSymProcess = reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(0x0000CAFE));
	SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_UNDNAME | SYMOPT_FAIL_CRITICAL_ERRORS);
	std::wstring wSymPath = Utf8ToWide(reportOut.symbolSearchPath);
	if (!SymInitializeW(hSymProcess, wSymPath.empty() ? nullptr : wSymPath.c_str(), FALSE))
	{
		reportOut.success = false;
		reportOut.errorMessage = "SymInitializeW failed (Win32 error " + std::to_string(GetLastError()) + ")";
		return -1;
	}

	s_pActiveReader = &reader;
	LoadDumpModules(hSymProcess, reader);

	const ExceptionInfo &ex = reader.GetException();
	if (ex.present && ex.pContext != nullptr && ex.contextSize >= sizeof(CONTEXT))
	{
		reportOut.registers = ExtractRegisters(ex.pContext);
		ThreadStackInfo faultStack = {};
		faultStack.threadId = ex.threadId;
		faultStack.isFaultingThread = true;
		faultStack.frames = WalkThreadStack(hSymProcess, reader.GetProcessorArch(),
		                                    *ex.pContext, reader, maxFrames);
		reportOut.threads.push_back(faultStack);
	}

	const std::vector<ThreadEntry> &threads = reader.GetThreads();
	for (size_t i = 0; i < threads.size(); ++i)
	{
		bool isFaulting = ex.present && (threads[i].threadId == ex.threadId);
		if (isFaulting && !reportOut.threads.empty())
		{
			continue;
		}
		if (!includeAllThreads && ex.present && !reportOut.threads.empty())
		{
			continue;
		}
		if (threads[i].pContext != nullptr && threads[i].contextSize >= sizeof(CONTEXT))
		{
			ThreadStackInfo thStack = {};
			thStack.threadId = threads[i].threadId;
			thStack.isFaultingThread = isFaulting;
			thStack.frames = WalkThreadStack(hSymProcess, reader.GetProcessorArch(),
			                                 *threads[i].pContext, reader, maxFrames);
			reportOut.threads.push_back(thStack);
		}
	}

	s_pActiveReader = nullptr;
	SymCleanup(hSymProcess);

	reportOut.success = true;
	return 0;
}
