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
		pbins.preprocessRows();
		require(!pbins.inferredUnsat, "unexpected preprocessing conflict");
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
	unsigned oracle(bool local = false) {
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
			for (rs::Lit literal : trail) model &= value(literal);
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
		cache.entry(child).set_father(father);
		cache.add_descendant(father, child);
		cache.storeValueOf(child, mpz_class(4));
		cache.entry(child).eraseComponentStackID();
		require(ResolveWithoutLit(level, learned.front()) == GPMC::RESOLVED &&
				decisionLevel() == 3 && trail[trail_lim.back()] == -3 &&
				constraints.size() == constraints_before && nbackjumps == jumps_before,
				"attached or jumped to a conflicting protected state");
		require(!cache.hasEntry(child) && cache.checkLinkConsistency(),
				"chronological native conflict retained a failed-branch cache entry");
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
