// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include "RetailLiquidLod.hpp"
#include <noggit/formats/TerrainHoles.hpp>
#include <array>
#include <span>

namespace Noggit::Formats::ADT::RetailTerrainPatch
{
  using RetailLiquid::Bytes;
  using RetailLiquid::put;
  using RetailLiquid::range;
  using RetailLiquid::word;

  inline constexpr unsigned doodadFileDataIdFlag = 0x40;

  // In this layout, MDDF has no filename tables to index. Resolve every
  // unmarked value before changing any record.
  template<class ValidateFileId>
  unsigned normalizeDoodadFileIds(Bytes& placements, ValidateFileId validate)
  {
    if (placements.size() % 36)
      throw std::runtime_error("Invalid Retail MDDF record size.");
    std::vector<std::size_t> missing;
    for (std::size_t at = 0; at < placements.size(); at += 36)
      if (!(word(placements, at + 34, 2) & doodadFileDataIdFlag))
      {
        auto const id = word(placements, at);
        if (!id || !validate(id))
          throw std::runtime_error("Unresolved M2 FileDataID " + std::to_string(id) + " in Retail MDDF.");
        missing.push_back(at + 34);
      }
    for (auto const at : missing)
      placements[at] |= doodadFileDataIdFlag;
    return static_cast<unsigned>(missing.size());
  }

  constexpr bool supportsPredominantRemap(unsigned build)
  {
    return build == 70575 || build == 71423;
  }

  // In builds 70575 and 71423 the first MPTX plane contributes bit 2 of the slot.
  // Native evidence covers factors 0 and 1 and slots 0..7 only.
  template<class Fallback>
  inline std::array<std::uint8_t, 16> remapPredominant70575(std::span<std::uint8_t,16> base,
    std::span<std::uint8_t const> sourceFactors, std::span<int const> destinations, Fallback fallback,
    unsigned* collapsed_cells = nullptr)
  {
    if (!sourceFactors.empty() && sourceFactors.size() != 16)
      throw std::runtime_error("Unverified MPTX material layout.");
    std::array<std::uint8_t,16> low{}, high{};
    for (unsigned cell = 0; cell < 64; ++cell)
    {
      unsigned const shift = (cell % 4) * 2;
      unsigned const pos = cell / 4;
      unsigned const factor = sourceFactors.empty() ? 0u : (sourceFactors[pos] >> shift) & 3u;
      unsigned const slot = ((base[pos] >> shift) & 3u) | (factor << 2);
      int const mapped = factor <= 1 && slot < destinations.size() ? destinations[slot] : -1;
      bool const used_fallback = mapped < 0 || mapped >= 8;
      int const target = used_fallback ? fallback(cell, slot, factor) : mapped;
      if (target < 0 || target >= 8)
        throw std::runtime_error("Missing, ambiguous or unverified MPTX material for cell " + std::to_string(cell));
      if (used_fallback && collapsed_cells)
        ++*collapsed_cells;
      auto const index = static_cast<unsigned>(target);
      low[pos] |= static_cast<std::uint8_t>((index & 3u) << shift);
      high[pos] |= static_cast<std::uint8_t>((index >> 2) << shift);
    }
    std::copy(low.begin(),low.end(),base.begin());
    return high;
  }

  // This pilot only swaps two overlays with explicit, full-size alpha maps.
  // Texture metadata indexed by MDID is independent of the overlay order.
  inline void swapOverlays(Bytes& mcly, Bytes& mcal, unsigned a, unsigned b, Bytes const& rootHeader,
                           Bytes const& extraDominance)
  {
    constexpr unsigned recordSize = 16;
    constexpr unsigned alphaSize = 4096;
    if (mcly.size() % recordSize || a == b || !a || !b || std::max(a, b) >= mcly.size() / recordSize)
      throw std::runtime_error("Choose two distinct non-base terrain layers in the chunk.");
    range(rootHeader, 64, 16);
    if ((!extraDominance.empty() && extraDominance.size() != 16)
        || std::any_of(extraDominance.begin(), extraDominance.end(), [](auto value) { return value != 0; }))
      throw std::runtime_error("The chunk uses extended predominant texture indices. Decode them before swapping layers.");
    for (unsigned row = 64; row < 80; ++row)
      for (unsigned shift = 0; shift < 8; shift += 2)
      {
        auto const index = (rootHeader[row] >> shift) & 3u;
        if (index == a || index == b)
          throw std::runtime_error("The swap affects the predominant texture table.");
      }

    auto const recordA = a * recordSize;
    auto const recordB = b * recordSize;
    auto const alphaA = word(mcly, recordA + 8);
    auto const alphaB = word(mcly, recordB + 8);
    if ((word(mcly, recordA + 4) & 0x300) != 0x100 || (word(mcly, recordB + 4) & 0x300) != 0x100)
      throw std::runtime_error("The overlay swap requires two uncompressed alpha maps.");
    range(mcal, alphaA, alphaSize);
    range(mcal, alphaB, alphaSize);
    unsigned previousEnd = 0;
    for (unsigned layer = 1; layer < mcly.size() / recordSize; ++layer)
    {
      unsigned const start = word(mcly, layer * recordSize + 8);
      if ((word(mcly, layer * recordSize + 4) & 0x300) != 0x100 || start < previousEnd)
        throw std::runtime_error("The overlay pilot requires ordered, uncompressed alpha maps.");
      range(mcal, start, alphaSize);
      previousEnd = start + alphaSize;
    }
    std::swap_ranges(mcly.begin() + recordA, mcly.begin() + recordA + recordSize, mcly.begin() + recordB);
    std::swap_ranges(mcal.begin() + alphaA, mcal.begin() + alphaA + alphaSize, mcal.begin() + alphaB);
    put(mcly, recordA + 8, alphaA);
    put(mcly, recordB + 8, alphaB);
  }

  inline bool setHole(Bytes& rootChunk, unsigned x, unsigned z, bool hole)
  {
    range(rootChunk, 0, 128);
    if (x >= 8 || z >= 8)
      throw std::runtime_error("Hole cell coordinates must be in 0..7.");
    auto const flags = word(rootChunk, 0);
    if (!(flags & 0x10000))
    {
      auto const coarse = word(rootChunk, 60, 2);
      auto const converted = TerrainHoles::apply_coarse_edits(0, static_cast<std::uint16_t>(coarse));
      if (((converted >> (z * 8 + x)) & 1) == hole)
        return false;
      put(rootChunk, 0, flags | 0x10000);
      put(rootChunk, 20, static_cast<unsigned>(converted));
      put(rootChunk, 24, static_cast<unsigned>(converted >> 32));
    }
    auto& byte = rootChunk[20 + z];
    auto const mask = 1u << x;
    bool const current = (byte & mask) != 0;
    byte = static_cast<std::uint8_t>(hole ? byte | mask : byte & ~mask);
    return current != hole;
  }

  struct LiquidClip
  {
    unsigned kept = 0, removed = 0, edge = 0;
  };

  // Keep cells intersecting the bowl. The stone lip covers their angular edges.
  // Change only the explicit bitmap of the matching level and type.
  inline LiquidClip clipLiquid(Bytes& data, double centerX, double centerZ, double radius,
                               double selectionRadius, double level, unsigned type)
  {
    constexpr double step = 25.0 / 6.0;
    range(data, 0, 256 * 12);
    LiquidClip result;
    for (unsigned chunk = 0; chunk < 256; ++chunk)
    {
      unsigned const offset = word(data, chunk * 12);
      unsigned const count = word(data, chunk * 12 + 4);
      if (count > 64 || (count && offset < 256 * 12))
        throw std::runtime_error("Invalid MH2O layer array.");
      range(data, offset, count * 24);
      for (unsigned layer = 0; layer < count; ++layer)
      {
        unsigned const entry = offset + layer * 24;
        if (word(data, entry, 2) != type || RetailLiquid::real(data, entry + 4) != level
            || RetailLiquid::real(data, entry + 8) != level)
          continue;
        unsigned const x = data[entry + 12], z = data[entry + 13];
        unsigned const width = data[entry + 14], height = data[entry + 15];
        unsigned const bitmap = word(data, entry + 16);
        if (word(data, entry + 2, 2) != 0 || !width || !height || x + width > 8 || z + height > 8
            || bitmap < 256 * 12)
          throw std::runtime_error("Liquid clipping needs a format-0 layer with an explicit bitmap.");
        range(data, bitmap, (width * height + 7) / 8);
        auto const left = ((chunk % 16) * 8 + x) * step;
        auto const top = ((chunk / 16) * 8 + z) * step;
        // Use the wider selection to include detached cells outside the rim.
        if (std::hypot(centerX - std::clamp(centerX, left, left + width * step),
                       centerZ - std::clamp(centerZ, top, top + height * step)) > selectionRadius)
          continue;
        unsigned layerKept = 0, layerRemoved = 0;
        for (unsigned cell = 0; cell < width * height; ++cell)
        {
          auto& byte = data[bitmap + cell / 8];
          auto const mask = 1u << (cell % 8);
          if (!(byte & mask))
            continue;
          auto const lowX = left + (cell % width) * step;
          auto const lowZ = top + (cell / width) * step;
          if (std::hypot(centerX - lowX - step / 2, centerZ - lowZ - step / 2) > selectionRadius)
          {
            ++layerKept;
            continue;
          }
          if (std::hypot(centerX - std::clamp(centerX, lowX, lowX + step),
                         centerZ - std::clamp(centerZ, lowZ, lowZ + step)) >= radius)
          {
            byte = static_cast<std::uint8_t>(byte & ~mask);
            ++layerRemoved;
            ++result.removed;
            continue;
          }
          ++layerKept;
          ++result.kept;
          if (std::hypot(std::max(std::abs(centerX - lowX), std::abs(centerX - lowX - step)),
                         std::max(std::abs(centerZ - lowZ), std::abs(centerZ - lowZ - step))) > radius)
            ++result.edge;
        }
        if (layerRemoved && !layerKept)
        {
          if (count != 1)
            throw std::runtime_error("Removing a whole layer requires a single-layer MH2O chunk.");
          for (unsigned field : {0u, 4u, 8u})
            put(data, chunk * 12 + field, 0);
        }
      }
    }
    if (!result.kept)
      throw std::runtime_error("No liquid at the requested type, height and location.");
    return result;
  }
}
