#include "core/Counter.h"

#include <gmpxx.h>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef PBMC_TEST_GLPK_BOUNDS
#include <glpk.h>

static int boundFault = 0;
static int boundError = 0;
static int lpColumns = 0;
static bool inInteger = false;

extern "C" int __real_glp_simplex(glp_prob*, const glp_smcp*);
extern "C" int __real_glp_intopt(glp_prob*, const glp_iocp*);

extern "C" int __wrap_glp_simplex(glp_prob* lp, const glp_smcp* options) {
	// GLPK may fix columns inside its own branch-and-bound subproblems.
	if (inInteger) return __real_glp_simplex(lp, options);
	lpColumns = glp_get_num_cols(lp);
	for (int column = 1; column <= lpColumns; ++column)
		if (glp_get_col_type(lp, column) != GLP_DB ||
				glp_get_col_lb(lp, column) != 0 || glp_get_col_ub(lp, column) != 1 ||
				glp_get_col_kind(lp, column) == GLP_CV)
			throw std::logic_error("RIR-LP retained a fixed or nonbinary column");
	if (boundFault == 1 || boundFault == 2) {
		const double fixed = boundFault - 1;
		glp_set_col_bnds(lp, 1, GLP_DB, fixed, fixed);
	}
	const int result = __real_glp_simplex(lp, options);
	if (result == GLP_EBOUND) ++boundError;
	return result;
}

extern "C" int __wrap_glp_intopt(glp_prob* lp, const glp_iocp* options) {
	if (boundFault == 4 && glp_get_obj_dir(lp) == GLP_MAX) return GLP_ENOPFS;
	if (boundFault == 3) glp_set_col_bnds(lp, 1, GLP_DB, 1, 1);
	inInteger = true;
	const int result = __real_glp_intopt(lp, options);
	inInteger = false;
	if (result == GLP_EBOUND) ++boundError;
	return result;
}
#endif

class RirlpCounter final : public GPMC::PBcounter {
public:
	explicit RirlpCounter(GPMC::Configuration& config) : PBcounter(config) {}

	bool prepare(const std::string& formula) {
		std::istringstream input(formula);
		load(input);
		// Exercise the LP rule even on small fixtures. The CLI routing test checks K.
		root_k.k = 0;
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

	bool batchRemovals() {
		const auto reasons = Reason;
		if (simplifyNode().status != GPMC::SimpStatus::ROW_REMOVED ||
				simp_stats.rirlp_commits != 2 || Reason != reasons) return false;
		size_t remaining = 0;
		for (const auto& info : rows_) {
			const auto* row = simp_rows_.find(info.version);
			remaining += row == nullptr || row->active;
		}
		return remaining == 1 && simplifyNode().status == GPMC::SimpStatus::UNCHANGED;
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
				simp_stats.rirlp_revalidations == 1 &&
				simp_stats.rirlp_removed_rows == 1 &&
				simp_stats.rirlp_commits == 1 &&
				simplifyNode().status == GPMC::SimpStatus::UNCHANGED;
	}

	bool targetIsExcluded() {
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.rirlp_mip_calls == 3 &&
				simp_stats.rirlp_candidates == 0 &&
				simp_stats.rirlp_commits == 0 && simp_rows_.size() == 0;
	}

	bool currentSystemHelpers() {
		PBconstraint changed = rows_[1].content;
		changed.lits = rows_[0].content.lits;
		changed.coeffs = rows_[0].content.coeffs;
		changed.rhs = rows_[0].content.rhs;
		if (!simp_rows_.set(rows_[1], changed, true, decisionLevel())) return false;
		if (simplifyNode().status != GPMC::SimpStatus::ROW_REMOVED) return false;
		const auto* first = simp_rows_.find(rows_[0].version);
		const auto* second = simp_rows_.find(rows_[1].version);
		return first != nullptr && !first->active && second != nullptr && second->active &&
				simp_stats.rirlp_commits == 1;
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
#ifdef PBMC_TEST_GLPK_BOUNDS
		if (lpColumns != nVars() - static_cast<int>(trail.size())) return false;
#endif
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

	bool infeasibleRemainder() {
		const GPMC::SimpResult result = simplifyNode();
		return result.status == GPMC::SimpStatus::CONFLICT &&
				result.conflict == GPMC::ConflictKind::RirHelpers &&
				result.conflict_rows.size() == rows_.size() - 1 &&
				std::find(result.conflict_rows.begin(), result.conflict_rows.end(),
						rows_.front().version) == result.conflict_rows.end() &&
				simp_stats.rirlp_conflicts == 1 &&
				simp_stats.rirlp_mip_calls == 1 &&
				simp_stats.rirlp_commits == 0 && simp_rows_.size() == 0;
	}

	bool impossibleTarget(bool feasible) {
		const auto result = simplifyNode();
		if (feasible) return result.status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.rirlp_conflicts == 0;
		return result.status == GPMC::SimpStatus::CONFLICT &&
				result.conflict == GPMC::ConflictKind::RirUpper &&
				result.conflict_rows.size() == 2 && simp_stats.rirlp_mip_calls == 2 &&
				simp_stats.rirlp_conflicts == 1 && simp_stats.rirlp_commits == 0;
	}

	bool rejectsInexactDouble() {
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.rirlp_numeric_rejected == 1 &&
				simp_stats.rirlp_mip_calls == 0 && simp_rows_.size() == 0 &&
				simp_stats.rirlp_glpk_seconds == 0;
	}

	bool scanAll() {
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.rirlp_targets == 65 && simp_stats.rirlp_mip_calls == 66 &&
				simp_rows_.size() == 0 && trail.empty();
	}



	bool ablationSkipsRirlp() {
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.rirlp_calls == 0 && simp_rows_.size() == 0;
	}

	bool initiallyFixed(rs::Lit fixed) {
		if (!rs::isTrue(Level, fixed) || !removesTarget() ||
				simp_stats.rirlp_mip_calls == 0) return false;
#ifdef PBMC_TEST_GLPK_BOUNDS
		if (lpColumns != 4) return false;
#endif
		return true;
	}

	bool allFixed() {
		for (rs::Var variable = 1; variable <= nVars(); ++variable)
			if (Pos[variable] == rs::INF) return false;
		return simplifyNode().status == GPMC::SimpStatus::ROW_REMOVED &&
				simplifyNode().status == GPMC::SimpStatus::UNCHANGED && noLp();
	}

	bool noLp() const {
		return simp_stats.rirlp_mip_calls == 0 && simp_stats.rirlp_unknown == 0 &&
				simp_stats.rirlp_commits == 0;
	}

#ifdef PBMC_TEST_GLPK_BOUNDS
	bool rejectsBadBounds(int fault, const char* phase) {
		const auto before = trail;
		const auto reasons = Reason;
		boundFault = fault;
		bool diagnosed = false;
		try {
			simplifyNode();
		} catch (const std::logic_error& error) {
			const std::string message(error.what());
			diagnosed = message.find("GLP_EBOUND") != std::string::npos &&
					message.find(phase) != std::string::npos;
		}
		boundFault = 0;
		return diagnosed && boundError == 1 && trail == before && Reason == reasons &&
				simp_stats.rirlp_unknown == 0 && simp_stats.rirlp_commits == 0 && simp_rows_.size() == 0;
	}
#endif
};

GPMC::Configuration config(
		uint64_t mode = 20,
		bool disabled = false) {
	GPMC::Configuration result;
	result.cm.cacheMaxCells = mode;
	result.cntr.ablation.insert(GPMC::SimpRule::BICP);
	result.cntr.ablation.insert(GPMC::SimpRule::CSGCD);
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

std::string scanFormula() {
	std::ostringstream formula;
	formula << "* #variable= 66 #constraint= 65\n";
	for (int variable = 2; variable <= 66; ++variable)
		formula << "+1 x1 +1 x" << variable << " >= 1 ;\n";
	return formula.str();
}

int main() {
	{
		auto options = config(20);
		RirlpCounter counter(options); counter.init();
		if (!counter.prepare("* #variable= 3 #constraint= 3\n"
				"+1 x1 +1 x2 +1 x3 >= 1 ;\n"
				"+1 x1 +1 x2 +1 x3 >= 1 ;\n"
				"+1 x1 +1 x2 +1 x3 >= 1 ;\n") ||
				!counter.batchRemovals()) return 31;
	}
	for (const char* formula : {kFullSearch, kNegative}) {
		GPMC::Configuration options = config(0);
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
				"* #variable= 4 #constraint= 2\n"
				"+1 x1 +1 x2 +1 x3 >= 1 ;\n"
				"+1 x1 +1 x2 +1 x3 +1 x4 >= 1 ;\n") || !counter.currentSystemHelpers())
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
				"+1 ~x2 +1 ~x3 >= 1 ;\n") || !counter.infeasibleRemainder())
			return 8;
	}
	for (bool feasible : {false, true}) {
		auto options = config();
		RirlpCounter counter(options);
		counter.init();
		const std::string rhs = feasible ? "1 ;\n" : "2 ;\n";
		if (!counter.prepare("* #variable= 3 #constraint= 2\n"
				"+1 x1 +1 x2 +1 x3 >= " + rhs + "+1 ~x1 +1 ~x2 +1 ~x3 >= " + rhs) ||
				!counter.impossibleTarget(feasible)) return 30;
	}
	{
		GPMC::Configuration options = config();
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
		if (!counter.prepare(scanFormula()) || !counter.scanAll()) return 10;
	}

	{
		GPMC::Configuration options = config(20, true);
		RirlpCounter counter(options);
		counter.init();
		if (!counter.prepare(kFullSearch) || !counter.ablationSkipsRirlp()) return 12;
	}
	{
		auto options = config();
		RirlpCounter counter(options);
		counter.init();
		if (!counter.prepare(scanFormula()) || !counter.scanAll()) return 13;
	}
	{
		auto options = config();
		RirlpCounter counter(options);
		counter.init();
		if (!counter.prepare("* #variable= 4 #constraint= 2\n"
				"+1 x1 +1 x2 +1 x3 >= 1 ;\n+1 x1 +1 x2 +1 x3 +1 x4 >= 1 ;\n") ||
				!counter.currentSystemHelpers()) return 14;
	}
	for (bool value : {false, true}) {
		const std::string literal = value ? "x5" : "~x5";
		std::string formula(kFullSearch);
		formula.replace(0, formula.find('\n') + 1,
				"* #variable= 5 #constraint= 6\n");
		const std::string replacement = "+1 " + literal + " >= 2";
		size_t at = 0;
		while ((at = formula.find(">= 1", at)) != std::string::npos) {
			formula.replace(at, 4, replacement);
			at += replacement.size();
		}
		formula += "+1 " + literal + " >= 1 ;\n";
		auto options = config();
		RirlpCounter counter(options);
		counter.init();
		if (!counter.prepare(formula) || !counter.initiallyFixed(value ? 5 : -5))
			return 15;
	}
	for (bool sat : {false, true}) {
		auto options = config();
		RirlpCounter counter(options);
		counter.init();
		const std::string formula =
				"* #variable= 2 #constraint= 3\n"
				"+1 x1 >= 1 ;\n+1 ~x2 >= 1 ;\n+1 x1 +1 x2 >= " +
				std::string(sat ? "1" : "2") + " ;\n";
		const bool ready = counter.prepare(formula);
		if (ready != sat || !counter.noLp() || (ready && !counter.allFixed())) return 18;
	}
#ifdef PBMC_TEST_GLPK_BOUNDS
	if (boundError != 0) return 16;
	{
		auto options = config();
		RirlpCounter counter(options);
		counter.init();
		boundFault = 4;
		if (!counter.prepare("* #variable= 3 #constraint= 2\n"
				"+1 x1 +1 x2 +1 x3 >= 1 ;\n+1 ~x1 +1 ~x2 +1 ~x3 >= 1 ;\n") ||
				!counter.impossibleTarget(true) || !counter.simp_stats.rirlp_numeric_rejected)
			return 31;
		boundFault = 0;
	}
	for (int fault : {1, 2, 3}) {
		auto options = config();
		RirlpCounter counter(options);
		counter.init();
		boundError = 0;
		if (!counter.prepare(kFullSearch) ||
				!counter.rejectsBadBounds(fault, fault == 3 ? "glp_intopt" : "glp_simplex"))
			return 17;
	}
#endif
	return 0;
}
