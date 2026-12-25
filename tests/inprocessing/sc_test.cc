#include "core/Counter.h"

#include <gmpxx.h>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

class SCTestCounter final : public GPMC::PBcounter {
public:
	explicit SCTestCounter(GPMC::Configuration& config) : PBcounter(config) {}

	bool prepare(const std::string& formula) {
		std::istringstream input(formula);
		load(input);
		pbins.prepareRows();
		pbins.preprocessRows();
		if (pbins.inferredUnsat) return false;
		pbins.computeVarCoeffScore(config.coef_tdscore, false);
		setNbVars(pbins.vars, true);
		copyPBInsPhase();
		if (!addRows()) return false;
		import();
		cmpmgr.init(nVars(), constraints, ca, rows_, &simp_rows_);
		validateRows(true);
		return true;
	}

	static Int coefficient(const GPMC::SimpRow& row, rs::Lit literal) {
		for (size_t i = 0; i < row.content.lits.size(); ++i)
			if (row.content.lits[i] == literal) return row.content.coeffs[i];
		return 0;
	}

	bool adaptiveThreshold() {
		if (root_k.k != 2 || runPropagationWithoutLearnt(true) || !trail.empty()) return false;
		if (simplifyNode().status == GPMC::SimpStatus::CONFLICT ||
				simp_stats.sclp_calls != 1 || simp_stats.sc_calls != 0) return false;

		// Two manual assignments leave exactly K variables in the same component.
		decide(1);
		if (runPropagationWithoutLearnt(true)) return false;
		decide(-2);
		if (runPropagationWithoutLearnt(true) || trail.size() != 2) return false;
		return simplifyNode().status != GPMC::SimpStatus::CONFLICT &&
				simp_stats.sclp_calls == 1 && simp_stats.sc_calls == 1;
	}

	bool adaptiveAfterSplit() {
		if (root_k.k != 2 || runPropagationWithoutLearnt(true)) return false;
		decide(-4); // fixed outside the smaller component
		if (runPropagationWithoutLearnt(true)) return false;
		syncAssign();
		if (cmpmgr.splitComponent(assigns) != 2 || cmpmgr.topComponent().nVars() != 3)
			return false;
		auto check = [&](int sc, int lp) {
			return simplifyNode().status != GPMC::SimpStatus::CONFLICT &&
					simp_stats.sc_calls == sc && simp_stats.sclp_calls == lp;
		};
		if (!check(0, 1)) return false; // three unfixed here despite one global assignment
		decide(-1);
		if (runPropagationWithoutLearnt(true) || !check(1, 1)) return false;
		backjumpTo(1);
		return check(1, 2);
	}

	bool commit(rs::Lit literal, Int replacement, bool check_fixpoint = true) {
		if (rows_.size() < 2 || rows_.front().state != RowState::ATTACHED)
			return false;
		const RowVersionID version = rows_.front().version;
		const rs::CRef cref = solverRef(version);
		const rs::ID id = ca[cref].id;
		const rs::BigVal degree = ca[cref].degree();
		const uint32_t allocator_before = ca.at;
		const std::vector<rs::CRef> reasons_before = Reason;
		std::vector<std::pair<rs::Lit, rs::BigCoef>> attached;
		for (size_t i = 0; i < ca[cref].size(); ++i)
			attached.emplace_back(ca[cref].lit(i), ca[cref].coef(i));

		if (simplifyNode().status != GPMC::SimpStatus::ROW_CHANGED) return false;
		const GPMC::SimpRow* view = simp_rows_.find(version);
		if (view == nullptr || !view->active || view->transaction != 0 ||
				coefficient(*view, literal) != replacement)
			return false;
		if (simp_stats.sc_proposals != 1 || simp_stats.sc_coefficients != 1 ||
				simp_stats.sc_revalidations != 1 ||
				simp_stats.sc_changed_rows != 1 || simp_stats.sc_commits != 1)
			return false;
		if (Reason != reasons_before || ca.at != allocator_before ||
				solverRef(version) != cref || ca[cref].id != id ||
				ca[cref].degree() != degree || ca[cref].size() != attached.size())
			return false;
		for (size_t i = 0; i < attached.size(); ++i)
			if (ca[cref].lit(i) != attached[i].first ||
					ca[cref].coef(i) != attached[i].second)
				return false;
		return !check_fixpoint ||
				simplifyNode().status == GPMC::SimpStatus::UNCHANGED;
	}



	bool unchanged(bool expect_pair = true) {
		const uint32_t allocator_before = ca.at;
		const std::vector<rs::CRef> reasons_before = Reason;
		if (simplifyNode().status != GPMC::SimpStatus::UNCHANGED) return false;
		return ca.at == allocator_before && Reason == reasons_before &&
				simp_rows_.size() == 0 && simp_stats.sc_calls == 1 &&
				simp_stats.sc_proposals == 0 && simp_stats.sc_commits == 0 &&
				(expect_pair == (simp_stats.sc_pairs > 0));
	}

	bool batchIsSequential() {
		if (simplifyNode().status != GPMC::SimpStatus::ROW_CHANGED) return false;
		const GPMC::SimpRow* view = simp_rows_.find(rows_.front().version);
		if (view == nullptr || view->content.rhs != 3 ||
				view->content.coeffs != std::vector<Int>({2, 2, 1, 1}))
			return false;
		if (simplifyNode().status != GPMC::SimpStatus::UNCHANGED) return false;
		return simp_stats.sc_commits == 1 && simp_stats.sc_changed_rows == 1 &&
				simp_stats.sc_coefficients == 2;
	}

	bool equalityCommit() {
		if (groups_.size() != 1 || rows_.size() != 3) return false;
		std::vector<rs::CRef> refs;
		for (const RowInfo& row : rows_)
			if (row.state == RowState::ATTACHED) refs.push_back(solverRef(row.version));
		const uint32_t allocator_before = ca.at;
		const std::vector<rs::CRef> reasons_before = Reason;
		if (simplifyNode().status != GPMC::SimpStatus::ROW_CHANGED) return false;
		const GPMC::SimpRow* lower = simp_rows_.find(groups_.front().lower);
		const GPMC::SimpRow* upper = simp_rows_.find(groups_.front().upper);
		if (lower == nullptr || upper == nullptr || lower->transaction == 0 ||
				lower->transaction != upper->transaction ||
				coefficient(*lower, 1) != 3)
			return false;
		if (Reason != reasons_before || ca.at != allocator_before)
			return false;
		for (size_t i = 0; i < refs.size(); ++i)
			if (solverRef(rows_[i].version) != refs[i]) return false;
		return simp_stats.sc_commits == 1 && simp_stats.sc_changed_rows == 1 &&
				simp_rows_.size() == 2;
	}

	bool reasonAndRollback() {
		if (rows_.size() != 2) return false;
		decide(-5);
		if (runPropagationWithoutLearnt(true)) return false;
		const RowVersionID version = rows_.front().version;
		const rs::CRef cref = solverRef(version);
		bool pinned = false;
		for (rs::Lit literal : trail)
			if (Reason[rs::toVar(literal)] == cref) pinned = true;
		if (!pinned) return false;
		const std::vector<rs::CRef> reasons_before = Reason;
		const uint32_t allocator_before = ca.at;
		if (simplifyNode().status != GPMC::SimpStatus::ROW_CHANGED) return false;
		const GPMC::SimpRow* view = simp_rows_.find(version);
		if (view == nullptr || coefficient(*view, 2) != 3 ||
				Reason != reasons_before || ca.at != allocator_before ||
				solverRef(version) != cref)
			return false;
		backjumpTo(0);
		return simp_rows_.size() == 0 && solverRef(version) == cref;
	}

	bool ablationSkipsSC() {
		if (simplifyNode().status != GPMC::SimpStatus::UNCHANGED) return false;
		return simp_stats.sc_calls == 0 && simp_stats.sc_rows == 0 &&
				simp_rows_.size() == 0;
	}

	bool indexedHelper(bool inactive) {
		if (inactive && !simp_rows_.set(rows_.back(), rows_.back().content,
				false, decisionLevel())) return false;
		if (inactive)
			return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
					simp_stats.sc_commits == 0;
		return commit(1, 3, false) && simp_stats.sc_pairs == 11 &&
				simp_stats.sc_occurrences > 0 && simp_stats.sc_candidates == 11;
	}

	bool disjointIndex() {
		return unchanged(false) && simp_stats.sc_candidates == 0 &&
				simp_stats.sc_occurrences == 3 * rows_.size();
	}

	bool unsaturatedHelper() {
		decide(4);
		return !runPropagationWithoutLearnt(true) && commit(1, 3, false);
	}

	bool unsaturatedTarget(bool positive_bound) {
		decide(4);
		if (runPropagationWithoutLearnt(true)) return false;
		// The target becomes 3*x1 + x2 + x3 >= 2. CS remains ablated.
		const bool result = positive_bound ? commit(1, 1) : unchanged();
		return result && simp_stats.cs_calls == 0 && simp_stats.gcd_calls == 0 &&
				simp_stats.card_calls == 0;
	}

	bool helperChangeAndRollback() {
		if (simplifyNode().status != GPMC::SimpStatus::UNCHANGED ||
				simp_stats.sc_pairs != 0 || simp_stats.sc_occurrences == 0) return false;
		decide(-4); // Only the helper changes; the first target contains no x4.
		if (runPropagationWithoutLearnt(true) || !commit(1, 3)) return false;
		backjumpTo(0);
		if (simplifyNode().status != GPMC::SimpStatus::UNCHANGED || simp_rows_.size() != 0)
			return false;
		decide(-4);
		if (runPropagationWithoutLearnt(true) ||
				simplifyNode().status != GPMC::SimpStatus::ROW_CHANGED) return false;
		const auto* row = simp_rows_.find(rows_.front().version);
		return row != nullptr && coefficient(*row, 1) == 3 && simp_stats.sc_commits == 2;
	}

	bool pendingTargets() {
		if (simplifyNode().status != GPMC::SimpStatus::ROW_CHANGED ||
				simplifyNode().status != GPMC::SimpStatus::UNCHANGED) return false;
		const auto* first = simp_rows_.find(rows_[0].version);
		const auto* second = simp_rows_.find(rows_[2].version);
		return first && second && coefficient(*first, 1) == 3 && coefficient(*second, 4) == 3 &&
				simp_stats.sc_commits == 2;
	}

	bool reactivatedHelper() {
		const auto& helper = rows_.back();
		if (!simp_rows_.set(helper, helper.content, false, decisionLevel()) ||
				simplifyNode().status != GPMC::SimpStatus::UNCHANGED) return false;
		if (!simp_rows_.set(helper, helper.content, true, decisionLevel())) return false;
		return commit(1, 3);
	}

	bool changedScope() {
		if (simplifyNode().status != GPMC::SimpStatus::UNCHANGED ||
				simp_sc_.scope.size() != 2) return false;
		syncAssign();
		if (cmpmgr.splitComponent(assigns) != 2) return false;
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED && simp_sc_.scope.size() == 1;
	}
};

GPMC::Configuration scConfig(
		uint64_t mode = 20) {
	GPMC::Configuration config;
	config.cm.cacheMaxCells = mode;
	config.cntr.ablation.insert(GPMC::SimpRule::BICP);
	config.cntr.ablation.insert(GPMC::SimpRule::CSGCD);
	config.cntr.ablation.insert(GPMC::SimpRule::CARD);
	config.cntr.ablation.insert(GPMC::SimpRule::RPR);
	config.cntr.ablation.insert(GPMC::SimpRule::RSR);
	config.cntr.ablation.insert(GPMC::SimpRule::RUP);
	config.cntr.ablation.insert(GPMC::SimpRule::SBLP);
	config.cntr.ablation.insert(GPMC::SimpRule::SCLP);
	config.cntr.ablation.insert(GPMC::SimpRule::RIRLP);
	return config;
}

int main() {
	{
		auto config = scConfig(512);
		config.cntr.ablation.erase(GPMC::SimpRule::SCLP);
		SCTestCounter counter(config);
		counter.init();
		std::string formula = "* #variable= 8 #constraint= 16\nx4 x5 x6 x7 x8 >= 1 ;\n";
		for (int i = 0; i < 15; ++i) formula += "x1 x2 x3 >= 1 ;\n";
		if (!counter.prepare(formula) || !counter.adaptiveAfterSplit()) return 26;
	}
	{
		GPMC::Configuration config = scConfig();
		config.cntr.ablation.erase(GPMC::SimpRule::SCLP);
		SCTestCounter counter(config);
		counter.init();
		const std::string formula =
				"* #variable= 4 #constraint= 2\n"
				"+1 x1 +1 x2 +1 x3 +1 x4 >= 2 ;\n"
				"+1 ~x1 +1 ~x2 +1 ~x3 +1 ~x4 >= 1 ;\n";
		if (!counter.prepare(formula) || !counter.adaptiveThreshold()) return 25;
	}
	const std::string positive =
			"* #variable= 3 #constraint= 2\n"
			"+8 x1 +3 x2 +2 x3 >= 5 ;\n"
			"+1 x2 +1 x3 >= 1 ;\n";
	{
		GPMC::Configuration config = scConfig(0);
		SCTestCounter counter(config);
		counter.init();
		if (!counter.prepare(positive) || !counter.commit(1, 3)) return 1;
	}
	{
		GPMC::Configuration config = scConfig();
		SCTestCounter counter(config);
		counter.init();
		const std::string formula =
				"* #variable= 3 #constraint= 2\n"
				"+8 ~x1 +3 x2 +2 ~x3 >= 5 ;\n"
				"+1 x2 +1 ~x3 >= 1 ;\n";
		if (!counter.prepare(formula) || !counter.commit(-1, 3)) return 2;
	}
	{
		GPMC::Configuration config = scConfig();
		SCTestCounter counter(config);
		counter.init();
		const std::string formula =
				"* #variable= 3 #constraint= 2\n"
				"+800000000000000003 x1 +300000000000000002 x2 "
				"+200000000000000001 x3 >= 500000000000000003 ;\n"
				"+1 x2 +1 x3 >= 1 ;\n";
		if (!counter.prepare(formula) ||
				!counter.commit(1, 300000000000000002, false)) return 3;
	}
	{
		GPMC::Configuration config = scConfig();
		SCTestCounter counter(config);
		counter.init();
		const std::string formula =
				"* #variable= 5 #constraint= 2\n"
				"+8 x1 +4 x2 +3 x3 +2 x4 >= 6 ;\n"
				"+2 x2 +2 x3 +1 x5 >= 3 ;\n";
		if (!counter.prepare(formula) || !counter.commit(1, 3, false)) return 4;
	}
	{
		GPMC::Configuration config = scConfig();
		SCTestCounter counter(config);
		counter.init();
		const std::string formula =
				"* #variable= 4 #constraint= 2\n"
				"+10 x1 +3 x2 +2 x3 +4 x4 >= 7 ;\n"
				"+1 x2 +1 x3 +1 x4 >= 2 ;\n";
		if (!counter.prepare(formula) || !counter.commit(1, 2, false)) return 5;
	}
	{
		GPMC::Configuration config = scConfig();
		SCTestCounter counter(config);
		counter.init();
		const std::string formula =
				"* #variable= 4 #constraint= 2\n"
				"+8 x1 +3 x2 +2 x3 >= 5 ;\n"
				"+1 x2 +1 x4 >= 1 ;\n";
		if (!counter.prepare(formula) || !counter.unchanged(false)) return 6;
	}
	{
		GPMC::Configuration config = scConfig();
		SCTestCounter counter(config);
		counter.init();
		const std::string formula =
				"* #variable= 3 #constraint= 1\n"
				"+8 x1 +3 x2 +2 x3 >= 5 ;\n";
		if (!counter.prepare(formula) || !counter.unchanged(false)) return 7;
	}
	{
		GPMC::Configuration config = scConfig();
		SCTestCounter counter(config);
		counter.init();
		const std::string formula =
				"* #variable= 4 #constraint= 2\n"
				"+3 x1 +1 x2 +1 x3 +3 x4 >= 3 ;\n"
				"+1 x2 +1 x3 >= 1 ;\n";
		if (!counter.prepare(formula) || !counter.batchIsSequential()) return 8;
	}
	{
		GPMC::Configuration config = scConfig();
		SCTestCounter counter(config);
		counter.init();
		const std::string formula =
				"* #variable= 3 #constraint= 2\n"
				"+5 x1 +3 x2 +2 x3 = 5 ;\n"
				"+1 x2 +1 x3 >= 1 ;\n";
		if (!counter.prepare(formula) || !counter.equalityCommit()) return 9;
	}
	{
		GPMC::Configuration config = scConfig();
		SCTestCounter counter(config);
		counter.init();
		const std::string formula =
				"* #variable= 5 #constraint= 2\n"
				"+6 x1 +5 x2 +3 x3 +2 x4 +1 x5 >= 11 ;\n"
				"+1 x3 +1 x4 >= 1 ;\n";
		if (!counter.prepare(formula) || !counter.reasonAndRollback()) return 10;
	}

	{
		GPMC::Configuration config = scConfig();
		config.cntr.ablation.insert(GPMC::SimpRule::SC);
		SCTestCounter counter(config);
		counter.init();
		if (!counter.prepare(positive) || !counter.ablationSkipsSC()) return 12;
	}
	for (bool inactive : {false, true}) {
		GPMC::Configuration config = scConfig();
		SCTestCounter counter(config);
		counter.init();
		std::ostringstream formula;
		formula << "* #variable= 13 #constraint= 12\n"
				<< "+8 x1 +3 x2 +2 x3 >= 5 ;\n";
		for (int variable = 4; variable <= 13; ++variable)
			formula << "+1 x1 +1 x2 +1 x" << variable << " >= 2 ;\n";
		formula << "+1 x2 +1 x3 >= 1 ;\n";
		if (!counter.prepare(formula.str()) || !counter.indexedHelper(inactive))
			return 13;
	}
	{
		GPMC::Configuration config = scConfig();
		SCTestCounter counter(config);
		counter.init();
		std::ostringstream formula;
		formula << "* #variable= 60 #constraint= 20\n";
		for (int variable = 1; variable <= 60; variable += 3)
			formula << "+2 x" << variable << " +1 x" << variable + 1
					<< " +1 x" << variable + 2 << " >= 2 ;\n";
		if (!counter.prepare(formula.str()) || !counter.disjointIndex()) return 14;
	}
	{
		auto config = scConfig();
		SCTestCounter counter(config);
		counter.init();
		if (!counter.prepare("* #variable= 4 #constraint= 2\n"
				"+5 x1 +3 x2 +2 x3 >= 5 ;\n"
				"+5 x2 +3 x3 +2 x4 >= 5 ;\n") || !counter.unsaturatedHelper())
			return 15;
	}
	for (bool positive_bound : {false, true}) {
		auto config = scConfig();
		SCTestCounter counter(config);
		counter.init();
		const std::string helper = positive_bound ?
				"+1 x2 +1 x3 >= 1 ;\n" : "+1 x1 +1 x2 >= 1 ;\n";
		if (!counter.prepare("* #variable= 4 #constraint= 2\n"
				"+3 x1 +1 x2 +1 x3 +1 x4 >= 3 ;\n" + helper) ||
				!counter.unsaturatedTarget(positive_bound)) return 16;
	}
	{
		auto config = scConfig(); SCTestCounter counter(config); counter.init();
		if (!counter.prepare("* #variable= 4 #constraint= 2\n"
				"+5 x1 +3 x2 +2 x3 >= 5 ;\n+1 x2 +1 x3 +1 x4 >= 1 ;\n") ||
				!counter.helperChangeAndRollback()) return 17;
	}
	{
		auto config = scConfig(); SCTestCounter counter(config); counter.init();
		if (!counter.prepare("* #variable= 6 #constraint= 4\n"
				"+8 x1 +3 x2 +2 x3 >= 5 ;\n+1 x2 +1 x3 >= 1 ;\n"
				"+8 x4 +3 x5 +2 x6 >= 5 ;\n+1 x5 +1 x6 >= 1 ;\n") ||
				!counter.pendingTargets()) return 18;
	}
	{
		auto config = scConfig(); SCTestCounter counter(config); counter.init();
		if (!counter.prepare(positive) || !counter.reactivatedHelper()) return 19;
	}
	{
		auto config = scConfig(); SCTestCounter counter(config); counter.init();
		if (!counter.prepare("* #variable= 4 #constraint= 2\n"
				"+1 x1 +1 x2 >= 1 ;\n+1 x3 +1 x4 >= 1 ;\n") || !counter.changedScope()) return 20;
	}
	return 0;
}
