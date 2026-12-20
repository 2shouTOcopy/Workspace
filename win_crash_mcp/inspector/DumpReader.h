#pragma once

#include "DumpTypes.h"

class DumpReader
{
public:
	DumpReader();
	~DumpReader();

	DumpReader(const DumpReader&) = delete;
	DumpReader& operator=(const DumpReader&) = delete;

	int Open(const std::string &dumpPath, std::string &errorOut);
	void Close();

	bool ReadMemory(uint64_t address, void *pBuffer, uint32_t size, uint32_t &bytesRead) const;
	uint64_t FindModuleBase(uint64_t address) const;
	PVOID FindRuntimeFunction(uint64_t address) const;

	const std::string& GetArchitecture() const { return m_architecture; }
	uint16_t GetProcessorArch() const { return m_processorArch; }
	const ExceptionInfo& GetException() const { return m_exception; }
	const std::vector<ModuleEntry>& GetModules() const { return m_modules; }
	const std::vector<ThreadEntry>& GetThreads() const { return m_threads; }

	static void DescribeExceptionCode(uint32_t code, std::string &nameOut, std::string &descOut);

private:
	struct MappedPeImage
	{
		uint64_t baseAddress;
		uint32_t sizeOfImage;
		HANDLE hFile;
		HANDLE hMapping;
		const uint8_t *pView;
		uint64_t fileSize;
	};

	int ParseSystemInfo();
	int ParseExceptionStream();
	int ParseModuleList();
	int ParseThreadList();
	int ParseMemoryStreams();

	bool ReadFromPeImage(uint64_t address, void *pBuffer, uint32_t size, uint32_t &bytesRead) const;
	const MappedPeImage* GetOrMapPeImage(const ModuleEntry &mod) const;
	void ClosePeImages();

	std::string ReadMiniDumpString(RVA rva) const;
	static std::string ExtractBaseName(const std::string &fullPath);

private:
	HANDLE m_hFile;
	HANDLE m_hMapping;
	const uint8_t *m_pBase;
	uint64_t m_fileSize;

	uint16_t m_processorArch;
	std::string m_architecture;
	ExceptionInfo m_exception;
	std::vector<ModuleEntry> m_modules;
	std::vector<ThreadEntry> m_threads;
	std::vector<MemoryRange> m_memoryRanges;
	mutable std::vector<MappedPeImage> m_peImages;
};
