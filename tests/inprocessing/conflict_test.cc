#include "core/Counter.h"

#include <gmpxx.h>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_set>

class ConflictCounter final : public GPMC::PBcounter {
public:
	explicit ConflictCounter(GPMC::Configuration& options) : PBcounter(options) {}

	void prepare(const std::string& formula) {
		std::istringstream input(formula);
		load(input);
		pbins.prepareRows();
		require(!pbins.unsat, "unexpected input conflict");
		pbins.computeVarCoeffScore(config.coef_tdscore, false);
		setNbVars(pbins.vars, true);
		copyPBInsPhase();
		require(addRows(), "unexpected import conflict");
		import();
		cmpmgr.init(nVars(), constraints, ca, rows_, &simp_rows_);
		propagate();
	}

	static void require(bool condition, const char* message) {
		if (!condition) throw std::logic_error(message);
	}

	void propagate() {
		require(!runPropagationWithoutLearnt(true), "native UP already found conflict");
	}

	bool checkSaved() {
		rs::CeSuper conflict = rs::CeNull();
		const bool excluded = excludedBySimplification(conflict);
		require(!conflict, "unexpected propagation conflict after promotion");
		return excluded;
	}

	int split() {
		syncAssign();
		return cmpmgr.splitComponent(assigns);
	}

	void branch(rs::Lit literal) {
		decide(literal);
		cmpmgr.pushDecision(trail.size());
		propagate();
	}

	GPMC::btStateT finishFree() {
		propagate();
		require(split() == 0, "leaf has unresolved components");
		cmpmgr.topDecision().increaseModels(mpz_class(1), true);
		return backtrack();
	}

	// Independent exhaustive proof of the original formula under the real trail.
	// Test inputs are tiny; production must provide its own exact proof.
	unsigned oracle(bool local = false, rs::Lit only = 0, rs::Lit second = 0) {
		std::unordered_set<GPMC::ClID> scope;
		if (local) {
			auto& component = cmpmgr.topComponent();
			for (int i = component.nVars() + 1;
					i < component.nVars() + component.nlongCls() + 1; ++i)
				scope.insert(component[i]);
		}
		unsigned count = 0;
		for (unsigned mask = 0; mask < (1u << nVars()); ++mask) {
			auto value = [&](rs::Lit literal) {
				const bool bit = (mask >> (rs::toVar(literal) - 1)) & 1;
				return literal > 0 ? bit : !bit;
			};
			bool model = true;
			if (only) model = value(only) && (!second || value(second));
			else for (rs::Lit literal : trail) model &= value(literal);
			for (const auto& row : rows_) {
				if (local && row.state == RowState::ATTACHED &&
						!scope.count(cmpmgr.rowBind(row.version).clid)) continue;
				rs::BigVal sum = 0;
				for (size_t i = 0; i < row.content.lits.size(); ++i)
					if (value(row.content.lits[i])) sum += row.content.coeffs[i];
				model &= sum >= row.content.rhs;
			}
			count += model;
		}
		return count;
	}

	GPMC::btStateT close() {
		require(oracle(true) == 0, "missing component-local UNSAT proof");
		const auto jumps = nbackjumps;
		const auto learned = learnedStack.size();
		const auto result = closeBranch();
		require(nbackjumps == jumps && learnedStack.size() == learned,
				"count-only conflict learned or jumped");
		return result;
	}

	void rootConflict() {
		cmpmgr.topDecision().increaseModels(mpz_class(8), true);
		require(close() == GPMC::EXIT, "root conflict did not terminate");
		require(cmpmgr.topDecision().totalModels() == 0 &&
				!cmpmgr.topDecision().hasModel() && conflicts == 1, "root count not zero");
	}

	void stageEquality(Int scale = 2) {
		require(groups_.size() == 1, "missing equality group");
		const auto& group = groups_.front();
		PBconstraint lower, upper;
		for (const auto& row : rows_) {
			if (row.version == group.lower) lower = row.content;
			if (row.version == group.upper) upper = row.content;
		}
		for (auto* row : {&lower, &upper}) {
			for (auto& coefficient : row->coeffs) coefficient *= scale;
			row->rhs *= scale;
		}
		require(simp_rows_.setGroup(group, lower, true, upper, true, decisionLevel()),
				"failed equivalent equality staging");
	}

	void branchConflict(bool failed_first, bool pollution) {
		require(split() == 1, "expected one root component");
		const auto component_id = cmpmgr.topComponent().id();
		branch(failed_first ? 1 : -1);
		if (!failed_first) {
			require(finishFree() == GPMC::RESOLVED, "did not visit second branch");
			propagate();
			require(cmpmgr.topDecision().totalModels() == 4, "lost first branch count");
		}
		require(oracle() == 0 && Reason[4] != rs::CRef_Undef,
				"missing real conflict scope or native equality Reason");
		const auto reason = Reason[4];
		const auto reason_id = ca[reason].id;
		const auto allocator = ca.at;
		GPMC::CacheEntryID child = 0;
		if (pollution) {
			require(split() == 1, "expected residual child");
			child = cmpmgr.topComponent().id();
			// This child really is UNSAT; simulate completion before the parent proof.
			cmpmgr.cacheModelCountOf(child, mpz_class(0));
			cmpmgr.eraseComponentStackID();
			cmpmgr.popComponent();
			require(cmpmgr.cache().hasEntry(child), "missing completed cache child");
			require(cmpmgr.cache().templateReferences() > 0, "child has no owned templates");
		}
		stageEquality();
		require(close() == (failed_first ? GPMC::RESOLVED : GPMC::EXIT),
				"wrong conflict transition");
		require(simp_rows_.size() == 0 && ca.at == allocator && ca[reason].id == reason_id,
				"conflict damaged equality undo or native Reason");
		if (pollution) {
			require(!cmpmgr.cache().hasEntry(child), "polluted descendant survived");
			if (failed_first)
				require(cmpmgr.cache().templateReferences() == 0, "template reference leaked");
		}
		if (failed_first)
			require(finishFree() == GPMC::EXIT, "sibling branch did not complete");
		require(cmpmgr.topDecision().totalModels() == 4, "incorrect branch sum");
		if (cmpmgr.cache().enabled())
			require(cmpmgr.cache().entry(component_id).model_count() == 4,
					"intermediate zero overwrote component sum");
	}

	void product() {
		require(split() == 2 && cmpmgr.topComponent().nVars() == 2,
				"expected independent small component first");
		const auto completed = cmpmgr.topComponent().id();
		branch(5);
		require(finishFree() == GPMC::RESOLVED, "small component first branch failed");
		require(finishFree() == GPMC::GO_TO_NEXT_COMP, "did not continue component product");
		require(cmpmgr.topDecision().totalModels() == 3, "lost completed component");
		branch(1);
		require(close() == GPMC::RESOLVED, "failed component branch skipped sibling");
		require(cmpmgr.cache().hasEntry(completed) &&
				cmpmgr.cache().entry(completed).model_count() == 3,
				"conflict erased an independent completed component");
		require(finishFree() == GPMC::EXIT, "component product did not finish");
		require(cmpmgr.topDecision().totalModels() == 12, "wrong component product");
	}

	void restart() {
		require(split() == 1, "missing component before jump");
		branch(1);
		stageEquality();
		require(close() == GPMC::RESOLVED, "could not leave failed branch");
		bjResolve(0); // Exercise the existing nonchronological restoration separately.
		require(decisionLevel() == 0 && simp_rows_.size() == 0 &&
				!cmpmgr.topDecision().hasUnprocessedSplitComp(), "bad restart state");
		branchConflict(false, false);
	}

	void nested() {
		require(oracle() == 44 && split() == 1, "incorrect nested input");
		branch(7);
		stageEquality(); // This parent's version must survive the inner conflict.
		const auto version = groups_.front().lower;
		const auto revision = simp_rows_.find(version)->revision;
		require(split() == 2, "outer decision did not split");
		branch(5);
		require(finishFree() == GPMC::RESOLVED, "inner first branch failed");
		require(finishFree() == GPMC::GO_TO_NEXT_COMP, "inner component did not finish");
		branch(1);
		stageEquality(3);
		require(close() == GPMC::RESOLVED && decisionLevel() == 2 &&
				simp_rows_.find(version)->revision == revision,
				"inner conflict did not restore parent overlay");
		require(finishFree() == GPMC::RESOLVED && decisionLevel() == 1 &&
				cmpmgr.topDecision().totalModels() == 12 && simp_rows_.size() == 0,
				"lost outer first branch or parent undo");
		propagate();
		require(split() == 1, "missing equality component in outer sibling");
		branch(1);
		require(finishFree() == GPMC::RESOLVED, "outer sibling equality branch failed");
		require(finishFree() == GPMC::EXIT && cmpmgr.topDecision().totalModels() == 44,
				"incorrect nested sum/product");
	}

	void bothZero() {
		require(split() == 1, "missing UNSAT component");
		branch(1);
		require(close() == GPMC::RESOLVED, "first zero skipped second branch");
		propagate();
		require(close() == GPMC::EXIT && cmpmgr.topDecision().totalModels() == 0,
				"two zero branches did not sum to zero");
	}

	void guards() {
		auto reject = [&] {
			const auto before = conflicts;
			try { (void)closeBranch(); }
			catch (const std::logic_error&) { return conflicts == before; }
			return false;
		};
		simp_active_ = true;
		require(reject(), "accepted conflict during simplification/probe");
		simp_active_ = false;

		branch(1);
		--qhead;
		require(reject(), "accepted unfinished propagation");
		++qhead;
		require(split() == 1 && reject(), "accepted unresolved split children");
	}

	void rprLearning(bool jump, bool product, bool counted) {
		on_bj = jump;
		require(split() == (product ? 2 : 1), "expected independent components");
		const auto scope = cmpmgr.topComponent().scope();
		require(cmpmgr.topComponent().containsVariable(7), "wrong first component");
		if (counted) {
			branch(7);
			require(finishFree() == GPMC::RESOLVED && limlevel == 1 &&
					cmpmgr.topDecision().totalModels() == 32, "missing protected RPR count");
			propagate();
		} else branch(-7);
		if (product) {
			auto& db = cmpmgr.ensureScopeNogoods();
			db.watch(0, {-7, 8});
			require(!checkSaved() && !simp_stats.learned_attached && db.watching(8) && Pos[8] == rs::INF,
					"propagated into an independent component");
		}
		// x1 is implied by x1 + x7 = 1, not a decision.
		require(rs::isTrue(Level, 1) && Reason[1] != rs::CRef_Undef, "missing equality reason");
		require(split() == 1 && cmpmgr.topComponent().scope() == scope, "lost chain scope");
		branch(2); // opposite unit weights on x2 must cancel
		auto result = simplifyNode();
		require(result.conflict == GPMC::ConflictKind::RprBounds, "RPR did not detect interval");
		auto proof = explainSimplification(result);
		require(proof == std::vector<rs::Lit>{-7}, "wrong polarity, pivot or global ID");
		require(oracle() == 0, "RPR proof admitted a model");
		require(resolveSimplification(result) == GPMC::RESOLVED &&
				simp_stats.learned == 1 && simp_stats.learned_literals == 1, "lost RPR proof");
		if (jump && !product && !counted) {
			require(nbackjumps == 1 && decisionLevel() == 0 && rs::isTrue(Level, 7) &&
					simp_stats.learned_jumps == 1 && cmpmgr.cache().checkLinkConsistency(),
					"failed to assert at the restored root");
		} else {
			require(nbackjumps == 0 && decisionLevel() == 2 && trail[trail_lim.back()] == -2,
					"jump across an independent component");
			propagate();
			syncAssign();
			const auto key = cmpmgr.referenceKey(cmpmgr.topComponent(), assigns);
			garbage_collect();
			require(checkSaved() && simp_stats.learned_pruned == 1 &&
					cmpmgr.referenceKey(cmpmgr.topComponent(), assigns) == key,
					"lost proof across GC or changed component key");
			if (counted) {
				require(closeBranch() == GPMC::EXIT && cmpmgr.topDecision().totalModels() == 32 &&
						cmpmgr.cache().checkLinkConsistency(), "lost protected RPR count");
				return;
			}
			require(closeBranch() == GPMC::RESOLVED && decisionLevel() == 1 &&
					rs::isTrue(Level, 7), "lost successful sibling after pruning");
			propagate();
			require(!checkSaved(), "excluded the feasible sibling");
		}
		require(oracle(false, -7) == 0, "short learned clause fails exhaustive check");
		if (product) {
			require(finishFree() == GPMC::GO_TO_NEXT_COMP && decisionLevel() == 0 &&
					cmpmgr.topDecision().totalModels() == 32, "lost first factor");
			require(cmpmgr.topComponent().scope() != scope && !cmpmgr.scopeNogoods() &&
					!cmpmgr.topComponent().containsVariable(7), "learned state escaped its scope");
			for (int v = 8; v <= 14; ++v) {
				if (v != 8) require(split() == 1, "missing remaining disjunction");
				branch(v);
				require(!checkSaved() && finishFree() == GPMC::RESOLVED,
						"wrong positive sibling");
				propagate();
			}
			require(finishFree() == GPMC::EXIT && cmpmgr.topDecision().totalModels() == 32 * 255 &&
					cmpmgr.cache().checkLinkConsistency(), "polluted component product");
			return;
		}
		require(finishFree() == GPMC::EXIT && cmpmgr.topDecision().totalModels() == 32 &&
				cmpmgr.cache().checkLinkConsistency(), "wrong learned count");
	}

	void jumpToProtectedLevel() {
		require(split() == 1, "missing two-gate component");
		branch(-7);
		require(finishFree() == GPMC::RESOLVED && limlevel == 1 &&
				cmpmgr.topDecision().totalModels() == 64, "missing first gate count");
		propagate();
		require(split() == 1, "missing second gate");
		branch(1);
		require(split() == 1, "missing conditional interval");
		branch(-2);
		auto result = simplifyNode();
		require(result.conflict == GPMC::ConflictKind::RprBounds &&
				explainSimplification(result) == std::vector<rs::Lit>{7, 1} && oracle(false, 7, 1) == 0,
				"failed to remove the irrelevant negative decision");
		require(resolveSimplification(result) == GPMC::RESOLVED && decisionLevel() == 1 &&
				limlevel == 1 && nbackjumps == 1 && cmpmgr.topDecision().totalModels() == 64 &&
				rs::isTrue(Level, -1) && Reason[1] != rs::CRef_Undef,
				"wrong assertion or lost first branch at the protected level");
		propagate();
		garbage_collect();
		require(oracle() == 32 && finishFree() == GPMC::EXIT &&
				cmpmgr.topDecision().totalModels() == 96 && cmpmgr.cache().checkLinkConsistency(),
				"incorrect sum after jumping to the protected level");
	}

	void wakeDecisionProof() {
		on_bj = false;
		require(split() == 1, "missing watched RPR component");
		branch(8);
		require(split() == 1, "missing first conditional component");
		branch(1);
		auto result = simplifyNode();
		require(explainSimplification(result) == std::vector<rs::Lit>{1} && oracle(false, 1) == 0,
				"failed to discharge a previous decision");
		require(resolveSimplification(result) == GPMC::RESOLVED, "missing chronological flip");
		propagate();
		require(!checkSaved() && cmpmgr.scopeNogoods()->watching(1),
				"did not watch the absent gate");
		require(finishFree() == GPMC::RESOLVED && rs::isTrue(Level, -8), "first half failed");
		propagate();
		require(!checkSaved() && split() == 1, "wrong scope after flipping x8");
		branch(1);
		require(checkSaved() && simp_stats.learned_pruned == 1 &&
				closeBranch() == GPMC::RESOLVED, "missed a previously learned gate");
		propagate();
		require(!checkSaved() && finishFree() == GPMC::EXIT &&
				cmpmgr.topDecision().totalModels() == 128 && cmpmgr.cache().checkLinkConsistency(),
				"wrong count after reactivating a watched proof");
	}

	void sparseJumpReason() {
		config.bj_threshold = 0.99;
		require(split() == 1, "missing unequal-weight fixture");
		for (int d : {8, 7, 1}) {
			branch(d);
			require(split() == 1, "lost residual interval");
		}
		branch(2);
		const auto result = simplifyNode();
		require(result.conflict == GPMC::ConflictKind::RprBounds && oracle(false, 7, 1) == 0 &&
				explainSimplification(result) == std::vector<rs::Lit>{7, 1},
				"retained a maximizing or cancelled decision");
		require(resolveSimplification(result) == GPMC::RESOLVED && decisionLevel() == 2 &&
				rs::isTrue(Level, -1) && Reason[1] != rs::CRef_Undef, "missed sparse assertion");
		propagate();
		garbage_collect();
		const auto& reason = ca[Reason[1]];
		require(reason.size() == 2 && reason.lit(0) == -1 && reason.lit(1) == -7 &&
				oracle() == 64, "jump restored unrelated decision in learned clause");
	}

	void promoteRprProof() {
		on_bj = false;
		const auto expected = oracle();
		require(expected == 384 && split() == 1, "wrong two-gate formula");
		branch(8);
		require(split() == 1, "missing first gate");
		branch(-7);
		require(finishFree() == GPMC::RESOLVED, "missing second branch of gate");
		propagate();
		require(split() == 1, "missing second gate");
		branch(1);
		const auto result = simplifyNode();
		require(explainSimplification(result) == std::vector<rs::Lit>{7, 1} &&
				oracle(false, 7, 1) == 0, "invalid binary RPR proof");
		const auto before = constraints.size();
		const auto conflicts_before = rs::stats.NCONFL;
		require(resolveSimplification(result) == GPMC::RESOLVED, "no chronological sibling");
		propagate();
		require(!checkSaved() && constraints.size() == before && cmpmgr.scopeNogoods()->watching(1),
				"attached above assertion level");
		require(finishFree() == GPMC::RESOLVED && rs::isTrue(Level, -8), "lost first half");
		propagate();
		require(!checkSaved() && simp_stats.learned_attached == 1 && constraints.size() == before + 1 &&
				rs::stats.NCONFL == conflicts_before + 1 && !cmpmgr.proofBudget().used && !cmpmgr.scopeNogoods(), "failed to move proof");
		require(split() == 1, "missing promoted component");
		branch(7);
		require(rs::isTrue(Level, -1) && Reason[1] == constraints.back(), "promotion did not propagate");
		reduceDB(true);
		garbage_collect();
		require(ca[Reason[1]].getOrigin() == rs::Origin::LEARNED && ca[Reason[1]].size() == 2,
				"lost promoted reason during cleanup");
		require(finishFree() == GPMC::RESOLVED && finishFree() == GPMC::EXIT &&
				cmpmgr.topDecision().totalModels() == expected && cmpmgr.cache().checkLinkConsistency(),
				"promotion changed count or cache links");
	}

	void deferAboveAssertion() {
		require(split() == 1 && oracle(false, 7, 1) == 0, "invalid gate fixture");
		branch(7);
		require(split() == 1, "missing second gate");
		branch(8);
		auto& db = cmpmgr.ensureScopeNogoods();
		db.watch(0, {7, 1});
		require(!checkSaved() && !simp_stats.learned_attached && db.watching(1) &&
				Pos[1] == rs::INF, "posted a unit above its assertion level");
		require(split() == 1, "missing last gate");
		branch(1);
		require(checkSaved() && simp_stats.learned_pruned == 1, "lost delayed branch exclusion");
	}

	void jointPropagation() {
		require(split() == 1 && !oracle(false, 3), "invalid joint proof fixture");
		branch(3);
		// The native row forbids x1 and x2 together. The other proof forces
		// x1 under x3. Their propagation forces -x2 and conflicts with the input.
		auto row = cePools.take32();
		row->addLhs(1, -1);
		row->addLhs(1, -2);
		row->addRhs(1);
		row->orig = rs::Origin::LEARNED;
		pending_learned_.emplace(1, PendingLearned{cmpmgr.topComponent().scope(), row->toSimple()});
		cmpmgr.ensureScopeNogoods().watch(0, {3, -1});
		rs::CeSuper conflict = rs::CeNull();
		require(!excludedByLearned(conflict) && conflict && conflict->hasNegativeSlack(Level) &&
				nchrono_attached == 1 && simp_stats.learned_attached == 1 &&
				!simp_stats.learned_pruned && !cmpmgr.proofBudget().used,
				"the two learned rows did not propagate together");
	}

	void fixedReason(int rule, rs::Lit implied, bool common) {
		root_k.k = 0;
		decide(4);
		propagate();
		if (!rule) {
			// Under x4 the two clauses together entail the staged unit.
			auto row = rows_[0].content;
			row.lits = {implied};
			row.coeffs = {1};
			simp_rows_.set(rows_[0], row, true, decisionLevel());
		}
		decide(5);
		propagate();
		decide(-6);
		propagate();
		require(oracle(false, 4, -implied) == 0 && oracle(false, -4, -implied) != 0,
				"bad conditional implication");
		require(simplifyNode().solved && rs::isTrue(Level, implied), "missing fixed variable");
		const auto ref = Reason[rs::toVar(implied)];
		require(ref != rs::CRef_Undef && simp_stats.bicp_probes <= 2 * simp_stats.bicp_candidates &&
				(!common || simp_stats.bicp_common), "lost reason or replayed ordinary probe");
		const auto& row = ca[ref];
		std::unordered_set<rs::Lit> expected{-4, 6, implied};
		if (!config.simplify_learning) expected.insert(-5);
		require(row.size() == expected.size() && simp_stats.reason_terms == row.size() &&
				simp_stats.reason_removed == static_cast<unsigned>(config.simplify_learning),
				"wrong reason length");
		for (unsigned i = 0; i < row.size(); ++i)
			require(expected.erase(row.lit(i)), "unexpected reason term");
		backjumpTo(1);
		require(Pos[rs::toVar(implied)] == rs::INF, "reason survived undo as an assignment");
		decide(-6);
		propagate();
		require(rs::isTrue(Level, implied) == config.simplify_learning,
				"incorrect propagation without the irrelevant middle decision");
	}

	void excessConflict(bool lp, bool tight) {
		root_k.k = 0;
		for (int d : {6, 7}) {
			decide(d);
			propagate();
		}
		const auto result = simplifyNode();
		const auto expected = tight ? std::vector<rs::Lit>{6, 7} : std::vector<rs::Lit>{6};
		require(result.conflict == (lp ? GPMC::ConflictKind::SbModel : GPMC::ConflictKind::RprBounds) &&
				explainSimplification(result) == expected && !oracle(false, 6, 7) &&
				(oracle(false, 6) > 0) == tight && oracle(false, 7) > 0,
				"incorrect strict deficit in the aggregated proof");
	}

	void sharedBrsReason() {
		// Resolving the input pair on x6 gives this overlay.
		auto row = rows_[0].content;
		row.lits = {1, 2, -3, -4};
		row.coeffs = {3, 3, 3, 1};
		row.rhs = 5;
		simp_rows_.set(rows_[0], row, true, 0);
		for (int d : {3, 4, 5}) {
			decide(d);
			propagate();
		}
		require(simplifyNode().status != GPMC::SimpStatus::CONFLICT &&
				simp_stats.brs_implied == 2 && simp_stats.reason_removed == 2,
				"missing shared BRS reduction");
		for (int p : {1, 2}) {
			require(oracle(false, 3, -p) == 0 && oracle(false, -3, -p) > 0 &&
					rs::isTrue(Level, p) && Reason[p] != rs::CRef_Undef, "invalid BRS witness");
			const auto& reason = ca[Reason[p]];
			std::unordered_set<rs::Lit> expected{-3, -5, p};
			for (unsigned i = 0; i < reason.size(); ++i)
				require(expected.erase(reason.lit(i)), "irrelevant false term in BRS reason");
			require(expected.empty(), "missing decision in BRS reason");
		}
	}

	void retainFullReason(bool bicp) {
		root_k.k = 0;
		for (int l : {4, 5, -6}) {
			decide(l);
			propagate();
		}
		require(simplifyNode().status != GPMC::SimpStatus::CONFLICT &&
				rs::isTrue(Level, -2) && ca[Reason[2]].size() == 4 && !simp_stats.reason_shortened,
				"discarded a necessary premise or used an insufficient row sum");
		if (bicp) require(simp_stats.bicp_common && oracle(false, -4, 2) && oracle(false, -5, 2),
				"each probe polarity needs its own premise");
		else require(simp_stats.sblp_implied && numeric_reasons_, "missing numeric fallback");
	}

	void assertingProof(bool contradict) {
		require(split() == 1 && oracle(false, 7, 1) == 0, "invalid asserting fixture");
		branch(7);
		auto& db = cmpmgr.ensureScopeNogoods();
		db.watch(0, {7, 1});
		rs::CeSuper conflict = rs::CeNull();
		require(!excludedBySimplification(conflict) && static_cast<bool>(conflict) == contradict &&
				simp_stats.learned_attached == 1 && Reason[1] == constraints.back() && rs::isTrue(Level, -1) &&
				!db.size() && !cmpmgr.proofBudget().used, "failed to propagate an asserting proof");
		if (contradict) require(conflict->hasNegativeSlack(Level), "lost native conflict");
		else require(qhead == static_cast<int>(trail.size()) && oracle() == 32, "unfinished propagation");
	}

	void oppositeRows(bool stale) {
		require(split() == 1, "missing BRS component");
		// Each block of four input clauses entails the corresponding shorter row.
		auto first = rows_[0].content, second = rows_[4].content;
		first.lits = {1}; first.coeffs = {1};
		second.lits = {-1, -6}; second.coeffs = {1, 1};
		simp_rows_.set(rows_[0], first, true, 0);
		simp_rows_.set(rows_[4], second, true, 0);
		branch(6);
		const auto result = simplifyNode();
		require(result.conflict == GPMC::ConflictKind::BrsOpposite &&
				explainSimplification(result) == std::vector<rs::Lit>{6} &&
				oracle(false, 6) == 0, "failed to resolve opposing BRS implications");
		if (stale) {
			simp_rows_.set(rows_[4], second, false, decisionLevel());
			try { (void)resolveSimplification(result); }
			catch (const std::logic_error&) {
				require(conflicts == 0 && decisionLevel() == 1, "stale conflict changed the search");
				return;
			}
			throw std::logic_error("accepted an obsolete row revision");
		}
		require(resolveSimplification(result) == GPMC::RESOLVED && rs::isTrue(Level, -6),
				"failed to flip the learned BRS gate");
		propagate();
		require(!checkSaved() && simplifyNode().solved &&
				finishFree() == GPMC::EXIT && cmpmgr.topDecision().totalModels() == 16,
				"BRS excluded valid models");
	}

	void bicpLearning() {
		require(split() == 1, "missing BICP component");
		branch(12);
		const auto before = trail;
		rs::CeSuper native;
		auto result = simplifyNode(native);
		require(!native && result.conflict == GPMC::ConflictKind::BicpOpposite &&
				result.pivot == 3 && result.first_probe == 1 && result.second_probe == 2 &&
				trail == before && qhead == static_cast<int>(trail.size()) &&
				!simp_stats.bicp_reused,
				"opposing probes leaked an assumption or a native conflict");
		require(explainSimplification(result) == std::vector<rs::Lit>{12} &&
				oracle() == 0, "wrong BICP explanation");
		require(resolveSimplification(result) == GPMC::RESOLVED && rs::isTrue(Level, -12) &&
				!checkSaved(), "BICP pruned a valid sibling");
		require(finishFree() == GPMC::EXIT && cmpmgr.topDecision().totalModels() == 2048,
				"wrong learned BICP count");
	}

	void bicpProof(bool bothGates, bool propagated, bool unrelatedNumeric = false) {
		require(split() == 1, "missing guarded probe component");
		const rs::Lit gate = propagated ? -14 : 12;
		branch(gate);
		require(rs::isTrue(Level, 12) && (!propagated || Reason[12] != rs::CRef_Undef),
				"missing real implication before speculative probe");
		require(split() == 1, "missing second probe decision");
		branch(13);
		numeric_reasons_ = unrelatedNumeric;
		garbage_collect();
		const auto before = trail, phases = phase;
		const auto reasons = Reason;
		const auto activities = activity;
		const auto pending = pending_learned_.size();
		const auto result = simplifyNode();
		require(result.conflict == GPMC::ConflictKind::BicpOpposite &&
				before == trail && phases == phase && reasons == Reason && activities == activity &&
				pending == pending_learned_.size() && qhead == static_cast<int>(trail.size()),
				"proof probes modified the real node");
		auto proof = explainSimplification(result);
		if (!config.simplify_learning || (unrelatedNumeric && bothGates)) {
			require(proof.empty() && !simp_stats.bicp_reused, "used an untrusted fallback");
			return;
		}
		require(simp_stats.bicp_probes == 4 && oracle(false, gate, 13) == 0 &&
				simp_stats.bicp_reused == (bothGates ? 0u : 2u),
				"did not reuse the original four probes");
		if (bothGates) {
			require(proof == std::vector<rs::Lit>{gate, 13} && oracle(false, gate) && oracle(false, 13) &&
					!simp_stats.bicp_shortened, "removed a necessary decision");
			require(resolveSimplification(result) == GPMC::RESOLVED && !nbackjumps &&
					rs::isTrue(Level, -13) && finishFree() == GPMC::RESOLVED &&
					finishFree() == GPMC::EXIT && cmpmgr.topDecision().totalModels() == 6144,
					"unsound pruning of the two-gate formula");
		} else {
			require(proof == std::vector<rs::Lit>{gate} && oracle(false, gate) == 0 &&
					simp_stats.bicp_shortened == 1 && simp_stats.bicp_removed == 1,
					"irrelevant decision retained in BICP proof");
			require(resolveSimplification(result) == GPMC::RESOLVED && nbackjumps == 1 &&
					decisionLevel() == 0 && rs::isTrue(Level, -gate) &&
					finishFree() == GPMC::EXIT && cmpmgr.topDecision().totalModels() == 4096,
					"wrong BICP assertion or free variable factor");
		}
		require(cmpmgr.cache().checkLinkConsistency(), "BICP proof corrupted cache links");
	}

	void lpProof(GPMC::ConflictKind source, bool certifiable) {
		root_k.k = 0;
		require(split() == 1, "missing guarded LP component");
		branch(-7);
		if (certifiable) {
			require(split() == 1, "missing residual LP component");
			branch(4);
		}
		const auto result = simplifyNode();
		require(result.conflict == source && oracle(false, -7) == 0,
				"wrong guarded LP conflict");
		auto calls = [&]() {
			return simp_stats.sblp_lp_calls + simp_stats.sclp_lp_calls + simp_stats.rirlp_lp_calls;
		};
		const auto before = calls();
		const auto proof = explainSimplification(result);
		if (certifiable) {
			require(proof == std::vector<rs::Lit>{-7}, "LP proof lost the gate or retained x4");
			auto incomplete = result;
			incomplete.conflict_rows.pop_back();
			require(explainSimplification(incomplete).empty(), "learned from an insufficient row sum");
		} else require(proof.empty(), "learned solely from the numerical result");
		require(resolveSimplification(result) == GPMC::RESOLVED && before == calls() &&
				nbackjumps == unsigned(certifiable) && simp_stats.lp_learned == unsigned(certifiable) &&
				simp_stats.lp_local == unsigned(!certifiable) && rs::isTrue(Level, 7),
				"wrong LP proof exit or extra optimization");
		require(finishFree() == GPMC::EXIT && cmpmgr.topDecision().totalModels() == 32 &&
				cmpmgr.cache().checkLinkConsistency(), "LP learning damaged count or cache");
	}

	void chronologicalLearning() {
		on_bj = false;
		require(split() == 1, "missing root component");
		branch(1);
		require(split() == 1, "missing residual component");
		decide(2);
		cmpmgr.pushDecision(trail.size());
		auto conflict = runPropagationWithoutLearnt(true);
		std::vector<rs::CeSuper> learned;
		int level = -1;
		require(conflict && analyzePBMC2(conflict, learned, level) && level == 1,
				"expected a conditional learned clause");
		const auto before = constraints.size();
		require(ResolveWithoutLit(level, learned.front()) == GPMC::RESOLVED &&
				trail[trail_lim.back()] == -2 && pending_learned_.size() == 1,
				"failed to retain the chronological proof");
		learned.clear();
		conflict = rs::CeNull();
		propagate();
		require(!excludedByLearned(conflict) && !conflict && constraints.size() == before &&
				pending_learned_.size() == 1, "attached above the assertion level");
		require(finishFree() == GPMC::RESOLVED && trail[trail_lim.back()] == -1,
				"failed to preserve the successful sibling");
		propagate();
		require(!excludedByLearned(conflict) && !conflict && constraints.size() == before + 1 &&
				ca[constraints.back()].getOrigin() == rs::Origin::LEARNED &&
				nchrono_attached == 1 && pending_learned_.empty() && nbackjumps == 0,
				"chronological proof did not become a watched learned constraint");
		require(finishFree() == GPMC::EXIT && cmpmgr.topDecision().totalModels() == 6,
				"wrong count after deferred attachment");
	}

	void protectedConflict() {
		require(split() == 1, "missing guarded component");
		branch(-1);
		require(finishFree() == GPMC::RESOLVED && limlevel == 1 &&
				cmpmgr.topDecision().totalModels() == 32, "missing counted sibling");
		propagate();
		require(split() == 1, "missing first residual component");
		branch(2);
		require(split() == 1, "missing second residual component");
		decide(3);
		cmpmgr.pushDecision(trail.size());
		auto conflict = runPropagationWithoutLearnt(true);
		require(static_cast<bool>(conflict), "missing native conflict");
		std::vector<rs::CeSuper> learned;
		int level = -1;
		require(analyzePBMC2(conflict, learned, level) && learned.size() == 1 &&
				level == 0 && limlevel == 1 && decisionLevel() == 3,
				"did not reproduce assertion/protected-level mismatch");
		require(learned.front()->vars.size() == 1 && learned.front()->hasLit(-1),
				"expected the global learned unit excluding the failed gate");
		// The learned unit is valid globally, but remains false at protected DL1.
		const auto constraints_before = constraints.size();
		const auto jumps_before = nbackjumps;
		// Seed a completed cached descendant born in the failed branch.
		GPMC::Component scope(2, 0);
		scope.pushVar(0); scope.pushVar(1); scope.closeVar(); scope.closeClID();
		Glucose::vec<Glucose::lbool> unassigned(nVars(), l_Undef);
		auto& cache = cmpmgr.cache();
		const auto father = cmpmgr.topComponent().id();
		const auto child = cache.createEntryFor(scope, 1, cmpmgr, unassigned);
		cache.add_descendant(father, child);
		cache.storeValueOf(child, mpz_class(4));
		cache.entry(child).eraseComponentStackID();
		require(ResolveWithoutLit(level, learned.front()) == GPMC::RESOLVED &&
				decisionLevel() == 3 && trail[trail_lim.back()] == -3 &&
				constraints.size() == constraints_before && nbackjumps == jumps_before,
				"attached or jumped to a conflicting protected state");
		require(!cache.hasEntry(child) && cache.checkLinkConsistency(),
				"chronological native conflict retained a failed-branch cache entry");
		learned.clear();
		conflict = rs::CeNull();
		for (int depth : {3, 2}) {
			propagate();
			require(decisionLevel() == depth && pending_learned_.size() == 1 &&
					excludedByLearned(conflict), "protected proof did not exclude the sibling");
			require(closeBranch() == (depth == 3 ? GPMC::RESOLVED : GPMC::EXIT),
					"protected proof skipped a chronological return");
		}
		require(nchrono_pruned == 2 && nbackjumps == jumps_before &&
				cmpmgr.topDecision().totalModels() == 32 && cache.checkLinkConsistency(),
				"lost counted models while reusing the protected proof");
	}
};

const std::string guarded =
		"* #variable= 4 #constraint= 5\n"
		"+1 ~x1 +1 x2 +1 x3 >= 1 ;\n"
		"+1 ~x1 +1 x2 +1 ~x3 >= 1 ;\n"
		"+1 ~x1 +1 ~x2 +1 x3 >= 1 ;\n"
		"+1 ~x1 +1 ~x2 +1 ~x3 >= 1 ;\n"
		"+1 x1 +1 x4 = 1 ;\n";

int main() {
	try {
		{
			GPMC::ProofBudget budget{64};
			GPMC::DecisionNogoods first(budget);
			first.watch(1, {1, -2});
			const auto initial = budget.used;
			{
				GPMC::DecisionNogoods second(budget);
				for (int i = 0; i < 100; ++i) second.watch(-3, {-3, 4});
				ConflictCounter::require(budget.skipped && budget.peak <= budget.limit &&
						first.watching(1) && !second.watching(1), "failed to bound independent proof tables");
				auto proof = second.take(-3);
				const auto used = budget.used;
				second.rewatch(std::move(proof), 4);
				ConflictCounter::require(second.watching(4) && budget.used == used, "lost watch on migration");
			}
			auto entry = first.take(1);
			ConflictCounter::require(budget.used == initial && entry.mapped() == std::vector<rs::Lit>{1, -2},
					"lost proof after scope exit");
			first.release(std::move(entry));
			ConflictCounter::require(!budget.used, "proof budget leaked after promotion");
		}
		{
			GPMC::Configuration cfg;
			ConflictCounter counter(cfg);
			counter.init();
			counter.prepare("* #variable= 6 #constraint= 6\n"
					"+1 ~x3 +1 x1 +1 x4 >= 1 ;\n+1 ~x3 +1 x1 +1 ~x4 >= 1 ;\n"
					"+1 ~x1 +1 ~x2 +1 x5 >= 1 ;\n+1 ~x1 +1 ~x2 +1 ~x5 >= 1 ;\n"
					"+1 ~x1 +1 x2 +1 x6 >= 1 ;\n+1 ~x1 +1 x2 +1 ~x6 >= 1 ;\n");
			counter.jointPropagation();
		}
		{
			GPMC::Configuration cfg;
			for (int id = 1; id <= 10; ++id)
				cfg.cntr.ablation.insert(static_cast<GPMC::SimpRule>(id));
			ConflictCounter counter(cfg);
			counter.init();
			counter.prepare("* #variable= 6 #constraint= 3\n"
					"+3 x1 +3 x2 +3 ~x3 +1 ~x4 +5 x6 >= 5 ;\n"
					"+3 x1 +3 x2 +3 ~x3 +1 ~x4 +5 ~x6 >= 5 ;\n"
					"+1 x3 +1 x5 >= 1 ;\n");
			counter.sharedBrsReason();
		}
		for (bool lp : {false, true}) for (bool tight : {false, true}) {
			GPMC::Configuration cfg;
			for (int id = 1; id <= 10; ++id)
				if (id != (lp ? 2 : 7)) cfg.cntr.ablation.insert(static_cast<GPMC::SimpRule>(id));
			ConflictCounter counter(cfg);
			counter.init();
			const std::string rhs = tight ? "3 ;\n" : "4 ;\n";
			counter.prepare("* #variable= 7 #constraint= 2\n"
					"+4 ~x6 +1 ~x7 +1 x1 +1 x2 +1 x3 +1 x4 +1 x5 >= " + rhs +
					"+4 ~x6 +1 ~x1 +1 ~x2 +1 ~x3 +1 ~x4 +1 ~x5 >= " + rhs);
			counter.excessConflict(lp, tight);
		}
		for (int rule : {0, 1, 2}) for (bool learn : {false, true}) {
			GPMC::Configuration cfg;
			cfg.cntr.simplify_learning = learn;
			for (int id = 1; id <= 10; ++id)
				if (id != rule) cfg.cntr.ablation.insert(static_cast<GPMC::SimpRule>(id));
			for (rs::Lit implied : {-1, -2}) {
				ConflictCounter counter(cfg);
				counter.init();
				const auto terms = implied == -1 ? "+1 ~x4 +1 ~x1 +1 " : "+1 ~x4 +1 ~x2 +1 ";
				const auto other = implied == -1 ? "x2" : "x1";
				counter.prepare(std::string("* #variable= 6 #constraint= 3\n") +
						terms + other + " >= 1 ;\n" + terms + "~" + other + " >= 1 ;\n"
						"+1 x4 +1 x5 +1 x6 +1 x3 >= 1 ;\n");
				counter.fixedReason(rule, implied, rule == 1 && implied == -2);
			}
			if (learn && rule != 0) {
				ConflictCounter counter(cfg);
				counter.init();
				counter.prepare(rule == 1 ?
						"* #variable= 6 #constraint= 3\n"
						"+1 ~x4 +1 ~x2 +1 x1 >= 1 ;\n+1 ~x5 +1 ~x2 +1 ~x1 >= 1 ;\n"
						"+1 x4 +1 x6 +1 x3 >= 1 ;\n" :
						"* #variable= 8 #constraint= 4\n"
						"+1 ~x4 +1 ~x2 +1 x1 >= 1 ;\n+1 ~x4 +1 ~x2 +1 ~x1 >= 1 ;\n"
						"+1 x4 +1 x5 +1 x6 +1 x3 >= 1 ;\n+1 x7 +1 x8 >= 1 ;\n");
				counter.retainFullReason(rule == 1);
			}
		}
		for (const auto source : {GPMC::ConflictKind::SbModel, GPMC::ConflictKind::ScHelpers,
				GPMC::ConflictKind::RirHelpers, GPMC::ConflictKind::RirUpper}) {
			const int rule = source == GPMC::ConflictKind::SbModel ? 2 :
					source == GPMC::ConflictKind::ScHelpers ? 6 : 10;
			const bool helpers = source == GPMC::ConflictKind::ScHelpers ||
					source == GPMC::ConflictKind::RirHelpers;
			GPMC::Configuration cfg;
			for (int id = 1; id <= 10; ++id)
				if (id != rule) cfg.cntr.ablation.insert(static_cast<GPMC::SimpRule>(id));
			for (int cache : {0, INT32_MAX}) {
				cfg.cm.cacheMaxCells = cache;
				ConflictCounter counter(cfg);
				counter.init();
				const std::string head = helpers ?
						"* #variable= 7 #constraint= 4\n+2 ~x1 +2 x2 +1 x3 +1 x5 >= 2 ;\n" :
						"* #variable= 7 #constraint= 3\n";
				counter.prepare(head +
						"+3 ~x1 +1 x2 +1 x3 +1 x4 +1 x5 +1 x6 >= 3 ;\n"
						"+3 ~x1 +1 ~x2 +1 ~x3 +1 ~x4 +1 ~x5 +1 ~x6 >= 3 ;\n"
						"+1 x1 +1 x7 = 1 ;\n");
				counter.lpProof(source, true);
			}
			if (rule == 2) {
				// The first pair demands ten units from nine available units.
				// The second system needs all three non-parallel inequalities.
				for (const std::string body : {
						"* #variable= 7 #constraint= 3\n"
						"+5 ~x1 +2 x2 +2 x3 +2 x4 +2 x5 +1 x6 >= 5 ;\n"
						"+5 ~x1 +2 ~x2 +2 ~x3 +2 ~x4 +2 ~x5 +1 ~x6 >= 5 ;\n",
						"* #variable= 7 #constraint= 4\n"
						"+2 ~x1 +1 x2 +1 x3 +1 x4 >= 2 ;\n"
						"+2 ~x1 +1 ~x2 +1 x5 +1 x6 >= 2 ;\n"
						"+2 ~x1 +1 ~x3 +1 ~x4 +1 ~x5 +1 ~x6 >= 2 ;\n"}) {
					ConflictCounter weighted(cfg);
					weighted.init();
					weighted.prepare(body + "+1 x1 +1 x7 = 1 ;\n");
					weighted.lpProof(source, true);
				}
				ConflictCounter counter(cfg);
				counter.init();
				// The first two rows contradict each other. The third adds enough
				// slack to prevent a certificate from the sum of all three.
				counter.prepare("* #variable= 7 #constraint= 4\n"
						"+2 ~x1 +1 x2 +1 x3 +1 x4 >= 2 ;\n"
						"+2 ~x1 +1 ~x2 +1 ~x3 +1 ~x4 >= 2 ;\n"
						"+1 ~x1 +1 x2 +1 x5 +1 x6 >= 1 ;\n"
						"+1 x1 +1 x7 = 1 ;\n");
				counter.lpProof(source, false);
			}
		}
		for (bool stale : {false, true}) {
			GPMC::Configuration cfg;
			ConflictCounter counter(cfg);
			counter.init();
			counter.prepare("* #variable= 6 #constraint= 8\n"
					"+1 x1 +1 x2 +1 x3 >= 1 ;\n+1 x1 +1 ~x2 +1 x3 >= 1 ;\n"
					"+1 x1 +1 x2 +1 ~x3 >= 1 ;\n+1 x1 +1 ~x2 +1 ~x3 >= 1 ;\n"
					"+1 ~x6 +1 ~x1 +1 x4 +1 x5 >= 1 ;\n+1 ~x6 +1 ~x1 +1 ~x4 +1 x5 >= 1 ;\n"
					"+1 ~x6 +1 ~x1 +1 x4 +1 ~x5 >= 1 ;\n+1 ~x6 +1 ~x1 +1 ~x4 +1 ~x5 >= 1 ;\n");
			counter.oppositeRows(stale);
		}
		for (int cache : {0, INT32_MAX}) {
			GPMC::Configuration cfg;
			cfg.cm.cacheMaxCells = cache;
			for (int id : {1, 2, 3, 4, 5, 6, 8, 9, 10})
				cfg.cntr.ablation.insert(static_cast<GPMC::SimpRule>(id));
			{
				ConflictCounter counter(cfg);
				counter.init();
				counter.prepare("* #variable= 7 #constraint= 2\n"
						"+3 ~x7 +3 ~x1 +1 x2 +1 x3 +1 x4 +1 x5 +1 x6 >= 3 ;\n"
						"+3 ~x7 +3 ~x1 +1 ~x2 +1 ~x3 +1 ~x4 +1 ~x5 +1 ~x6 >= 3 ;\n");
				counter.jumpToProtectedLevel();
			}
			{
				ConflictCounter counter(cfg);
				counter.init();
				counter.prepare("* #variable= 8 #constraint= 2\n"
						"+4 ~x1 +1 x2 +1 x3 +1 x4 +1 x5 +1 x6 +1 x7 +1 x8 >= 4 ;\n"
						"+4 ~x1 +1 ~x2 +1 ~x3 +1 ~x4 +1 ~x5 +1 ~x6 +1 ~x7 +1 ~x8 >= 4 ;\n");
				counter.wakeDecisionProof();
			}
			{
				ConflictCounter counter(cfg);
				counter.init();
				counter.prepare("* #variable= 9 #constraint= 2\n"
						"+5 ~x7 +5 ~x1 +1 x2 +1 x3 +1 x4 +1 x5 +1 x6 +2 x8 +1 x9 >= 5 ;\n"
						"+4 ~x7 +4 ~x1 +1 ~x2 +1 ~x3 +1 ~x4 +1 ~x5 +1 ~x6 +1 ~x8 +1 ~x9 >= 4 ;\n");
				counter.sparseJumpReason();
			}
			for (bool defer : {false, true}) {
				ConflictCounter counter(cfg);
				counter.init();
				counter.prepare("* #variable= 9 #constraint= 2\n"
						"+4 ~x7 +4 ~x1 +1 x2 +1 x3 +1 x4 +1 x5 +1 x6 +1 x8 +1 x9 >= 4 ;\n"
						"+4 ~x7 +4 ~x1 +1 ~x2 +1 ~x3 +1 ~x4 +1 ~x5 +1 ~x6 +1 ~x8 +1 ~x9 >= 4 ;\n");
				if (defer) counter.deferAboveAssertion();
				else counter.promoteRprProof();
			}
			for (bool contradict : {false, true}) {
				ConflictCounter counter(cfg);
				counter.init();
				counter.prepare(std::string("* #variable= 7 #constraint= ") + (contradict ? "4" : "2") +
						"\n+3 ~x7 +3 ~x1 +1 x2 +1 x3 +1 x4 +1 x5 +1 x6 >= 3 ;\n"
						"+3 ~x7 +3 ~x1 +1 ~x2 +1 ~x3 +1 ~x4 +1 ~x5 +1 ~x6 >= 3 ;\n" +
						(contradict ? "+1 ~x7 +1 x1 +1 x2 >= 1 ;\n+1 ~x7 +1 x1 +1 ~x2 >= 1 ;\n" : ""));
				counter.assertingProof(contradict);
			}
			for (bool jump : {false, true}) for (int scenario : {0, 1, 2}) {
				const bool product = scenario == 1;
				ConflictCounter counter(cfg);
				counter.init();
				std::string header = product ? "* #variable= 15 #constraint= 4\n" :
						"* #variable= 7 #constraint= 3\n";
				counter.prepare(header +
						"+3 ~x1 +1 x2 +1 x3 +1 x4 +1 x5 +1 x6 >= 3 ;\n"
						"+3 ~x1 +1 ~x2 +1 ~x3 +1 ~x4 +1 ~x5 +1 ~x6 >= 3 ;\n"
						"+1 x1 +1 x7 = 1 ;\n" +
						(product ? "+1 x8 +1 x9 +1 x10 +1 x11 +1 x12 +1 x13 +1 x14 +1 x15 >= 1 ;\n" : ""));
				counter.rprLearning(jump, product, scenario == 2);
			}
		}
		{
			GPMC::Configuration cfg;
			for (int id = 2; id <= 10; ++id)
				cfg.cntr.ablation.insert(static_cast<GPMC::SimpRule>(id));
			std::string formula;
			for (int i = 0; i < 4; ++i) {
				const auto a = std::to_string(4 + 2 * i), b = std::to_string(5 + 2 * i);
				const auto head = std::string("+1 ~x12 +1 ") + (i % 2 ? "~x" : "x") +
						std::to_string(i / 2 + 1) + " +1 x";
				formula += head + a + " >= 1 ;\n" + head + b + " >= 1 ;\n";
				formula += "+1 ~x12 +1 ~x" + a + " +1 ~x" + b + " +1 " +
						(i < 2 ? "x3" : "~x3") + " >= 1 ;\n";
			}
			ConflictCounter counter(cfg);
			counter.init();
			counter.prepare("* #variable= 12 #constraint= 12\n" + formula);
			counter.bicpLearning();
			std::string both = formula;
			for (size_t pos = 0; (pos = both.find("~x12", pos)) != std::string::npos; ) {
				pos += 4;
				both.insert(pos, " +1 ~x13");
			}
			for (bool necessary : {false, true}) {
				ConflictCounter traced(cfg);
				traced.init();
				traced.prepare(necessary ? "* #variable= 13 #constraint= 12\n" + both :
						"* #variable= 13 #constraint= 13\n" + formula + "+1 ~x12 +1 x13 +1 x1 >= 1 ;\n");
				traced.bicpProof(necessary, false, true);
			}
			for (int cache : {0, INT32_MAX}) for (bool learn : {false, true}) {
				cfg.cm.cacheMaxCells = cache;
				cfg.cntr.simplify_learning = learn;
				for (bool necessary : {false, true}) for (bool propagated : {false, true}) {
					ConflictCounter nested(cfg);
					nested.init();
					const auto head = "* #variable= " + std::to_string(13 + propagated) +
							" #constraint= " + std::to_string(13 - necessary + propagated) + "\n";
					const auto body = necessary ? both : formula + "+1 ~x12 +1 x13 +1 x1 >= 1 ;\n";
					nested.prepare(head + body + (propagated ? "+1 x12 +1 x14 = 1 ;\n" : ""));
					nested.bicpProof(necessary, propagated);
				}
			}
		}
		for (auto cache : {0, 20}) {
			GPMC::Configuration options;
			// Inspect completed payloads whenever the cache is enabled.
			options.cm.cacheMaxCells = cache ? INT32_MAX : 0;
			for (bool first : {false, true}) {
				ConflictCounter counter(options);
				counter.init();
				counter.prepare(guarded);
				counter.branchConflict(first, cache == 20);
			}
			ConflictCounter counter(options);
			counter.init();
			counter.prepare("* #variable= 2 #constraint= 4\n"
					"+1 x1 +1 x2 >= 1 ;\n+1 x1 +1 ~x2 >= 1 ;\n"
					"+1 ~x1 +1 x2 >= 1 ;\n+1 ~x1 +1 ~x2 >= 1 ;\n");
			counter.rootConflict();
		}
		GPMC::Configuration options;
		options.cm.cacheMaxCells = 20;
		options.cm.cacheMaxCells = INT32_MAX;
		{
			ConflictCounter counter(options);
			counter.init();
			counter.prepare("* #variable= 6 #constraint= 6\n" +
					guarded.substr(guarded.find('\n') + 1) + "+1 x5 +1 x6 >= 1 ;\n");
			counter.product();
		}
		{
			ConflictCounter counter(options);
			counter.init();
			counter.prepare(guarded);
			counter.restart();
		}
		{
			ConflictCounter counter(options);
			counter.init();
			counter.prepare(guarded);
			counter.guards();
		}
		{
			ConflictCounter counter(options);
			counter.init();
			counter.prepare("* #variable= 7 #constraint= 3\n"
					"+3 ~x1 +1 x2 +1 x3 +1 x4 +1 x5 +1 x6 >= 3 ;\n"
					"+3 ~x1 +1 ~x2 +1 ~x3 +1 ~x4 +1 ~x5 +1 ~x6 >= 3 ;\n"
					"+1 x1 +1 x7 = 1 ;\n");
			counter.protectedConflict();
		}
		{
			ConflictCounter counter(options);
			counter.init();
			counter.prepare("* #variable= 3 #constraint= 2\n"
					"+1 ~x1 +1 ~x2 +1 x3 >= 1 ;\n"
					"+1 ~x1 +1 ~x2 +1 ~x3 >= 1 ;\n");
			counter.chronologicalLearning();
		}
		{
			ConflictCounter counter(options);
			counter.init();
			counter.prepare("* #variable= 7 #constraint= 6\n"
					"+1 ~x7 +1 ~x1 +1 x2 +1 x3 >= 1 ;\n"
					"+1 ~x7 +1 ~x1 +1 x2 +1 ~x3 >= 1 ;\n"
					"+1 ~x7 +1 ~x1 +1 ~x2 +1 x3 >= 1 ;\n"
					"+1 ~x7 +1 ~x1 +1 ~x2 +1 ~x3 >= 1 ;\n"
					"+1 x1 +1 x4 = 1 ;\n"
					"+1 ~x7 +1 x5 +1 x6 >= 1 ;\n");
			counter.nested();
		}
		{
			ConflictCounter counter(options);
			counter.init();
			std::string formula = "* #variable= 3 #constraint= 8\n";
			for (int mask = 0; mask < 8; ++mask) {
				for (int variable = 1; variable <= 3; ++variable)
					formula += "+1 " + std::string((mask >> (variable - 1)) & 1 ? "~x" : "x") +
							std::to_string(variable) + " ";
				formula += ">= 1 ;\n";
			}
			counter.prepare(formula);
			counter.bothZero();
		}
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
	return 0;
}
