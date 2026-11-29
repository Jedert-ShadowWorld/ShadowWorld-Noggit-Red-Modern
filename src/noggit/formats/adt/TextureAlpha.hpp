// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>

namespace Noggit::Formats::ADT
{
  using TextureAlpha = std::array<std::uint8_t, 64 * 64>;

  inline bool decodeTextureAlpha(std::span<std::uint8_t const> encoded, bool compressed,
                                 TextureAlpha& decoded)
  {
    if (compressed)
    {
      std::size_t pos = 0;
      while (pos < decoded.size() && !encoded.empty())
      {
        auto const control = encoded.front();
        encoded = encoded.subspan(1);
        std::size_t const count = control & 0x7Fu;
        if (!count)
          continue;
        auto const write = std::min(count, decoded.size() - pos);
        if (control & 0x80u)
        {
          if (encoded.empty())
            return false;
          std::fill_n(decoded.begin() + pos, write, encoded.front());
          encoded = encoded.subspan(1);
        }
        else
        {
          if (encoded.size() < count)
            return false;
          std::copy_n(encoded.begin(), write, decoded.begin() + pos);
          encoded = encoded.subspan(count);
        }
        pos += write;
      }
      return pos == decoded.size();
    }

    if (encoded.size() >= decoded.size())
    {
      std::copy_n(encoded.begin(), decoded.size(), decoded.begin());
      return true;
    }
    if (encoded.size() < decoded.size() / 2)
      return false;
    for (std::size_t i = 0; i < decoded.size() / 2; ++i)
    {
      decoded[i * 2] = (encoded[i] & 0x0Fu) * 17u;
      decoded[i * 2 + 1] = (encoded[i] >> 4) * 17u;
    }
    return true;
  }
}
