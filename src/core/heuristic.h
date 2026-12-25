#ifndef PBMC_HEURISTIC_H
#define PBMC_HEURISTIC_H

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>
#include <gmpxx.h>
#include "core/SolverTypes.h"
#include "mtl/Vec.h"
#include "core/pbconstraint.h"

namespace GPMC {

enum class BranchHeuristic : std::uint8_t {
    Legacy, TD, VCIS, Gap, GapTight, GapP, GapTightP,
    BC, DHP, Wdeg, BC_P, DHP_P, Wdeg_P, SHP
};

enum class DynamicVCISMode : std::uint8_t { Off, Gap, GapTight, GapP, GapTightP };
const char* dynamicVCISName(DynamicVCISMode mode);
bool dynamicVCISPersistent(DynamicVCISMode mode);

BranchHeuristic parseBranchHeuristic(const std::string& name);
const char* branchHeuristicName(BranchHeuristic kind);
bool isScoreHeuristic(BranchHeuristic kind);
DynamicVCISMode dynamicVCISMode(BranchHeuristic kind);
bool patohAvailable();
bool isPersistentHeuristic(BranchHeuristic kind);
inline constexpr double heuristicScoreScale = 100;
bool requiresPatoh(BranchHeuristic kind);

struct HeuristicRow {
    RowVersionID version = NO_ROW_VERSION;
    std::vector<Glucose::Var> support;
    mpz_class failure_weight = 1;
    // Optional numeric residual view; aligned with support. Structural callers
    // leave these empty and avoid coefficient conversion costs.
    std::vector<mpz_class> coefficients;
    mpz_class gap = 0;
    // A positive sum from residualRow avoids a second coefficient pass.
    // Zero requests exact GMP summation (standalone views or larger totals).
    unsigned long available = 0;
};

// IDs are stable, zero-based PBMC variables, never local graph indices.
struct HeuristicView {
    std::vector<Glucose::Var> variables;
    std::vector<Glucose::Var> eligible;
    std::vector<HeuristicRow> rows;
};

struct DynamicPBScores {
    // All vectors align with HeuristicView::variables, not the original ID space.
    std::vector<double> gap_mean, tight_mean;
};

// Pure numeric kernel; does not change TD scores, phase, assignments or caches.
DynamicPBScores computeDynamicPBScores(const HeuristicView& view);

enum class HeuristicStatus : std::uint8_t {
    Selected, EmptyCandidates, EmptyCut, ZeroDegree, Budget, BackendFailure
};

// Only the immutable ordering is shared. Every search visit owns its cursor.
struct HeuristicPathState {
    std::shared_ptr<const std::vector<Glucose::Var>> pending;
    std::size_t next = 0;
    std::size_t shp_next = 0;
};

struct HeuristicChoice {
    Glucose::Var variable = var_Undef;
    HeuristicStatus status = HeuristicStatus::EmptyCandidates;
    HeuristicPathState child_state;
};

struct DynamicVCISStats {
    std::uint64_t selections = 0, recomputations = 0, hits = 0, skips = 0;
    double seconds = 0;
};
// TD/frequency/activity vectors align with view.variables. Only P modes persist ranking.
HeuristicChoice selectDynamicVCIS(const HeuristicView& view, const std::vector<double>& td,
    const std::vector<double>& frequency, const std::vector<long double>& activity,
    DynamicVCISMode mode,
    const HeuristicPathState& inherited, DynamicVCISStats& stats);

struct HeuristicStats {
    std::uint64_t selections = 0, fallbacks = 0, empty_cuts = 0;
    std::uint64_t budgets = 0, backend_failures = 0, patoh_calls = 0, zero_degrees = 0;
    std::uint64_t partition_hits = 0;
    std::uint64_t weight_updates = 0, unmapped_conflicts = 0;
    std::uint64_t persistent_hits = 0, persistent_skips = 0, persistent_rebuilds = 0;
    std::uint64_t shp_builds = 0, shp_fallback_leaves = 0, shp_skips = 0;
    std::uint64_t row_views = 0, numeric_views = 0;
    double view_seconds = 0, select_seconds = 0;
    double shp_build_seconds = 0;
};

class HeuristicIndex;

class HeuristicEngine {
public:
    void configure(BranchHeuristic kind, std::uint32_t seed);
    void reset(std::size_t variables = 0);
    // Search-time ranking reads the solver's stable-ID arrays in place.
    HeuristicChoice rankDynamicVCIS(const HeuristicView& view, const Glucose::vec<double>& td,
        const Glucose::vec<double>& frequency, const std::vector<long double>& activity,
        DynamicVCISMode mode, DynamicVCISStats& stats);
    BranchHeuristic kind() const { return kind_; }
    bool needsWeights() const;
    HeuristicChoice selectFromOrder(const Glucose::Var* first, const Glucose::Var* last,
        const HeuristicPathState& inherited, DynamicVCISStats* dynamic = nullptr);
    mpz_class weight(RowVersionID row) const;
    void bumpRow(RowVersionID row);
    void bumpRows(const std::vector<RowVersionID>& rows);
    void initializeRootOrder(const HeuristicView& root);
    bool rootOrderInitialized() const { return root_order_initialized_; }
    const std::vector<Glucose::Var>& rootOrder() const { return root_order_; }
    HeuristicChoice select(const HeuristicView& view, const HeuristicPathState& inherited = {});
    const HeuristicStats& stats() const { return stats_; }
    void addViewSeconds(double seconds) { stats_.view_seconds += seconds; }
    void noteRowView(bool numeric) { ++stats_.row_views; if (numeric) ++stats_.numeric_views; }
    void noteFallback() { ++stats_.fallbacks; }
    // Bounds both clique expansion and BC traversals; incomplete BC is discarded.
    void setWorkLimit(std::uint64_t limit) { work_limit_ = limit; }

private:
    BranchHeuristic kind_ = BranchHeuristic::Legacy;
    std::uint32_t seed_ = 1;
    std::uint64_t work_limit_ = 2000000;
    std::unordered_map<RowVersionID, mpz_class> weights_;
    HeuristicStats stats_;
    bool root_order_initialized_ = false;
    std::vector<Glucose::Var> root_order_;
    // Reused across components. Only the current view's entries are written.
    std::vector<int> positions_;
    // Unit-weight PaToH input in local variable and row order. Only DHP-P
    // retains small partitions. Current eligibility and Wdeg never enter here.
    struct Partition {
        std::vector<int> offsets, pins, sides;
    };
    Partition small_graph_;
    std::vector<std::array<Partition, 2>> partitions_;
    const std::vector<int>* partitionSides(Partition& graph, int rows, bool reuse);
    using Children = std::array<std::vector<Glucose::Var>, 2>;
    HeuristicChoice centrality(const HeuristicView& view, const HeuristicIndex& index,
                               std::vector<Glucose::Var>* ties);
    HeuristicChoice partition(const HeuristicView& view, const HeuristicIndex& index,
                              std::vector<Glucose::Var>* cuts, Children* children = nullptr);
};

// Testable independently of PaToH's randomized partition choice.
std::vector<Glucose::Var> cutVariables(
    const HeuristicView& view, const std::vector<int>& row_parts);

}
#endif
