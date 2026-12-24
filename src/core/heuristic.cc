#include "core/heuristic.h"

#include <algorithm>
#include <chrono>
#include <cmath>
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

void releaseConsumedPool(HeuristicPathState& state) {
    if (state.pending && state.next == state.pending->size()) {
        state.pending.reset();
        state.next = 0;
    }
}

std::unordered_map<Var, mpz_class> weightedDegrees(const HeuristicView& view) {
    std::unordered_map<Var, mpz_class> degree;
    for (const auto& row : view.rows)
        if (row.support.size() > 1)
            for (Var v : row.support) degree[v] += row.failure_weight;
    return degree;
}

void validate(const HeuristicView& view) {
    auto ordered = [](const std::vector<Var>& vars) {
        return std::is_sorted(vars.begin(), vars.end()) &&
            std::adjacent_find(vars.begin(), vars.end()) == vars.end() &&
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
        for (Var v : row.support)
            if (!std::binary_search(view.variables.begin(), view.variables.end(), v))
                throw std::logic_error("heuristic support outside component");
    }
}
}

BranchHeuristic parseBranchHeuristic(const std::string& name) {
    for (auto kind : {BranchHeuristic::Legacy, BranchHeuristic::TD, BranchHeuristic::VCIS,
            BranchHeuristic::Gap, BranchHeuristic::GapTight, BranchHeuristic::GapP,
            BranchHeuristic::GapTightP,
            BranchHeuristic::Random, BranchHeuristic::BC, BranchHeuristic::DHP,
            BranchHeuristic::Wdeg, BranchHeuristic::DomWdeg,
            BranchHeuristic::BC_P, BranchHeuristic::DHP_P, BranchHeuristic::DomWdeg_P,
            BranchHeuristic::SHP})
        if (name == branchHeuristicName(kind)) return kind;
    throw std::invalid_argument("unsupported -heuristic: " + name +
        " (available: legacy, td, vcis, dyvcis, dyvcis-tight, dyvcis-p, dyvcis-tight-p, "
        "random, bc, dhp, wdeg, domwdeg, bc-p, dhp-p, domwdeg-p, shp)");
}

static DynamicPBScores dynamicPBScores(const HeuristicView& view, bool want_gap, bool want_tight) {
    const std::size_t n = view.variables.size();
    std::unordered_map<Var, std::size_t> index;
    index.reserve(n);
    for (std::size_t i = 0; i < n; ++i) index.emplace(view.variables[i], i);
    std::vector<long double> gap_sum(want_gap ? n : 0, 0), tight_sum(want_tight ? n : 0, 0);
    std::vector<std::size_t> occurrences(n, 0);
    for (const auto& row : view.rows) {
        if (row.coefficients.size() != row.support.size())
            throw std::logic_error("dynamic PB score requires aligned coefficients");
        mpz_class available = 0;
        for (const auto& coefficient : row.coefficients) {
            if (coefficient <= 0) throw std::logic_error("non-positive dynamic PB coefficient");
            available += coefficient;
        }
        if (row.gap <= 0) continue;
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
    return dynamicPBScores(view, true, true);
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
    case BranchHeuristic::Random: return "random";
    case BranchHeuristic::BC: return "bc";
    case BranchHeuristic::DHP: return "dhp";
    case BranchHeuristic::Wdeg: return "wdeg";
    case BranchHeuristic::DomWdeg: return "domwdeg";
    case BranchHeuristic::BC_P: return "bc-p";
    case BranchHeuristic::DHP_P: return "dhp-p";
    case BranchHeuristic::DomWdeg_P: return "domwdeg-p";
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

bool hasPoolCandidate(const HeuristicView& view, const HeuristicPathState& state) {
    if (!state.pending) return false;
    if (state.next > state.pending->size()) throw std::logic_error("invalid heuristic pool cursor");
    for (std::size_t i = state.next; i < state.pending->size(); ++i)
        if (std::binary_search(view.eligible.begin(), view.eligible.end(), (*state.pending)[i])) return true;
    return false;
}

HeuristicChoice selectDynamicVCIS(const HeuristicView& view, const std::vector<double>& td,
    const std::vector<double>& frequency, const std::vector<long double>& activity,
    DynamicVCISMode mode,
    const HeuristicPathState& inherited, DynamicVCISStats& stats) {
    const auto start = Clock::now();
    validate(view);
    if (mode == DynamicVCISMode::Off)
        throw std::logic_error("invalid dynamic VCIS selection inputs");
    ++stats.selections;
    const bool persistent = dynamicVCISPersistent(mode);
    HeuristicChoice result;
    if (persistent && inherited.pending) {
        auto state = inherited;
        if (state.next > state.pending->size()) throw std::logic_error("invalid dynamic VCIS cursor");
        while (!view.eligible.empty() && state.next < state.pending->size()) {
            const Var v = (*state.pending)[state.next++];
            if (std::binary_search(view.eligible.begin(), view.eligible.end(), v)) {
                releaseConsumedPool(state);
                result = chosen(v); result.child_state = state; ++stats.hits; break;
            }
            ++stats.skips;
        }
    }
    if (result.status != HeuristicStatus::Selected && !view.eligible.empty()) {
        if (td.size() != view.variables.size() || frequency.size() != td.size() || activity.size() != td.size())
            throw std::logic_error("invalid dynamic VCIS ranking inputs");
        ++stats.recomputations;
        const bool gap_mode = mode == DynamicVCISMode::Gap || mode == DynamicVCISMode::GapP;
        const auto raw = dynamicPBScores(view, gap_mode, !gap_mode);
        const auto& score = gap_mode ? raw.gap_mean : raw.tight_mean;
        std::vector<std::size_t> indices;
        indices.reserve(view.eligible.size());
        double maximum = 0;
        std::size_t i = 0;
        for (Var v : view.eligible) {
            while (view.variables[i] < v) ++i;
            if (!std::isfinite(td[i]) || !std::isfinite(frequency[i]) || !std::isfinite(activity[i]))
                throw std::logic_error("non-finite dynamic VCIS ranking key");
            indices.push_back(i); maximum = std::max(maximum, score[i]);
        }
        std::vector<double> extra(td.size(), 0);
        for (auto i : indices) extra[i] = (td[i] + (maximum > 0 ? heuristicScoreScale * score[i] / maximum : 0)) / 2;
        auto better = [&](std::size_t a, std::size_t b) {
            if (extra[a] != extra[b]) return extra[a] > extra[b];
            if (frequency[a] != frequency[b]) return frequency[a] > frequency[b];
            if (activity[a] != activity[b]) return activity[a] > activity[b];
            return view.variables[a] < view.variables[b];
        };
        if (!persistent) {
            auto best = indices.front();
            for (auto i : indices) if (better(i, best)) best = i;
            result = chosen(view.variables[best]);
        } else {
            std::sort(indices.begin(), indices.end(), better);
            std::vector<Var> order;
            order.reserve(indices.size());
            for (auto index : indices) order.push_back(view.variables[index]);
            result = chosen(order.front());
            if (order.size() > 1) {
                result.child_state.pending = std::make_shared<const std::vector<Var>>(std::move(order));
                result.child_state.next = 1;
            }
        }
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
        kind == BranchHeuristic::DomWdeg_P || kind == BranchHeuristic::GapP ||
        kind == BranchHeuristic::GapTightP;
}

bool requiresPatoh(BranchHeuristic kind) {
    return kind == BranchHeuristic::DHP || kind == BranchHeuristic::DHP_P || kind == BranchHeuristic::SHP;
}

void HeuristicEngine::configure(BranchHeuristic kind, std::uint32_t seed) {
    if (requiresPatoh(kind) && !patohAvailable())
        throw std::invalid_argument(std::string("-heuristic=") + branchHeuristicName(kind) +
            " requires PBMC_USE_PATOH=ON");
    // TD/coefficient modes share ComponentManager's score selector. The engine
    // only owns structural selection and its history/persistent queues.
    kind_ = isScoreHeuristic(kind) ? BranchHeuristic::Legacy : kind;
    seed_ = seed;
    reset();
}

void HeuristicEngine::reset() {
    random_.seed(seed_);
    weights_.clear();
    root_order_.clear();
    root_order_initialized_ = false;
    stats_ = {};
}

bool HeuristicEngine::needsWeights() const {
    return kind_ == BranchHeuristic::Wdeg || kind_ == BranchHeuristic::DomWdeg ||
        isPersistentHeuristic(kind_);
}

bool HeuristicEngine::needsResidualRows(const HeuristicView& scope,
                                      const HeuristicPathState& inherited) const {
    if (kind_ == BranchHeuristic::Random ||
        kind_ == BranchHeuristic::SHP || kind_ == BranchHeuristic::Legacy) return false;
    return !isPersistentHeuristic(kind_) || !hasPoolCandidate(scope, inherited);
}

mpz_class HeuristicEngine::weight(RowVersionID row) const {
    auto found = weights_.find(row);
    return found == weights_.end() ? mpz_class(1) : found->second;
}

void HeuristicEngine::bumpRows(const std::vector<RowVersionID>& rows) {
    if (!needsWeights()) return;
    std::unordered_set<RowVersionID> unique;
    for (RowVersionID row : rows) {
        if (row == NO_ROW_VERSION || !unique.insert(row).second) continue;
        auto inserted = weights_.emplace(row, 1);
        ++inserted.first->second;
        ++stats_.weight_updates;
    }
    if (unique.empty()) ++stats_.unmapped_conflicts;
}

HeuristicChoice HeuristicEngine::select(const HeuristicView& view, const HeuristicPathState& inherited) {
    validate(view);
    const auto start = Clock::now();
    ++stats_.selections;
    HeuristicChoice result;
    const bool persistent = isPersistentHeuristic(kind_);
    if (persistent && inherited.pending) {
        if (inherited.next > inherited.pending->size())
            throw std::logic_error("invalid persistent heuristic cursor");
        auto state = inherited;
        while (!view.eligible.empty() && state.next < state.pending->size()) {
            Var v = (*state.pending)[state.next++];
            if (std::binary_search(view.eligible.begin(), view.eligible.end(), v)) {
                result = chosen(v);
                releaseConsumedPool(state);
                result.child_state = state;
                ++stats_.persistent_hits;
                break;
            }
            ++stats_.persistent_skips;
        }
    }
    if (!view.eligible.empty() && result.status != HeuristicStatus::Selected) {
        std::vector<Var> pending;
        if (persistent) ++stats_.persistent_rebuilds;
        switch (kind_) {
        case BranchHeuristic::Legacy:
        case BranchHeuristic::TD:
        case BranchHeuristic::VCIS:
        case BranchHeuristic::Gap:
        case BranchHeuristic::GapTight:
        case BranchHeuristic::GapP:
        case BranchHeuristic::GapTightP:
            throw std::logic_error("legacy selection must use ComponentManager");
        case BranchHeuristic::Random:
            result = chosen(view.eligible[std::uniform_int_distribution<std::size_t>(
                0, view.eligible.size() - 1)(random_)]);
            break;
        case BranchHeuristic::BC: result = centrality(view); break;
        case BranchHeuristic::DHP: result = partition(view); break;
        case BranchHeuristic::BC_P: result = centrality(view, &pending); break;
        case BranchHeuristic::DHP_P: result = partition(view, &pending); break;
        case BranchHeuristic::SHP: {
            if (!root_order_initialized_) throw std::logic_error("SHP root order was not initialized");
            if (inherited.shp_next > root_order_.size()) throw std::logic_error("invalid SHP cursor");
            auto pos = inherited.shp_next;
            while (pos < root_order_.size()) {
                const Var v = root_order_[pos++];
                if (std::binary_search(view.eligible.begin(), view.eligible.end(), v)) {
                    result = chosen(v);
                    result.child_state.shp_next = pos;
                    break;
                }
                ++stats_.shp_skips;
            }
            if (result.status != HeuristicStatus::Selected) result.child_state.shp_next = pos;
            break;
        }
        case BranchHeuristic::Wdeg:
        case BranchHeuristic::DomWdeg:
        case BranchHeuristic::DomWdeg_P: {
            result = failed(HeuristicStatus::ZeroDegree);
            auto degree = weightedDegrees(view);
            mpz_class best = 0;
            for (Var v : view.eligible) {
                // All live Boolean domains have size 2: min(2/w) == max(w).
                if (degree[v] > best) {
                    best = degree[v]; result = chosen(v);
                    if (persistent) pending.clear();
                }
                if (persistent && best > 0 && degree[v] == best) pending.push_back(v);
            }
            break;
        }
        }
        if (persistent && result.status == HeuristicStatus::Selected) {
            if (pending.empty()) throw std::logic_error("persistent heuristic omitted candidates");
            // Boolean domains are all 2. Increasing Dom/Wdeg is decreasing Wdeg.
            // DomWdeg-P candidates already have equal Wdeg; its tie key is ID.
            if (pending.size() > 1 && kind_ != BranchHeuristic::DomWdeg_P) {
                auto degree = weightedDegrees(view);
                std::sort(pending.begin(), pending.end(), [&](Var a, Var b) {
                    if (degree[a] != degree[b]) return degree[a] > degree[b];
                    return a < b;
                });
            }
            result.variable = pending.front();
            if (pending.size() > 1) {
                result.child_state.pending = std::make_shared<const std::vector<Var>>(std::move(pending));
                result.child_state.next = 1;
            }
        }
    }
    if (result.status == HeuristicStatus::Budget) ++stats_.budgets;
    if (result.status == HeuristicStatus::EmptyCut) ++stats_.empty_cuts;
    if (result.status == HeuristicStatus::ZeroDegree) ++stats_.zero_degrees;
    if (result.status == HeuristicStatus::BackendFailure) ++stats_.backend_failures;
    stats_.select_seconds += std::chrono::duration<double>(Clock::now() - start).count();
    return result;
}

HeuristicChoice HeuristicEngine::centrality(const HeuristicView& view, std::vector<Var>* ties) {
    const std::size_t n = view.variables.size();
    if (n > work_limit_) return failed(HeuristicStatus::Budget);
    std::unordered_map<Var, std::size_t> index;
    index.reserve(n);
    for (std::size_t i = 0; i < n; ++i) index.emplace(view.variables[i], i);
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

HeuristicChoice HeuristicEngine::partition(const HeuristicView& view, std::vector<Var>* cuts,
                                          std::vector<int>* row_parts) {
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
    std::vector<int> cells(c, 1), nets(n, 1), offsets(n + 1), pins(nnz);
    {
        std::unordered_map<Var, int> index;
        index.reserve(n);
        for (int i = 0; i < n; ++i) index.emplace(view.variables[i], i);
        for (const auto& row : view.rows)
            for (Var v : row.support) ++offsets[index.at(v) + 1];
        std::partial_sum(offsets.begin(), offsets.end(), offsets.begin());
        std::vector<int> cursor(offsets.begin(), offsets.end() - 1);
        // Keep the same net order and ascending row order within each net.
        for (int r = 0; r < c; ++r)
            for (Var v : view.rows[r].support) pins[cursor[index.at(v)]++] = r;
    }
    PaToH_Parameters args;
    if (PaToH_Initialize_Parameters(&args, PATOH_CONPART, PATOH_SUGPARAM_DEFAULT) != 0)
        return failed(HeuristicStatus::BackendFailure);
    args._k = 2;
    args.seed = static_cast<int>(seed_ & 0x7fffffffU);
    std::vector<int> parts(c, -1), part_weights(2, 0);
    int cut = 0;
    struct FreeBackend { ~FreeBackend() { PaToH_Free(); } } release;
    ++stats_.patoh_calls;
    if (PaToH_Alloc(&args, c, n, 1, cells.data(), nets.data(), offsets.data(), pins.data()) != 0 ||
        PaToH_Part(&args, c, n, 1, 0, cells.data(), nets.data(), offsets.data(), pins.data(),
                   nullptr, parts.data(), part_weights.data(), &cut) != 0)
        return failed(HeuristicStatus::BackendFailure);
    if (std::any_of(parts.begin(), parts.end(), [](int p) { return p != 0 && p != 1; }))
        return failed(HeuristicStatus::BackendFailure);
    if (row_parts) *row_parts = std::move(parts);
    const auto& sides = row_parts ? *row_parts : parts;
    Var first = var_Undef;
    int i = 0;
    for (Var v : view.eligible) {
        while (view.variables[i] < v) ++i;
        const int begin = offsets[i], end = offsets[i + 1];
        if (end - begin < 2) continue;
        const int side = sides[pins[begin]];
        for (int p = begin + 1; p < end; ++p) {
            if (sides[pins[p]] == side) continue;
            if (!cuts) return chosen(v);
            if (first == var_Undef) first = v;
            cuts->push_back(v);
            break;
        }
    }
    return first == var_Undef ? failed(HeuristicStatus::EmptyCut) : chosen(first);
#else
    (void)view;
    (void)cuts;
    (void)row_parts;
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
        sub.variables = variables;
        sub.eligible = variables;
        bool budget = !spend(variables.size()) || !spend(root.rows.size());
        std::unordered_set<Var> members;
        if (!budget) members.insert(variables.begin(), variables.end());
        for (const auto& row : root.rows) {
            if (budget || !spend(row.support.size())) { budget = true; break; }
            HeuristicRow filtered;
            filtered.version = row.version;
            for (Var v : row.support) if (members.count(v)) filtered.support.push_back(v);
            // EDPLLSim keeps ALL root rows as cells, including rows with no
            // remaining pins in this subtree. Preserve that representation.
            sub.rows.push_back(std::move(filtered));
        }
        std::vector<Var> cuts;
        std::vector<int> parts;
        auto result = budget ? failed(HeuristicStatus::Budget) : partition(sub, &cuts, &parts);
        if (result.status != HeuristicStatus::Selected) {
            // Empty cuts are terminal leaves in EDPLLSim. On resource/backend
            // failure use the same stable leaf order, never publish a partial permutation.
            root_order_.insert(root_order_.end(), variables.begin(), variables.end());
            if (result.status != HeuristicStatus::EmptyCut) {
                ++stats_.shp_fallback_leaves;
                if (result.status == HeuristicStatus::Budget) ++stats_.budgets;
                else ++stats_.backend_failures;
            }
            continue;
        }
        root_order_.insert(root_order_.end(), cuts.begin(), cuts.end());
        std::unordered_set<Var> cut_set(cuts.begin(), cuts.end());
        std::unordered_map<Var, int> side;
        for (std::size_t r = 0; r < sub.rows.size(); ++r)
            for (Var v : sub.rows[r].support)
                if (!cut_set.count(v)) side.emplace(v, parts[r]);
        std::vector<Var> left, right;
        for (Var v : variables) {
            if (cut_set.count(v)) continue;
            auto found = side.find(v);
            (found != side.end() && found->second == 1 ? right : left).push_back(v);
        }
        if (!left.empty()) queue.push(std::move(left));
        if (!right.empty()) queue.push(std::move(right));
    }
    root_order_initialized_ = true;
    ++stats_.shp_builds;
    stats_.shp_build_seconds += std::chrono::duration<double>(Clock::now() - start).count();
}
}
