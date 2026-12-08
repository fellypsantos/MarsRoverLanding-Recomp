// marsrover - real Kinect for Xbox 360 through the Kinect for Windows runtime
// 1.8 (Phase 5). Kinect10.dll is loaded at run time, so the game still starts
// without it and falls back to the gamepad's synthetic skeleton.
//
// A background thread opens the first sensor, enables skeleton tracking,
// smooths each frame (NuiTransformSmooth) and keeps the latest one here, along
// with the latest depth image (step 5.2). No
// rex headers: tools\kinect_probe builds this file on its own.
#pragma once

#include <atomic>
#include <cstdint>

namespace kinect {

constexpr uint32_t kSkeletonCount = 6;
constexpr uint32_t kJointCount = 20;
constexpr uint32_t kTracked = 2;  // NUI_SKELETON_TRACKED

struct Vec4 {
  float x, y, z, w;
};

// The PC SDK's NUI_SKELETON_DATA / NUI_SKELETON_FRAME (NuiSensor.h), byte for
// byte. Unlike the console, Vector4 is only 4-byte aligned here, so a skeleton
// is 0x1B4 bytes instead of 0x1C0.
struct SkeletonSlot {
  uint32_t eTrackingState;
  uint32_t dwTrackingID;
  uint32_t dwEnrollmentIndex;
  uint32_t dwUserIndex;
  Vec4 Position;
  Vec4 SkeletonPositions[kJointCount];
  uint32_t eSkeletonPositionTrackingState[kJointCount];
  uint32_t dwQualityFlags;
};
static_assert(sizeof(SkeletonSlot) == 0x1B4);

struct SkeletonFrame {
  int64_t liTimeStamp;
  uint32_t dwFrameNumber;
  uint32_t dwFlags;
  Vec4 vFloorClipPlane;
  Vec4 vNormalToGravity;
  SkeletonSlot SkeletonData[kSkeletonCount];
};
static_assert(sizeof(SkeletonFrame) == 0xA68);

enum class Status {
  kOff,          // turned off in the settings (marsrover.kinect)
  kNoRuntime,    // Kinect10.dll missing (runtime 1.8 not installed)
  kNoSensor,     // runtime present, no sensor (or it failed to start)
  kRunning,      // frames are arriving
};

// Logging hook (the game routes it to its log; the probe prints it).
using LogFn = void (*)(const char* line);
void SetLogger(LogFn fn);

// Options, read live by the worker (step 6.2: the game's settings window sets
// them; the probe keeps the defaults). Turning `enabled` off shuts the sensor
// down, so another program can use it; changing `depth` restarts the sensor.
struct Options {
  std::atomic<bool> enabled{true};
  std::atomic<bool> smooth{true};
  std::atomic<bool> depth{true};
  std::atomic<bool> tilt{true};      // motor requests (the game's and ours)
  std::atomic<bool> autotilt{true};  // our automatic framing
};
Options& GetOptions();

// Starts the worker thread once. Cheap to call every frame.
void Start();

Status GetStatus();
const char* StatusName(Status s);

// Copies the latest frame if it is newer than *seq (and updates *seq).
// Returns false when there is nothing new.
bool Latest(SkeletonFrame* out, uint64_t* seq);

// Milliseconds since the last frame arrived (a large number when none yet).
uint32_t MsSinceLastFrame();

// Number of skeletons with eTrackingState == TRACKED in a frame.
uint32_t TrackedCount(const SkeletonFrame& f);

// Players tracked in the latest frame (0 when the sensor is not running).
uint32_t LastTrackedCount();

// Step 5.2: depth image with player index, as the console delivers it
// (each pixel = depth_mm << 3 | player, player 1-6 = skeleton slot + 1).
// Always 640x480: a 320x240 stream is upscaled. Options::depth off leaves
// the depth stream closed.
constexpr uint32_t kDepthWidth = 640;
constexpr uint32_t kDepthHeight = 480;

// Copies the latest depth image (kDepthWidth * kDepthHeight host-order
// pixels) if it is newer than *seq. Returns false when there is nothing new.
bool LatestDepth(uint16_t* out, uint64_t* seq);

// True while depth frames are arriving (one in the last second).
bool DepthRunning();

// Tilt motor. The request is applied by a helper thread (the SDK blocks while
// the motor moves and refuses more than ~15 moves in 20 s), at most once per
// 1.5 s; the latest request wins. Options::tilt off ignores requests.
// Angles in degrees, -27..27, relative to gravity.
void RequestElevation(int degrees);

// Last angle read from the sensor. Returns false if no sensor is running.
bool GetElevation(int* degrees);

}  // namespace kinect
