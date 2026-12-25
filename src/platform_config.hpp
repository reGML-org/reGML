#pragma once

#include <cstddef>
#include <string_view>

namespace regml::platform {

#if REGML_DSI
inline constexpr std::string_view kName = "dsi";
inline constexpr bool kLowMemory = true;
inline constexpr bool kHasGpuBackend = true;
inline constexpr bool kHasShaders = false;
inline constexpr bool kUsesTexpack = true;
inline constexpr bool kDefaultHardwareRenderer = true;
inline constexpr bool kStreamStrings = true;
inline constexpr std::size_t kPageCacheLimitBytes = 256ULL * 1024;
inline constexpr std::size_t kRegionCacheLimitBytes = 64ULL * 1024;
inline constexpr std::size_t kDecodedAudioLimitBytes = 128ULL * 1024;
#elif REGML_WII
inline constexpr std::string_view kName = "wii";
inline constexpr bool kLowMemory = true;
inline constexpr bool kHasGpuBackend = true;
inline constexpr bool kHasShaders = false;
inline constexpr bool kUsesTexpack = false;
inline constexpr bool kDefaultHardwareRenderer = true;
inline constexpr bool kStreamStrings = true;
inline constexpr std::size_t kPageCacheLimitBytes = 2ULL * 1024 * 1024;
inline constexpr std::size_t kRegionCacheLimitBytes = 512ULL * 1024;
inline constexpr std::size_t kDecodedAudioLimitBytes = 128ULL * 1024;
#elif REGML_WIIU
inline constexpr std::string_view kName = "wiiu";
inline constexpr bool kLowMemory = false;
inline constexpr bool kHasGpuBackend = true;
inline constexpr bool kHasShaders = false;
inline constexpr bool kUsesTexpack = false;
inline constexpr bool kDefaultHardwareRenderer = true;
inline constexpr bool kStreamStrings = false;
inline constexpr std::size_t kPageCacheLimitBytes = 96ULL * 1024 * 1024;
inline constexpr std::size_t kRegionCacheLimitBytes = 16ULL * 1024 * 1024;
inline constexpr std::size_t kDecodedAudioLimitBytes = 1024ULL * 1024;
#elif REGML_ANDROID
inline constexpr std::string_view kName = "android";
inline constexpr bool kLowMemory = REGML_LOW_MEMORY != 0;
inline constexpr bool kHasGpuBackend = REGML_GLMODERN != 0;
inline constexpr bool kHasShaders = REGML_GLMODERN != 0;
inline constexpr bool kUsesTexpack = false;
inline constexpr bool kDefaultHardwareRenderer = false;
inline constexpr bool kStreamStrings = REGML_LOW_MEMORY != 0;
inline constexpr std::size_t kPageCacheLimitBytes = REGML_LOW_MEMORY ? (2ULL * 1024 * 1024) : 0;
inline constexpr std::size_t kRegionCacheLimitBytes = REGML_LOW_MEMORY ? (512ULL * 1024) : 0;
inline constexpr std::size_t kDecodedAudioLimitBytes = 1024ULL * 1024;
#elif REGML_WEB
inline constexpr std::string_view kName = "web";
inline constexpr bool kLowMemory = REGML_LOW_MEMORY != 0;
inline constexpr bool kHasGpuBackend = REGML_GLMODERN != 0;
inline constexpr bool kHasShaders = REGML_GLMODERN != 0;
inline constexpr bool kUsesTexpack = false;
inline constexpr bool kDefaultHardwareRenderer = false;
inline constexpr bool kStreamStrings = REGML_LOW_MEMORY != 0;
inline constexpr std::size_t kPageCacheLimitBytes = REGML_LOW_MEMORY ? (2ULL * 1024 * 1024) : 0;
inline constexpr std::size_t kRegionCacheLimitBytes = REGML_LOW_MEMORY ? (512ULL * 1024) : 0;
inline constexpr std::size_t kDecodedAudioLimitBytes = 1024ULL * 1024;
#else
inline constexpr std::string_view kName = "desktop";
inline constexpr bool kLowMemory = REGML_LOW_MEMORY != 0;
inline constexpr bool kHasGpuBackend = REGML_GLMODERN != 0;
inline constexpr bool kHasShaders = REGML_GLMODERN != 0;
inline constexpr bool kUsesTexpack = false;
inline constexpr bool kDefaultHardwareRenderer = true;
inline constexpr bool kStreamStrings = REGML_LOW_MEMORY != 0;
inline constexpr std::size_t kPageCacheLimitBytes = REGML_LOW_MEMORY ? (2ULL * 1024 * 1024) : 0;
inline constexpr std::size_t kRegionCacheLimitBytes = REGML_LOW_MEMORY ? (512ULL * 1024) : 0;
inline constexpr std::size_t kDecodedAudioLimitBytes = 1024ULL * 1024;
#endif

} // namespace regml::platform
