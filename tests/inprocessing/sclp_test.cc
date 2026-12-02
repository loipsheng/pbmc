#include "core/Counter.h"

#include <gmpxx.h>
#include <sstream>
#include <string>
#include <vector>

class SclpCounter final : public GPMC::PBcounter<mpz_class> {
public:
	explicit SclpCounter(GPMC::Configuration& config) : PBcounter(config) {}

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

	static Int coefficient(const GPMC::SimpRow& row, rs::Lit literal) {
		for (size_t i = 0; i < row.content.lits.size(); ++i)
			if (row.content.lits[i] == literal) return row.content.coeffs[i];
		return 0;
	}

	bool jointCommit(rs::Lit literal) {
		if (rows_.size() < 4) return false;
		const RowVersionID version = rows_.front().version;
		const rs::CRef cref = solverRef(version);
		const uint32_t allocator_before = ca.at;
		const std::vector<rs::CRef> reasons_before = Reason;
		if (simplifyNode().status != GPMC::SimpStatus::ROW_CHANGED) return false;
		const GPMC::SimpRow* changed = simp_rows_.find(version);
		if (changed == nullptr || coefficient(*changed, literal) != 1 ||
				solverRef(version) != cref || ca.at != allocator_before ||
				Reason != reasons_before)
			return false;
		if (simp_stats.sclp_candidates == 0 ||
				simp_stats.sclp_exact_checks == 0 ||
				simp_stats.sclp_exact_passed == 0 ||
				simp_stats.sclp_coefficients != 1 ||
				simp_stats.sclp_commits != 1)
			return false;
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED;
	}

	bool oneCoefficientPerCall() {
		if (rows_.size() < 4) return false;
		const RowVersionID version = rows_.front().version;
		if (simplifyNode().status != GPMC::SimpStatus::ROW_CHANGED) return false;
		const GPMC::SimpRow* first = simp_rows_.find(version);
		if (first == nullptr || coefficient(*first, 1) != 1 ||
				coefficient(*first, 5) != 3 || simp_stats.sclp_commits != 1)
			return false;
		if (simplifyNode().status != GPMC::SimpStatus::ROW_CHANGED) return false;
		const GPMC::SimpRow* second = simp_rows_.find(version);
		if (second == nullptr || coefficient(*second, 1) != 1 ||
				coefficient(*second, 5) != 1 || simp_stats.sclp_commits != 2)
			return false;
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED;
	}

	bool equalityCommit() {
		if (groups_.size() != 1 || rows_.size() < 5) return false;
		if (simplifyNode().status != GPMC::SimpStatus::ROW_CHANGED) return false;
		const GPMC::SimpRow* lower = simp_rows_.find(groups_.front().lower);
		const GPMC::SimpRow* upper = simp_rows_.find(groups_.front().upper);
		return lower != nullptr && upper != nullptr && lower->transaction != 0 &&
				lower->transaction == upper->transaction &&
				coefficient(*lower, 1) == 2 && simp_stats.sclp_commits == 1;
	}

	bool rejectsUnprovedOverlay() {
		if (rows_.size() != 2) return false;
		PBconstraint stronger = rows_[1].content;
		stronger.rhs = 2;
		if (!simp_rows_.set(rows_[1], stronger, true, decisionLevel())) return false;
		const std::vector<rs::CRef> reasons_before = Reason;
		const uint32_t allocator_before = ca.at;
		const GPMC::SimpResult result = simplifyNode();
		return result.status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.sclp_candidates >= 1 &&
				simp_stats.sclp_exact_checks >= 1 &&
				simp_stats.sclp_exact_passed == 0 &&
				simp_stats.sclp_exact_rejected >= 1 &&
				simp_stats.sclp_commits == 0 && Reason == reasons_before &&
				ca.at == allocator_before;
	}

	bool targetIsExcluded() {
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.sclp_calls == 1 && simp_stats.sclp_mip_calls == 0 &&
				simp_stats.sclp_candidates == 0 && simp_rows_.size() == 0;
	}

	bool redundantRemoval() {
		if (simplifyNode().status != GPMC::SimpStatus::ROW_REMOVED) return false;
		const GPMC::SimpRow* removed = simp_rows_.find(rows_.front().version);
		return removed != nullptr && !removed->active &&
				simp_stats.sclp_redundant >= 1 &&
				simp_stats.sclp_removed_rows == 1 &&
				simp_stats.sclp_commits == 1;
	}

	bool rollback() {
		decide(5);
		if (runPropagationWithoutLearnt(true) ||
				simplifyNode().status != GPMC::SimpStatus::ROW_CHANGED)
			return false;
		const RowVersionID version = rows_.front().version;
		if (simp_rows_.find(version) == nullptr) return false;
		backjumpTo(0);
		return simp_rows_.find(version) == nullptr;
	}

	bool rejectsInexactDouble() {
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.sclp_numeric_rejected == 1 &&
				simp_stats.sclp_mip_calls == 0 && simp_rows_.size() == 0 &&
				simp_stats.sclp_glpk_seconds == 0 && simp_stats.sclp_check_seconds == 0 &&
				simp_stats.sclp_check_solve_seconds == 0;
	}

	bool fullScan() {
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.sclp_targets == 65 && simp_stats.sclp_terms == 130 &&
				simp_stats.sclp_mip_calls == 130 && simp_stats.sclp_budgets == 0 &&
				simp_rows_.size() == 0 && trail.empty();
	}

	bool budgetIsUnknown() {
		return simplifyNode().status == GPMC::SimpStatus::BUDGET &&
				simp_stats.sclp_budgets == 1 && simp_stats.sclp_commits == 0 &&
				simp_stats.sclp_targets == 8 && simp_stats.sclp_terms == 16 &&
				simp_stats.sclp_mip_calls == 16;
	}

	bool legacyProposal() {
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.sclp_exact_passed >= 1 &&
				simp_stats.sclp_commits == 0 && simp_rows_.size() == 0;
	}

	bool ablationSkipsSclp() {
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.sclp_calls == 0;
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
	result.cntr.ablation.insert(GPMC::SimpRule::SC);
	result.cntr.ablation.insert(GPMC::SimpRule::GCD);
	result.cntr.ablation.insert(GPMC::SimpRule::CARD);
	result.cntr.ablation.insert(GPMC::SimpRule::RPR);
	result.cntr.ablation.insert(GPMC::SimpRule::RSR);
	result.cntr.ablation.insert(GPMC::SimpRule::RUP);
	result.cntr.ablation.insert(GPMC::SimpRule::SBLP);
	if (disabled) result.cntr.ablation.insert(GPMC::SimpRule::SCLP);
	result.cntr.ablation.insert(GPMC::SimpRule::RIRLP);
	return result;
}

constexpr const char* kJoint =
		"* #variable= 5 #constraint= 4\n"
		"+8 x1 +1 x2 +1 x3 +1 x4 >= 3 ;\n"
		"+1 x2 +1 x3 >= 1 ;\n"
		"+1 x2 +1 x4 >= 1 ;\n"
		"+1 x3 +1 x4 >= 1 ;\n";

constexpr const char* kNegative =
		"* #variable= 4 #constraint= 4\n"
		"+8 ~x1 +1 ~x2 +1 x3 +1 ~x4 >= 3 ;\n"
		"+1 ~x2 +1 x3 >= 1 ;\n"
		"+1 ~x2 +1 ~x4 >= 1 ;\n"
		"+1 x3 +1 ~x4 >= 1 ;\n";

constexpr const char* kFalseOverlay =
		"* #variable= 4 #constraint= 2\n"
		"+3 x1 +1 x2 +1 x3 +1 x4 >= 3 ;\n"
		"+1 x2 +1 x3 +1 x4 >= 1 ;\n";

std::string budgetFormula(int variables = 10) {
	std::ostringstream out;
	out << "* #variable= " << variables << " #constraint= " << variables - 1 << '\n';
	for (int variable = 1; variable < variables; ++variable)
		out << "+1 x" << variable << " +1 x" << variables << " >= 1 ;\n";
	return out.str();
}

int main() {
	{
		GPMC::Configuration options = config(GPMC::CacheMode::BYPASS);
		SclpCounter counter(options);
		counter.init();
		if (!counter.prepare(kJoint) || !counter.jointCommit(1)) return 1;
	}
	{
		GPMC::Configuration options = config();
		SclpCounter counter(options);
		counter.init();
		if (!counter.prepare(kNegative) || !counter.jointCommit(-1)) return 2;
	}
	{
		GPMC::Configuration options = config();
		SclpCounter counter(options);
		counter.init();
		if (!counter.prepare(
				"* #variable= 5 #constraint= 4\n"
				"+3 x1 +1 x2 +1 x3 +1 x4 +1 x5 = 4 ;\n"
				"+1 x2 +1 x3 >= 1 ;\n"
				"+1 x2 +1 x4 >= 1 ;\n"
				"+1 x3 +1 x4 >= 1 ;\n") || !counter.equalityCommit())
			return 3;
	}
	{
		GPMC::Configuration options = config();
		SclpCounter counter(options);
		counter.init();
		if (!counter.prepare(kFalseOverlay) || !counter.rejectsUnprovedOverlay())
			return 4;
	}
	{
		GPMC::Configuration options = config();
		SclpCounter counter(options);
		counter.init();
		if (!counter.prepare(
				"* #variable= 3 #constraint= 1\n"
				"+3 x1 +1 x2 +1 x3 >= 2 ;\n") || !counter.targetIsExcluded())
			return 5;
	}
	{
		GPMC::Configuration options = config();
		SclpCounter counter(options);
		counter.init();
		if (!counter.prepare(
				"* #variable= 4 #constraint= 4\n"
				"+3 x1 +1 x2 +1 x3 +1 x4 >= 2 ;\n"
				"+1 x2 +1 x3 >= 1 ;\n"
				"+1 x2 +1 x4 >= 1 ;\n"
				"+1 x3 +1 x4 >= 1 ;\n") || !counter.redundantRemoval())
			return 6;
	}
	{
		GPMC::Configuration options = config();
		SclpCounter counter(options);
		counter.init();
		if (!counter.prepare(kJoint) || !counter.rollback()) return 7;
	}
	for (bool full : {false, true}) {
		GPMC::Configuration options = config();
		options.cntr.lp_full = full;
		SclpCounter counter(options);
		counter.init();
		if (!counter.prepare(
				"* #variable= 4 #constraint= 2\n"
				"+9007199254740993 x1 +9007199254740992 x2 +1 x3 >= 9007199254740993 ;\n"
				"+1 x2 +1 x4 >= 1 ;\n") || !counter.rejectsInexactDouble())
			return 8;
	}
	{
		GPMC::Configuration options = config();
		SclpCounter counter(options);
		counter.init();
		if (!counter.prepare(budgetFormula()) || !counter.budgetIsUnknown()) return 9;
	}
	{
		GPMC::Configuration options = config(GPMC::CacheMode::LEGACY);
		SclpCounter counter(options);
		counter.init();
		if (!counter.prepare(kJoint) || !counter.legacyProposal()) return 10;
	}
	{
		GPMC::Configuration options = config(GPMC::CacheMode::RESIDUAL, true);
		SclpCounter counter(options);
		counter.init();
		if (!counter.prepare(kJoint) || !counter.ablationSkipsSclp()) return 11;
	}
	{
		GPMC::Configuration options = config();
		SclpCounter counter(options);
		counter.init();
		if (!counter.prepare(
				"* #variable= 5 #constraint= 4\n"
				"+8 x1 +1 x2 +1 x3 +1 x4 +8 x5 >= 3 ;\n"
				"+1 x2 +1 x3 >= 1 ;\n"
				"+1 x2 +1 x4 >= 1 ;\n"
				"+1 x3 +1 x4 >= 1 ;\n") || !counter.oneCoefficientPerCall())
			return 12;
	}
	{
		auto options = config();
		options.cntr.lp_full = true;
		SclpCounter counter(options);
		counter.init();
		if (!counter.prepare(budgetFormula(66)) || !counter.fullScan()) return 13;
	}
	{
		auto options = config();
		options.cntr.lp_full = true;
		SclpCounter counter(options);
		counter.init();
		if (!counter.prepare(kFalseOverlay) || !counter.rejectsUnprovedOverlay()) return 14;
	}
	return 0;
}
