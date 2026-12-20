#include "WinMiniDump.h"
#include "crash_demo_dll.h"

#include <cstdio>
#include <cstring>
#include <string>

struct DeadlockPair
{
	CRITICAL_SECTION lockA;
	CRITICAL_SECTION lockB;
	HANDLE readyEvent;
};

static DWORD WINAPI WorkerLockBThenA(LPVOID pParam)
{
	DeadlockPair *pPair = static_cast<DeadlockPair*>(pParam);
	EnterCriticalSection(&pPair->lockB);
	SetEvent(pPair->readyEvent);
	Sleep(200);
	EnterCriticalSection(&pPair->lockA);
	LeaveCriticalSection(&pPair->lockA);
	LeaveCriticalSection(&pPair->lockB);
	return 0;
}

static int TriggerDeadlockScenario()
{
	DeadlockPair pair = {};
	InitializeCriticalSection(&pair.lockA);
	InitializeCriticalSection(&pair.lockB);
	pair.readyEvent = CreateEventA(nullptr, TRUE, FALSE, nullptr);

	HANDLE hWorker = CreateThread(nullptr, 0, &WorkerLockBThenA, &pair, 0, nullptr);
	WaitForSingleObject(pair.readyEvent, 2000);

	EnterCriticalSection(&pair.lockA);
	Sleep(200);
	EnterCriticalSection(&pair.lockB);

	LeaveCriticalSection(&pair.lockB);
	LeaveCriticalSection(&pair.lockA);
	WaitForSingleObject(hWorker, INFINITE);
	CloseHandle(hWorker);
	CloseHandle(pair.readyEvent);
	DeleteCriticalSection(&pair.lockA);
	DeleteCriticalSection(&pair.lockB);
	return 0;
}

static int RunPipelineWithNullFrame()
{
	const CameraFrameHeader *pMissingFrame = nullptr;
	return FramePipelineDemo::RunStage(pMissingFrame);
}

int main(int argc, char **argv)
{
	std::string mode = (argc >= 2) ? argv[1] : "ok";
	std::string dumpDir = (argc >= 3) ? argv[2] : "dumps";

	WinMiniDump::Install(dumpDir, "crash_demo");

	if (mode == "ok")
	{
		uint8_t pixelBuf[16] = { 42 };
		CameraFrameHeader frame = { 1, 640, 480, 640, pixelBuf };
		int score = FramePipelineDemo::RunStage(&frame);
		std::printf("[crash_demo] ok score=%d\n", score);
		return 0;
	}
	if (mode == "null_deref")
	{
		return RunPipelineWithNullFrame();
	}
	if (mode == "div_zero")
	{
		return ComputeRoiBlocks(1920, 0);
	}
	if (mode == "stack_overflow")
	{
		return RecursiveAlgoPass(1);
	}
	if (mode == "deadlock")
	{
		return TriggerDeadlockScenario();
	}

	std::fprintf(stderr, "Usage: crash_demo.exe <ok|null_deref|div_zero|stack_overflow|deadlock> [dump_dir]\n");
	return 1;
}
