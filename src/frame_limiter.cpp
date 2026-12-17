// Sleeps on a waitable timer, then spins on QPC up to an ideal deadline.
#include "frame_limiter.h"

namespace
{
    double QpcNow()
    {
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        return double(now.QuadPart);
    }
}

FrameLimiter::FrameLimiter()
{
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    m_ticksPerSecond = double(frequency.QuadPart);

    // The spin has to cover how late each kind of timer can wake up.
    m_timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    m_spinSeconds = 0.0015;
    if (!m_timer)
    {
        // Windows before 10 1803 only has timers that follow the 15.6 ms system tick.
        m_timer = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
        m_spinSeconds = 0.016;
    }
}

FrameLimiter::~FrameLimiter()
{
    if (m_timer)
        CloseHandle(m_timer);
}

void FrameLimiter::Wait(double targetFps)
{
    // Advancing from the previous deadline, not from now, keeps the average rate exact.
    const double period = m_ticksPerSecond / targetFps;
    m_deadline += period;

    const double now = QpcNow();
    if (now - m_deadline > period)
    {
        // Too far behind after a stall or a pause, so restart here instead of catching up.
        m_deadline = now;
        return;
    }

    const double sleepSeconds = (m_deadline - now) / m_ticksPerSecond - m_spinSeconds;
    if (m_timer && sleepSeconds > 0.0)
    {
        // Negative due times are relative, in units of 100 ns.
        LARGE_INTEGER dueTime;
        dueTime.QuadPart = -LONGLONG(sleepSeconds * 1e7);
        if (SetWaitableTimer(m_timer, &dueTime, 0, nullptr, nullptr, FALSE))
            WaitForSingleObject(m_timer, INFINITE);
    }
    while (QpcNow() < m_deadline)
        YieldProcessor();
}
