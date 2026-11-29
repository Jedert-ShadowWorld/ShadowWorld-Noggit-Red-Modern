// Standalone unit tests for the pure layer-reduction planner. No Qt, OpenGL,
// editor or client data is required.
#define NOGGIT_MAPPING_BATCH_EDIT_STANDALONE
#include <noggit/mapping/MappingBatchEdit.hpp>

#include <cmath>
#include <iostream>
#include <vector>

namespace
{
  using Noggit::Mapping::BatchEdit::LayerStats;
  using Noggit::Mapping::BatchEdit::ReductionOptions;
  using Noggit::Mapping::BatchEdit::LayerOperationKind;
  using Noggit::Mapping::BatchEdit::planLayerReduction;
  using Noggit::Mapping::BatchEdit::appearanceRisk;

  int failures = 0;

  void check(bool condition, char const* message)
  {
    if (condition) return;
    std::cerr << "FAIL: " << message << '\n';
    ++failures;
  }

  LayerStats layer(std::uint32_t file_data_id, int max_weight, double mean_weight,
                   double dominant_fraction = 0.0, int coverage = 4096)
  {
    LayerStats result;
    result.file_data_id = file_data_id;
    result.max_weight = max_weight;
    result.mean_weight = mean_weight;
    result.dominant_fraction = dominant_fraction;
    result.coverage_texels = coverage;
    return result;
  }

  ReductionOptions options(int target_layers, double drop_below = 2.0)
  {
    ReductionOptions result;
    result.target_layers = target_layers;
    result.drop_below_weight = drop_below;
    result.protect_dominant_ratio = 0.05;
    result.merge_into_largest = true;
    return result;
  }

  // Every operation must reference a slot that exists at the time it runs.
  void checkOperationOrder(Noggit::Mapping::BatchEdit::ReductionPlan const& plan)
  {
    int layers = plan.before;
    for (auto const& operation : plan.operations)
    {
      check(operation.slot >= 0 && operation.slot < layers, "operation source slot in range");
      if (operation.kind == LayerOperationKind::remove)
        check(operation.slot > 0, "slot 0 is never removed");
      else
      {
        check(operation.into >= 0 && operation.into < layers, "merge target slot in range");
        check(operation.into != operation.slot, "merge source and target differ");
      }
      --layers;
    }
    check(layers == plan.after, "operation count matches before/after");
  }
}

int main()
{
  // Nothing to do when the chunk is already within budget.
  {
    auto plan = planLayerReduction({layer(1, 255, 200.0, 1.0), layer(2, 20, 10.0)}, options(8));
    check(!plan.changed(), "within budget is a no-op");
    check(plan.before == 2 && plan.after == 2, "no-op keeps layer count");
    check(plan.appearance_risk == "low", "no-op risk is low");
  }

  // Zero-weight layers are dropped, the base layer and protected layers are kept.
  {
    auto plan = planLayerReduction(
      {layer(1, 255, 200.0, 1.0), layer(2, 0, 0.0, 0.0, 0), layer(3, 10, 5.0)}, options(8));
    check(plan.removed == 1, "zero-weight layer removed");
    check(plan.operations.size() == 1
          && plan.operations[0].kind == LayerOperationKind::remove
          && plan.operations[0].slot == 1, "zero-weight removal targets slot 1");
    check(plan.after == 2, "zero-weight removal reduces layer count");
    checkOperationOrder(plan);

    ReductionOptions protected_zero = options(8);
    protected_zero.protect_file_data_ids = {42};
    auto kept = planLayerReduction(
      {layer(1, 255, 200.0, 1.0), layer(42, 0, 0.0, 0.0, 0)}, protected_zero);
    check(kept.removed == 0 && kept.after == 2, "protected zero-weight layer is kept");
  }

  // Duplicate FileDataIDs merge into the lowest slot and do not count as an
  // appearance change.
  {
    auto plan = planLayerReduction(
      {layer(7, 255, 100.0, 1.0), layer(9, 20, 20.0), layer(7, 10, 10.0)}, options(8));
    check(plan.merges == 1, "duplicate FileDataID merged");
    check(plan.operations.size() == 1
          && plan.operations[0].kind == LayerOperationKind::merge
          && plan.operations[0].slot == 2
          && plan.operations[0].into == 0, "duplicate merge keeps the lowest slot");
    check(plan.after == 2, "duplicate merge reduces layer count");
    check(plan.max_weight_delta == 0.0, "duplicate merge has no appearance delta");
    checkOperationOrder(plan);
  }

  // Low-weight layers are dropped and merging picks the lowest remaining
  // unprotected layer.
  {
    auto plan = planLayerReduction(
      {layer(1, 255, 100.0, 1.0), layer(2, 20, 20.0), layer(3, 15, 15.0),
       layer(4, 10, 10.0), layer(5, 8, 8.0), layer(6, 6, 6.0), layer(7, 4, 4.0),
       layer(8, 3, 3.0), layer(9, 2, 2.5), layer(10, 2, 2.1)}, options(8));
    check(plan.removed == 0, "layers above the drop threshold are kept");
    check(plan.merges == 2 && plan.after == 8, "two lowest layers merged into the budget");
    check(plan.operations.size() == 2, "two merge operations produced");
    for (auto const& operation : plan.operations)
    {
      check(operation.kind == LayerOperationKind::merge, "reduction only merges");
      check(operation.into == 0, "merge target is the largest (base) layer");
    }
    check(plan.max_weight_delta > 0.0, "merged weight recorded in the delta");
    checkOperationOrder(plan);
  }

  // merge_into=base merges into slot 0; merge_into=largest targets the biggest layer.
  {
    ReductionOptions largest = options(2);
    auto plan = planLayerReduction({layer(1, 10, 10.0), layer(2, 20, 20.0), layer(3, 200, 200.0)},
                                   largest);
    check(plan.after == 2 && plan.operations.size() == 1, "single merge to budget");
    check(plan.operations[0].slot == 1 && plan.operations[0].into == 2,
          "merge_into=largest targets the dominant layer");
    checkOperationOrder(plan);

    ReductionOptions base = options(2);
    base.merge_into_largest = false;
    auto into_base = planLayerReduction(
      {layer(1, 10, 10.0), layer(2, 20, 20.0), layer(3, 200, 200.0)}, base);
    check(into_base.after == 2 && into_base.operations.size() == 1, "base merge to budget");
    check(into_base.operations[0].slot == 1 && into_base.operations[0].into == 0,
          "merge_into=base targets slot 0");
    checkOperationOrder(into_base);
  }

  // Protected dominant layers and protected FileDataIDs block an unreachable budget.
  {
    ReductionOptions blocked_options = options(1);
    blocked_options.protect_file_data_ids = {42};
    auto plan = planLayerReduction(
      {layer(1, 255, 100.0, 1.0), layer(42, 40, 40.0), layer(3, 30, 30.0, 0.5)},
      blocked_options);
    check(plan.blocked, "all remaining layers protected reports blocked");
    check(!plan.blocked_reason.empty(), "blocked plan has a reason");
    check(!plan.changed(), "blocked plan made no changes");
    check(plan.after == 3, "blocked plan keeps every layer");
    checkOperationOrder(plan);
  }

  // max_weight_delta drives the qualitative appearance risk.
  {
    auto high = planLayerReduction({layer(1, 255, 200.0, 1.0), layer(2, 255, 100.0)}, options(1));
    check(high.after == 1 && high.operations.size() == 1, "forced merge to one layer");
    check(std::abs(high.max_weight_delta - 1.0) < 1e-9, "full-weight merge records delta 1");
    check(high.appearance_risk == "high", "full-weight merge is high risk");
    checkOperationOrder(high);

    auto low = planLayerReduction({layer(1, 255, 200.0, 1.0), layer(2, 3, 1.5)}, options(8));
    check(low.removed == 1, "sub-threshold layer dropped");
    check(!low.changed() || low.operations.size() == 1, "single removal recorded");
    check(low.max_weight_delta <= 0.05, "tiny removal stays below low-risk delta");
    check(low.appearance_risk == "low", "tiny removal is low risk");
  }

  check(appearanceRisk(0.0) == "low", "risk boundary 0 is low");
  check(appearanceRisk(0.05) == "low", "risk boundary 0.05 is low");
  check(appearanceRisk(0.2) == "medium", "risk 0.2 is medium");
  check(appearanceRisk(0.26) == "high", "risk 0.26 is high");

  if (failures)
  {
    std::cerr << failures << " planner checks failed\n";
    return 1;
  }
  return 0;
}
