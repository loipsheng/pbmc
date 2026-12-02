#include "core/Counter.h"

#include <gmpxx.h>
#include <sstream>
#include <string>

class BudgetCounter final : public GPMC::PBcounter<mpz_class> {
public:
	explicit BudgetCounter(GPMC::Configuration& options) : PBcounter(options) {}

	bool prepare(const std::string& formula) {
		std::istringstream input(formula);
		load(input);
		pbins.renumberVar();
		pbins.makeRenumberedCoeffPositive();
		pbins.simplifyRenumberedConstraint();
		if (pbins.inferredUnsat) return false;
		pbins.computeVarCoeffScore(config.coef_tdscore, false);
		setNbVars(pbins.vars, true);
		copyPBInsNPVar();
		copyPBInsPhase();
		if (!addRows()) return false;
		import();
		cmpmgr.init(nVars(), nPVars(), constraints, ca, rows_, &simp_rows_);
		return !runPropagationWithoutLearnt(true);
	}

	void enable(GPMC::SimpRule rule) { config.ablation.erase(rule); }

	bool repeatsAndRollback() {
		enable(GPMC::SimpRule::SC);
		if (simplifyNode().status != GPMC::SimpStatus::ROW_CHANGED) return false;
		const auto first_work = simp_stats.sc_work;
		const auto first_nodes = simp_stats.nodes;
		if (first_work == 0 || first_nodes != 1) return false;
		simp_stats.sc_work = simp_budget_.start.sc_work + 200000;
		const auto trail_before = trail;
		const auto reasons_before = Reason;
		if (simplifyNode().status != GPMC::SimpStatus::BUDGET ||
				simp_stats.nodes != first_nodes || simp_stats.optional_skips != 1 ||
				trail != trail_before || Reason != reasons_before)
			return false;
		// A real decision changes the prefix, even at the same component.
		decide(5);
		if (runPropagationWithoutLearnt(true)) return false;
		simplifyNode();
		if (simp_stats.nodes != 2 || simp_budget_.start.sc_work != 200000)
			return false;
		// Returning from a child is a new visit, not an old pointer/level match.
		backjumpTo(0);
		simplifyNode();
		return simp_stats.nodes == 3 && !simp_active_;
	}

	bool probingAndImplication() {
		enable(GPMC::SimpRule::BICP);
		if (simplifyNode().status != GPMC::SimpStatus::IMPLIED ||
				!rs::isTrue(Level, 1) || simp_stats.nodes != 1)
			return false;
		if (runPropagationWithoutLearnt(true)) return false;
		const auto probes = simp_stats.bicp_probes;
		if (probes == 0 || simplifyNode().status != GPMC::SimpStatus::UNCHANGED ||
				simp_stats.nodes != 1 || simp_budget_.start.bicp_candidates != 0)
			return false;
		simp_stats.bicp_candidates = 32;
		const auto work = simp_stats.bicp_work;
		const auto completed_probes = simp_stats.bicp_probes;
		return simplifyNode().status == GPMC::SimpStatus::BUDGET &&
				simp_stats.bicp_work == work &&
				simp_stats.bicp_probes == completed_probes && simp_stats.nodes == 1;
	}

	bool budgetDoesNotSkipGcd() {
		enable(GPMC::SimpRule::BICP);
		decide(1);
		if (runPropagationWithoutLearnt(true) ||
				simplifyNode().status != GPMC::SimpStatus::UNCHANGED)
			return false;
		simp_stats.bicp_work = simp_budget_.start.bicp_work + 200000;
		PBconstraint doubled = rows_[1].content;
		for (Int& coefficient : doubled.coeffs) coefficient *= 2;
		doubled.rhs *= 2;
		if (!simp_rows_.set(rows_[1], doubled, true, decisionLevel())) return false;
		enable(GPMC::SimpRule::GCD);
		return simplifyNode().status == GPMC::SimpStatus::ROW_CHANGED &&
				simp_stats.optional_skips == 1 && simp_stats.gcd_commits == 1 &&
				simp_stats.nodes == 1;
	}

	bool revalidationSharesWork() {
		if (simplifyNode().status != GPMC::SimpStatus::UNCHANGED) return false;
		enable(GPMC::SimpRule::RSR);
		// Both pair directions cost 10; only 2 remain for revalidation.
		simp_stats.rsr_work = simp_budget_.start.rsr_work + 199988;
		if (simplifyNode().status != GPMC::SimpStatus::BUDGET ||
				simp_stats.rsr_proposals != 1 || simp_stats.rsr_commits != 0 ||
				simp_stats.rsr_work != 199998)
			return false;
		simp_budget_.clear();
		return simplifyNode().status == GPMC::SimpStatus::ROW_REMOVED &&
				simp_stats.rsr_commits == 1 && simp_stats.nodes == 2;
	}

	bool lpBudgetsStop() {
		if (simplifyNode().status != GPMC::SimpStatus::UNCHANGED) return false;
		enable(GPMC::SimpRule::SBLP);
		enable(GPMC::SimpRule::SCLP);
		enable(GPMC::SimpRule::RIRLP);
		simp_stats.sblp_mip_calls = 32;
		simp_stats.sclp_mip_calls = 32;
		simp_stats.rirlp_mip_calls = 8;
		const auto result = simplifyNode();
		if (simp_stats.sblp_mip_calls != 32 || simp_stats.sclp_mip_calls != 32 ||
				simp_stats.rirlp_mip_calls != 8 || simp_stats.nodes != 1)
			return false;
		// Both builds are tested: compiled-out LP does no optional work.
		if (simp_stats.sblp_calls == 0)
			return result.status == GPMC::SimpStatus::UNCHANGED &&
					simp_stats.sclp_calls == 0 && simp_stats.rirlp_calls == 0;
		return result.status == GPMC::SimpStatus::BUDGET &&
				simp_stats.optional_skips == 3 && simp_stats.sblp_calls == 1 &&
				simp_stats.sclp_calls == 1 && simp_stats.rirlp_calls == 1;
	}
};

GPMC::Configuration config() {
	GPMC::Configuration options;
	options.cntr.inprocess = true;
	options.cm.cacheMode = GPMC::CacheMode::RESIDUAL;
	for (int id = 1; id <= 12; ++id)
		options.cntr.ablation.insert(static_cast<GPMC::SimpRule>(id));
	return options;
}

int main() {
	{
		GPMC::Component first(0, 0, false), second(0, 0, false);
		GPMC::SimpStats stats;
		GPMC::SimpBudget budget;
		stats.sc_work = 10;
		if (!budget.begin(&first, {1}, stats)) return 5;
		stats.sc_work += 40;
		stats.changed++;
		if (budget.begin(&first, {1}, stats) ||
				budget.left(stats, &GPMC::SimpStats::sc_work, 200) != 160 ||
				budget.left(stats, &GPMC::SimpStats::sc_work, 200, true) != UINT64_MAX)
			return 5;
		if (!budget.begin(&second, {1}, stats) ||
				!budget.begin(&second, {-1}, stats)) return 5;
		budget.clear();
		if (!budget.begin(&second, {-1}, stats) ||
				budget.left(stats, &GPMC::SimpStats::sc_work, 200) != 200)
			return 5;
	}
	{
		auto options = config();
		BudgetCounter counter(options);
		counter.init();
		if (!counter.prepare("* #variable= 5 #constraint= 2\n"
				"+8 x1 +3 x2 +2 x3 >= 5 ;\n"
				"+1 x2 +1 x3 >= 1 ;\n") || !counter.repeatsAndRollback()) return 1;
	}
	{
		auto options = config();
		BudgetCounter counter(options);
		counter.init();
		if (!counter.prepare("* #variable= 3 #constraint= 2\n"
				"+1 x1 +1 x2 >= 1 ;\n"
				"+1 x1 +1 ~x2 >= 1 ;\n") || !counter.probingAndImplication()) return 2;
	}
	{
		auto options = config();
		BudgetCounter counter(options);
		counter.init();
		if (!counter.prepare("* #variable= 4 #constraint= 2\n"
				"+1 x1 +1 x2 >= 1 ;\n"
				"+1 x3 +1 x4 >= 1 ;\n") || !counter.budgetDoesNotSkipGcd()) return 3;
	}
	{
		auto options = config();
		BudgetCounter counter(options);
		counter.init();
		if (!counter.prepare("* #variable= 3 #constraint= 2\n"
				"+1 x1 +1 x2 >= 1 ;\n"
				"+1 x1 +1 x2 +1 x3 >= 1 ;\n") || !counter.revalidationSharesWork()) return 4;
	}
	{
		auto options = config();
		BudgetCounter counter(options);
		counter.init();
		if (!counter.prepare("* #variable= 3 #constraint= 2\n"
				"+1 x1 +1 x2 >= 1 ;\n"
				"+1 x2 +1 x3 >= 1 ;\n") || !counter.lpBudgetsStop()) return 6;
	}
	return 0;
}
