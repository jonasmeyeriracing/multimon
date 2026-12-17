// Optional CPU-side FPS limiter, independent of vsync.
#pragma once

#include "common.h"

class FrameLimiter
{
public:
    FrameLimiter();
    ~FrameLimiter();
    FrameLimiter(const FrameLimiter&) = delete;
    FrameLimiter& operator=(const FrameLimiter&) = delete;

    // Blocks until the next frame is due.
    void Wait(double targetFps);

    // Blocks until this QPC time, precisely.
    void WaitUntil(double deadline);

private:
    HANDLE m_timer = nullptr;
    double m_ticksPerSecond = 0.0;
    double m_spinSeconds = 0.0;
    double m_deadline = 0.0;
};
