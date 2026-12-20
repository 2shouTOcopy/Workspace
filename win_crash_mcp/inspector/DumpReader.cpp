#include "DumpReader.h"

#include <algorithm>
#include <cstring>

DumpReader::DumpReader()
	: m_hFile(INVALID_HANDLE_VALUE)
	, m_hMapping(nullptr)
	, m_pBase(nullptr)
	, m_fileSize(0)
	, m_processorArch(PROCESSOR_ARCHITECTURE_UNKNOWN)
	, m_architecture("unknown")
{
	m_exception.present = false;
	m_exception.threadId = 0;
	m_exception.code = 0;
	m_exception.address = 0;
	m_exception.pContext = nullptr;
	m_exception.contextSize = 0;
}

DumpReader::~DumpReader()
{
	Close();
}

void DumpReader::Close()
{
	ClosePeImages();
	if (m_pBase != nullptr)
	{
		UnmapViewOfFile(m_pBase);
		m_pBase = nullptr;
	}
	if (m_hMapping != nullptr)
	{
		CloseHandle(m_hMapping);
		m_hMapping = nullptr;
	}
	if (m_hFile != INVALID_HANDLE_VALUE)
	{
		CloseHandle(m_hFile);
		m_hFile = INVALID_HANDLE_VALUE;
	}
	m_fileSize = 0;
	m_modules.clear();
	m_threads.clear();
	m_memoryRanges.clear();
}

int DumpReader::Open(const std::string &dumpPath, std::string &errorOut)
{
	Close();

	int wLen = MultiByteToWideChar(CP_UTF8, 0, dumpPath.c_str(), -1, nullptr, 0);
	std::vector<wchar_t> wPath(static_cast<size_t>(wLen > 0 ? wLen : 1), L'\0');
	if (wLen > 0)
	{
		MultiByteToWideChar(CP_UTF8, 0, dumpPath.c_str(), -1, &wPath[0], wLen);
	}

	m_hFile = CreateFileW(&wPath[0], GENERIC_READ, FILE_SHARE_READ, nullptr,
	                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (m_hFile == INVALID_HANDLE_VALUE)
	{
		errorOut = "Failed to open dump file (Win32 error " + std::to_string(GetLastError()) + ")";
		return -1;
	}

	LARGE_INTEGER sizeLi = {};
	if (!GetFileSizeEx(m_hFile, &sizeLi) || sizeLi.QuadPart < static_cast<LONGLONG>(sizeof(MINIDUMP_HEADER)))
	{
		errorOut = "Dump file is empty or smaller than MINIDUMP_HEADER";
		Close();
		return -2;
	}
	m_fileSize = static_cast<uint64_t>(sizeLi.QuadPart);

	m_hMapping = CreateFileMappingW(m_hFile, nullptr, PAGE_READONLY, 0, 0, nullptr);
	if (m_hMapping == nullptr)
	{
		errorOut = "CreateFileMapping failed (Win32 error " + std::to_string(GetLastError()) + ")";
		Close();
		return -3;
	}

	m_pBase = static_cast<const uint8_t*>(MapViewOfFile(m_hMapping, FILE_MAP_READ, 0, 0, 0));
	if (m_pBase == nullptr)
	{
		errorOut = "MapViewOfFile failed (Win32 error " + std::to_string(GetLastError()) + ")";
		Close();
		return -4;
	}

	const MINIDUMP_HEADER *pHeader = reinterpret_cast<const MINIDUMP_HEADER*>(m_pBase);
	if (pHeader->Signature != MINIDUMP_SIGNATURE)
	{
		errorOut = "Invalid minidump signature (expected MDMP)";
		Close();
		return -5;
	}

	ParseSystemInfo();
	ParseExceptionStream();
	ParseModuleList();
	ParseThreadList();
	ParseMemoryStreams();
	return 0;
}

int DumpReader::ParseSystemInfo()
{
	PMINIDUMP_DIRECTORY pDir = nullptr;
	PVOID pStream = nullptr;
	ULONG streamSize = 0;
	if (!MiniDumpReadDumpStream(const_cast<uint8_t*>(m_pBase), SystemInfoStream, &pDir, &pStream, &streamSize)
	    || pStream == nullptr)
	{
		return -1;
	}

	const MINIDUMP_SYSTEM_INFO *pSys = static_cast<const MINIDUMP_SYSTEM_INFO*>(pStream);
	m_processorArch = pSys->ProcessorArchitecture;
	switch (m_processorArch)
	{
	case PROCESSOR_ARCHITECTURE_AMD64: m_architecture = "x64"; break;
	case PROCESSOR_ARCHITECTURE_INTEL: m_architecture = "x86"; break;
	case PROCESSOR_ARCHITECTURE_ARM:   m_architecture = "arm"; break;
	default:                           m_architecture = "unknown"; break;
	}
	return 0;
}

int DumpReader::ParseExceptionStream()
{
	PMINIDUMP_DIRECTORY pDir = nullptr;
	PVOID pStream = nullptr;
	ULONG streamSize = 0;
	if (!MiniDumpReadDumpStream(const_cast<uint8_t*>(m_pBase), ExceptionStream, &pDir, &pStream, &streamSize)
	    || pStream == nullptr)
	{
		return -1;
	}

	const MINIDUMP_EXCEPTION_STREAM *pEx = static_cast<const MINIDUMP_EXCEPTION_STREAM*>(pStream);
	m_exception.present = true;
	m_exception.threadId = pEx->ThreadId;
	m_exception.code = pEx->ExceptionRecord.ExceptionCode;
	m_exception.address = pEx->ExceptionRecord.ExceptionAddress;
	DescribeExceptionCode(m_exception.code, m_exception.codeName, m_exception.description);

	uint32_t paramCount = std::min<uint32_t>(pEx->ExceptionRecord.NumberParameters, EXCEPTION_MAXIMUM_PARAMETERS);
	for (uint32_t i = 0; i < paramCount; ++i)
	{
		m_exception.parameters.push_back(pEx->ExceptionRecord.ExceptionInformation[i]);
	}

	if (pEx->ThreadContext.Rva != 0 &&
	    static_cast<uint64_t>(pEx->ThreadContext.Rva) + pEx->ThreadContext.DataSize <= m_fileSize)
	{
		m_exception.pContext = reinterpret_cast<const CONTEXT*>(m_pBase + pEx->ThreadContext.Rva);
		m_exception.contextSize = pEx->ThreadContext.DataSize;
	}
	return 0;
}

int DumpReader::ParseModuleList()
{
	PMINIDUMP_DIRECTORY pDir = nullptr;
	PVOID pStream = nullptr;
	ULONG streamSize = 0;
	if (!MiniDumpReadDumpStream(const_cast<uint8_t*>(m_pBase), ModuleListStream, &pDir, &pStream, &streamSize)
	    || pStream == nullptr)
	{
		return -1;
	}

	const MINIDUMP_MODULE_LIST *pList = static_cast<const MINIDUMP_MODULE_LIST*>(pStream);
	for (ULONG32 i = 0; i < pList->NumberOfModules; ++i)
	{
		const MINIDUMP_MODULE &mod = pList->Modules[i];
		ModuleEntry entry = {};
		entry.baseAddress = mod.BaseOfImage;
		entry.sizeOfImage = mod.SizeOfImage;
		entry.timeDateStamp = mod.TimeDateStamp;
		entry.path = ReadMiniDumpString(mod.ModuleNameRva);
		entry.name = ExtractBaseName(entry.path);
		m_modules.push_back(entry);
	}
	return 0;
}

int DumpReader::ParseThreadList()
{
	PMINIDUMP_DIRECTORY pDir = nullptr;
	PVOID pStream = nullptr;
	ULONG streamSize = 0;
	if (!MiniDumpReadDumpStream(const_cast<uint8_t*>(m_pBase), ThreadListStream, &pDir, &pStream, &streamSize)
	    || pStream == nullptr)
	{
		return -1;
	}

	const MINIDUMP_THREAD_LIST *pList = static_cast<const MINIDUMP_THREAD_LIST*>(pStream);
	for (ULONG32 i = 0; i < pList->NumberOfThreads; ++i)
	{
		const MINIDUMP_THREAD &th = pList->Threads[i];
		ThreadEntry entry = {};
		entry.threadId = th.ThreadId;
		entry.pContext = nullptr;
		entry.contextSize = 0;
		if (th.ThreadContext.Rva != 0 &&
		    static_cast<uint64_t>(th.ThreadContext.Rva) + th.ThreadContext.DataSize <= m_fileSize)
		{
			entry.pContext = reinterpret_cast<const CONTEXT*>(m_pBase + th.ThreadContext.Rva);
			entry.contextSize = th.ThreadContext.DataSize;
		}
		m_threads.push_back(entry);

		if (th.Stack.Memory.Rva != 0 && th.Stack.Memory.DataSize > 0 &&
		    static_cast<uint64_t>(th.Stack.Memory.Rva) + th.Stack.Memory.DataSize <= m_fileSize)
		{
			MemoryRange range = {};
			range.startAddress = th.Stack.StartOfMemoryRange;
			range.dataSize = th.Stack.Memory.DataSize;
			range.pData = m_pBase + th.Stack.Memory.Rva;
			m_memoryRanges.push_back(range);
		}
	}
	return 0;
}

int DumpReader::ParseMemoryStreams()
{
	PMINIDUMP_DIRECTORY pDir = nullptr;
	PVOID pStream = nullptr;
	ULONG streamSize = 0;

	if (MiniDumpReadDumpStream(const_cast<uint8_t*>(m_pBase), MemoryListStream, &pDir, &pStream, &streamSize)
	    && pStream != nullptr)
	{
		const MINIDUMP_MEMORY_LIST *pMemList = static_cast<const MINIDUMP_MEMORY_LIST*>(pStream);
		for (ULONG32 i = 0; i < pMemList->NumberOfMemoryRanges; ++i)
		{
			const MINIDUMP_MEMORY_DESCRIPTOR &desc = pMemList->MemoryRanges[i];
			if (desc.Memory.Rva != 0 && desc.Memory.DataSize > 0 &&
			    static_cast<uint64_t>(desc.Memory.Rva) + desc.Memory.DataSize <= m_fileSize)
			{
				MemoryRange range = {};
				range.startAddress = desc.StartOfMemoryRange;
				range.dataSize = desc.Memory.DataSize;
				range.pData = m_pBase + desc.Memory.Rva;
				m_memoryRanges.push_back(range);
			}
		}
	}

	if (MiniDumpReadDumpStream(const_cast<uint8_t*>(m_pBase), Memory64ListStream, &pDir, &pStream, &streamSize)
	    && pStream != nullptr)
	{
		const MINIDUMP_MEMORY64_LIST *pMem64 = static_cast<const MINIDUMP_MEMORY64_LIST*>(pStream);
		uint64_t currentRva = pMem64->BaseRva;
		for (ULONG64 i = 0; i < pMem64->NumberOfMemoryRanges; ++i)
		{
			const MINIDUMP_MEMORY_DESCRIPTOR64 &desc = pMem64->MemoryRanges[i];
			if (desc.DataSize > 0 && currentRva + desc.DataSize <= m_fileSize)
			{
				MemoryRange range = {};
				range.startAddress = desc.StartOfMemoryRange;
				range.dataSize = desc.DataSize;
				range.pData = m_pBase + currentRva;
				m_memoryRanges.push_back(range);
			}
			currentRva += desc.DataSize;
		}
	}
	return 0;
}

bool DumpReader::ReadMemory(uint64_t address, void *pBuffer, uint32_t size, uint32_t &bytesRead) const
{
	bytesRead = 0;
	if (pBuffer == nullptr || size == 0)
	{
		return false;
	}

	for (size_t i = 0; i < m_memoryRanges.size(); ++i)
	{
		const MemoryRange &r = m_memoryRanges[i];
		if (address >= r.startAddress && address < r.startAddress + r.dataSize)
		{
			uint64_t offset = address - r.startAddress;
			uint64_t available = r.dataSize - offset;
			uint32_t toCopy = static_cast<uint32_t>(std::min<uint64_t>(size, available));
			std::memcpy(pBuffer, r.pData + offset, toCopy);
			bytesRead = toCopy;
			return true;
		}
	}
	return ReadFromPeImage(address, pBuffer, size, bytesRead);
}

uint64_t DumpReader::FindModuleBase(uint64_t address) const
{
	for (size_t i = 0; i < m_modules.size(); ++i)
	{
		if (address >= m_modules[i].baseAddress &&
		    address < m_modules[i].baseAddress + m_modules[i].sizeOfImage)
		{
			return m_modules[i].baseAddress;
		}
	}
	return 0;
}

PVOID DumpReader::FindRuntimeFunction(uint64_t address) const
{
	for (size_t i = 0; i < m_modules.size(); ++i)
	{
		const ModuleEntry &mod = m_modules[i];
		if (address < mod.baseAddress || address >= mod.baseAddress + mod.sizeOfImage)
		{
			continue;
		}

		const MappedPeImage *pImg = GetOrMapPeImage(mod);
		if (pImg == nullptr || pImg->fileSize < sizeof(IMAGE_DOS_HEADER))
		{
			return nullptr;
		}

		const IMAGE_DOS_HEADER *pDos = reinterpret_cast<const IMAGE_DOS_HEADER*>(pImg->pView);
		if (pDos->e_magic != IMAGE_DOS_SIGNATURE ||
		    static_cast<uint64_t>(pDos->e_lfanew) + sizeof(IMAGE_NT_HEADERS64) > pImg->fileSize)
		{
			return nullptr;
		}

		const IMAGE_NT_HEADERS64 *pNt =
			reinterpret_cast<const IMAGE_NT_HEADERS64*>(pImg->pView + pDos->e_lfanew);
		if (pNt->Signature != IMAGE_NT_SIGNATURE ||
		    pNt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
		{
			return nullptr;
		}

		const IMAGE_DATA_DIRECTORY &exDir =
			pNt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
		if (exDir.VirtualAddress == 0 || exDir.Size < sizeof(IMAGE_RUNTIME_FUNCTION_ENTRY))
		{
			return nullptr;
		}

		const IMAGE_SECTION_HEADER *pSec = IMAGE_FIRST_SECTION(pNt);
		uint64_t tableFileOffset = 0;
		bool foundSec = false;
		for (WORD s = 0; s < pNt->FileHeader.NumberOfSections; ++s)
		{
			uint32_t secSize = std::max<uint32_t>(pSec[s].Misc.VirtualSize, pSec[s].SizeOfRawData);
			if (exDir.VirtualAddress >= pSec[s].VirtualAddress &&
			    exDir.VirtualAddress < pSec[s].VirtualAddress + secSize)
			{
				tableFileOffset = static_cast<uint64_t>(pSec[s].PointerToRawData) +
					(exDir.VirtualAddress - pSec[s].VirtualAddress);
				foundSec = true;
				break;
			}
		}
		if (!foundSec || tableFileOffset + exDir.Size > pImg->fileSize)
		{
			return nullptr;
		}

		uint32_t rva = static_cast<uint32_t>(address - mod.baseAddress);
		const IMAGE_RUNTIME_FUNCTION_ENTRY *pEntries =
			reinterpret_cast<const IMAGE_RUNTIME_FUNCTION_ENTRY*>(pImg->pView + tableFileOffset);
		uint32_t count = exDir.Size / sizeof(IMAGE_RUNTIME_FUNCTION_ENTRY);
		for (uint32_t e = 0; e < count; ++e)
		{
			if (rva >= pEntries[e].BeginAddress && rva < pEntries[e].EndAddress)
			{
				return const_cast<IMAGE_RUNTIME_FUNCTION_ENTRY*>(&pEntries[e]);
			}
		}
		return nullptr;
	}
	return nullptr;
}

void DumpReader::ClosePeImages()
{
	for (size_t i = 0; i < m_peImages.size(); ++i)
	{
		if (m_peImages[i].pView != nullptr)
		{
			UnmapViewOfFile(m_peImages[i].pView);
		}
		if (m_peImages[i].hMapping != nullptr)
		{
			CloseHandle(m_peImages[i].hMapping);
		}
		if (m_peImages[i].hFile != INVALID_HANDLE_VALUE)
		{
			CloseHandle(m_peImages[i].hFile);
		}
	}
	m_peImages.clear();
}

const DumpReader::MappedPeImage* DumpReader::GetOrMapPeImage(const ModuleEntry &mod) const
{
	for (size_t i = 0; i < m_peImages.size(); ++i)
	{
		if (m_peImages[i].baseAddress == mod.baseAddress)
		{
			return m_peImages[i].pView != nullptr ? &m_peImages[i] : nullptr;
		}
	}

	MappedPeImage img = {};
	img.baseAddress = mod.baseAddress;
	img.sizeOfImage = mod.sizeOfImage;
	img.hFile = INVALID_HANDLE_VALUE;
	img.hMapping = nullptr;
	img.pView = nullptr;
	img.fileSize = 0;

	int wLen = MultiByteToWideChar(CP_UTF8, 0, mod.path.c_str(), -1, nullptr, 0);
	if (wLen > 0)
	{
		std::vector<wchar_t> wPath(static_cast<size_t>(wLen), L'\0');
		MultiByteToWideChar(CP_UTF8, 0, mod.path.c_str(), -1, &wPath[0], wLen);
		img.hFile = CreateFileW(&wPath[0], GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
		                        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (img.hFile != INVALID_HANDLE_VALUE)
		{
			LARGE_INTEGER li = {};
			if (GetFileSizeEx(img.hFile, &li) && li.QuadPart > 0)
			{
				img.fileSize = static_cast<uint64_t>(li.QuadPart);
				img.hMapping = CreateFileMappingW(img.hFile, nullptr, PAGE_READONLY, 0, 0, nullptr);
				if (img.hMapping != nullptr)
				{
					img.pView = static_cast<const uint8_t*>(
						MapViewOfFile(img.hMapping, FILE_MAP_READ, 0, 0, 0));
				}
			}
		}
	}

	m_peImages.push_back(img);
	return m_peImages.back().pView != nullptr ? &m_peImages.back() : nullptr;
}

bool DumpReader::ReadFromPeImage(uint64_t address, void *pBuffer, uint32_t size, uint32_t &bytesRead) const
{
	for (size_t i = 0; i < m_modules.size(); ++i)
	{
		const ModuleEntry &mod = m_modules[i];
		if (address < mod.baseAddress || address >= mod.baseAddress + mod.sizeOfImage)
		{
			continue;
		}

		const MappedPeImage *pImg = GetOrMapPeImage(mod);
		if (pImg == nullptr || pImg->fileSize < sizeof(IMAGE_DOS_HEADER))
		{
			return false;
		}

		uint32_t rva = static_cast<uint32_t>(address - mod.baseAddress);
		const IMAGE_DOS_HEADER *pDos = reinterpret_cast<const IMAGE_DOS_HEADER*>(pImg->pView);
		if (pDos->e_magic != IMAGE_DOS_SIGNATURE ||
		    static_cast<uint64_t>(pDos->e_lfanew) + sizeof(IMAGE_NT_HEADERS64) > pImg->fileSize)
		{
			return false;
		}

		const IMAGE_NT_HEADERS64 *pNt =
			reinterpret_cast<const IMAGE_NT_HEADERS64*>(pImg->pView + pDos->e_lfanew);
		if (pNt->Signature != IMAGE_NT_SIGNATURE)
		{
			return false;
		}

		if (rva < pNt->OptionalHeader.SizeOfHeaders && rva < pImg->fileSize)
		{
			uint32_t avail = static_cast<uint32_t>(std::min<uint64_t>(pNt->OptionalHeader.SizeOfHeaders - rva, pImg->fileSize - rva));
			uint32_t toCopy = std::min<uint32_t>(size, avail);
			std::memcpy(pBuffer, pImg->pView + rva, toCopy);
			bytesRead = toCopy;
			return true;
		}

		const IMAGE_SECTION_HEADER *pSec = IMAGE_FIRST_SECTION(pNt);
		for (WORD s = 0; s < pNt->FileHeader.NumberOfSections; ++s)
		{
			uint32_t secSize = std::max<uint32_t>(pSec[s].Misc.VirtualSize, pSec[s].SizeOfRawData);
			if (rva >= pSec[s].VirtualAddress && rva < pSec[s].VirtualAddress + secSize)
			{
				uint32_t secOffset = rva - pSec[s].VirtualAddress;
				if (secOffset >= pSec[s].SizeOfRawData)
				{
					return false;
				}
				uint64_t fileOffset = static_cast<uint64_t>(pSec[s].PointerToRawData) + secOffset;
				if (fileOffset >= pImg->fileSize)
				{
					return false;
				}
				uint64_t avail = std::min<uint64_t>(pSec[s].SizeOfRawData - secOffset, pImg->fileSize - fileOffset);
				uint32_t toCopy = static_cast<uint32_t>(std::min<uint64_t>(size, avail));
				std::memcpy(pBuffer, pImg->pView + fileOffset, toCopy);
				bytesRead = toCopy;
				return true;
			}
		}
		return false;
	}
	return false;
}

std::string DumpReader::ReadMiniDumpString(RVA rva) const
{
	if (rva == 0 || static_cast<uint64_t>(rva) + sizeof(ULONG32) > m_fileSize)
	{
		return std::string();
	}
	const MINIDUMP_STRING *pStr = reinterpret_cast<const MINIDUMP_STRING*>(m_pBase + rva);
	if (static_cast<uint64_t>(rva) + sizeof(ULONG32) + pStr->Length > m_fileSize)
	{
		return std::string();
	}
	int wcharCount = static_cast<int>(pStr->Length / sizeof(wchar_t));
	return WideToUtf8(pStr->Buffer, wcharCount);
}

std::string DumpReader::ExtractBaseName(const std::string &fullPath)
{
	size_t pos = fullPath.find_last_of("\\/");
	if (pos == std::string::npos)
	{
		return fullPath;
	}
	return fullPath.substr(pos + 1);
}

void DumpReader::DescribeExceptionCode(uint32_t code, std::string &nameOut, std::string &descOut)
{
	switch (code)
	{
	case 0xC0000005:
		nameOut = "STATUS_ACCESS_VIOLATION";
		descOut = "Illegal memory read/write/execute (null pointer, dangling pointer, or buffer overrun).";
		break;
	case 0xC0000374:
		nameOut = "STATUS_HEAP_CORRUPTION";
		descOut = "Windows heap corruption (double free, heap overrun, or cross-DLL CRT mismatch free).";
		break;
	case 0xC00000FD:
		nameOut = "STATUS_STACK_OVERFLOW";
		descOut = "Thread stack exhausted (infinite recursion or oversized local stack buffer).";
		break;
	case 0xC0000094:
		nameOut = "STATUS_INTEGER_DIVIDE_BY_ZERO";
		descOut = "Integer division by zero.";
		break;
	case 0xC000001D:
		nameOut = "STATUS_ILLEGAL_INSTRUCTION";
		descOut = "Invalid CPU instruction (corrupted function pointer or incompatible ISA).";
		break;
	case 0xC0000409:
		nameOut = "STATUS_STACK_BUFFER_OVERRUN";
		descOut = "Fast-fail / GS stack buffer overrun or CRT invalid parameter / abort.";
		break;
	case 0xE06D7363:
		nameOut = "MSVC_CPP_EXCEPTION";
		descOut = "Unhandled C++ exception thrown via MSVC runtime.";
		break;
	case 0x80000003:
		nameOut = "STATUS_BREAKPOINT";
		descOut = "Hardcoded breakpoint, debug assertion, or manual dump capture.";
		break;
	default:
		nameOut = FormatHex32(code);
		descOut = "Windows structured exception.";
		break;
	}
}
