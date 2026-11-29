// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <map>
#include <span>
#include <stdexcept>
#include <unordered_map>
#include <vector>

namespace Noggit::Formats::ADT
{
  struct TextureParameterEdit
  {
    std::uint32_t uvScale;
    float heightScale;
    float heightOffset;
  };

  using TextureParameterEdits = std::map<std::uint32_t, TextureParameterEdit>;

  // Indexed texture tables must follow the rebuilt MDID, not the old tile order.
  inline std::vector<std::uint8_t> remapTextureMetadata(
    std::span<std::uint32_t const> old_ids, std::span<std::uint32_t const> new_ids,
    std::span<std::uint8_t const> records, std::span<std::uint8_t const> default_record)
  {
    auto const stride = default_record.size();
    if (!stride || records.size() % stride || records.size() / stride > old_ids.size())
      throw std::runtime_error("Modern ADT texture metadata has an invalid record count.");

    std::unordered_map<std::uint32_t, std::size_t> indices;
    for (std::size_t i = 0; i < records.size() / stride; ++i)
    {
      auto const [it, inserted] = indices.emplace(old_ids[i], i);
      if (!inserted && !std::equal(records.begin() + i * stride,
                                  records.begin() + (i + 1) * stride,
                                  records.begin() + it->second * stride))
        throw std::runtime_error("Modern ADT has conflicting metadata for a duplicate texture ID.");
    }

    std::vector<std::uint8_t> result;
    result.reserve(new_ids.size() * stride);
    for (auto id : new_ids)
    {
      auto const it = indices.find(id);
      auto const record = it == indices.end()
        ? default_record : records.subspan(it->second * stride, stride);
      result.insert(result.end(), record.begin(), record.end());
    }
    return result;
  }

  inline void applyTextureParameterEdits(std::span<std::uint8_t> records,
    std::span<std::uint32_t const> ids, TextureParameterEdits const& edits)
  {
    constexpr std::size_t stride = 16;
    if (records.size() != ids.size() * stride)
      throw std::runtime_error("Modern ADT texture parameter table has an invalid record count.");

    for (std::size_t index = 0; index < ids.size(); ++index)
    {
      auto const edit = edits.find(ids[index]);
      if (edit == edits.end())
        continue;
      auto* record = records.data() + index * stride;
      std::uint32_t flags = 0;
      std::memcpy(&flags, record, sizeof(flags));
      flags = (flags & ~0xF0u) | ((edit->second.uvScale & 0xFu) << 4);
      std::memcpy(record, &flags, sizeof(flags));
      std::memcpy(record + 4, &edit->second.heightScale, sizeof(float));
      std::memcpy(record + 8, &edit->second.heightOffset, sizeof(float));
    }
  }
}
