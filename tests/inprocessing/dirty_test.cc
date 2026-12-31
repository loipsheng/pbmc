#include "core/Counter.h"

#include <gmpxx.h>
#include <sstream>
#include <string>

class DirtyCounter final : public GPMC::PBcounter {
public:
	explicit DirtyCounter(GPMC::Configuration& options) : PBcounter(options) {}

	bool prepare(const std::string& formula) {
		std::istringstream input(formula);
		load(input);
		pbins.prepareRows();
		if (pbins.unsat) return false;
		pbins.computeVarCoeffScore(config.coef_tdscore, false);
		setNbVars(pbins.vars, true);
		copyPBInsPhase();
		if (!addRows()) return false;
		import();
		cmpmgr.init(nVars(), constraints, ca, rows_, &simp_rows_);
		return !runPropagationWithoutLearnt(true);
	}

	bool stable() {
		for (int round = 0; round < 12; ++round) {
			const auto result = simplifyNode();
			if (result.status == GPMC::SimpStatus::UNCHANGED) return true;
			if ((result.status != GPMC::SimpStatus::ROW_CHANGED &&
					result.status != GPMC::SimpStatus::ROW_REMOVED) ||
					runPropagationWithoutLearnt(true)) return false;
		}
		return false;
	}

	std::uint64_t scans() const {
		return simp_stats.cs_rows + simp_stats.gcd_rows + simp_stats.card_rows;
	}

	bool rootAndAssignments() {
		if (!stable() || !stable() || scans() != 0 || simp_stats.cs_skipped != 4 ||
				simp_stats.gcd_skipped != 4 || simp_stats.card_skipped != 4)
			return false;
		decide(6); // free variable: no incident row should be awakened
		if (runPropagationWithoutLearnt(true) || !stable() || scans() != 0)
			return false;
		decide(3);
		if (runPropagationWithoutLearnt(true) || !stable() ||
				simp_stats.cs_commits == 0 || simp_stats.gcd_commits == 0)
			return false;
		const auto unrelated = cmpmgr.rowBind(rows_[1].version).clid;
		if (simp_dirty_.rows[unrelated].pending != 0) return false;
		const auto before = scans();
		if (!stable() || scans() != before) return false;
		backjumpTo(0);
		if (simp_rows_.size() != 0 || !stable() || scans() <= before) return false;
		const auto restored = scans();
		return stable() && scans() == restored;
	}

	bool batchNormalization() {
		decide(3); decide(6);
		if (runPropagationWithoutLearnt(true)) return false;
		const auto reasons = Reason;
		if (simplifyNode().status != GPMC::SimpStatus::ROW_CHANGED ||
				simp_stats.cs_commits != 2 || simp_stats.gcd_commits != 2) return false;
		for (const RowInfo& info : rows_) {
			const auto* row = simp_rows_.find(info.version);
			if (!row || !row->active || row->content.rhs != 1 ||
					row->content.coeffs != std::vector<Int>({1, 1})) return false;
		}
		if (Reason != reasons) return false;
		backjumpTo(0);
		return simp_rows_.size() == 0 && simplifyNode().status == GPMC::SimpStatus::UNCHANGED;
	}

	bool stageIndependence() {
		config.ablation.insert(GPMC::SimpRule::CSGCD);
		config.ablation.insert(GPMC::SimpRule::CARD);
		decide(3);
		if (runPropagationWithoutLearnt(true) || !stable()) return false;
		const auto clid = cmpmgr.rowBind(rows_.front().version).clid;
		if (simp_dirty_.rows[clid].pending != GPMC::SimpDirty::ALL)
			return false;
		config.ablation.erase(GPMC::SimpRule::CSGCD);
		if (!stable() || simp_stats.cs_commits != 1 || simp_stats.gcd_commits != 1 ||
				simp_dirty_.rows[clid].pending != GPMC::SimpDirty::CARD) return false;
		config.ablation.erase(GPMC::SimpRule::CARD);
		return stable() && simp_stats.card_rows > 0 && simp_dirty_.rows[clid].pending == 0;
	}

	bool rewriteWakes() {
		if (!stable() || scans() != 0) return false;
		PBconstraint changed = rows_.front().content;
		for (Int& coefficient : changed.coeffs) coefficient *= 2;
		changed.rhs *= 2; // exact equivalent row with a new content revision
		if (!simp_rows_.set(rows_.front(), changed, true, decisionLevel())) return false;
		const auto trail_before = trail;
		const auto reasons = Reason;
		if (!stable() || simp_stats.gcd_commits != 1 || simp_stats.norm_wakes == 0 ||
				trail != trail_before || Reason != reasons) return false;
		const auto before = scans();
		return stable() && scans() == before;
	}

	bool undoBeforeResync() {
		if (!stable() || scans() != 0) return false;
		if (addUnitConstraint(3, rs::Origin::FORMULA).second == rs::ID_Unsat) return false;
		decide(4); // unrelated decision: undoing it does not touch the row incidence
		if (runPropagationWithoutLearnt(true) ||
				simplifyNode().status != GPMC::SimpStatus::ROW_CHANGED ||
				simp_stats.cs_commits != 1) return false;
		backjumpTo(0); // undo the new overlay before syncDirty has seen its revision
		if (simp_rows_.size() != 0 || !rs::isTrue(Level, 3)) return false;
		return simplifyNode().status == GPMC::SimpStatus::ROW_CHANGED &&
				simp_stats.cs_commits == 2;
	}

	bool scWakesNormalization() {
		config.ablation.erase(GPMC::SimpRule::SC);
		if (simplifyNode().status != GPMC::SimpStatus::ROW_CHANGED ||
				simp_stats.sc_commits != 1 || simp_stats.card_commits != 1 ||
				simp_stats.card_rows == 0) return false;
		// Cardinality must consume the rewrite before this pass returns.
		return stable() && simp_stats.card_commits == 1 && simp_stats.norm_wakes >= 2;
	}

	bool equalityAndGC() {
		if (!stable() || scans() != 0) return false;
		decide(-4);
		if (runPropagationWithoutLearnt(true) || !stable() || groups_.size() != 1)
			return false;
		const auto* lower = simp_rows_.find(groups_.front().lower);
		const auto* upper = simp_rows_.find(groups_.front().upper);
		if (lower == nullptr || upper == nullptr || lower->transaction == 0 ||
				lower->transaction != upper->transaction) return false;
		const auto before = scans();
		garbage_collect();
		validateRows(true);
		if (!stable() || scans() != before) return false;
		backjumpTo(0);
		return simp_rows_.size() == 0 && stable() && scans() > before;
	}

	bool legacyDoesNotRescan() {
		decide(3);
		if (runPropagationWithoutLearnt(true) || !stable() || simp_stats.cs_changed_rows != 1)
			return false;
		const auto before = scans();
		return stable() && scans() == before && simp_rows_.size() == 0 &&
				simp_stats.cs_commits == 0 && simp_stats.gcd_commits == 0;
	}
};

GPMC::Configuration config(uint64_t mode = 20) {
	GPMC::Configuration options;
	options.cm.cacheMaxCells = mode;
	for (int id = 1; id <= 10; ++id)
		options.cntr.ablation.insert(static_cast<GPMC::SimpRule>(id));
	options.cntr.ablation.erase(GPMC::SimpRule::CSGCD);
	options.cntr.ablation.erase(GPMC::SimpRule::CARD);
	return options;
}

constexpr const char* kRow =
		"* #variable= 4 #constraint= 1\n"
		"+7 x1 +5 x2 +2 x3 >= 7 ;\n";

int main() {
	{
		auto options = config();
		options.cntr.ablation.insert(GPMC::SimpRule::CARD);
		DirtyCounter counter(options); counter.init();
		if (!counter.prepare("* #variable= 6 #constraint= 2\n"
				"+7 x1 +5 x2 +2 x3 >= 7 ;\n+7 x4 +5 x5 +2 x6 >= 7 ;\n") ||
				!counter.batchNormalization()) return 20;
	}

	for (auto mode : {0, 20}) {
		auto options = config(mode);
		DirtyCounter counter(options);
		counter.init();
		if (!counter.prepare("* #variable= 6 #constraint= 2\n"
				"+7 x1 +5 x2 +2 x3 >= 7 ;\n"
				"+1 x4 +1 x5 >= 1 ;\n") || !counter.rootAndAssignments()) return 1;
	}
	{
		auto options = config(); DirtyCounter counter(options); counter.init();
		if (!counter.prepare(kRow) || !counter.stageIndependence()) return 2;
	}
	{
		auto options = config(); DirtyCounter counter(options); counter.init();
		if (!counter.prepare("* #variable= 3 #constraint= 1\n"
				"+1 x1 +1 x2 +1 x3 >= 2 ;\n") || !counter.rewriteWakes()) return 3;
	}
	{
		auto options = config(); DirtyCounter counter(options); counter.init();
		if (!counter.prepare(kRow) || !counter.undoBeforeResync()) return 4;
	}
	{
		auto options = config(); DirtyCounter counter(options); counter.init();
		if (!counter.prepare("* #variable= 3 #constraint= 2\n"
				"+5 x1 +3 x2 +2 x3 >= 5 ;\n"
				"+1 x2 +1 x3 >= 1 ;\n") || !counter.scWakesNormalization()) return 5;
	}
	{
		auto options = config(); DirtyCounter counter(options); counter.init();
		if (!counter.prepare("* #variable= 4 #constraint= 1\n"
				"+4 x1 +2 x2 +2 x3 +1 x4 = 4 ;\n") || !counter.equalityAndGC()) return 6;
	}

	return 0;
}
