#include "core/Counter.h"
#include "core/heuristic.h"

#include <iostream>
#include <algorithm>
#include <cmath>
#include <limits>
#include <sstream>
#include <stdexcept>

using namespace GPMC;

static void require(bool ok, const char* message) {
    if (!ok) throw std::logic_error(message);
}

class ScoreCounter : public PBcounter {
public:
    explicit ScoreCounter(Configuration& options) : PBcounter(options) {}
    void check(bool td, bool vcis, bool coefficient_phase) {
        config.doTD = td;
        config.alwTD = false;
        config.useVCIS = vcis;
        config.useCoeffPhase = coefficient_phase;
        std::istringstream input("* #variable= 3 #constraint= 2\n"
            "+2 x1 +1 ~x2 >= 2 ;\n+1 x2 +1 x3 >= 1 ;\n");
        load(input);
        pbins.prepareRows();
        pbins.computeVarCoeffScore(config.coef_tdscore, false);
        setNbVars(pbins.vars, true);
        copyPBInsPhase();
        setExtraVarScore();
        // Preserve the original automatic TD skip, but never enable a separate
        // coefficient ranking when the TD framework is explicitly disabled.
        require(pbins.varCoeffScores.at(0) > 0, "fixture needs nonzero VCIS");
        for (int v = 0; v < pbins.vars; ++v) {
            require(exscore[v] == (td && vcis ? pbins.varCoeffScores.at(v) / 2 : 0),
                    "VCIS ranking must stay inside the TD framework");
            const int expected_phase = coefficient_phase && pbins.phase[v] > 0
                ? v + 1 : -(v + 1);
            require(phase[v + 1] == expected_phase, "coefficient phase ablation");
        }
    }
};

static HeuristicView graph(std::vector<int> variables,
                           std::vector<std::vector<int>> supports) {
    HeuristicView view{variables, variables, {}};
    RowVersionID version = 1;
    for (auto& support : supports) view.rows.push_back({version++, support, 1});
    return view;
}

class ViewCounter : public PBcounter {
public:
    explicit ViewCounter(Configuration& options) : PBcounter(options) {}
    void run() {
        std::istringstream input("* #variable= 3 #constraint= 2\n"
            "+1 x1 +1 x2 >= 1 ;\n+1 x2 +1 x3 >= 1 ;\n");
        load(input);
        pbins.prepareRows();
        pbins.preprocessRows();
        pbins.computeVarCoeffScore(config.coef_tdscore, false);
        setNbVars(pbins.vars, true);
        copyPBInsPhase();
        require(addRows(), "view import");
        import();
        cmpmgr.init(nVars(), constraints, ca, rows_, &simp_rows_);
        require(!runPropagationWithoutLearnt(true), "unexpected root conflict");
        syncAssign();
        require(cmpmgr.splitComponent(assigns) == 1, "view decomposition");
        auto view = cmpmgr.buildHeuristicView(assigns);
        require(view.variables == std::vector<int>({0, 1, 2}), "zero-based stable IDs");
        require(view.rows.size() == 2, "view row count");
        require(view.rows.front().coefficients.empty(), "structural view avoids numeric conversion");
        auto numeric = cmpmgr.buildHeuristicView(assigns, false, true);
        require(numeric.rows.front().gap == 1 &&
                numeric.rows.front().coefficients == std::vector<mpz_class>({1, 1}),
                "numeric view contains exact aligned residual terms");
        require(computeDynamicPBScores(numeric).gap_mean.size() == 3, "numeric view feeds score kernel");
        auto version = view.rows.front().version;
        const RowInfo* metadata = nullptr;
        for (const auto& row : rows_) if (row.version == version) metadata = &row;
        require(metadata != nullptr, "view row identity");
        cmpmgr.bumpHeuristicConflict(metadata->solver_id);
        view = cmpmgr.buildHeuristicView(assigns);
        require(view.rows.front().failure_weight == 2, "mapped native weight update");
        simp_rows_.set(*metadata, metadata->content, false, 1);
        view = cmpmgr.buildHeuristicView(assigns);
        require(view.rows.size() == 1, "inactive overlay omitted");
        require(cmpmgr.buildHeuristicView(assigns, false, true).rows.size() == 1,
                "numeric view also omits deleted rows");
        simp_rows_.undo(0);
        view = cmpmgr.buildHeuristicView(assigns);
        require(view.rows.size() == 2 && view.rows.front().failure_weight == 2,
                "overlay undo preserves historical weights");
        PBconstraint reduced = metadata->content;
        reduced.lits.resize(1); reduced.coeffs.resize(1);
        simp_rows_.set(*metadata, reduced, true, 1);
        view = cmpmgr.buildHeuristicView(assigns);
        require(view.rows.front().support.size() == 1, "read shrunken overlay");
        numeric = cmpmgr.buildHeuristicView(assigns, false, true);
        require(numeric.rows.front().coefficients.size() == 1 && numeric.rows.front().gap == 1,
                "numeric view reads shrunken overlay coefficients");
        simp_rows_.undo(0);
        // x2=false leaves both incident rows unary; native propagation fixes x1,x3.
        decide(-2);
        require(!runPropagationWithoutLearnt(true), "view propagation");
        syncAssign();
        // The original component now contains assigned variables and is rejected.
        bool rejected = false;
        try { cmpmgr.buildHeuristicView(assigns); }
        catch (const std::logic_error&) { rejected = true; }
        require(rejected, "stale component must be rejected");
        view = cmpmgr.buildHeuristicView(assigns, true);
        require(view.variables.empty() && view.rows.empty(), "root view filters fixed variables and satisfied rows");
    }
};

class NumericCounter : public PBcounter {
public:
    explicit NumericCounter(Configuration& options) : PBcounter(options) {}
    void run() {
        std::istringstream input("* #variable= 4 #constraint= 1\n"
            "+8 x1 +4 ~x2 +3 x3 +3 x4 >= 10 ;\n");
        load(input);
        pbins.prepareRows();
        pbins.computeVarCoeffScore(config.coef_tdscore, false);
        setNbVars(pbins.vars, true); copyPBInsPhase();
        require(addRows(), "numeric import"); import();
        cmpmgr.init(nVars(), constraints, ca, rows_, &simp_rows_);
        auto snapshot = [&]() {
            require(!runPropagationWithoutLearnt(true), "unexpected numeric conflict");
            syncAssign(); return cmpmgr.buildHeuristicView(assigns, true, true);
        };
        auto root = snapshot();
        require(root.rows.size() == 1 && root.rows[0].gap == 10 && root.rows[0].available == 18,
                "initial numeric gap and coefficient sum");
        decide(1);
        auto residual = snapshot();
        require(residual.rows[0].gap == 2 && residual.rows[0].available == 10 &&
                residual.rows[0].coefficients == std::vector<mpz_class>({4, 3, 3}),
                "numeric gap subtracts real positive assignment once");
        require(std::fabs(computeDynamicPBScores(residual).tight_mean[0] - .2) < 1e-12,
                "residual tightness uses uncropped remaining coefficient sum");
        decide(-2);
        require(snapshot().rows.empty(), "true negative literal satisfies numeric row");
        backjumpTo(0);
        auto restored = snapshot();
        require(restored.rows[0].gap == root.rows[0].gap &&
                restored.rows[0].available == root.rows[0].available &&
                restored.rows[0].coefficients == root.rows[0].coefficients,
                "numeric snapshot restored after rollback");
    }
};

class ProbeCounter : public PBcounter {
public:
    explicit ProbeCounter(Configuration& options) : PBcounter(options) {}
    void run() {
        std::istringstream input("* #variable= 3 #constraint= 3\n"
            "+1 x1 +1 x2 >= 1 ;\n+1 x1 +1 ~x2 >= 1 ;\n+1 x2 +1 x3 >= 1 ;\n");
        load(input);
        pbins.prepareRows();
        // Keep failed-literal work for the recursive simplifier.
        pbins.computeVarCoeffScore(config.coef_tdscore, false);
        setNbVars(pbins.vars, true); copyPBInsPhase();
        require(addRows(), "probe import");
        import();
        cmpmgr.init(nVars(), constraints, ca, rows_, &simp_rows_);
        require(!runPropagationWithoutLearnt(true), "probe native root conflict");
        syncAssign();
        require(cmpmgr.splitComponent(assigns) == 1, "probe component");
        simplifyNode();
        require(simp_stats.bicp_conflicts > 0, "fixture must find a failed probe");
        const auto& stats = cmpmgr.heuristicEngine().stats();
        require(stats.weight_updates == 0 && stats.unmapped_conflicts == 0,
                "temporary probes must not change heuristic history");
    }
};

class PersistentCounter : public PBcounter {
public:
    explicit PersistentCounter(Configuration& options) : PBcounter(options) {}
    void run() {
        std::istringstream input("* #variable= 5 #constraint= 4\n"
            "+1 x1 +1 x2 +1 x3 >= 1 ;\n+1 x1 +1 x4 +1 x5 >= 1 ;\n"
            "+1 x2 +1 x3 >= 1 ;\n+1 x4 +1 x5 >= 1 ;\n");
        load(input);
        pbins.prepareRows();
        pbins.computeVarCoeffScore(config.coef_tdscore, false);
        setNbVars(pbins.vars, true); copyPBInsPhase();
        require(addRows(), "persistent import");
        import();
        if (config.dynamicVCIS != DynamicVCISMode::Off) setExtraVarScore();
        cmpmgr.init(nVars(), constraints, ca, rows_, &simp_rows_);
        auto split = [&]() {
            require(!runPropagationWithoutLearnt(true), "persistent propagation");
            syncAssign();
            return cmpmgr.splitComponent(assigns);
        };
        require(split() == 1, "connected parent");
        const bool shp = cmpmgr.heuristicEngine().kind() == BranchHeuristic::SHP;
        const auto root_order = cmpmgr.heuristicEngine().rootOrder();
        const auto root_calls = cmpmgr.heuristicEngine().stats().patoh_calls;
        auto pending = std::make_shared<const std::vector<int>>(std::vector<int>{1, 2, 3, 4});
        cmpmgr.topComponent().heuristic_child = {pending, 0};
        decide(-1); cmpmgr.pushDecision(trail.size());
        require(split() == 2, "first value splits into siblings");
        auto choose = [&]() {
            const auto before = cmpmgr.heuristicEngine().stats().row_views;
            const auto v = cmpmgr.pickBranchVar(activity, exscore, assigns);
            require(cmpmgr.heuristicEngine().stats().row_views == before,
                    "pool hits and SHP selection must not build residual rows");
            return v;
        };
        auto completePair = [&](int variable) {
            decide(variable + 1); cmpmgr.pushDecision(trail.size());
            require(split() == 0, "pair positive leaf");
            cmpmgr.topDecision().increaseModels(mpz_class(1), true);
            require(backtrack() == RESOLVED, "pair second value");
            require(split() == 0, "pair negative leaf");
            cmpmgr.topDecision().increaseModels(mpz_class(1), true);
            return backtrack();
        };
        auto expected = [&]() {
            if (!shp) return cmpmgr.topComponent()[0];
            auto view = cmpmgr.buildHeuristicView(assigns);
            for (int v : root_order)
                if (std::binary_search(view.eligible.begin(), view.eligible.end(), v)) return v;
            return var_Undef;
        };
        const int first = expected();
        require(choose() == first, "first sibling uses inherited order");
        require(cmpmgr.topDecision().heuristic_seed.next == 0, "parent seed immutable");
        require(cmpmgr.topDecision().heuristic_seed.shp_next == 0, "parent SHP seed immutable");
        require(completePair(first) == GO_TO_NEXT_COMP, "next sibling");
        require(cmpmgr.topComponent().heuristic_inherited.next == 0, "sibling cursor independent");
        require(cmpmgr.topComponent().heuristic_inherited.shp_next == 0, "sibling SHP cursor independent");
        syncAssign();
        const int second = expected();
        require(choose() == second, "sibling did not lose earlier candidates");
        require(completePair(second) == RESOLVED, "parent opposite value");
        require(cmpmgr.topDecision().heuristic_seed.pending == pending &&
                cmpmgr.topDecision().heuristic_seed.next == 0, "opposite value preserves seed");
        require(split() == 2, "second value splits independently");
        require(cmpmgr.topDecision().heuristic_seed.shp_next == 0, "second value restores SHP cursor");
        require(choose() == first, "opposite value starts at original queue position");
        backjumpTo(0); cmpmgr.backjumpTo(0);
        require(!cmpmgr.topDecision().heuristic_seed.pending, "backjump drops descendant seeds");
        require(split() == 1, "root restored after jump");
        require(!cmpmgr.topComponent().heuristic_inherited.pending, "new root visit has no stale queue");
        require(cmpmgr.topComponent().heuristic_inherited.shp_next == 0, "jump restores root SHP cursor");
        if (shp) require(cmpmgr.heuristicEngine().rootOrder() == root_order &&
                cmpmgr.heuristicEngine().stats().shp_builds == 1 &&
                cmpmgr.heuristicEngine().stats().patoh_calls == root_calls,
                "SHP root order remains static through search and jumps");
    }
};

class SelectionCounter : public PBcounter {
public:
    explicit SelectionCounter(Configuration& options) : PBcounter(options) {}
    void run(bool pool_hit, bool reads_rows) {
        std::istringstream input("* #variable= 3 #constraint= 1\n"
            "+1 x1 +1 x2 +1 x3 >= 1 ;\n");
        load(input);
        pbins.prepareRows();
        pbins.computeVarCoeffScore(config.coef_tdscore, false);
        setNbVars(pbins.vars, true); copyPBInsPhase();
        require(addRows(), "selection import"); import(); setExtraVarScore();
        cmpmgr.init(nVars(), constraints, ca, rows_, &simp_rows_);
        require(!runPropagationWithoutLearnt(true), "selection propagation");
        syncAssign();
        require(cmpmgr.splitComponent(assigns) == 1, "selection component");
        // Poison the unused slot: the old PB overload read activity[v], so it
        // selected x1 here rather than the highest-activity variable x3.
        activity[0] = 100000;
        activity[1] = 10; activity[2] = 20; activity[3] = 100;
        cmpmgr.topComponent().heuristic_inherited = {
            std::make_shared<const std::vector<int>>(std::vector<int>{99, 1, 0}), 0};
        const auto before = cmpmgr.heuristicEngine().stats().row_views;
        const int selected = cmpmgr.pickBranchVar(activity, exscore, assigns);
        const auto& engine = cmpmgr.heuristicEngine();
        require(engine.stats().row_views == before + reads_rows,
                "row view is built only when scoring needs it");
        require(selected >= 0 && selected < 3, "eligible selection");
        if (pool_hit) {
            const auto& stats = engine.stats();
            const auto& dynamic = cmpmgr.dynamicVCISStats();
            require(selected == 1 && cmpmgr.topComponent().heuristic_child.next == 2 &&
                    cmpmgr.topComponent().heuristic_inherited.next == 0,
                    "pool hit advances only the child cursor");
            require(stats.persistent_hits + dynamic.hits == 1 &&
                    stats.persistent_skips + dynamic.skips == 1 &&
                    stats.selections + dynamic.selections == 1 &&
                    stats.persistent_rebuilds + dynamic.recomputations == 0,
                    "pool lookup counts a skipped candidate and a hit once");
        } else if (engine.kind() == BranchHeuristic::Legacy || engine.kind() == BranchHeuristic::DHP)
            require(selected == 2, "PB activity uses one-based RoundingSat IDs");
        else require(selected == 0, "pool-off follows its base heuristic");
        if (!pool_hit && engine.kind() != BranchHeuristic::SHP) {
            require(!cmpmgr.topComponent().heuristic_child.pending,
                    "disabled or non-P mode retains no candidate pool");
            cmpmgr.pushDecision(trail.size());
            require(!cmpmgr.topDecision().heuristic_seed.pending,
                    "disabled or non-P mode propagates no candidate pool");
        }
    }
};

static void selectionIntegrationChecks() {
    for (auto kind : {BranchHeuristic::Legacy, BranchHeuristic::SHP, BranchHeuristic::BC_P, BranchHeuristic::Wdeg_P,
                     BranchHeuristic::DHP_P}) {
        if (requiresPatoh(kind) && !patohAvailable()) continue;
        Configuration options;
        options.cntr.doTD = false;
        options.cm.cacheMaxCells = 0;
        options.cm.heuristic = kind;
        SelectionCounter counter(options);
        counter.run(isPersistentHeuristic(kind), false);
    }
    // Exercise both native PB legacy ranking branches.
    Configuration activity_options;
    activity_options.cntr.doTD = false;
    activity_options.cm.cacheMaxCells = 0;
    activity_options.cm.heuristic = BranchHeuristic::Legacy;
    activity_options.cm.varSelectionHueristics = 0;
    SelectionCounter activity_counter(activity_options);
    activity_counter.run(false, false);
    for (auto mode : {DynamicVCISMode::Gap, DynamicVCISMode::GapTight,
                      DynamicVCISMode::GapP, DynamicVCISMode::GapTightP}) {
        Configuration options;
        options.cntr.dynamicVCIS = mode;
        options.cntr.doTD = true;
        options.cntr.useVCIS = false;
        options.cm.cacheMaxCells = 0;
        options.cm.heuristic = BranchHeuristic::Legacy;
        options.cm.dynamicVCIS = mode;
        SelectionCounter counter(options);
        const bool hit = dynamicVCISPersistent(mode);
        counter.run(hit, !hit);
    }
}

static void persistentEngineChecks(HeuristicEngine& engine) {
    for (auto kind : {BranchHeuristic::BC_P, BranchHeuristic::Wdeg_P, BranchHeuristic::DHP_P}) {
        if (requiresPatoh(kind) && !patohAvailable()) continue;
        engine.configure(kind, 7);
        HeuristicPathState seed{std::make_shared<const std::vector<int>>(
            std::vector<int>{99, 0, 4, 8}), 0};
        auto a = engine.select(graph({0, 8}, {{0, 8}}), seed);
        auto aa = engine.select(graph({8}, {{8}}), a.child_state);
        auto b = engine.select(graph({4}, {{4}}), seed);
        auto opposite = engine.select(graph({0, 8}, {{0, 8}}), seed);
        require(a.variable == 0 && aa.variable == 8 && b.variable == 4 && opposite.variable == 0,
                "persistent branch and sibling filtering");
        require(!aa.child_state.pending, "consumed structural pool is not passed to descendants");
        require(seed.next == 0 && engine.stats().persistent_hits == 4 &&
                engine.stats().persistent_rebuilds == 0 && engine.stats().patoh_calls == 0,
                "inherited queue bypasses scoring and leaves input immutable");
        auto exhausted = engine.select(graph({12, 16}, {{12, 16}}), seed);
        if (kind == BranchHeuristic::DHP_P)
            require(exhausted.status == HeuristicStatus::EmptyCut && !exhausted.child_state.pending,
                    "DHP-P exhausted queue fallback clears old state");
        else require(exhausted.variable == 12 && exhausted.child_state.pending,
                     "persistent candidates rebuilt after exhaustion");
    }
    auto clique = graph({0, 4, 8}, {{0, 4, 8}, {4, 8}});
    clique.rows.back().failure_weight = 5;
    engine.configure(BranchHeuristic::BC_P, 1);
    auto bc = engine.select(clique);
    require(bc.variable == 4 && *bc.child_state.pending == std::vector<int>({4, 8, 0}),
            "BC-P ties sorted by weighted degree and stable ID");
    engine.setWorkLimit(0);
    require(engine.select(clique, bc.child_state).variable == 8,
            "BC-P queue hit does not recompute scores even without work budget");
    engine.setWorkLimit(2000000);
    engine.configure(BranchHeuristic::Wdeg_P, 1);
    auto wdeg = engine.select(clique);
    require(wdeg.variable == 4 && wdeg.child_state.pending &&
            *wdeg.child_state.pending == std::vector<int>({4, 8}),
            "Wdeg-P stores only maximum-weight ties in ID order");
    if (patohAvailable()) {
        engine.configure(BranchHeuristic::DHP_P, 1);
        auto triangle = graph({0, 4, 8}, {{0, 4}, {4, 8}, {0, 8}});
        auto dhp = engine.select(triangle);
        require(dhp.status == HeuristicStatus::Selected && dhp.child_state.pending &&
                dhp.child_state.pending->size() == 2,
                "DHP-P stores whole cutset");
        const Var other = dhp.child_state.pending->back();
        for (auto& row : triangle.rows)
            if (std::find(row.support.begin(), row.support.end(), other) != row.support.end() &&
                std::find(row.support.begin(), row.support.end(), dhp.variable) == row.support.end())
                row.failure_weight = 20;
        const auto reranked = engine.select(triangle);
        require(reranked.variable == other && reranked.child_state.pending &&
                reranked.child_state.pending->back() == dhp.variable,
                "DHP-P ranks the same PaToH cut by descending weighted degree");
        require(engine.stats().patoh_calls == 1 && engine.stats().partition_hits == 1 &&
                engine.stats().persistent_rebuilds == 2 && engine.stats().persistent_hits == 0,
                "DHP-P reuses only the partition and reranks using current weights");
        auto next = engine.select(triangle, dhp.child_state);
        require(next.variable != dhp.variable && engine.stats().patoh_calls == 1 &&
                engine.stats().partition_hits == 1 && engine.stats().persistent_hits == 1,
                "candidate hits bypass the partition table");

        auto renamed = graph({10, 14, 18}, {{10, 14}, {14, 18}, {10, 18}});
        renamed.eligible = {other + 10};
        auto filtered = engine.select(renamed);
        require(filtered.variable == other + 10 && !filtered.child_state.pending &&
                engine.stats().partition_hits == 2, "map cached sides to current IDs and eligibility");
        engine.setWorkLimit(1);
        require(engine.select(renamed).status == HeuristicStatus::Budget &&
                engine.stats().partition_hits == 2, "partition hits cannot bypass work limits");
        engine.setWorkLimit(2000000);
        std::swap(renamed.rows[0], renamed.rows[1]);
        engine.select(renamed);
        require(engine.stats().patoh_calls == 2, "same dimensions and degrees, different ordered pins");
        renamed.rows.emplace_back();
        engine.select(renamed);
        require(engine.stats().patoh_calls == 3, "an extra empty row changes the partition input");

        engine.configure(BranchHeuristic::DHP_P, 7);
        engine.select(triangle);
        require(engine.stats().patoh_calls == 1 && !engine.stats().partition_hits,
                "changing seeds clears partition history");
        engine.configure(BranchHeuristic::DHP_P, 0);
        engine.select(triangle);
        engine.select(triangle);
        require(engine.stats().patoh_calls == 2 && !engine.stats().partition_hits,
                "seed zero must call PaToH for every refresh");
        bool rejected = false;
        try { engine.configure(BranchHeuristic::DHP_P, INT32_MAX); }
        catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "reject the PaToH seed that can stall the backend");
    }
}

static void staticEngineChecks(HeuristicEngine& engine) {
    if (!patohAvailable()) {
        bool rejected = false;
        try { engine.configure(BranchHeuristic::SHP, 1); }
        catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "SHP requires PaToH");
        return;
    }
    auto root = graph({2, 7, 11, 20, 25}, {{2, 7}, {7, 11}, {11, 20}, {20, 25}});
    engine.configure(BranchHeuristic::DHP_P, 7);
    auto selected = engine.select(root);
    auto cuts = selected.child_state.pending ? *selected.child_state.pending :
        std::vector<int>{selected.variable};
    std::sort(cuts.begin(), cuts.end());
    engine.configure(BranchHeuristic::SHP, 7);
    bool rejected = false;
    try { engine.select(root); } catch (const std::logic_error&) { rejected = true; }
    require(rejected, "SHP cannot initialize lazily on a child component");
    engine.initializeRootOrder(root);
    auto order = engine.rootOrder();
    HeuristicEngine indexed;
    indexed.configure(BranchHeuristic::SHP, 7);
    indexed.reset(26);
    indexed.initializeRootOrder(root);
    require(indexed.rootOrder() == order, "SHP workspace preserves the sparse-ID root order");
    auto sorted = order;
    std::sort(sorted.begin(), sorted.end());
    require(sorted == root.variables, "SHP root order is a complete permutation");
    require(std::equal(cuts.begin(), cuts.end(), order.begin()), "SHP emits root cutset first");
    const auto calls = engine.stats().patoh_calls;
    require(calls > 0 && engine.stats().shp_builds == 1, "SHP actually partitions at root");
    engine.initializeRootOrder(graph({99}, {}));
    require(engine.rootOrder() == order && engine.stats().shp_builds == 1, "SHP root initialized once");
    HeuristicPathState state;
    for (int v : order) {
        auto selected = engine.select(root, state);
        require(selected.variable == v, "SHP cursor follows static order");
        state = selected.child_state;
    }
    require(engine.select(root, state).variable == var_Undef, "SHP exhausted order requests fallback");
    auto a = engine.select(graph({order[1]}, {}));
    auto b = engine.select(graph({order[0]}, {}));
    auto opposite = engine.select(graph({order[1]}, {}));
    require(a.variable == order[1] && b.variable == order[0] && opposite.variable == order[1],
            "SHP siblings and opposite branches have independent cursors");
    require(engine.stats().patoh_calls == calls, "SHP selection never repartitions");
    engine.reset();
    require(!engine.rootOrderInitialized() && engine.rootOrder().empty(), "new instance clears SHP order");
    engine.setWorkLimit(0);
    engine.initializeRootOrder(root);
    require(engine.rootOrder() == root.variables && engine.stats().shp_fallback_leaves == 1,
            "SHP budget fallback preserves all variables in stable order");
    engine.setWorkLimit(2000000);
    engine.reset();
    engine.initializeRootOrder(graph({}, {}));
    require(engine.rootOrderInitialized() && engine.rootOrder().empty(), "empty SHP root initialized");
    engine.reset();
    engine.initializeRootOrder(graph({99}, {}));
    require(engine.rootOrder() == std::vector<int>{99} && engine.stats().patoh_calls == 0,
            "singleton SHP leaf needs no backend call");
}

static void nonPersistentChecks() {
    const auto view = graph({0, 4, 8}, {{0, 4}, {4, 8}});
    const HeuristicPathState stale{std::make_shared<const std::vector<int>>(
        std::vector<int>{8}), 0};
    for (auto kind : {BranchHeuristic::BC, BranchHeuristic::DHP, BranchHeuristic::Wdeg}) {
        if (requiresPatoh(kind) && !patohAvailable()) continue;
        HeuristicEngine engine;
        engine.configure(kind, 7);
        const auto expected = engine.select(view);
        engine.reset();
        const auto actual = engine.select(view, stale);
        require(actual.variable == expected.variable && actual.status == expected.status,
                "non-P selection must ignore inherited candidate pool");
        require(!actual.child_state.pending && actual.child_state.next == 0 && stale.next == 0,
                "non-P selection must not save a reusable candidate pool");
        engine.select(view, stale);
        const auto& stats = engine.stats();
        require(stats.persistent_hits == 0 && stats.persistent_skips == 0 &&
                stats.persistent_rebuilds == 0, "non-P pool counters remain zero");
        if (kind == BranchHeuristic::DHP)
            require(stats.patoh_calls == 2, "non-P DHP repartitions each decision");
    }
    for (auto kind : {BranchHeuristic::BC_P, BranchHeuristic::DHP_P, BranchHeuristic::Wdeg_P}) {
        if (requiresPatoh(kind) && !patohAvailable()) continue;
        HeuristicEngine singleton;
        singleton.configure(kind, 7);
        auto one = singleton.select(graph({0}, {{0}}));
        require(!one.child_state.pending, "singleton structural ranking has no reusable pool");
    }
}

static void dynamicScoreChecks() {
    auto close = [](double a, double b) { return std::fabs(a - b) < 1e-12; };
    auto view = graph({2, 7, 11, 20, 99}, {{2, 7, 11}, {2, 20}});
    view.eligible = {2}; // U must still include every unassigned variable.
    view.rows[0].coefficients = {8, 6, 6}; view.rows[0].gap = 8;
    view.rows[1].coefficients = {3, 6}; view.rows[1].gap = 6;
    auto scores = computeDynamicPBScores(view);
    require(close(scores.gap_mean[0], .75) && close(scores.tight_mean[0], 11.0/30),
            "dynamic score hand calculation");
    require(close(scores.tight_mean[1], .3) && scores.gap_mean[4] == 0,
            "all-variable denominator and zero occurrence");
    const mpz_class huge = mpz_class(1) << 4096;
    view.rows[0].coefficients = {huge * 8, huge * 6, huge * 6};
    view.rows[0].gap = huge * 8;
    auto scaled = computeDynamicPBScores(view);
    require(close(scaled.gap_mean[0], scores.gap_mean[0]) &&
            close(scaled.tight_mean[0], scores.tight_mean[0]), "huge exact coefficients avoid inf/inf");
    view.rows[0].gap = huge * 4;
    scaled = computeDynamicPBScores(view);
    require(close(scaled.tight_mean[0], (0.2 + 1.0/3)/2), "coefficient clipping at gap");
    view.rows[0].gap = 0;
    require(close(computeDynamicPBScores(view).gap_mean[0], .5), "satisfied rows excluded from mean");
    view.rows[0].gap = huge * 30;
    bool rejected = false;
    try { computeDynamicPBScores(view); } catch (const std::logic_error&) { rejected = true; }
    require(rejected, "residual conflict is not a normal score");
    rejected = false;
    try { computeDynamicPBScores(graph({0, 1}, {{0, 1}})); }
    catch (const std::logic_error&) { rejected = true; }
    require(rejected, "missing numeric coefficients rejected");
    PBInstance instance;
    instance.vars = 3;
    PBconstraint a; a.lits = {1, 2, 3}; a.coeffs = {8, 2, 4}; a.rhs = 10;
    PBconstraint b; b.lits = {1, 2}; b.coeffs = {3, 6}; b.rhs = 6;
    instance.preparedRows = {a, b};
    instance.computeVarCoeffScore(100, false);
    require(close(instance.varCoeffScores.at(0), 100) &&
            close(instance.varCoeffScores.at(1), 100.0*12/13) &&
            close(instance.varCoeffScores.at(2), 100.0*4/13), "preserve actual static VCIS normalization");
}

static void dynamicSelectionChecks() {
    auto view = graph({0, 4, 8}, {{0, 4}, {4, 8}});
    for (auto& row : view.rows) { row.coefficients = {2, 1}; row.gap = 2; }
    const std::vector<double> zero(3, 0), frequency{0, 1, 0};
    const std::vector<long double> no_activity(3, 0), activity{0, 0, 2};
    for (auto mode : {DynamicVCISMode::Gap, DynamicVCISMode::GapTight}) {
        DynamicVCISStats stats;
        // Raw Gap: x0=1, x4=.75, x8=.5. A strong TD score must be retained.
        auto chosen = selectDynamicVCIS(view, {0, 0, 100}, zero, no_activity, mode, {}, stats);
        require(chosen.variable == 8 && !chosen.child_state.pending, "dynamic PB is combined with TD, not substituted for TD");
        HeuristicPathState stale{std::make_shared<const std::vector<int>>(std::vector<int>{8}), 0};
        auto fresh = selectDynamicVCIS(view, zero, zero, no_activity, mode, stale, stats);
        require(fresh.variable == 0 && !fresh.child_state.pending && stats.hits == 0,
                "non-P dynamic scoring never reuses a pool");
        auto p = mode == DynamicVCISMode::Gap ? DynamicVCISMode::GapP : DynamicVCISMode::GapTightP;
        DynamicVCISStats ps;
        auto singleton_view = graph({0}, {});
        auto one = selectDynamicVCIS(singleton_view, {0}, {0}, {0}, p, {}, ps);
        require(one.variable == 0 && !one.child_state.pending, "one candidate needs no pool");
        auto batch = selectDynamicVCIS(view, zero, zero, no_activity, p, {}, ps);
        require(batch.child_state.pending && batch.child_state.next == 1, "P stores remaining final-score ranking");
        auto sibling = selectDynamicVCIS(view, zero, zero, no_activity, p, batch.child_state, ps);
        auto opposite = selectDynamicVCIS(view, zero, zero, no_activity, p, batch.child_state, ps);
        require(sibling.variable == opposite.variable && batch.child_state.next == 1,
                "P siblings and opposite branches have independent cursors");
        auto structure_only = view;
        for (auto& row : structure_only.rows) row.coefficients.clear();
        require(selectDynamicVCIS(structure_only, zero, zero, no_activity, p, batch.child_state, ps).variable == sibling.variable,
                "P hit bypasses numeric view and score recomputation");
        require(selectDynamicVCIS(structure_only, {}, {}, {}, p, batch.child_state, ps).variable == sibling.variable,
                "P hit does not require unused TD/frequency/activity arrays");
        auto last = selectDynamicVCIS(structure_only, {}, {}, {}, p, sibling.child_state, ps);
        require(last.variable != sibling.variable && !last.child_state.pending,
                "consumed dynamic pool is not passed to descendants");
    }
    auto ties = graph({0, 4, 8}, {{0, 4, 8}});
    ties.rows[0].coefficients = {1, 1, 1}; ties.rows[0].gap = 1;
    DynamicVCISStats stats;
    require(selectDynamicVCIS(ties, zero, frequency, activity, DynamicVCISMode::Gap, {}, stats).variable == 4,
            "frequency breaks equal extra scores before activity");
    require(selectDynamicVCIS(ties, zero, zero, activity, DynamicVCISMode::Gap, {}, stats).variable == 8,
            "activity breaks equal extra scores and frequency");
    if (std::numeric_limits<long double>::max_exponent >
        std::numeric_limits<double>::max_exponent + 1) {
        const long double large = std::ldexp(1.0L, std::numeric_limits<double>::max_exponent);
        require(selectDynamicVCIS(ties, zero, zero, {0, large, 2 * large},
                    DynamicVCISMode::Gap, {}, stats).variable == 8,
                "native VSIDS values above DBL_MAX remain distinguishable");
    }

    // A P refresh retains the whole ranking, including positions beyond the old limit.
    std::vector<Var> variables;
    for (int i = 0; i < 25; ++i) variables.push_back(i);
    auto wide = graph(variables, {variables});
    wide.rows[0].coefficients.assign(variables.size(), 1);
    wide.rows[0].gap = 1;
    const std::vector<double> scores(variables.size(), 0);
    const std::vector<long double> wide_activity(variables.size(), 0);
    auto full = selectDynamicVCIS(wide, scores, scores, wide_activity, DynamicVCISMode::GapP, {}, stats);
    require(full.child_state.pending && *full.child_state.pending == variables,
            "dynamic P retains every eligible variable in score order");
}

int main() {
    try {
        for (bool td : {false, true}) {
            for (bool vcis : {false, true}) {
                Configuration options;
                ScoreCounter counter(options);
                counter.check(td, vcis, vcis);
            }
        }
        HeuristicEngine engine;
        dynamicScoreChecks();
        dynamicSelectionChecks();
        selectionIntegrationChecks();
        nonPersistentChecks();
        auto star = graph({2, 7, 11, 20}, {{2, 11}, {7, 11}, {11, 20}});
        engine.configure(BranchHeuristic::BC, 3);
        require(engine.select(star).variable == 11, "star BC center");
        star.eligible = {2, 7};
        require(engine.select(star).variable == 2, "BC eligible filtering");
        auto path = graph({0, 4, 8, 12}, {{0, 4}, {4, 8}, {8, 12}});
        require(engine.select(path).variable == 4, "path BC tie");
        auto disconnected = graph({0, 3, 6, 9}, {{0, 3}, {6, 9}});
        require(engine.select(disconnected).variable == 0, "disconnected zero BC");
        engine.setWorkLimit(1);
        require(engine.select(path).status == HeuristicStatus::Budget, "BC budget");
        engine.setWorkLimit(2000000);
        engine.configure(BranchHeuristic::Wdeg, 1);
        auto weighted = graph({0, 4, 8}, {{0, 4}, {4, 8}, {0}});
        weighted.rows.back().failure_weight = 1000;
        require(engine.select(weighted).variable == 4, "ignore unary weighted row");
        engine.reset(16);
        require(engine.select(weighted).variable == 4 &&
                engine.select(graph({2, 6, 12}, {{2, 6}, {6, 12}})).variable == 6,
                "reuse the same positions for disjoint components");
        bool stale = false;
        try { engine.select(graph({2, 6, 12}, {{4, 6}})); }
        catch (const std::logic_error&) { stale = true; }
        require(stale, "reject a previous component's variable at the same local index");
        engine.bumpRows({1, 1, 0});
        require(engine.weight(1) == 2 && engine.stats().weight_updates == 1,
                "deduplicate conflict premises");
        engine.bumpRows({});
        require(engine.stats().unmapped_conflicts == 1, "unmapped conflict");
        engine.reset();
        require(engine.weight(1) == 1, "new instance history reset");
        require(engine.select(graph({0}, {{0}})).variable == var_Undef, "zero degree fallback");
        require(cutVariables(path, {0, 1, 1}) == std::vector<int>{4}, "dual cut extraction");
        if (patohAvailable()) {
            engine.configure(BranchHeuristic::DHP, 1);
            auto choice = engine.select(path);
            require(choice.status == HeuristicStatus::Selected &&
                    (choice.variable == 4 || choice.variable == 8), "real PaToH cut");
            require(engine.stats().patoh_calls == 1, "PaToH actually called");
            require(engine.select(graph({0, 1}, {{0, 1}})).status == HeuristicStatus::EmptyCut,
                    "tiny partition fallback");
        } else {
            bool rejected = false;
            try { engine.configure(BranchHeuristic::DHP, 1); }
            catch (const std::invalid_argument&) { rejected = true; }
            require(rejected, "disabled PaToH rejected");
        }
        Configuration options;
        options.cm.cacheMaxCells = 20;
        options.cm.heuristic = BranchHeuristic::Wdeg;
        ViewCounter counter(options);
        counter.run();
        NumericCounter numeric(options);
        numeric.run();
        ProbeCounter probe(options);
        probe.run();
        persistentEngineChecks(engine);
        options.cm.cacheMaxCells = 0;
        options.cm.heuristic = BranchHeuristic::BC_P;
        PersistentCounter persistent(options);
        persistent.run();
        for (auto dynamic : {DynamicVCISMode::GapP, DynamicVCISMode::GapTightP}) {
            Configuration dynamic_options;
            dynamic_options.cntr.doTD = true;
            dynamic_options.cntr.useVCIS = false;
            dynamic_options.cntr.dynamicVCIS = dynamic;
            dynamic_options.cm.heuristic = BranchHeuristic::Legacy;
            dynamic_options.cm.dynamicVCIS = dynamic;
            dynamic_options.cm.cacheMaxCells = 0;
            PersistentCounter dynamic_counter(dynamic_options);
            dynamic_counter.run();
        }
        staticEngineChecks(engine);
        if (patohAvailable()) {
            options.cm.heuristic = BranchHeuristic::DHP_P;
            PersistentCounter dhp(options);
            dhp.run();
            options.cm.heuristic = BranchHeuristic::SHP;
            PersistentCounter shp(options);
            shp.run();
        }
        std::cout << "heuristic unit and residual-view checks passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
