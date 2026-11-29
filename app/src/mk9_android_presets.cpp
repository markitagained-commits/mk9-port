/**
 * @file    mk9_android_presets.cpp
 * @brief   Android quality presets (low / medium / high), picked at start from the phone's RAM and SoC
 *
 * android-port (2026-11-28). Android phones range from 3 GB budget Mali-G52 handsets to 16 GB flagships, so the
 * port carries three presets instead of the Switch's single tuned configuration. mk9_quality_preset = "auto"
 * (the default in the mk9.toml the app writes on first start) picks one at every start; "low", "medium" or
 * "high" forces it. Any key the player sets in mk9.toml wins over the preset, key by key (the preset only fills
 * keys still at their default).
 *
 *              low          low720         medium         high
 *   render     480p (renut) 720p           720p           720p
 *   fps cap    30           30             60             60
 *   GPU budget 256 MB       320 MB         384 MB         512 MB (the Switch's mk9_deko3d_memory_budget_mb)
 *   reserve    96 MB        112 MB         128 MB         192 MB (banjo_renut_textures_reserve_mb)
 *
 * low720 ("Low 720p30", 2026-11-28): the low tier's 30 fps at 720p, for 4 GB phones whose GPU holds 720p at 30
 * (fill rate halves at 30 fps); chosen by hand or from the settings menu, never by auto.
 *   MSAA       off                  off                off (the game's own; 2x is a manual option)
 *
 * Auto: RAM <= 4.5 GB, or a SoC known to carry a 2-core Mali/PowerVR class GPU -> low; RAM <= 6.5 GB -> medium;
 * otherwise high. Target for low: total app RSS ~1.4-1.6 GB (docs/android.md, "Memory").
 */

#include <rex/platform.h>

#if REX_PLATFORM_ANDROID

#include <sys/system_properties.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <string>
#include <string_view>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/main_android.h>

REXCVAR_DECLARE(int32_t, mk9_fps_cap);  // renut_engine/gpu/backend/present.cpp

REXCVAR_DEFINE_STRING(mk9_quality_preset, "auto", "MK9/Android",
                      "Quality preset: auto (from the phone's RAM and SoC at each start), low (360p, 256 MB GPU budget), "
                      "low720 (540p, 320 MB; name kept for old mk9.toml files), medium (720p, 384 MB) or high "
                      "(720p, 512 MB); all paced at 60 fps. Keys set in mk9.toml win over the preset")
    .allowed({"auto", "low", "low720", "medium", "high"});

namespace mk9::android {

namespace {

std::string Property(const char* name) {
  char value[PROP_VALUE_MAX] = {};
  __system_property_get(name, value);
  std::string s(value);
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
  return s;
}

// SoCs whose GPU is a 2-core Mali-G52/G57/G68 or a PowerVR GE8320-class part: too little fill rate for 720p60
// with MK9's post-processing, whatever the RAM. Matched as substrings of ro.soc.model / ro.board.platform /
// ro.hardware.
constexpr std::array<std::string_view, 14> kLowGpuSocs = {
    "mt6789",   // Helio G99 (Mali-G57 MC2): Galaxy A16 4G/A15, many budget phones
    "mt6768",   // Helio G85/G88 (Mali-G52 MC2)
    "mt6769",   // Helio G80/G85
    "mt6785",   // Helio G90/G95 (Mali-G76 MC4, borderline)
    "mt6833",   // Dimensity 700/6020 (Mali-G57 MC2)
    "mt6835",   // Dimensity 6100+/6300 (Mali-G57 MC2): Galaxy A16 5G (some regions)
    "s5e8535",  // Exynos 1330 (Mali-G68 MP2): Galaxy A16 5G, A14 5G
    "exynos850", "s5e3830",  // Exynos 850 (Mali-G52 MP1)
    "sm6225",   // Snapdragon 680 (Adreno 610)
    "sm4350",   // Snapdragon 480 (Adreno 619)
    "sm4375",   // Snapdragon 4 Gen 1
    "ums9230",  // Unisoc T606/T616 (Mali-G57 MP1)
    "mt6765",   // Helio G35/P35 (PowerVR GE8320)
};

bool KnownLowGpu(const std::string& soc) {
  for (auto id : kLowGpuSocs) {
    if (soc.find(id) != std::string::npos) return true;
  }
  return false;
}

void SetUnlessPlayerSet(const char* name, const std::string& value) {
  if (!rex::cvar::HasNonDefaultValue(name)) {
    rex::cvar::SetFlagByName(name, value);
  }
}

}  // namespace

void ApplyQualityPreset() {
  std::string preset = REXCVAR_GET(mk9_quality_preset);
  const uint64_t ram = rex::GetAndroidTotalMemory();
  const std::string soc = Property("ro.soc.model") + "|" + Property("ro.board.platform") + "|" +
                          Property("ro.hardware");
  if (preset == "auto") {
    const double gb = double(ram) / (1024.0 * 1024.0 * 1024.0);
    // totalram excludes the kernel's carve-outs: a "4 GB" phone reports ~3.6, a "6 GB" one ~5.5.
    if (gb <= 4.5 || KnownLowGpu(soc)) {
      preset = "low";
    } else if (gb <= 6.5) {
      preset = "medium";
    } else {
      preset = "high";
    }
  }
  struct Values {
    const char* resolution;
    int fps_cap, budget_mb, reserve_mb;
  };
  // android-port (2026-11-29, owner): MK9's logic runs at 60, so every preset paces at 60 (a 30 cap changed the game's
  // speed/timing); the low presets reach it with a lower render resolution and GPU budget instead.
  const Values v = preset == "low"      ? Values{"360p", 60, 256, 96}
                   : preset == "low720" ? Values{"540p", 60, 320, 112}
                   : preset == "medium" ? Values{"720p", 60, 384, 128}
                                        : Values{"720p", 60, 512, 192};
  SetUnlessPlayerSet("renut_resolution", v.resolution);
  SetUnlessPlayerSet("mk9_fps_cap", std::to_string(v.fps_cap));
  // MK9 runs its logic at 60: any other cap (an older mk9.toml's 30 or 45) slows the game; only 60 or 0 (uncapped,
  // for testing) are taken.
  if (const int32_t cap = REXCVAR_GET(mk9_fps_cap); cap != 0 && cap != 60) {
    REXLOG_WARN("[android] mk9_fps_cap = {} is not supported (the game's logic runs at 60): using 60", cap);
    rex::cvar::SetFlagByName("mk9_fps_cap", "60");
  }
  SetUnlessPlayerSet("mk9_gpu_memory_budget_mb", std::to_string(v.budget_mb));
  SetUnlessPlayerSet("banjo_renut_textures_reserve_mb", std::to_string(v.reserve_mb));
  REXLOG_WARN("[android] quality preset {} ({}; RAM {} MB, SoC \"{}\"): render {}, fps cap {}, GPU budget {} MB, "
              "texture reserve {} MB (keys set in mk9.toml win)",
              preset, REXCVAR_GET(mk9_quality_preset) == "auto" ? "auto" : "forced", ram >> 20, soc,
              v.resolution, v.fps_cap, v.budget_mb, v.reserve_mb);
}

}  // namespace mk9::android

#endif  // REX_PLATFORM_ANDROID
