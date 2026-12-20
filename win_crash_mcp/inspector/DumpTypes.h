#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <dbghelp.h>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

struct MemoryRange
{
	uint64_t startAddress;
	uint64_t dataSize;
	const uint8_t *pData;
};

struct ModuleEntry
{
	std::string path;
	std::string name;
	uint64_t baseAddress;
	uint32_t sizeOfImage;
	uint32_t timeDateStamp;
};

struct ThreadEntry
{
	uint32_t threadId;
	const CONTEXT *pContext;
	uint32_t contextSize;
};

struct ExceptionInfo
{
	bool present;
	uint32_t threadId;
	uint32_t code;
	std::string codeName;
	std::string description;
	uint64_t address;
	std::vector<uint64_t> parameters;
	const CONTEXT *pContext;
	uint32_t contextSize;
};

struct StackFrameInfo
{
	uint32_t index;
	uint64_t address;
	std::string moduleName;
	std::string symbolName;
	uint64_t symbolOffset;
	std::string sourceFile;
	uint32_t sourceLine;
};

struct ThreadStackInfo
{
	uint32_t threadId;
	bool isFaultingThread;
	std::vector<StackFrameInfo> frames;
};

struct RegisterSnapshot
{
	bool valid;
	uint64_t rip;
	uint64_t rsp;
	uint64_t rbp;
	uint64_t rax;
	uint64_t rbx;
	uint64_t rcx;
	uint64_t rdx;
	uint64_t rsi;
	uint64_t rdi;
	uint64_t r8;
	uint64_t r9;
};

struct DumpAnalysisReport
{
	bool success;
	std::string errorMessage;
	std::string dumpPath;
	std::string architecture;
	std::string symbolSearchPath;
	ExceptionInfo exception;
	RegisterSnapshot registers;
	std::vector<ThreadStackInfo> threads;
	std::vector<ModuleEntry> modules;
};

inline std::string WideToUtf8(const wchar_t *pWide, int charCount = -1)
{
	if (pWide == nullptr || charCount == 0)
	{
		return std::string();
	}
	int required = WideCharToMultiByte(CP_UTF8, 0, pWide, charCount, nullptr, 0, nullptr, nullptr);
	if (required <= 0)
	{
		return std::string();
	}
	std::string result(static_cast<size_t>(required), '\0');
	WideCharToMultiByte(CP_UTF8, 0, pWide, charCount, &result[0], required, nullptr, nullptr);
	if (!result.empty() && result.back() == '\0')
	{
		result.pop_back();
	}
	return result;
}

inline std::string AnsiToUtf8(const char *pAnsi)
{
	if (pAnsi == nullptr || pAnsi[0] == '\0')
	{
		return std::string();
	}
	int wLen = MultiByteToWideChar(CP_ACP, 0, pAnsi, -1, nullptr, 0);
	if (wLen <= 0)
	{
		return std::string(pAnsi);
	}
	std::vector<wchar_t> wide(static_cast<size_t>(wLen));
	MultiByteToWideChar(CP_ACP, 0, pAnsi, -1, &wide[0], wLen);
	return WideToUtf8(&wide[0], -1);
}

inline std::string FormatHex64(uint64_t value)
{
	char buf[32] = {};
	_snprintf_s(buf, sizeof(buf), _TRUNCATE, "0x%016llx", static_cast<unsigned long long>(value));
	return std::string(buf);
}

inline std::string FormatHex32(uint32_t value)
{
	char buf[16] = {};
	_snprintf_s(buf, sizeof(buf), _TRUNCATE, "0x%08x", value);
	return std::string(buf);
}

inline std::string JsonEscape(const std::string &input)
{
	std::string out;
	out.reserve(input.size() + 16);
	for (size_t i = 0; i < input.size(); ++i)
	{
		unsigned char c = static_cast<unsigned char>(input[i]);
		switch (c)
		{
		case '\"': out += "\\\""; break;
		case '\\': out += "\\\\"; break;
		case '\b': out += "\\b"; break;
		case '\f': out += "\\f"; break;
		case '\n': out += "\\n"; break;
		case '\r': out += "\\r"; break;
		case '\t': out += "\\t"; break;
		default:
			if (c < 0x20)
			{
				char hex[8] = {};
				_snprintf_s(hex, sizeof(hex), _TRUNCATE, "\\u%04x", c);
				out += hex;
			}
			else
			{
				out.push_back(static_cast<char>(c));
			}
			break;
		}
	}
	return out;
}
