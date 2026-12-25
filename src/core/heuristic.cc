#include "core/heuristic.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <limits>
#include <numeric>
#include <queue>
#include <stdexcept>
#include <unordered_set>

#ifdef PBMC_USE_PATOH
#include "patoh.h"
#endif

namespace GPMC {
namespace {
using Clock = std::chrono::steady_clock;
using Glucose::Var;

HeuristicChoice chosen(Var v) { return {v, HeuristicStatus::Selected}; }
HeuristicChoice failed(HeuristicStatus status) { return {var_Undef, status}; }

// Consume only the caller's cursor. Siblings and opposite branches share the order.
HeuristicChoice takeCandidate(const Var* first, const Var* last, const HeuristicPathState& inherited,
                              std::uint64_t& skips) {
    if (!inherited.pending || first == last) return {};
    const auto& order = *inherited.pending;
    if (inherited.next > order.size()) throw std::logic_error("invalid heuristic pool cursor");
    for (auto i = inherited.next; i < order.size(); ++i) {
        if (std::binary_search(first, last, order[i])) {
            auto result = chosen(order[i]);
            if (i + 1 < order.size()) result.child_state = {inherited.pending, i + 1};
            return result;
        }
        ++skips;
    }
    return {};
}

HeuristicChoice rankedChoice(std::vector<Var> order) {
    auto result = chosen(order.front());
    if (order.size() > 1)
        result.child_state = {std::make_shared<const std::vector<Var>>(std::move(order)), 1};
    return result;
}

} // namespace

// A component overwrites just its own stable IDs. Checking the reverse
// mapping rejects stale entries without clearing a solver-sized array.
class HeuristicIndex {
    const std::vector<Var>& vars;
    const std::vector<int>& positions;
public:
    HeuristicIndex(const std::vector<Var>& variables, std::vector<int>& scratch)
        : vars(variables), positions(scratch) {
        if (!scratch.empty())
            for (std::size_t i = 0; i < vars.size(); ++i) scratch.at(vars[i]) = i;
    }

    std::size_t find(Var v) const {
        // Standalone views can have sparse IDs and no solver-sized workspace.
        const std::size_t i = positions.empty()
            ? std::lower_bound(vars.begin(), vars.end(), v) - vars.begin()
            : positions.at(v);
        return i < vars.size() && vars[i] == v ? i : vars.size();
    }

    std::size_t at(Var v) const {
        const auto i = find(v);
        if (i == vars.size()) throw std::logic_error("heuristic support outside component");
        return i;
    }
};

namespace {
std::vector<mpz_class> weightedDegrees(const HeuristicView& view, const HeuristicIndex& index) {
    std::vector<mpz_class> degree(view.variables.size());
    for (const auto& row : view.rows)
        if (row.support.size() > 1)
            for (Var v : row.support) degree[index.at(v)] += row.failure_weight;
    return degree;
}

void validate(const HeuristicView& view) {
    auto ordered = [](const std::vector<Var>& vars) {
        return std::adjacent_find(vars.begin(), vars.end(), std::greater_equal<Var>()) == vars.end() &&
            (vars.empty() || vars.front() >= 0);
    };
    if (!ordered(view.variables) || !ordered(view.eligible))
        throw std::logic_error("heuristic variables must be sorted unique stable IDs");
    if (!std::includes(view.variables.begin(), view.variables.end(),
                       view.eligible.begin(), view.eligible.end()))
        throw std::logic_error("heuristic candidate outside component");
    for (const auto& row : view.rows) {
        if (!ordered(row.support) || row.failure_weight <= 0)
            throw std::logic_error("invalid heuristic row");
    }
}
}

BranchHeuristic parseBranchHeuristic(const std::string& name) {
    for (auto kind : {BranchHeuristic::Legacy, BranchHeuristic::TD, BranchHeuristic::VCIS,
            BranchHeuristic::Gap, BranchHeuristic::GapTight, BranchHeuristic::GapP,
            BranchHeuristic::GapTightP,
            BranchHeuristic::Wdeg, BranchHeuristic::Wdeg_P, BranchHeuristic::BC,
            BranchHeuristic::BC_P, BranchHeuristic::DHP, BranchHeuristic::DHP_P, BranchHeuristic::SHP})
        if (name == branchHeuristicName(kind)) return kind;
    throw std::invalid_argument("unsupported -heuristic: " + name +
        " (available: legacy, td, vcis, dyvcis, dyvcis-tight, dyvcis-p, dyvcis-tight-p, "
        "wdeg, wdeg-p, bc, bc-p, dhp, dhp-p, shp)");
}

static DynamicPBScores dynamicPBScores(const HeuristicView& view, bool want_gap, bool want_tight,
                                       std::vector<int>& positions) {
    const std::size_t n = view.variables.size();
    const HeuristicIndex index(view.variables, positions);
    std::vector<long double> gap_sum(want_gap ? n : 0, 0), tight_sum(want_tight ? n : 0, 0);
    std::vector<std::size_t> occurrences(n, 0);
    for (const auto& row : view.rows) {
        if (row.coefficients.size() != row.support.size())
            throw std::logic_error("dynamic PB score requires aligned coefficients");
        if (row.gap <= 0) continue;
        mpz_class available = row.available;
        if (!row.available) {
            for (const auto& coefficient : row.coefficients) {
                if (coefficient <= 0) throw std::logic_error("non-positive dynamic PB coefficient");
                available += coefficient;
            }
        }
        if (row.gap > available) throw std::logic_error("dynamic PB score reached a residual conflict");
        const mpz_class* previous = nullptr;
        double gap_ratio = 0, tight_ratio = 0;
        auto ratio = [](const mpz_class& numerator, const mpz_class& denominator) {
            if (numerator == denominator) return 1.0;
            // GMP converts the bounded ratio even when both operands exceed double's range.
            mpq_class value(numerator, denominator);
            value.canonicalize();
            return value.get_d();
        };
        for (std::size_t j = 0; j < row.support.size(); ++j) {
            const auto i = index.at(row.support[j]);
            const mpz_class& capped = std::min(row.coefficients[j], row.gap);
            // Denominators are fixed within this row. Cardinality rows reuse one ratio.
            if (previous == nullptr || (previous != &capped && *previous != capped)) {
                if (want_gap) gap_ratio = ratio(capped, row.gap);
                if (want_tight) tight_ratio = ratio(capped, available);
                previous = &capped;
            }
            if (want_gap) gap_sum[i] += gap_ratio;
            if (want_tight) tight_sum[i] += tight_ratio;
            ++occurrences[i];
        }
    }
    DynamicPBScores result;
    if (want_gap) result.gap_mean.resize(n);
    if (want_tight) result.tight_mean.resize(n);
    for (std::size_t i = 0; i < n; ++i) {
        if (occurrences[i]) {
            if (want_gap) result.gap_mean[i] = static_cast<double>(gap_sum[i] / occurrences[i]);
            if (want_tight) result.tight_mean[i] = static_cast<double>(tight_sum[i] / occurrences[i]);
        }
    }
    return result;
}

DynamicPBScores computeDynamicPBScores(const HeuristicView& view) {
    validate(view);
    std::vector<int> positions;
    return dynamicPBScores(view, true, true, positions);
}

const char* branchHeuristicName(BranchHeuristic kind) {
    switch (kind) {
    case BranchHeuristic::Legacy: return "legacy";
    case BranchHeuristic::TD: return "td";
    case BranchHeuristic::VCIS: return "vcis";
    case BranchHeuristic::Gap: return "dyvcis";
    case BranchHeuristic::GapTight: return "dyvcis-tight";
    case BranchHeuristic::GapP: return "dyvcis-p";
    case BranchHeuristic::GapTightP: return "dyvcis-tight-p";
    case BranchHeuristic::Wdeg: return "wdeg";
    case BranchHeuristic::Wdeg_P: return "wdeg-p";
    case BranchHeuristic::BC: return "bc";
    case BranchHeuristic::BC_P: return "bc-p";
    case BranchHeuristic::DHP: return "dhp";
    case BranchHeuristic::DHP_P: return "dhp-p";
    case BranchHeuristic::SHP: return "shp";
    }
    throw std::logic_error("invalid branch heuristic enum");
}

bool isScoreHeuristic(BranchHeuristic kind) {
    return kind == BranchHeuristic::Legacy || kind == BranchHeuristic::TD ||
        kind == BranchHeuristic::VCIS ||
        dynamicVCISMode(kind) != DynamicVCISMode::Off;
}

DynamicVCISMode dynamicVCISMode(BranchHeuristic kind) {
    switch (kind) {
    case BranchHeuristic::Gap: return DynamicVCISMode::Gap;
    case BranchHeuristic::GapTight: return DynamicVCISMode::GapTight;
    case BranchHeuristic::GapP: return DynamicVCISMode::GapP;
    case BranchHeuristic::GapTightP: return DynamicVCISMode::GapTightP;
    default: return DynamicVCISMode::Off;
    }
}

const char* dynamicVCISName(DynamicVCISMode mode) {
    switch (mode) {
    case DynamicVCISMode::Off: return "off";
    case DynamicVCISMode::Gap: return "dyvcis";
    case DynamicVCISMode::GapTight: return "dyvcis-tight";
    case DynamicVCISMode::GapP: return "dyvcis-p";
    case DynamicVCISMode::GapTightP: return "dyvcis-tight-p";
    }
    throw std::logic_error("invalid dynamic VCIS mode");
}

bool dynamicVCISPersistent(DynamicVCISMode mode) {
    return mode == DynamicVCISMode::GapP || mode == DynamicVCISMode::GapTightP;
}

namespace {
struct DynamicCandidate {
    Var variable;
    double extra, frequency;
    long double activity;
};

bool betterCandidate(const DynamicCandidate& a, const DynamicCandidate& b) {
    if (a.extra != b.extra) return a.extra > b.extra;
    if (a.frequency != b.frequency) return a.frequency > b.frequency;
    if (a.activity != b.activity) return a.activity > b.activity;
    return a.variable < b.variable;
}

// The solver's arrays use stable IDs. Standalone views can use compact local arrays.
template<class ReadCandidate>
HeuristicChoice rankDynamic(const HeuristicView& view, DynamicVCISMode mode,
                            DynamicVCISStats& stats, std::vector<int>& positions, ReadCandidate read) {
    ++stats.recomputations;
    const bool gap = mode == DynamicVCISMode::Gap || mode == DynamicVCISMode::GapP;
    const auto raw = dynamicPBScores(view, gap, !gap, positions);
    const auto& scores = gap ? raw.gap_mean : raw.tight_mean;
    const bool persistent = dynamicVCISPersistent(mode);
    double maximum = 0;
    std::size_t i = 0;
    for (Var v : view.eligible) {
        while (view.variables[i] < v) ++i;
        maximum = std::max(maximum, scores[i]);
    }
    std::vector<DynamicCandidate> ranking;
    if (persistent) ranking.reserve(view.eligible.size());
    DynamicCandidate best{var_Undef, 0, 0, 0};
    i = 0;
    for (Var v : view.eligible) {
        while (view.variables[i] < v) ++i;
        auto candidate = read(v, i);
        if (!std::isfinite(candidate.extra) || !std::isfinite(candidate.frequency) ||
            !std::isfinite(candidate.activity))
            throw std::logic_error("non-finite dynamic VCIS ranking key");
        const double pb = maximum > 0 ? heuristicScoreScale * scores[i] / maximum : 0;
        candidate.extra = (candidate.extra + pb) / 2;
        if (persistent) ranking.push_back(candidate);
        else if (best.variable == var_Undef || betterCandidate(candidate, best)) best = candidate;
    }
    if (!persistent) return chosen(best.variable);
    std::sort(ranking.begin(), ranking.end(), betterCandidate);
    std::vector<Var> order;
    order.reserve(ranking.size());
    for (const auto& candidate : ranking) order.push_back(candidate.variable);
    return rankedChoice(std::move(order));
}
}

HeuristicChoice HeuristicEngine::rankDynamicVCIS(const HeuristicView& view, const Glucose::vec<double>& td,
    const Glucose::vec<double>& frequency, const std::vector<long double>& activity,
    DynamicVCISMode mode, DynamicVCISStats& stats) {
    const auto start = Clock::now();
    validate(view);
    if (mode == DynamicVCISMode::Off || view.eligible.empty() || view.variables.back() >= td.size() ||
        view.variables.back() >= frequency.size() || std::size_t(view.variables.back()) + 1 >= activity.size())
        throw std::logic_error("invalid dynamic VCIS ranking inputs");
    ++stats.selections;
    auto result = rankDynamic(view, mode, stats, positions_, [&](Var v, std::size_t) {
        // RoundingSat reserves activity[0].
        return DynamicCandidate{v, td[v], frequency[v], activity[v + 1]};
    });
    stats.seconds += std::chrono::duration<double>(Clock::now() - start).count();
    return result;
}

HeuristicChoice selectDynamicVCIS(const HeuristicView& view, const std::vector<double>& td,
    const std::vector<double>& frequency, const std::vector<long double>& activity,
    DynamicVCISMode mode, const HeuristicPathState& inherited, DynamicVCISStats& stats) {
    const auto start = Clock::now();
    validate(view);
    if (mode == DynamicVCISMode::Off) throw std::logic_error("missing dynamic VCIS mode");
    ++stats.selections;
    HeuristicChoice result;
    if (dynamicVCISPersistent(mode) && inherited.pending && !view.eligible.empty()) {
        const auto first = view.eligible.data();
        result = takeCandidate(first, first + view.eligible.size(), inherited, stats.skips);
        if (result.status == HeuristicStatus::Selected) ++stats.hits;
    }
    if (result.status != HeuristicStatus::Selected && !view.eligible.empty()) {
        if (td.size() != view.variables.size() || frequency.size() != td.size() || activity.size() != td.size())
            throw std::logic_error("invalid dynamic VCIS ranking inputs");
        std::vector<int> positions;
        result = rankDynamic(view, mode, stats, positions, [&](Var v, std::size_t i) {
            return DynamicCandidate{v, td[i], frequency[i], activity[i]};
        });
    }
    stats.seconds += std::chrono::duration<double>(Clock::now() - start).count();
    return result;
}

bool patohAvailable() {
#ifdef PBMC_USE_PATOH
    return true;
#else
    return false;
#endif
}

bool isPersistentHeuristic(BranchHeuristic kind) {
    return kind == BranchHeuristic::BC_P || kind == BranchHeuristic::DHP_P ||
        kind == BranchHeuristic::Wdeg_P || kind == BranchHeuristic::GapP ||
        kind == BranchHeuristic::GapTightP;
}

bool requiresPatoh(BranchHeuristic kind) {
    return kind == BranchHeuristic::DHP || kind == BranchHeuristic::DHP_P || kind == BranchHeuristic::SHP;
}

void HeuristicEngine::configure(BranchHeuristic kind, std::uint32_t seed) {
    if (requiresPatoh(kind) && !patohAvailable())
        throw std::invalid_argument(std::string("-heuristic=") + branchHeuristicName(kind) +
            " requires PBMC_USE_PATOH=ON");
    if (requiresPatoh(kind) && seed >= INT32_MAX)
        throw std::invalid_argument("PaToH requires -heuristic-seed in [0, 2147483646]");
    // TD/coefficient modes share ComponentManager's score selector. The engine
    // only owns structural selection and its history/persistent queues.
    kind_ = isScoreHeuristic(kind) ? BranchHeuristic::Legacy : kind;
    seed_ = seed;
    reset();
}

void HeuristicEngine::reset(std::size_t variables) {
    positions_.resize(variables);
    partitions_.clear();
    weights_.clear();
    root_order_.clear();
    root_order_initialized_ = false;
    stats_ = {};
}

bool HeuristicEngine::needsWeights() const {
    return kind_ == BranchHeuristic::Wdeg || isPersistentHeuristic(kind_);
}

HeuristicChoice HeuristicEngine::selectFromOrder(const Var* first, const Var* last,
        const HeuristicPathState& inherited, DynamicVCISStats* dynamic) {
    const auto start = Clock::now();
    HeuristicChoice result;
    if (kind_ == BranchHeuristic::SHP) {
        if (!root_order_initialized_ || inherited.shp_next > root_order_.size())
            throw std::logic_error("invalid SHP root order or cursor");
        auto pos = inherited.shp_next;
        while (pos < root_order_.size()) {
            const Var v = root_order_[pos++];
            if (std::binary_search(first, last, v)) {
                result = chosen(v);
                break;
            }
            ++stats_.shp_skips;
        }
        result.child_state.shp_next = pos;
        ++stats_.selections;
    } else {
        result = takeCandidate(first, last, inherited,
                               dynamic ? dynamic->skips : stats_.persistent_skips);
        // A miss is counted by the subsequent refresh.
        if (result.status == HeuristicStatus::Selected) {
            if (dynamic) {
                ++dynamic->hits;
                ++dynamic->selections;
            } else {
                ++stats_.persistent_hits;
                ++stats_.selections;
            }
        }
    }
    auto& seconds = dynamic ? dynamic->seconds : stats_.select_seconds;
    seconds += std::chrono::duration<double>(Clock::now() - start).count();
    return result;
}

mpz_class HeuristicEngine::weight(RowVersionID row) const {
    auto found = weights_.find(row);
    return found == weights_.end() ? mpz_class(1) : found->second;
}

void HeuristicEngine::bumpRow(RowVersionID row) {
    if (row == NO_ROW_VERSION) {
        ++stats_.unmapped_conflicts;
        return;
    }
    ++weights_.try_emplace(row, 1).first->second;
    ++stats_.weight_updates;
}

void HeuristicEngine::bumpRows(const std::vector<RowVersionID>& rows) {
    if (!needsWeights()) return;
    if (rows.size() == 1) return bumpRow(rows.front());
    std::unordered_set<RowVersionID> unique;
    for (RowVersionID row : rows)
        if (row != NO_ROW_VERSION && unique.insert(row).second) bumpRow(row);
    if (unique.empty()) ++stats_.unmapped_conflicts;
}

HeuristicChoice HeuristicEngine::select(const HeuristicView& view, const HeuristicPathState& inherited) {
    validate(view);
    const bool persistent = isPersistentHeuristic(kind_);
    if (!view.eligible.empty() && (kind_ == BranchHeuristic::SHP || (persistent && inherited.pending))) {
        const auto first = view.eligible.data();
        auto result = selectFromOrder(first, first + view.eligible.size(), inherited);
        if (kind_ == BranchHeuristic::SHP || result.status == HeuristicStatus::Selected) return result;
    }
    const auto start = Clock::now();
    ++stats_.selections;
    HeuristicChoice result;
    if (!view.eligible.empty()) {
        const HeuristicIndex index(view.variables, positions_);
        std::vector<Var> pending;
        auto* candidates = persistent ? &pending : nullptr;
        if (persistent) ++stats_.persistent_rebuilds;
        switch (kind_) {
        case BranchHeuristic::BC:
        case BranchHeuristic::BC_P: result = centrality(view, index, candidates); break;
        case BranchHeuristic::DHP:
        case BranchHeuristic::DHP_P: result = partition(view, index, candidates); break;
        case BranchHeuristic::Wdeg:
        case BranchHeuristic::Wdeg_P: {
            result = failed(HeuristicStatus::ZeroDegree);
            const auto degree = weightedDegrees(view, index);
            mpz_class best = 0;
            for (Var v : view.eligible) {
                const auto& weight = degree[index.at(v)];
                if (weight > best) {
                    best = weight; result = chosen(v);
                    if (persistent) pending.clear();
                }
                if (persistent && best > 0 && weight == best) pending.push_back(v);
            }
            break;
        }
        default:
            throw std::logic_error("unexpected heuristic for structural scoring");
        }
        if (persistent && result.status == HeuristicStatus::Selected) {
            if (pending.empty()) throw std::logic_error("persistent heuristic omitted candidates");
            // Wdeg-P ties were already collected in ascending variable ID order.
            if (pending.size() > 1 && kind_ != BranchHeuristic::Wdeg_P) {
                const auto degree = weightedDegrees(view, index);
                std::sort(pending.begin(), pending.end(), [&](Var a, Var b) {
                    const auto& wa = degree[index.at(a)];
                    const auto& wb = degree[index.at(b)];
                    if (wa != wb) return wa > wb;
                    return a < b;
                });
            }
            result = rankedChoice(std::move(pending));
        }
    }
    if (result.status == HeuristicStatus::Budget) ++stats_.budgets;
    if (result.status == HeuristicStatus::EmptyCut) ++stats_.empty_cuts;
    if (result.status == HeuristicStatus::ZeroDegree) ++stats_.zero_degrees;
    if (result.status == HeuristicStatus::BackendFailure) ++stats_.backend_failures;
    stats_.select_seconds += std::chrono::duration<double>(Clock::now() - start).count();
    return result;
}

HeuristicChoice HeuristicEngine::centrality(const HeuristicView& view, const HeuristicIndex& index,
                                           std::vector<Var>* ties) {
    const std::size_t n = view.variables.size();
    if (n > work_limit_) return failed(HeuristicStatus::Budget);
    std::vector<std::vector<std::size_t>> adj(n);
    std::uint64_t work = 0;
    auto spend = [&]() { return ++work <= work_limit_; };
    std::vector<std::size_t> local;
    for (const auto& row : view.rows) {
        const auto size = row.support.size();
        if (size < 2) continue;
        const std::uint64_t pairs = static_cast<std::uint64_t>(size) * (size - 1) / 2;
        if (pairs > work_limit_ - work) return failed(HeuristicStatus::Budget);
        local.clear();
        for (Var v : row.support) local.push_back(index.at(v));
        for (std::size_t i = 0; i < size; ++i)
            for (std::size_t j = i + 1; j < size; ++j) {
                const auto a = local[i], b = local[j];
                adj[a].push_back(b); adj[b].push_back(a);
            }
        work += pairs;
    }
    std::vector<std::size_t> predecessor_offsets(n + 1, 0);
    for (std::size_t v = 0; v < n; ++v) {
        auto& neighbors = adj[v];
        std::sort(neighbors.begin(), neighbors.end());
        neighbors.erase(std::unique(neighbors.begin(), neighbors.end()), neighbors.end());
        predecessor_offsets[v + 1] = predecessor_offsets[v] + neighbors.size();
    }
    // A vertex can have at most one predecessor per neighbor. Append in BFS order.
    std::vector<std::size_t> predecessors(predecessor_offsets.back());
    std::vector<std::size_t> ends(n), queue;
    queue.reserve(n);
    std::vector<int> distance(n);
    std::vector<long double> score(n, 0), paths(n), dependency(n);
    for (std::size_t s = 0; s < n; ++s) {
        // Clearing per-source arrays also costs O(n), even for isolated nodes.
        if (n > work_limit_ - work) return failed(HeuristicStatus::Budget);
        work += n;
        std::fill(distance.begin(), distance.end(), -1);
        std::fill(paths.begin(), paths.end(), 0);
        std::fill(dependency.begin(), dependency.end(), 0);
        std::copy_n(predecessor_offsets.begin(), n, ends.begin());
        queue.clear();
        queue.push_back(s);
        distance[s] = 0; paths[s] = 1;
        for (std::size_t head = 0; head < queue.size(); ++head) {
            const auto u = queue[head];
            if (!spend()) return failed(HeuristicStatus::Budget);
            for (auto v : adj[u]) {
                if (!spend()) return failed(HeuristicStatus::Budget);
                if (distance[v] < 0) { distance[v] = distance[u] + 1; queue.push_back(v); }
                if (distance[v] == distance[u] + 1) {
                    paths[v] += paths[u];
                    if (!std::isfinite(paths[v])) return failed(HeuristicStatus::Budget);
                    predecessors[ends[v]++] = u;
                }
            }
        }
        for (auto it = queue.rbegin(); it != queue.rend(); ++it) {
            const auto v = *it;
            for (std::size_t p = predecessor_offsets[v]; p < ends[v]; ++p) {
                if (!spend()) return failed(HeuristicStatus::Budget);
                const auto u = predecessors[p];
                dependency[u] += paths[u] / paths[v] * (1 + dependency[v]);
            }
            if (v != s) score[v] += dependency[v];
        }
    }
    Var best = view.eligible.front();
    for (Var v : view.eligible)
        if (score[index.at(v)] > score[index.at(best)]) best = v;
    if (ties)
        for (Var v : view.eligible)
            if (score[index.at(v)] == score[index.at(best)]) ties->push_back(v);
    return chosen(best);
}

std::vector<Var> cutVariables(const HeuristicView& view, const std::vector<int>& parts) {
    validate(view);
    if (parts.size() != view.rows.size()) throw std::logic_error("invalid row partition");
    std::unordered_map<Var, int> first;
    std::unordered_set<Var> cut;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (parts[i] != 0 && parts[i] != 1) throw std::logic_error("invalid partition side");
        for (Var v : view.rows[i].support) {
            auto inserted = first.emplace(v, parts[i]);
            if (!inserted.second && inserted.first->second != parts[i]) cut.insert(v);
        }
    }
    std::vector<Var> result;
    for (Var v : view.eligible) if (cut.count(v)) result.push_back(v);
    return result;
}

#ifdef PBMC_USE_PATOH
const std::vector<int>* HeuristicEngine::partitionSides(Partition& graph, int rows, bool reuse) {
    const int nets = static_cast<int>(graph.offsets.size()) - 1;
    Partition* slot = nullptr;
    if (reuse) {
        // The hash only chooses a slot. Compare the entire ordered incidence
        // structure, including empty nets and rows. configure() resets on seed changes.
        if (partitions_.empty()) partitions_.resize(128);
        std::uint64_t hash = rows;
        for (int x : graph.offsets) hash = (hash ^ x) * 1099511628211ULL;
        for (int x : graph.pins) hash = (hash ^ x) * 1099511628211ULL;
        auto& bucket = partitions_[(hash ^ (hash >> 32)) % partitions_.size()];
        auto& recent = bucket[0];
        auto& older = bucket[1];
        const auto matches = [&](const Partition& saved) {
            return saved.sides.size() == static_cast<std::size_t>(rows) &&
                   saved.offsets == graph.offsets && saved.pins == graph.pins;
        };
        // Promote a hit. On two misses reuse the older slot after a successful call.
        if (matches(recent)) {
            ++stats_.partition_hits;
            return &recent.sides;
        }
        std::swap(recent, older);
        if (matches(recent)) {
            ++stats_.partition_hits;
            return &recent.sides;
        }
        slot = &recent;
    }

    PaToH_Parameters args;
    if (PaToH_Initialize_Parameters(&args, PATOH_CONPART, PATOH_SUGPARAM_DEFAULT) != 0)
        return nullptr;
    args._k = 2;
    args.seed = static_cast<int>(seed_);
    std::vector<int> weights(std::size_t(rows) + nets, 1);
    auto* cells = weights.data();
    auto* net_weights = cells + rows;
    graph.sides.assign(rows, -1);
    int part_weights[2] = {}, cut = 0;
    struct FreeBackend { ~FreeBackend() { PaToH_Free(); } } release;
    ++stats_.patoh_calls;
    if (PaToH_Alloc(&args, rows, nets, 1, cells, net_weights, graph.offsets.data(), graph.pins.data()) != 0 ||
        PaToH_Part(&args, rows, nets, 1, 0, cells, net_weights, graph.offsets.data(), graph.pins.data(),
                   nullptr, graph.sides.data(), part_weights, &cut) != 0 ||
        std::any_of(graph.sides.begin(), graph.sides.end(), [](int p) { return p != 0 && p != 1; }))
        return nullptr;
    if (slot) *slot = graph;
    return &graph.sides;
}
#endif

HeuristicChoice HeuristicEngine::partition(const HeuristicView& view, const HeuristicIndex& index,
                                          std::vector<Var>* cuts, Children* children) {
#ifdef PBMC_USE_PATOH
    if (view.rows.size() < 2) return failed(HeuristicStatus::EmptyCut);
    if (view.rows.size() > work_limit_ || view.variables.size() > work_limit_ ||
        view.rows.size() >= INT32_MAX || view.variables.size() >= INT32_MAX)
        return failed(HeuristicStatus::Budget);
    const int c = static_cast<int>(view.rows.size()), n = static_cast<int>(view.variables.size());
    std::size_t nnz = 0;
    for (const auto& row : view.rows) {
        nnz += row.support.size();
        if (nnz > work_limit_ || nnz >= INT32_MAX) return failed(HeuristicStatus::Budget);
    }
    if (nnz == 0) return failed(HeuristicStatus::EmptyCut);
    // Limit retained buffers and lookup cost. Large graphs are transient.
    // Seed zero can return different partitions for identical inputs.
    const bool reuse = kind_ == BranchHeuristic::DHP_P && seed_ != 0 && nnz + n + c + 1 <= 512;
    Partition temporary;
    auto& graph = reuse ? small_graph_ : temporary;
    auto& offsets = graph.offsets;
    auto& pins = graph.pins;
    offsets.assign(n + 1, 0);
    pins.resize(nnz);
    for (const auto& row : view.rows)
        for (Var v : row.support) ++offsets[index.at(v)];
    std::partial_sum(offsets.begin(), offsets.end(), offsets.begin());
    // End offsets double as write cursors. Reverse filling restores the starts
    // and preserves ascending row order within every net, including empty nets.
    for (int r = c - 1; r >= 0; --r)
        for (Var v : view.rows[r].support) pins[--offsets[index.at(v)]] = r;

    const auto* sides = partitionSides(graph, c, reuse);
    if (!sides) return failed(HeuristicStatus::BackendFailure);
    const auto& parts = *sides;
    // The same net scan yields the cut and, for SHP, both child scopes.
    // An isolated variable stays on the left, as in the original partition.
    Var first = var_Undef;
    for (Var v : view.eligible) {
        const auto i = index.at(v);
        const int begin = offsets[i], end = offsets[i + 1];
        const int side = begin == end ? 0 : parts[pins[begin]];
        int p = begin + 1;
        while (p < end && parts[pins[p]] == side) ++p;
        if (p >= end) {
            if (children) (*children)[side].push_back(v);
            continue;
        }
        if (!cuts) return chosen(v);
        if (first == var_Undef) first = v;
        cuts->push_back(v);
    }
    return first == var_Undef ? failed(HeuristicStatus::EmptyCut) : chosen(first);
#else
    (void)view;
    (void)cuts;
    (void)index;
    (void)children;
    return failed(HeuristicStatus::BackendFailure);
#endif
}

void HeuristicEngine::initializeRootOrder(const HeuristicView& root) {
    if (kind_ != BranchHeuristic::SHP || root_order_initialized_) return;
    validate(root);
    const auto start = Clock::now();
    std::queue<std::vector<Var>> queue;
    queue.push(root.variables);
    std::uint64_t remaining = work_limit_;
    auto spend = [&](std::size_t amount) {
        if (amount > remaining) { remaining = 0; return false; }
        remaining -= amount;
        return true;
    };
    while (!queue.empty()) {
        auto variables = std::move(queue.front());
        queue.pop();
        if (variables.empty()) continue;
        if (variables.size() == 1) { root_order_.push_back(variables.front()); continue; }
        HeuristicView sub;
        sub.variables = std::move(variables);
        sub.eligible = sub.variables;
        const HeuristicIndex index(sub.variables, positions_);
        bool budget = !spend(sub.variables.size()) || !spend(root.rows.size());
        if (!budget) sub.rows.reserve(root.rows.size());
        for (const auto& row : root.rows) {
            if (budget || !spend(row.support.size())) { budget = true; break; }
            HeuristicRow filtered;
            filtered.version = row.version;
            for (Var v : row.support)
                if (index.find(v) != sub.variables.size()) filtered.support.push_back(v);
            // EDPLLSim keeps ALL root rows as cells, including rows with no
            // remaining pins in this subtree. Preserve that representation.
            sub.rows.push_back(std::move(filtered));
        }
        std::vector<Var> cuts;
        Children children;
        auto result = budget ? failed(HeuristicStatus::Budget) : partition(sub, index, &cuts, &children);
        if (result.status != HeuristicStatus::Selected) {
            // Empty cuts are terminal leaves in EDPLLSim. On resource/backend
            // failure use the same stable leaf order, never publish a partial permutation.
            root_order_.insert(root_order_.end(), sub.variables.begin(), sub.variables.end());
            if (result.status != HeuristicStatus::EmptyCut) {
                ++stats_.shp_fallback_leaves;
                if (result.status == HeuristicStatus::Budget) ++stats_.budgets;
                else ++stats_.backend_failures;
            }
            continue;
        }
        root_order_.insert(root_order_.end(), cuts.begin(), cuts.end());
        for (auto& child : children)
            if (!child.empty()) queue.push(std::move(child));
    }
    root_order_initialized_ = true;
    ++stats_.shp_builds;
    stats_.shp_build_seconds += std::chrono::duration<double>(Clock::now() - start).count();
}
}
