// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once
#include <noggit/Log.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <initializer_list>
#include <sstream>

namespace Noggit
{
  // Main-thread wall timings, accumulated into one line per site per five seconds.
  class FrameTimings
  {
    using Clock = std::chrono::steady_clock;
  public:
    struct Counters
    {
      explicit Counters(std::initializer_list<char const*> labels)
      {
        std::copy(labels.begin(), labels.end(), names.begin());
        count = labels.size();
      }
      std::array<char const*, 16> names{};
      std::array<double, 16> sums{};
      std::size_t count = 0, frames = 0;
      double total = 0, maximum = 0;
      Clock::time_point report = Clock::now();
    };
    FrameTimings(Counters& counters, char const* site, bool enabled)
      : _counters(counters), _site(site), _enabled(enabled), _start(Clock::now()), _last(_start) {}
    void mark(std::size_t phase)
    {
      if (!_enabled) return;
      auto now = Clock::now();
      _counters.sums.at(phase) += std::chrono::duration<double, std::milli>(now - _last).count();
      _last = now;
    }
    ~FrameTimings()
    {
      if (!_enabled) return;
      mark(_counters.count - 1);
      auto now = Clock::now();
      auto elapsed = std::chrono::duration<double, std::milli>(now - _start).count();
      _counters.total += elapsed;
      _counters.maximum = std::max(_counters.maximum, elapsed);
      ++_counters.frames;
      if (now - _counters.report < std::chrono::seconds(5)) return;
      std::ostringstream message;
      message.setf(std::ios::fixed);
      message.precision(2);
      message << "[Performance] " << _site << " frames=" << _counters.frames
              << " avg_ms=" << _counters.total / _counters.frames << " max_ms=" << _counters.maximum;
      for (std::size_t i = 0; i < _counters.count; ++i)
        message << ' ' << _counters.names[i] << "_ms=" << _counters.sums[i] / _counters.frames;
      Log << message.str() << '\n';
      _counters.sums.fill(0);
      _counters.frames = 0;
      _counters.total = _counters.maximum = 0;
      _counters.report = now;
    }
  private:
    Counters& _counters;
    char const* _site;
    bool _enabled;
    Clock::time_point _start, _last;
  };
}
