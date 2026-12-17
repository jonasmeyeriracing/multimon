// Everything the debug UI can change while running.
#pragma once

struct Settings
{
    // Present
    int syncInterval = 1;
    bool allowTearing = false;
    int bufferCount = 3;
    int maxFrameLatency = 1;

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
    int lineThickness = 80;
    float lineSpeed = 2000.0f;
    float lineColour[3] = { 1.0f, 1.0f, 1.0f };
    bool blackBackground = false;

    bool showUi = true;
};
