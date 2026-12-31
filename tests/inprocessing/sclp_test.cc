#include "core/Counter.h"

#include <gmpxx.h>
#include <sstream>
#include <string>
#include <vector>

class SclpCounter final : public GPMC::PBcounter {
public:
	explicit SclpCounter(GPMC::Configuration& config) : PBcounter(config) {}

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
		validateRows(true);
		return !runPropagationWithoutLearnt(true);
	}

	static Int coefficient(const GPMC::SimpRow& row, rs::Lit literal) {
		for (size_t i = 0; i < row.content.lits.size(); ++i)
			if (row.content.lits[i] == literal) return row.content.coeffs[i];
		return 0;
	}

	bool overlayClosure(bool conflict) {
		if (conflict) {
			// The same valid strengthening, installed before a contradictory
			// decision, exercises BRS conflict and rollback independently.
			PBconstraint changed = rows_[0].content;
			for (size_t i = 0; i < changed.lits.size(); ++i)
				if (changed.lits[i] == 1) changed.coeffs[i] = 3;
			if (!simp_rows_.set(rows_[0], changed, true, decisionLevel())) return false;
			decide(-2);
			if (runPropagationWithoutLearnt(true)) return false;
			const auto result = simplifyNode();
			if (result.status != GPMC::SimpStatus::CONFLICT ||
					result.conflict != GPMC::ConflictKind::BrsRow ||
					explainSimplification(result) != std::vector<rs::Lit>{-2} ||
					result.conflict_rows != std::vector<RowVersionID>({rows_[0].version}) ||
					simp_stats.brs_conflicts != 1) return false;
			backjumpTo(0);
			return simplifyNode().status == GPMC::SimpStatus::ROW_REMOVED &&
					rs::isTrue(Level, 2) && simp_stats.brs_implied == 1 &&
					qhead == static_cast<int>(trail.size());
		}
		if (simplifyNode().status != GPMC::SimpStatus::ROW_CHANGED ||
				Pos[2] != rs::INF || simp_stats.brs_implied != 0 ||
				simp_stats.sclp_coefficients != 1)
			return false;

		// The mother is satisfied by this decision, but the retained
		// overlay still forces x2 when the child enters BRS.
		decide(1);
		if (runPropagationWithoutLearnt(true) || Pos[2] != rs::INF) return false;
		return simplifyNode().status == GPMC::SimpStatus::ROW_REMOVED &&
				rs::isTrue(Level, 2) && simp_stats.brs_implied == 1 &&
				qhead == static_cast<int>(trail.size());
	}

	bool splitsWithoutClosingOverlays() {
		if (simplifyNode().status != GPMC::SimpStatus::ROW_CHANGED ||
				Pos[2] != rs::INF || Pos[7] != rs::INF ||
				simp_stats.brs_calls != 1 || simp_stats.brs_implied != 0 ||
				simp_stats.sclp_coefficients != 2 || simp_stats.sclp_calls != 1 ||
				simp_stats.rup_calls != 1)
			return false;
		syncAssign();
		return cmpmgr.splitComponent(assigns) == 2 && Pos[2] == rs::INF && Pos[7] == rs::INF;
	}

	bool keepsConstrainedSingleton() {
		decide(-2);
		syncAssign();
		return Pos[1] == rs::INF && cmpmgr.splitComponent(assigns) == 1 &&
				cmpmgr.topComponent().nVars() == 1 && cmpmgr.topComponent().nlongCls() == 1;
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
				simp_stats.sclp_coefficients != 1 ||
				simp_stats.sclp_commits != 1)
			return false;
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED;
	}

	bool batchCoefficients() {
		if (rows_.size() < 4 || simplifyNode().status != GPMC::SimpStatus::ROW_CHANGED)
			return false;
		const auto* row = simp_rows_.find(rows_.front().version);
		return row && coefficient(*row, 1) == 1 && coefficient(*row, 5) == 1 &&
				simp_stats.sclp_coefficients == 2 && simp_stats.sclp_commits == 1 &&
				simplifyNode().status == GPMC::SimpStatus::UNCHANGED;
	}

	bool equalityCommit() {
		if (groups_.size() != 1 || rows_.size() < 5) return false;
		if (simplifyNode().status != GPMC::SimpStatus::ROW_CHANGED) return false;
		const GPMC::SimpRow* lower = simp_rows_.find(groups_.front().lower);
		const GPMC::SimpRow* upper = simp_rows_.find(groups_.front().upper);
		return lower != nullptr && upper != nullptr && lower->transaction != 0 &&
				lower->transaction == upper->transaction &&
				coefficient(*lower, 1) == 2 && simp_stats.sclp_coefficients == 1 &&
				simp_stats.sclp_commits == 1 &&
				simplifyNode().status == GPMC::SimpStatus::UNCHANGED;
	}

	bool independentHelpers() {
		PBconstraint changed = rows_[1].content;
		changed.lits = rows_[0].content.lits;
		changed.coeffs = rows_[0].content.coeffs;
		changed.rhs = rows_[0].content.rhs; // valid strengthening, implied by target
		if (!simp_rows_.set(rows_[1], changed, true, decisionLevel())) return false;
		const auto reasons = Reason;
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.sclp_commits == 0 && Reason == reasons;
	}

	bool skipsUnitRows() {
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.sclp_calls == 1 && !simp_stats.sclp_rows &&
				!simp_stats.sclp_lp_calls;
	}

	bool skipsSingleRow() {
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.sclp_calls == 0 && simp_stats.sclp_lp_calls == 0 &&
				simp_stats.sclp_candidates == 0 && simp_rows_.size() == 0;
	}

	bool leavesRedundantRow() {
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_rows_.size() == 0 && simp_stats.sclp_commits == 0;
	}

	bool scansWithoutFullModelProbe() {
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.sclp_targets == 2 && simp_stats.sclp_terms == 6 &&
				simp_stats.sclp_lp_calls == 2 && simp_stats.sclp_conflicts == 0;
	}

	bool infeasibleHelpers() {
		const auto result = simplifyNode();
		return result.status == GPMC::SimpStatus::CONFLICT &&
				result.conflict == GPMC::ConflictKind::ScHelpers &&
				result.conflict_rows == std::vector<RowVersionID>({rows_[1].version, rows_[2].version}) &&
				simp_stats.sclp_lp_calls == 1 && simp_stats.sclp_conflicts == 1;
	}

	bool fractionalHelperBound() {
		if (simplifyNode().status != GPMC::SimpStatus::ROW_CHANGED) return false;
		const auto* row = simp_rows_.find(rows_.front().version);
		// The helpers imply ~x2 >= 1/2. The first coefficient can drop to 2.
		return row && coefficient(*row, 1) == 2 && coefficient(*row, -2) == 2 &&
				simp_stats.sclp_lp_calls == 2 && simp_stats.sclp_coefficients == 1 &&
				simp_stats.brs_calls == 1 && trail.empty();
	}

	bool consecutiveReductions() {
		if (simplifyNode().status != GPMC::SimpStatus::ROW_CHANGED) return false;
		const auto* row = simp_rows_.find(rows_.front().version);
		// x3 >= 1/2 gives a rounded contribution of 2 for its weight of 3.
		return row && coefficient(*row, -1) == 2 && coefficient(*row, 2) == 2 &&
				coefficient(*row, 3) == 3 && simp_stats.sclp_coefficients == 2 &&
				simp_stats.sclp_lp_calls == 3 && simp_stats.sclp_commits == 1;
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
				simp_stats.sclp_lp_calls == 0 && simp_rows_.size() == 0 &&
				simp_stats.sclp_glpk_seconds == 0;
	}

	bool wideScan() {
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.sclp_targets == 65 && simp_stats.sclp_terms == 195 &&
				simp_stats.sclp_lp_calls == 65 &&
				simp_rows_.size() == 0 && trail.empty();
	}

	bool scanAll() {
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.sclp_commits == 0 && simp_stats.sclp_targets == 9 &&
				simp_stats.sclp_terms == 27 && simp_stats.sclp_lp_calls == 9;
	}



	bool ablationSkipsSclp() {
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.sclp_calls == 0;
	}
};

GPMC::Configuration config(
		uint64_t mode = 20,
		bool disabled = false) {
	GPMC::Configuration result;
	result.cm.cacheMaxCells = mode;
	result.cntr.ablation.insert(GPMC::SimpRule::BICP);
	result.cntr.ablation.insert(GPMC::SimpRule::CSGCD);
	result.cntr.ablation.insert(GPMC::SimpRule::SC);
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
		"+1 x1 +1 x2 +1 x3 >= 1 ;\n"
		"+1 x1 +1 x2 +1 x3 +1 x4 >= 1 ;\n";

std::string scanFormula(int variables = 10, bool units = false) {
	std::ostringstream out;
	out << "* #variable= " << variables + !units << " #constraint= " << variables - 1 << '\n';
	for (int variable = 1; variable < variables; ++variable) {
		out << (units ? "+1 x" : "+2 x") << variable << " +1 x" << variables;
		if (units) out << " >= 1 ;\n";
		else out << " +1 x" << variables + 1 << " >= 2 ;\n";
	}
	return out.str();
}

int main() {
	{
		auto options = config();
		SclpCounter counter(options);
		counter.init();
		if (!counter.prepare(scanFormula(66, true)) || !counter.skipsUnitRows()) return 37;
	}
	{
		auto options = config();
		SclpCounter counter(options); counter.init();
		if (!counter.prepare("* #variable= 5 #constraint= 3\n"
				"+3 x1 +2 ~x2 +1 x3 +1 x4 >= 3 ;\n"
				"+1 ~x2 +1 x5 >= 1 ;\n"
				"+1 ~x2 +1 ~x5 >= 1 ;\n") || !counter.fractionalHelperBound()) return 35;
	}
	{
		auto options = config();
		SclpCounter counter(options); counter.init();
		if (!counter.prepare("* #variable= 5 #constraint= 3\n"
				"+4 ~x1 +3 x2 +3 x3 +1 x4 >= 4 ;\n"
				"+1 x3 +1 x5 >= 1 ;\n"
				"+1 x3 +1 ~x5 >= 1 ;\n") || !counter.consecutiveReductions()) return 36;
	}
	{
		auto options = config();
		options.cntr.ablation.erase(GPMC::SimpRule::RUP);
		SclpCounter counter(options);
		counter.init();
		std::ostringstream formula;
		formula << "* #variable= 10 #constraint= 6\n";
		for (int base : {0, 5}) {
			formula << "+3 x" << base + 1 << " +3 x" << base + 2
					<< " +1 x" << base + 3 << " >= 3 ;\n";
			for (const char* sign : {"", "~"})
				formula << "+1 x" << base + 2 << " +1 " << sign << 'x' << base + 4 << " >= 1 ;\n";
		}
		if (!counter.prepare(formula.str()) || !counter.splitsWithoutClosingOverlays()) return 31;
	}

	{
		auto options = config();
		SclpCounter counter(options);
		counter.init();
		if (!counter.prepare("* #variable= 3 #constraint= 2\n"
				"+2 x1 +1 x2 +1 x3 >= 2 ;\n"
				"+2 ~x1 +1 ~x2 +1 ~x3 >= 2 ;\n") ||
				!counter.scansWithoutFullModelProbe()) return 32;
	}
	{
		auto options = config();
		SclpCounter counter(options);
		counter.init();
		if (!counter.prepare("* #variable= 6 #constraint= 3\n"
				"+2 x4 +1 x5 +1 x6 >= 2 ;\n"
				"+1 x1 +1 x2 +1 x3 >= 2 ;\n"
				"+1 ~x1 +1 ~x2 +1 ~x3 >= 2 ;\n") ||
				!counter.infeasibleHelpers()) return 33;
	}

	{
		auto options = config();
		SclpCounter counter(options);
		counter.init();
		if (!counter.prepare("* #variable= 2 #constraint= 1\n+1 x1 +1 x2 >= 1 ;\n") ||
				!counter.keepsConstrainedSingleton()) return 34;
	}

	for (bool conflict : {false, true}) {
		auto options = config(); SclpCounter counter(options); counter.init();
		// The two helpers imply x2 >= 1/4, without a native UP conflict at x2=0.
		if (!counter.prepare("* #variable= 6 #constraint= 3\n"
				"+5 x1 +5 x2 +1 x3 >= 5 ;\n"
				"+2 x2 +1 x4 +1 x5 +1 x6 >= 2 ;\n"
				"+2 x2 +1 ~x4 +1 ~x5 +1 ~x6 >= 2 ;\n") ||
				!counter.overlayClosure(conflict)) return 30;
	}

	{
		GPMC::Configuration options = config(0);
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
		if (!counter.prepare(kFalseOverlay) || !counter.independentHelpers())
			return 4;
	}
	{
		GPMC::Configuration options = config();
		SclpCounter counter(options);
		counter.init();
		if (!counter.prepare(
				"* #variable= 3 #constraint= 1\n"
				"+3 x1 +1 x2 +1 x3 >= 2 ;\n") || !counter.skipsSingleRow())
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
				"+1 x3 +1 x4 >= 1 ;\n") || !counter.leavesRedundantRow())
			return 6;
	}
	{
		GPMC::Configuration options = config();
		SclpCounter counter(options);
		counter.init();
		if (!counter.prepare(kJoint) || !counter.rollback()) return 7;
	}
	{
		GPMC::Configuration options = config();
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
		if (!counter.prepare(scanFormula()) || !counter.scanAll()) return 9;
	}

	{
		GPMC::Configuration options = config(20, true);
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
				"+1 x3 +1 x4 >= 1 ;\n") || !counter.batchCoefficients())
			return 12;
	}
	{
		auto options = config();
		SclpCounter counter(options);
		counter.init();
		if (!counter.prepare(scanFormula(66)) || !counter.wideScan()) return 13;
	}
	{
		auto options = config();
		SclpCounter counter(options);
		counter.init();
		if (!counter.prepare(kFalseOverlay) || !counter.independentHelpers()) return 14;
	}
	return 0;
}
