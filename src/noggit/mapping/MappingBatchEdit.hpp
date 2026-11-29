// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

// Fast batch diagnostics and chunk/object editing tools for the mapping MCP
// endpoint. The layer-reduction planner at the top is deliberately free of Qt
// and OpenGL so tests/mapping_batch_edit.cpp can exercise it standalone:
//
//   #define NOGGIT_MAPPING_BATCH_EDIT_STANDALONE
//   #include <noggit/mapping/MappingBatchEdit.hpp>
//
// Production translation units include this header normally and get the
// endpoint entry point at the bottom.

#include <noggit/Alphamap.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace Noggit::Mapping::BatchEdit
{
  // Per-layer weight summary in the editor's raw 0..255 weight units.
  struct LayerStats
  {
    std::uint32_t file_data_id = 0; // 0 = unknown (asset only)
    int max_weight = 0;             // largest per-texel weight, 0..255
    double mean_weight = 0.0;       // mean per-texel weight over 4096 texels, 0..255
    double dominant_fraction = 0.0; // fraction of texels where this layer is strongest, 0..1
    int coverage_texels = 0;        // texels with a nonzero weight
  };

  struct ReductionOptions
  {
    int target_layers = 8;
    double drop_below_weight = 2.0; // mean weight below which an unprotected layer is dropped
    std::vector<std::uint32_t> protect_file_data_ids;
    double protect_dominant_ratio = 0.05; // own >= this share of dominant texels => protected
    bool merge_into_largest = true;       // false = always merge into slot 0 (base)
  };

  enum class LayerOperationKind
  {
    remove,
    merge
  };

  struct LayerOperation
  {
    LayerOperationKind kind = LayerOperationKind::remove;
    int slot = 0;    // slot index at the moment this operation runs
    int into = -1;   // merge target slot (merge only)
    std::uint32_t file_data_id = 0;
  };

  struct ReductionPlan
  {
    std::vector<LayerOperation> operations;
    int before = 0;
    int after = 0;
    bool blocked = false;
    std::string blocked_reason;
    double max_weight_delta = 0.0; // 0..1, largest single-texel weight removed/reassigned
    std::string appearance_risk = "low";
    int merges = 0;
    int removed = 0;

    [[nodiscard]] bool changed() const { return !operations.empty(); }
  };

  inline std::string appearanceRisk(double max_weight_delta)
  {
    if (max_weight_delta <= 0.05) return "low";
    if (max_weight_delta <= 0.25) return "medium";
    return "high";
  }

  namespace detail
  {
    inline bool protectedLayer(std::vector<LayerStats> const& layers, int index, int largest,
                               ReductionOptions const& options)
    {
      if (index <= 0) return true;
      auto const fdid = layers[static_cast<std::size_t>(index)].file_data_id;
      if (fdid != 0 && std::find(options.protect_file_data_ids.begin(),
                                 options.protect_file_data_ids.end(), fdid)
                         != options.protect_file_data_ids.end())
        return true;
      if (index == largest) return true;
      return layers[static_cast<std::size_t>(index)].dominant_fraction
             >= options.protect_dominant_ratio;
    }

    inline int largestLayer(std::vector<LayerStats> const& layers)
    {
      int best = 0;
      for (int i = 1; i < static_cast<int>(layers.size()); ++i)
        if (layers[static_cast<std::size_t>(i)].mean_weight
            > layers[static_cast<std::size_t>(best)].mean_weight + 1e-9)
          best = i;
      return best;
    }

    // Sums source weights into target and removes source, mirroring the
    // editor-side merge helper used by the batch tools.
    inline void mergeStats(std::vector<LayerStats>& layers, int target, int source, bool keep_delta,
                           double& max_delta)
    {
      auto& into = layers[static_cast<std::size_t>(target)];
      auto const from = layers[static_cast<std::size_t>(source)];
      if (keep_delta)
        max_delta = std::max(max_delta, from.max_weight / 255.0);
      into.max_weight = std::max(into.max_weight, from.max_weight);
      into.mean_weight = std::min(255.0, into.mean_weight + from.mean_weight);
      into.dominant_fraction = std::min(1.0, into.dominant_fraction + from.dominant_fraction);
      into.coverage_texels = std::max(into.coverage_texels, from.coverage_texels);
      layers.erase(layers.begin() + source);
    }
  }

  // Pure planner for reduce_chunk_layers.
  //
  // 1. merges duplicate FileDataIDs (same texture, visually lossless),
  // 2. drops zero-weight and low-weight unprotected layers,
  // 3. merges the lowest-weight unprotected layer into the target layer until
  //    at most options.target_layers remain (or reports blocked).
  //
  // Slot indices in the returned operations are current indices in execution
  // order, matching the editor-side TextureSet mutations.
  inline ReductionPlan planLayerReduction(std::vector<LayerStats> layers,
                                          ReductionOptions options)
  {
    ReductionPlan plan;
    plan.before = static_cast<int>(layers.size());

    options.target_layers = std::clamp(options.target_layers, 1, MAX_TEXTURE_LAYERS - 1);
    if (!std::isfinite(options.drop_below_weight)) options.drop_below_weight = 0.0;
    options.drop_below_weight = std::clamp(options.drop_below_weight, 0.0, 255.0);
    if (!std::isfinite(options.protect_dominant_ratio)) options.protect_dominant_ratio = 0.0;
    options.protect_dominant_ratio = std::clamp(options.protect_dominant_ratio, 0.0, 1.0);

    for (auto& layer : layers)
    {
      layer.max_weight = std::clamp(layer.max_weight, 0, 255);
      if (!std::isfinite(layer.mean_weight)) layer.mean_weight = 0.0;
      layer.mean_weight = std::clamp(layer.mean_weight, 0.0, 255.0);
      if (!std::isfinite(layer.dominant_fraction)) layer.dominant_fraction = 0.0;
      layer.dominant_fraction = std::clamp(layer.dominant_fraction, 0.0, 1.0);
      layer.coverage_texels = std::max(0, layer.coverage_texels);
    }

    double max_delta = 0.0;
    auto erase = [&layers](int slot)
    {
      layers.erase(layers.begin() + slot);
    };

    // 1. Duplicate FileDataIDs: merging identical textures cannot change the
    // rendered result, so it is not counted in the appearance delta.
    for (int i = 0; i < static_cast<int>(layers.size()); ++i)
    {
      if (layers[static_cast<std::size_t>(i)].file_data_id == 0) continue;
      for (int j = i + 1; j < static_cast<int>(layers.size());)
      {
        if (layers[static_cast<std::size_t>(j)].file_data_id
            != layers[static_cast<std::size_t>(i)].file_data_id)
        {
          ++j;
          continue;
        }
        plan.operations.push_back({LayerOperationKind::merge, j, i,
                                   layers[static_cast<std::size_t>(j)].file_data_id});
        detail::mergeStats(layers, i, j, false, max_delta);
        ++plan.merges;
        // Do not advance j: the next layer shifted into j.
      }
    }

    // 2. Zero-weight and low-weight layers (highest slots first so lower slot
    // indices stay valid while erasing).
    for (int i = static_cast<int>(layers.size()) - 1; i >= 1; --i)
    {
      auto const largest = detail::largestLayer(layers);
      if (detail::protectedLayer(layers, i, largest, options)) continue;
      auto const& layer = layers[static_cast<std::size_t>(i)];
      const bool zero = layer.max_weight <= 0 || layer.coverage_texels == 0;
      const bool low = layer.mean_weight < options.drop_below_weight;
      if (!zero && !low) continue;
      plan.operations.push_back({LayerOperationKind::remove, i, -1, layer.file_data_id});
      if (!zero) max_delta = std::max(max_delta, layer.max_weight / 255.0);
      erase(i);
      ++plan.removed;
    }

    // 3. Merge the lowest-total-weight unprotected layer into the target until
    // the requested layer budget is met, unless every remaining layer is
    // protected.
    while (static_cast<int>(layers.size()) > options.target_layers)
    {
      auto const largest = detail::largestLayer(layers);
      int const target = options.merge_into_largest ? largest : 0;
      int candidate = -1;
      double candidate_weight = std::numeric_limits<double>::infinity();
      for (int i = 1; i < static_cast<int>(layers.size()); ++i)
      {
        if (i == target) continue;
        if (detail::protectedLayer(layers, i, largest, options)) continue;
        auto const weight = layers[static_cast<std::size_t>(i)].mean_weight;
        if (weight < candidate_weight - 1e-9
            || (std::abs(weight - candidate_weight) <= 1e-9 && i > candidate))
        {
          candidate = i;
          candidate_weight = weight;
        }
      }
      if (candidate < 0)
      {
        plan.blocked = true;
        plan.blocked_reason = "Every remaining layer is protected (slot 0, protected FileDataIDs, "
                              "the dominant layer or a layer above protect_dominant_ratio).";
        break;
      }
      plan.operations.push_back({LayerOperationKind::merge, candidate, target,
                                 layers[static_cast<std::size_t>(candidate)].file_data_id});
      detail::mergeStats(layers, target, candidate, true, max_delta);
      ++plan.merges;
    }

    plan.after = static_cast<int>(layers.size());
    plan.max_weight_delta = std::clamp(max_delta, 0.0, 1.0);
    plan.appearance_risk = appearanceRisk(plan.max_weight_delta);
    return plan;
  }
}

#ifndef NOGGIT_MAPPING_BATCH_EDIT_STANDALONE
#include <QJsonObject>

class MapView;

namespace Noggit::Mapping
{
  // Dispatches one of the batch tools below. Two-phase tools preview unless
  // args["preview"] is false; the MCP endpoint owns the operation_id handshake.
  //
  //   scan_tile_chunks        inspect_chunk          inspect_object_lod
  //   edit_chunk_layers       reduce_chunk_layers    delete_models
  //   update_models           set_adt_material       edit_area_id
  //   edit_shadows
  QJsonObject batchCommand(MapView& view, QString const& name, QJsonObject const& args);
}
#endif
