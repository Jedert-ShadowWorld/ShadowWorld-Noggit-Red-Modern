// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <string_view>
#include <vector>

namespace Noggit::Rendering
{
  struct WmoLiquidDraw;
  struct WmoTransparency;
  enum class WmoLodMode { primary, one, two, three, distance };

  constexpr WmoLodMode wmoLodMode(std::string_view value)
  {
    if (value == "distance") return WmoLodMode::distance;
    if (value == "1") return WmoLodMode::one;
    if (value == "2") return WmoLodMode::two;
    if (value == "3") return WmoLodMode::three;
    // Unknown, "0", "off" and "auto" all keep the existing editor default.
    return WmoLodMode::primary;
  }

  // Use different thresholds for entering and leaving each level. A new
  // instance has no history and uses the nominal thresholds on its first draw.
  inline unsigned wmoScreenLevel(float pixels, unsigned previous = 4)
  {
    if (!std::isfinite(pixels) || pixels <= 0.f) return 0;
    constexpr std::array<float, 3> cuts{256.f, 96.f, 32.f};
    unsigned level = 0;
    while (level < cuts.size())
    {
      float const factor = previous > 3 ? 1.f : (previous > level ? 1.15f : .85f);
      if (pixels >= cuts[level] * factor) break;
      ++level;
    }
    return level;
  }

  struct WmoLodStats
  {
    std::array<std::uint32_t, 4> levels{};
    std::uint32_t queued{}, pending{}, failed{}, fallback{};
    std::uint64_t triangles{};
  };

  // Only an explicit world pass enables LOD. Preview, picking, minimap and
  // secondary cameras do not consume the main camera's history.
  class WmoLodFrame
  {
  public:
    explicit WmoLodFrame(bool enabled);
    ~WmoLodFrame();
    WmoLodFrame(WmoLodFrame const&) = delete;
    WmoLodFrame& operator=(WmoLodFrame const&) = delete;
    void instance(std::uint32_t uid) { instanceId = uid; }
    static WmoLodFrame* current() { return _active; }
    static WmoLodStats const& lastStats() { return _last; }

    WmoLodStats stats;
    std::vector<WmoLiquidDraw>* liquids{};
    WmoTransparency* transparency{};
    WmoLodMode mode = WmoLodMode::primary;
    std::uint32_t instanceId{};
    float viewportHeight{};
  private:
    inline static thread_local WmoLodFrame* _active{};
    inline static thread_local WmoLodStats _last{};
    WmoLodFrame* _previous{};
    bool _enabled{};
  };
}
