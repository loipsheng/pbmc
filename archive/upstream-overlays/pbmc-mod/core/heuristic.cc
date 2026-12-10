#include "core/heuristic.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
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
    for (Var v : view.eligible)
        if (!std::binary_search(view.variables.begin(), view.variables.end(), v))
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
    for (auto kind : {BranchHeuristic::Legacy, BranchHeuristic::Dom,
            BranchHeuristic::Random, BranchHeuristic::BC, BranchHeuristic::DHP,
            BranchHeuristic::Wdeg, BranchHeuristic::DomWdeg,
            BranchHeuristic::BC_P, BranchHeuristic::DHP_P, BranchHeuristic::DomWdeg_P,
            BranchHeuristic::SHP})
        if (name == branchHeuristicName(kind)) return kind;
    throw std::invalid_argument("unsupported -heuristic: " + name +
        " (available: legacy, dom, random, bc, dhp, wdeg, domwdeg, bc-p, dhp-p, domwdeg-p, shp)");
}

const char* branchHeuristicName(BranchHeuristic kind) {
    switch (kind) {
    case BranchHeuristic::Legacy: return "legacy";
    case BranchHeuristic::Dom: return "dom";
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

bool patohAvailable() {
#ifdef PBMC_USE_PATOH
    return true;
#else
    return false;
#endif
}

bool isPersistentHeuristic(BranchHeuristic kind) {
    return kind == BranchHeuristic::BC_P || kind == BranchHeuristic::DHP_P ||
        kind == BranchHeuristic::DomWdeg_P;
}

bool requiresPatoh(BranchHeuristic kind) {
    return kind == BranchHeuristic::DHP || kind == BranchHeuristic::DHP_P || kind == BranchHeuristic::SHP;
}

void HeuristicEngine::configure(BranchHeuristic kind, std::uint32_t seed) {
    if (requiresPatoh(kind) && !patohAvailable())
        throw std::invalid_argument(std::string("-heuristic=") + branchHeuristicName(kind) +
            " requires PBMC_USE_PATOH=ON");
    kind_ = kind;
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
            throw std::logic_error("legacy selection must use ComponentManager");
        case BranchHeuristic::Dom: result = chosen(view.eligible.front()); break;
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
            if (kind_ != BranchHeuristic::DomWdeg_P) {
                auto degree = weightedDegrees(view);
                std::sort(pending.begin(), pending.end(), [&](Var a, Var b) {
                    if (degree[a] != degree[b]) return degree[a] > degree[b];
                    return a < b;
                });
            }
            result.variable = pending.front();
            result.child_state.pending = std::make_shared<const std::vector<Var>>(std::move(pending));
            result.child_state.next = 1;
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
    for (std::size_t i = 0; i < n; ++i) index.emplace(view.variables[i], i);
    std::vector<std::vector<std::size_t>> adj(n);
    std::uint64_t work = 0;
    auto spend = [&]() { return ++work <= work_limit_; };
    for (const auto& row : view.rows) {
        for (std::size_t i = 0; i < row.support.size(); ++i)
            for (std::size_t j = i + 1; j < row.support.size(); ++j) {
                if (!spend()) return failed(HeuristicStatus::Budget);
                const auto a = index.at(row.support[i]), b = index.at(row.support[j]);
                adj[a].push_back(b); adj[b].push_back(a);
            }
    }
    for (auto& neighbors : adj) {
        std::sort(neighbors.begin(), neighbors.end());
        neighbors.erase(std::unique(neighbors.begin(), neighbors.end()), neighbors.end());
    }
    std::vector<long double> score(n, 0);
    for (std::size_t s = 0; s < n; ++s) {
        // Clearing per-source arrays also costs O(n), even for isolated nodes.
        if (n > work_limit_ - work) return failed(HeuristicStatus::Budget);
        work += n;
        std::vector<int> distance(n, -1);
        std::vector<long double> paths(n, 0), dependency(n, 0);
        std::vector<std::vector<std::size_t>> predecessors(n);
        std::vector<std::size_t> queue{s};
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
                    predecessors[v].push_back(u);
                }
            }
        }
        for (auto it = queue.rbegin(); it != queue.rend(); ++it) {
            const auto v = *it;
            for (auto u : predecessors[v]) {
                if (!spend()) return failed(HeuristicStatus::Budget);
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
    std::unordered_map<Var, int> index;
    for (int i = 0; i < n; ++i) index.emplace(view.variables[i], i);
    std::vector<std::vector<int>> occurrences(n);
    std::size_t nnz = 0;
    for (int r = 0; r < c; ++r)
        for (Var v : view.rows[r].support) {
            if (++nnz > work_limit_ || nnz >= INT32_MAX) return failed(HeuristicStatus::Budget);
            occurrences[index.at(v)].push_back(r);
        }
    if (nnz == 0) return failed(HeuristicStatus::EmptyCut);
    std::vector<int> cells(c, 1), nets(n, 1), offsets(n + 1), pins;
    pins.reserve(nnz);
    for (int i = 0; i < n; ++i) {
        offsets[i] = static_cast<int>(pins.size());
        pins.insert(pins.end(), occurrences[i].begin(), occurrences[i].end());
    }
    offsets[n] = static_cast<int>(pins.size());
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
    auto variables = cutVariables(view, parts);
    if (cuts) *cuts = variables;
    if (row_parts) *row_parts = std::move(parts);
    return variables.empty() ? failed(HeuristicStatus::EmptyCut) : chosen(variables.front());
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
