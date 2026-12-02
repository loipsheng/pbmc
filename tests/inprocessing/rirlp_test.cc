#include "core/Counter.h"

#include <gmpxx.h>
#include <sstream>
#include <string>
#include <vector>

class RirlpCounter final : public GPMC::PBcounter<mpz_class> {
public:
	explicit RirlpCounter(GPMC::Configuration& config) : PBcounter(config) {}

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
		validateRows(true);
		return !runPropagationWithoutLearnt(true);
	}

	bool removesTarget() {
		if (rows_.size() < 5) return false;
		const RowVersionID target = rows_.front().version;
		const rs::CRef cref = solverRef(target);
		const uint32_t allocator = ca.at;
		const std::vector<rs::CRef> reasons = Reason;
		if (simplifyNode().status != GPMC::SimpStatus::ROW_REMOVED) return false;
		const GPMC::SimpRow* removed = simp_rows_.find(target);
		return removed != nullptr && !removed->active && solverRef(target) == cref &&
				ca.at == allocator && Reason == reasons &&
				simp_stats.rirlp_candidates >= 1 &&
				simp_stats.rirlp_exact_checks >= 1 &&
				simp_stats.rirlp_exact_passed == 1 &&
				simp_stats.rirlp_revalidations == 1 &&
				simp_stats.rirlp_removed_rows == 1 &&
				simp_stats.rirlp_commits == 1 &&
				simplifyNode().status == GPMC::SimpStatus::UNCHANGED;
	}

	bool targetIsExcluded() {
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.rirlp_mip_calls == 2 &&
				simp_stats.rirlp_candidates == 0 &&
				simp_stats.rirlp_commits == 0 && simp_rows_.size() == 0;
	}

	bool rejectsUnprovedOverlay() {
		if (rows_.size() != 2) return false;
		PBconstraint stronger = rows_[1].content;
		stronger.lits = {1};
		stronger.coeffs = {1};
		stronger.rhs = 1;
		stronger.equals = false;
		if (!simp_rows_.set(rows_[1], stronger, true, decisionLevel())) return false;
		const std::vector<rs::CRef> reasons = Reason;
		const uint32_t allocator = ca.at;
		const GPMC::SimpResult result = simplifyNode();
		return result.status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.rirlp_candidates >= 1 &&
				simp_stats.rirlp_exact_checks >= 1 &&
				simp_stats.rirlp_exact_passed == 0 &&
				simp_stats.rirlp_exact_rejected >= 1 &&
				simp_stats.rirlp_commits == 0 && Reason == reasons &&
				ca.at == allocator;
	}

	bool equalityDirection() {
		if (groups_.size() != 1 || rows_.size() < 6 ||
				simplifyNode().status != GPMC::SimpStatus::ROW_REMOVED)
			return false;
		const EqGroup& group = groups_.front();
		const GPMC::SimpRow* lower = simp_rows_.find(group.lower);
		const GPMC::SimpRow* upper = simp_rows_.find(group.upper);
		return lower != nullptr && upper != nullptr && !lower->active &&
				upper->active && lower->transaction != 0 &&
				lower->transaction == upper->transaction &&
				simp_stats.rirlp_equality_rows >= 2 &&
				simp_stats.rirlp_commits == 1;
	}

	bool oneRemovalPerCall() {
		if (rows_.size() != 2 ||
				simplifyNode().status != GPMC::SimpStatus::ROW_REMOVED)
			return false;
		if (simp_stats.rirlp_commits != 1 || simp_rows_.size() != 1) return false;
		if (simplifyNode().status != GPMC::SimpStatus::UNCHANGED) return false;
		return simp_stats.rirlp_commits == 1 && simp_rows_.size() == 1;
	}

	bool liveReason() {
		if (rows_.size() < 5) return false;
		const RowVersionID target = rows_.front().version;
		const rs::CRef attached = solverRef(target);
		const rs::ID id = ca[attached].id;
		decide(-7);
		if (runPropagationWithoutLearnt(true) || !rs::isTrue(Level, 1) ||
				Reason[1] != attached)
			return false;
		const std::vector<rs::CRef> reasons = Reason;
		const uint32_t allocator = ca.at;
		if (simplifyNode().status != GPMC::SimpStatus::ROW_REMOVED) return false;
		const GPMC::SimpRow* removed = simp_rows_.find(target);
		if (removed == nullptr || removed->active || Reason != reasons ||
				Reason[1] != attached || ca.at != allocator || ca[attached].id != id)
			return false;
		backjumpTo(0);
		return simp_rows_.find(target) == nullptr && solverRef(target) == attached &&
				ca[attached].id == id;
	}

	bool rollback() {
		decide(5);
		if (runPropagationWithoutLearnt(true) ||
				simplifyNode().status != GPMC::SimpStatus::ROW_REMOVED)
			return false;
		const RowVersionID target = rows_.front().version;
		const GPMC::SimpRow* removed = simp_rows_.find(target);
		if (removed == nullptr || removed->active || removed->level != 1) return false;
		backjumpTo(0);
		return simp_rows_.find(target) == nullptr && decisionLevel() == 0;
	}

	bool infeasibleIsUnknown() {
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.rirlp_unknown >= 1 &&
				simp_stats.rirlp_exact_checks == 0 &&
				simp_stats.rirlp_commits == 0 && simp_rows_.size() == 0;
	}

	bool rejectsInexactDouble() {
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.rirlp_numeric_rejected == 1 &&
				simp_stats.rirlp_mip_calls == 0 && simp_rows_.size() == 0 &&
				simp_stats.rirlp_glpk_seconds == 0 && simp_stats.rirlp_check_seconds == 0 &&
				simp_stats.rirlp_check_solve_seconds == 0;
	}

	bool fullScan() {
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.rirlp_targets == 65 && simp_stats.rirlp_mip_calls == 65 &&
				simp_stats.rirlp_budgets == 0 && simp_rows_.size() == 0 && trail.empty();
	}

	bool budgetIsUnknown() {
		return simplifyNode().status == GPMC::SimpStatus::BUDGET &&
				simp_stats.rirlp_budgets == 1 &&
				simp_stats.rirlp_commits == 0 && simp_rows_.size() == 0;
	}

	bool legacyProposal() {
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.rirlp_exact_passed == 1 &&
				simp_stats.rirlp_revalidations == 1 &&
				simp_stats.rirlp_commits == 0 && simp_rows_.size() == 0;
	}

	bool ablationSkipsRirlp() {
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.rirlp_calls == 0 && simp_rows_.size() == 0;
	}
};

GPMC::Configuration config(
		GPMC::CacheMode mode = GPMC::CacheMode::RESIDUAL,
		bool disabled = false) {
	GPMC::Configuration result;
	result.cntr.inprocess = true;
	result.cm.cacheMode = mode;
	result.cntr.ablation.insert(GPMC::SimpRule::BRS);
	result.cntr.ablation.insert(GPMC::SimpRule::BICP);
	result.cntr.ablation.insert(GPMC::SimpRule::CS);
	result.cntr.ablation.insert(GPMC::SimpRule::GCD);
	result.cntr.ablation.insert(GPMC::SimpRule::CARD);
	result.cntr.ablation.insert(GPMC::SimpRule::SC);
	result.cntr.ablation.insert(GPMC::SimpRule::RPR);
	result.cntr.ablation.insert(GPMC::SimpRule::RSR);
	result.cntr.ablation.insert(GPMC::SimpRule::RUP);
	result.cntr.ablation.insert(GPMC::SimpRule::SBLP);
	result.cntr.ablation.insert(GPMC::SimpRule::SCLP);
	if (disabled) result.cntr.ablation.insert(GPMC::SimpRule::RIRLP);
	return result;
}

constexpr const char* kFullSearch =
		"* #variable= 5 #constraint= 5\n"
		"+1 x1 +1 x2 >= 1 ;\n"
		"+1 x1 +1 x2 +1 x3 +1 x4 >= 1 ;\n"
		"+1 x1 +1 x2 +1 x3 +1 ~x4 >= 1 ;\n"
		"+1 x1 +1 x2 +1 ~x3 +1 x4 >= 1 ;\n"
		"+1 x1 +1 x2 +1 ~x3 +1 ~x4 >= 1 ;\n";

constexpr const char* kNegative =
		"* #variable= 4 #constraint= 5\n"
		"+1 ~x1 +1 x2 >= 1 ;\n"
		"+1 ~x1 +1 x2 +1 ~x3 +1 x4 >= 1 ;\n"
		"+1 ~x1 +1 x2 +1 ~x3 +1 ~x4 >= 1 ;\n"
		"+1 ~x1 +1 x2 +1 x3 +1 x4 >= 1 ;\n"
		"+1 ~x1 +1 x2 +1 x3 +1 ~x4 >= 1 ;\n";

constexpr const char* kReason =
		"* #variable= 7 #constraint= 5\n"
		"+5 x1 +3 x2 +3 x3 +5 x7 >= 7 ;\n"
		"+1 x2 +1 x3 +1 x4 +1 x5 >= 1 ;\n"
		"+1 x2 +1 x3 +1 x4 +1 ~x5 >= 1 ;\n"
		"+1 x2 +1 x3 +1 ~x4 +1 x5 >= 1 ;\n"
		"+1 x2 +1 x3 +1 ~x4 +1 ~x5 >= 1 ;\n";

std::string budgetFormula() {
	std::ostringstream formula;
	formula << "* #variable= 66 #constraint= 65\n";
	for (int variable = 2; variable <= 66; ++variable)
		formula << "+1 x1 +1 x" << variable << " >= 1 ;\n";
	return formula.str();
}

int main() {
	for (const char* formula : {kFullSearch, kNegative}) {
		GPMC::Configuration options = config(GPMC::CacheMode::BYPASS);
		RirlpCounter counter(options);
		counter.init();
		if (!counter.prepare(formula) || !counter.removesTarget()) return 1;
	}
	{
		GPMC::Configuration options = config();
		RirlpCounter counter(options);
		counter.init();
		if (!counter.prepare(
				"* #variable= 3 #constraint= 2\n"
				"+1 x1 +1 x2 >= 1 ;\n"
				"+1 x2 +1 x3 >= 1 ;\n") || !counter.targetIsExcluded())
			return 2;
	}
	{
		GPMC::Configuration options = config();
		RirlpCounter counter(options);
		counter.init();
		if (!counter.prepare(
				"* #variable= 3 #constraint= 2\n"
				"+1 x1 +1 x2 >= 1 ;\n"
				"+1 x2 +1 x3 >= 1 ;\n") || !counter.rejectsUnprovedOverlay())
			return 3;
	}
	{
		GPMC::Configuration options = config();
		RirlpCounter counter(options);
		counter.init();
		if (!counter.prepare(
				"* #variable= 4 #constraint= 5\n"
				"+1 x1 +1 x2 = 1 ;\n"
				"+1 x1 +1 x2 +1 x3 +1 x4 >= 1 ;\n"
				"+1 x1 +1 x2 +1 x3 +1 ~x4 >= 1 ;\n"
				"+1 x1 +1 x2 +1 ~x3 +1 x4 >= 1 ;\n"
				"+1 x1 +1 x2 +1 ~x3 +1 ~x4 >= 1 ;\n") ||
				!counter.equalityDirection())
			return 4;
	}
	{
		GPMC::Configuration options = config();
		RirlpCounter counter(options);
		counter.init();
		if (!counter.prepare(
				"* #variable= 3 #constraint= 2\n"
				"+1 x1 +1 x2 >= 1 ;\n"
				"+1 x1 +1 x2 +1 x3 >= 1 ;\n") ||
				!counter.oneRemovalPerCall())
			return 5;
	}
	{
		GPMC::Configuration options = config();
		RirlpCounter counter(options);
		counter.init();
		if (!counter.prepare(kReason) || !counter.liveReason()) return 6;
	}
	{
		GPMC::Configuration options = config();
		RirlpCounter counter(options);
		counter.init();
		if (!counter.prepare(kFullSearch) || !counter.rollback()) return 7;
	}
	{
		GPMC::Configuration options = config();
		RirlpCounter counter(options);
		counter.init();
		if (!counter.prepare(
				"* #variable= 4 #constraint= 5\n"
				"+1 x1 +1 x2 >= 1 ;\n"
				"+1 x2 +1 x3 >= 1 ;\n"
				"+1 x2 +1 ~x3 >= 1 ;\n"
				"+1 ~x2 +1 x3 >= 1 ;\n"
				"+1 ~x2 +1 ~x3 >= 1 ;\n") || !counter.infeasibleIsUnknown())
			return 8;
	}
	for (bool full : {false, true}) {
		GPMC::Configuration options = config();
		options.cntr.lp_full = full;
		RirlpCounter counter(options);
		counter.init();
		if (!counter.prepare(
				"* #variable= 4 #constraint= 2\n"
				"+9007199254740993 x1 +9007199254740992 x2 +1 x3 >= 9007199254740993 ;\n"
				"+1 x2 +1 x4 >= 1 ;\n") ||
				!counter.rejectsInexactDouble())
			return 9;
	}
	{
		GPMC::Configuration options = config();
		RirlpCounter counter(options);
		counter.init();
		if (!counter.prepare(budgetFormula()) || !counter.budgetIsUnknown()) return 10;
	}
	{
		GPMC::Configuration options = config(GPMC::CacheMode::LEGACY);
		RirlpCounter counter(options);
		counter.init();
		if (!counter.prepare(kFullSearch) || !counter.legacyProposal()) return 11;
	}
	{
		GPMC::Configuration options = config(GPMC::CacheMode::RESIDUAL, true);
		RirlpCounter counter(options);
		counter.init();
		if (!counter.prepare(kFullSearch) || !counter.ablationSkipsRirlp()) return 12;
	}
	{
		auto options = config();
		options.cntr.lp_full = true;
		RirlpCounter counter(options);
		counter.init();
		if (!counter.prepare(budgetFormula()) || !counter.fullScan()) return 13;
	}
	{
		auto options = config();
		options.cntr.lp_full = true;
		RirlpCounter counter(options);
		counter.init();
		if (!counter.prepare("* #variable= 3 #constraint= 2\n"
				"+1 x1 +1 x2 >= 1 ;\n+1 x2 +1 x3 >= 1 ;\n") ||
				!counter.rejectsUnprovedOverlay()) return 14;
	}
	return 0;
}
