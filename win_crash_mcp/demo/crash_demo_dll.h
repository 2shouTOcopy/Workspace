#pragma once

#include <cstdint>

#ifdef CRASH_DEMO_DLL_EXPORTS
#define CRASH_DEMO_API __declspec(dllexport)
#else
#define CRASH_DEMO_API __declspec(dllimport)
#endif

struct CameraFrameHeader
{
	uint32_t frameId;
	uint32_t width;
	uint32_t height;
	uint32_t stride;
	uint8_t *pPixels;
};

extern "C"
{
	CRASH_DEMO_API int ProcessCameraFrame(const CameraFrameHeader *pFrame);
	CRASH_DEMO_API int ComputeRoiBlocks(int totalWidth, int blockWidth);
	CRASH_DEMO_API int RecursiveAlgoPass(int depth);
}

class CRASH_DEMO_API FramePipelineDemo
{
public:
	static int RunStage(const CameraFrameHeader *pFrame);
};
