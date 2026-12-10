#include "core/Counter.h"
#include "core/heuristic.h"

#include <iostream>
#include <algorithm>
#include <sstream>
#include <stdexcept>

using namespace GPMC;

static void require(bool ok, const char* message) {
    if (!ok) throw std::logic_error(message);
}

class ScoreCounter : public PBcounter<mpz_class> {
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
        pbins.renumberVar();
        pbins.makeRenumberedCoeffPositive();
        pbins.computeVarCoeffScore(config.coef_tdscore, false);
        setNbVars(pbins.vars, true);
        copyPBInsNPVar();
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

class ViewCounter : public PBcounter<mpz_class> {
public:
    explicit ViewCounter(Configuration& options) : PBcounter(options) {}
    void run() {
        std::istringstream input("* #variable= 3 #constraint= 2\n"
            "+1 x1 +1 x2 >= 1 ;\n+1 x2 +1 x3 >= 1 ;\n");
        load(input);
        pbins.renumberVar();
        pbins.makeRenumberedCoeffPositive();
        pbins.simplifyRenumberedConstraint();
        pbins.computeVarCoeffScore(config.coef_tdscore, false);
        setNbVars(pbins.vars, true);
        copyPBInsNPVar(); copyPBInsPhase();
        require(addRows(), "view import");
        import();
        cmpmgr.init(nVars(), nPVars(), constraints, ca, rows_, &simp_rows_);
        require(!runPropagationWithoutLearnt(true), "unexpected root conflict");
        syncAssign();
        require(cmpmgr.splitComponent(assigns, lit_weight) == 1, "view decomposition");
        auto view = cmpmgr.buildHeuristicView(assigns);
        require(view.variables == std::vector<int>({0, 1, 2}), "zero-based stable IDs");
        require(view.rows.size() == 2, "view row count");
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
        simp_rows_.undo(0);
        view = cmpmgr.buildHeuristicView(assigns);
        require(view.rows.size() == 2 && view.rows.front().failure_weight == 2,
                "overlay undo preserves historical weights");
        PBconstraint reduced = metadata->content;
        reduced.lits.resize(1); reduced.coeffs.resize(1);
        simp_rows_.set(*metadata, reduced, true, 1);
        view = cmpmgr.buildHeuristicView(assigns);
        require(view.rows.front().support.size() == 1, "read shrunken overlay");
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

class ProbeCounter : public PBcounter<mpz_class> {
public:
    explicit ProbeCounter(Configuration& options) : PBcounter(options) {}
    void run() {
        std::istringstream input("* #variable= 3 #constraint= 3\n"
            "+1 x1 +1 x2 >= 1 ;\n+1 x1 +1 ~x2 >= 1 ;\n+1 x2 +1 x3 >= 1 ;\n");
        load(input);
        pbins.renumberVar(); pbins.makeRenumberedCoeffPositive();
        // Keep failed-literal work for the recursive simplifier.
        pbins.computeVarCoeffScore(config.coef_tdscore, false);
        setNbVars(pbins.vars, true); copyPBInsNPVar(); copyPBInsPhase();
        require(addRows(), "probe import");
        import();
        cmpmgr.init(nVars(), nPVars(), constraints, ca, rows_, &simp_rows_);
        require(!runPropagationWithoutLearnt(true), "probe native root conflict");
        syncAssign();
        require(cmpmgr.splitComponent(assigns, lit_weight) == 1, "probe component");
        simplifyNode();
        require(simp_stats.bicp_conflicts > 0, "fixture must find a failed probe");
        const auto& stats = cmpmgr.heuristicEngine().stats();
        require(stats.weight_updates == 0 && stats.unmapped_conflicts == 0,
                "temporary probes must not change heuristic history");
    }
};

class PersistentCounter : public PBcounter<mpz_class> {
public:
    explicit PersistentCounter(Configuration& options) : PBcounter(options) {}
    void run() {
        std::istringstream input("* #variable= 5 #constraint= 4\n"
            "+1 x1 +1 x2 +1 x3 >= 1 ;\n+1 x1 +1 x4 +1 x5 >= 1 ;\n"
            "+1 x2 +1 x3 >= 1 ;\n+1 x4 +1 x5 >= 1 ;\n");
        load(input);
        pbins.renumberVar(); pbins.makeRenumberedCoeffPositive();
        pbins.computeVarCoeffScore(config.coef_tdscore, false);
        setNbVars(pbins.vars, true); copyPBInsNPVar(); copyPBInsPhase();
        require(addRows(), "persistent import");
        import();
        cmpmgr.init(nVars(), nPVars(), constraints, ca, rows_, &simp_rows_);
        auto split = [&]() {
            require(!runPropagationWithoutLearnt(true), "persistent propagation");
            syncAssign();
            return cmpmgr.splitComponent(assigns, lit_weight);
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
            return cmpmgr.pickBranchVar(activity, exscore, assigns);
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

static void persistentEngineChecks(HeuristicEngine& engine) {
    for (auto kind : {BranchHeuristic::BC_P, BranchHeuristic::DomWdeg_P, BranchHeuristic::DHP_P}) {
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
    engine.configure(BranchHeuristic::DomWdeg_P, 1);
    auto dw = engine.select(clique);
    require(dw.variable == 4 && *dw.child_state.pending == std::vector<int>({4, 8}),
            "DomWdeg-P stores only best-ratio ties");
    if (patohAvailable()) {
        engine.configure(BranchHeuristic::DHP_P, 1);
        auto triangle = graph({0, 4, 8}, {{0, 4}, {4, 8}, {0, 8}});
        auto dhp = engine.select(triangle);
        require(dhp.status == HeuristicStatus::Selected && dhp.child_state.pending->size() == 2,
                "DHP-P stores whole cutset");
        const auto calls = engine.stats().patoh_calls;
        auto next = engine.select(triangle, dhp.child_state);
        require(next.variable != dhp.variable && engine.stats().patoh_calls == calls,
                "DHP-P reuses cut without partitioning again");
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
    auto cuts = *engine.select(root).child_state.pending;
    std::sort(cuts.begin(), cuts.end());
    engine.configure(BranchHeuristic::SHP, 7);
    bool rejected = false;
    try { engine.select(root); } catch (const std::logic_error&) { rejected = true; }
    require(rejected, "SHP cannot initialize lazily on a child component");
    engine.initializeRootOrder(root);
    auto order = engine.rootOrder();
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
        engine.configure(BranchHeuristic::Dom, 1);
        require(engine.select(path).variable == 0, "Boolean Dom");
        engine.configure(BranchHeuristic::Wdeg, 1);
        auto weighted = graph({0, 4, 8}, {{0, 4}, {4, 8}, {0}});
        weighted.rows.back().failure_weight = 1000;
        require(engine.select(weighted).variable == 4, "ignore unary weighted row");
        engine.bumpRows({1, 1, 0});
        require(engine.weight(1) == 2 && engine.stats().weight_updates == 1,
                "deduplicate conflict premises");
        engine.bumpRows({});
        require(engine.stats().unmapped_conflicts == 1, "unmapped conflict");
        engine.reset();
        require(engine.weight(1) == 1, "new instance history reset");
        engine.configure(BranchHeuristic::DomWdeg, 1);
        require(engine.select(weighted).variable == 4, "Boolean DomWdeg");
        require(engine.select(graph({0}, {{0}})).variable == var_Undef, "zero degree fallback");
        engine.configure(BranchHeuristic::Random, 55);
        std::vector<int> draws;
        for (int i = 0; i < 20; ++i) draws.push_back(engine.select(path).variable);
        engine.reset();
        for (int expected : draws) require(engine.select(path).variable == expected, "random reset seed");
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
        options.cntr.inprocess = true;
        options.cm.cacheMode = CacheMode::RESIDUAL;
        options.cm.heuristic = BranchHeuristic::Wdeg;
        ViewCounter counter(options);
        counter.run();
        ProbeCounter probe(options);
        probe.run();
        persistentEngineChecks(engine);
        options.cm.cacheMode = CacheMode::BYPASS;
        options.cm.heuristic = BranchHeuristic::BC_P;
        PersistentCounter persistent(options);
        persistent.run();
        staticEngineChecks(engine);
        if (patohAvailable()) {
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
