#include "DumpReader.h"
#include "StackResolver.h"
#include "ProcessRunner.h"

#include <cstdlib>
#include <iostream>
#include <sstream>

static void PrintReportJson(const DumpAnalysisReport &r)
{
	std::ostringstream os;
	os << "{\n";
	os << "  \"success\": " << (r.success ? "true" : "false") << ",\n";
	os << "  \"error\": \"" << JsonEscape(r.errorMessage) << "\",\n";
	os << "  \"dump_path\": \"" << JsonEscape(r.dumpPath) << "\",\n";
	os << "  \"architecture\": \"" << JsonEscape(r.architecture) << "\",\n";
	os << "  \"symbol_search_path\": \"" << JsonEscape(r.symbolSearchPath) << "\",\n";

	os << "  \"exception\": {\n";
	os << "    \"present\": " << (r.exception.present ? "true" : "false") << ",\n";
	os << "    \"thread_id\": " << r.exception.threadId << ",\n";
	os << "    \"code\": \"" << FormatHex32(r.exception.code) << "\",\n";
	os << "    \"code_name\": \"" << JsonEscape(r.exception.codeName) << "\",\n";
	os << "    \"description\": \"" << JsonEscape(r.exception.description) << "\",\n";
	os << "    \"address\": \"" << FormatHex64(r.exception.address) << "\",\n";
	os << "    \"parameters\": [";
	for (size_t i = 0; i < r.exception.parameters.size(); ++i)
	{
		if (i > 0) os << ", ";
		os << "\"" << FormatHex64(r.exception.parameters[i]) << "\"";
	}
	os << "]\n  },\n";

	os << "  \"registers\": {\n";
	os << "    \"valid\": " << (r.registers.valid ? "true" : "false") << ",\n";
	os << "    \"rip\": \"" << FormatHex64(r.registers.rip) << "\",\n";
	os << "    \"rsp\": \"" << FormatHex64(r.registers.rsp) << "\",\n";
	os << "    \"rbp\": \"" << FormatHex64(r.registers.rbp) << "\",\n";
	os << "    \"rax\": \"" << FormatHex64(r.registers.rax) << "\",\n";
	os << "    \"rbx\": \"" << FormatHex64(r.registers.rbx) << "\",\n";
	os << "    \"rcx\": \"" << FormatHex64(r.registers.rcx) << "\",\n";
	os << "    \"rdx\": \"" << FormatHex64(r.registers.rdx) << "\"\n";
	os << "  },\n";

	os << "  \"threads\": [\n";
	for (size_t t = 0; t < r.threads.size(); ++t)
	{
		const ThreadStackInfo &th = r.threads[t];
		os << "    {\n";
		os << "      \"thread_id\": " << th.threadId << ",\n";
		os << "      \"is_faulting_thread\": " << (th.isFaultingThread ? "true" : "false") << ",\n";
		os << "      \"frames\": [\n";
		for (size_t f = 0; f < th.frames.size(); ++f)
		{
			const StackFrameInfo &fr = th.frames[f];
			os << "        {";
			os << "\"index\": " << fr.index << ", ";
			os << "\"address\": \"" << FormatHex64(fr.address) << "\", ";
			os << "\"module\": \"" << JsonEscape(fr.moduleName) << "\", ";
			os << "\"symbol\": \"" << JsonEscape(fr.symbolName) << "\", ";
			os << "\"offset\": \"" << FormatHex64(fr.symbolOffset) << "\", ";
			os << "\"source_file\": \"" << JsonEscape(fr.sourceFile) << "\", ";
			os << "\"source_line\": " << fr.sourceLine;
			os << "}" << (f + 1 < th.frames.size() ? "," : "") << "\n";
		}
		os << "      ]\n";
		os << "    }" << (t + 1 < r.threads.size() ? "," : "") << "\n";
	}
	os << "  ],\n";

	os << "  \"modules\": [\n";
	for (size_t m = 0; m < r.modules.size(); ++m)
	{
		const ModuleEntry &mod = r.modules[m];
		os << "    {";
		os << "\"name\": \"" << JsonEscape(mod.name) << "\", ";
		os << "\"path\": \"" << JsonEscape(mod.path) << "\", ";
		os << "\"base\": \"" << FormatHex64(mod.baseAddress) << "\", ";
		os << "\"size\": " << mod.sizeOfImage;
		os << "}" << (m + 1 < r.modules.size() ? "," : "") << "\n";
	}
	os << "  ]\n";
	os << "}\n";

	std::cout << os.str();
}

static void PrintRunResultJson(const RunCaptureResult &res)
{
	std::ostringstream os;
	os << "{\n";
	os << "  \"launched\": " << (res.launched ? "true" : "false") << ",\n";
	os << "  \"crashed\": " << (res.crashed ? "true" : "false") << ",\n";
	os << "  \"timed_out\": " << (res.timedOut ? "true" : "false") << ",\n";
	os << "  \"exit_code\": \"" << FormatHex32(res.exitCode) << "\",\n";
	os << "  \"exception_code\": \"" << FormatHex32(res.exceptionCode) << "\",\n";
	os << "  \"exception_name\": \"" << JsonEscape(res.exceptionName) << "\",\n";
	os << "  \"dump_path\": \"" << JsonEscape(res.dumpPath) << "\",\n";
	os << "  \"error\": \"" << JsonEscape(res.errorMessage) << "\"\n";
	os << "}\n";
	std::cout << os.str();
}

static std::string GetArgValue(const std::vector<std::string> &args, const std::string &flag)
{
	for (size_t i = 1; i + 1 < args.size(); ++i)
	{
		if (flag == args[i])
		{
			return args[i + 1];
		}
	}
	return std::string();
}

static bool HasFlag(const std::vector<std::string> &args, const std::string &flag)
{
	for (size_t i = 1; i < args.size(); ++i)
	{
		if (flag == args[i])
		{
			return true;
		}
	}
	return false;
}

int wmain(int argc, wchar_t **wargv)
{
	SetConsoleOutputCP(CP_UTF8);

	std::vector<std::string> args;
	args.reserve(static_cast<size_t>(argc));
	for (int i = 0; i < argc; ++i)
	{
		args.push_back(WideToUtf8(wargv[i], -1));
	}

	if (HasFlag(args, "--analyze"))
	{
		std::string dumpPath = GetArgValue(args, "--dump");
		std::string symPaths = GetArgValue(args, "--symbols");
		bool allThreads = HasFlag(args, "--all-threads");
		std::string maxFramesStr = GetArgValue(args, "--max-frames");
		uint32_t maxFrames = maxFramesStr.empty() ? 48 : static_cast<uint32_t>(std::atoi(maxFramesStr.c_str()));

		DumpAnalysisReport report = {};
		report.dumpPath = dumpPath;
		if (dumpPath.empty())
		{
			report.success = false;
			report.errorMessage = "Missing required --dump <path>";
			PrintReportJson(report);
			return 1;
		}

		DumpReader reader;
		std::string openErr;
		if (reader.Open(dumpPath, openErr) != 0)
		{
			report.success = false;
			report.errorMessage = openErr;
			PrintReportJson(report);
			return 2;
		}

		StackResolver resolver;
		int rc = resolver.Analyze(reader, dumpPath, symPaths, allThreads, maxFrames, report);
		PrintReportJson(report);
		return rc == 0 ? 0 : 3;
	}

	if (HasFlag(args, "--run"))
	{
		std::string exePath = GetArgValue(args, "--exe");
		std::string runArgs = GetArgValue(args, "--args");
		std::string workDir = GetArgValue(args, "--cwd");
		std::string dumpOut = GetArgValue(args, "--dump-out");
		std::string timeoutStr = GetArgValue(args, "--timeout-ms");
		uint32_t timeoutMs = timeoutStr.empty() ? 15000 : static_cast<uint32_t>(std::atoi(timeoutStr.c_str()));

		RunCaptureResult res = {};
		if (exePath.empty() || dumpOut.empty())
		{
			res.errorMessage = "Missing required --exe <path> and --dump-out <path>";
			PrintRunResultJson(res);
			return 1;
		}

		int rc = ProcessRunner::RunAndCapture(exePath, runArgs, workDir, dumpOut, timeoutMs, res);
		PrintRunResultJson(res);
		return rc == 0 ? 0 : 2;
	}

	std::cerr << "Usage:\n"
	          << "  win_dump_inspector --analyze --dump <file.dmp> [--symbols <dirs>] [--all-threads] [--max-frames N]\n"
	          << "  win_dump_inspector --run --exe <app.exe> --dump-out <out.dmp> [--args \"...\"] [--cwd <dir>] [--timeout-ms N]\n";
	return 1;
}
