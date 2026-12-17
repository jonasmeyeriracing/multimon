// Everything the debug UI can change while running.
#pragma once

enum class LineMotion
{
    ConstantSpeed,
    FixedStep,
};

enum class PresentMode
{
    OneSwapChain,
    ThreeSwapChains,
};

enum class PresentTiming
{
    RightAway,
    AfterGpu,
    AfterGpuClearOfVsync,
};

struct Settings
{
    // Displays
    bool trackDisplays = true;

    // Present
    PresentMode presentMode = PresentMode::OneSwapChain;
    int syncInterval = 1;
    bool allowTearing = false;
    int bufferCount = 3;
    int maxFrameLatency = 1;
    bool limitFps = false;
    float targetFps = 144.0f;
    PresentTiming presentTiming = PresentTiming::RightAway;
    float vsyncGuardMs = 1.0f;
    bool markFullscreen = false;

    // Views
    float horizontalFovDegrees = 50.0f;
    float sideYawDegrees = 50.0f;
    bool lockYawToFov = true;

    // Scene
    bool pauseAnimation = false;
    float animationSpeed = 1.0f;
    int sphereCount = 64;

    // Sync line
    bool showSyncLine = false;
    int lineThickness = 160;
    LineMotion lineMotion = LineMotion::ConstantSpeed;
    float lineSpeed = 2000.0f;
    int lineStep = 200;
    float lineColour[3] = { 1.0f, 1.0f, 1.0f };
    bool blackBackground = false;

    bool showUi = true;
};
