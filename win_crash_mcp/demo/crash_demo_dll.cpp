#include "crash_demo_dll.h"

#include <cstdio>

int ProcessCameraFrame(const CameraFrameHeader *pFrame)
{
	// Deliberate bug for crash demo: missing null check before reading pFrame->pPixels
	volatile uint8_t firstByte = pFrame->pPixels[0];
	return static_cast<int>(firstByte) + static_cast<int>(pFrame->width);
}

int ComputeRoiBlocks(int totalWidth, int blockWidth)
{
	// Deliberate bug for crash demo: integer divide by zero when blockWidth == 0
	return totalWidth / blockWidth;
}

int RecursiveAlgoPass(int depth)
{
	volatile char stackPad[4096];
	stackPad[0] = static_cast<char>(depth & 0xFF);
	return RecursiveAlgoPass(depth + 1) + static_cast<int>(stackPad[0]);
}

int FramePipelineDemo::RunStage(const CameraFrameHeader *pFrame)
{
	return ProcessCameraFrame(pFrame);
}
