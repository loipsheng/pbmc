#include "core/Counter.h"

#include <gmpxx.h>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

class BrsCounter final : public GPMC::PBcounter {
public:
	explicit BrsCounter(GPMC::Configuration& config) : PBcounter(config) {}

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

	GPMC::ReferenceKey key() {
		syncAssign();
		return cmpmgr.referenceKey(cmpmgr.topComponent(), assigns);
	}

	bool singleCommitAndRollback(rs::Lit literal) {
		if (rows_.size() != 1 || rows_.front().state != RowState::ATTACHED)
			return false;
		const GPMC::ReferenceKey root = key();
		const RowVersionID version = rows_.front().version;
		const rs::CRef cref = solverRef(version);
		const rs::ID id = ca[cref].id;
		const rs::BigVal degree = ca[cref].degree();
		std::vector<std::pair<rs::Lit, rs::BigCoef>> terms;
		for (size_t i = 0; i < ca[cref].size(); ++i)
			terms.emplace_back(ca[cref].lit(i), ca[cref].coef(i));

		decide(literal);
		if (runPropagationWithoutLearnt(true)) return false;
		const GPMC::ReferenceKey satisfied = key();
		const std::vector<rs::CRef> reasons = Reason;
		const uint32_t allocator = ca.at;
		if (simplifyNode().status != GPMC::SimpStatus::ROW_REMOVED) return false;
		const GPMC::SimpRow* removed = simp_rows_.find(version);
		if (removed == nullptr || removed->active || removed->transaction != 0 ||
				removed->level != decisionLevel() || key() != satisfied)
			return false;
		if (simp_stats.brs_calls != 1 || simp_stats.brs_active != 1 ||
				simp_stats.brs_equality_rows != 0 ||
				simp_stats.brs_proposals != 1 ||
				simp_stats.brs_removed_rows != 1 || simp_stats.brs_commits != 1)
			return false;
		if (Reason != reasons || ca.at != allocator || solverRef(version) != cref ||
				ca[cref].id != id || ca[cref].degree() != degree ||
				ca[cref].size() != terms.size())
			return false;
		for (size_t i = 0; i < terms.size(); ++i)
			if (ca[cref].lit(i) != terms[i].first || ca[cref].coef(i) != terms[i].second)
				return false;
		if (simplifyNode().status != GPMC::SimpStatus::UNCHANGED ||
				simp_stats.brs_commits != 1)
			return false;

		backjumpTo(0);
		return simp_rows_.find(version) == nullptr && key() == root &&
				solverRef(version) == cref && ca[cref].id == id;
	}

	bool equalityReasonAndRollback() {
		if (groups_.size() != 1 || rows_.size() != 2) return false;
		decide(1);
		if (runPropagationWithoutLearnt(true)) return false;
		if (!rs::isFalse(Level, 2) || Reason[2] == rs::CRef_Undef) return false;
		const rs::CRef reason = Reason[2];
		const rs::ID reason_id = ca[reason].id;
		const std::vector<rs::CRef> reasons = Reason;
		const uint32_t allocator = ca.at;
		if (simplifyNode().status != GPMC::SimpStatus::ROW_REMOVED) return false;

		const EqGroup& group = groups_.front();
		const GPMC::SimpRow* lower = simp_rows_.find(group.lower);
		const GPMC::SimpRow* upper = simp_rows_.find(group.upper);
		if (lower == nullptr || upper == nullptr || lower->active || upper->active ||
				lower->transaction == 0 || lower->transaction != upper->transaction ||
				lower->level != decisionLevel() || upper->level != decisionLevel())
			return false;
		if (simp_stats.brs_equality_rows != 2 ||
				simp_stats.brs_removed_rows != 2 || simp_stats.brs_commits != 1 ||
				Reason != reasons || ca.at != allocator || ca[Reason[2]].id != reason_id)
			return false;

		backjumpTo(0);
		return simp_rows_.find(group.lower) == nullptr &&
				simp_rows_.find(group.upper) == nullptr && ca[reason].id == reason_id;
	}

	bool unchanged(rs::Lit literal) {
		decide(literal);
		if (runPropagationWithoutLearnt(true)) return false;
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_rows_.size() == 0 && simp_stats.brs_calls == 1 &&
				simp_stats.brs_proposals == 0 && simp_stats.brs_commits == 0;
	}

	bool legacyProposal(rs::Lit literal) {
		decide(literal);
		if (runPropagationWithoutLearnt(true)) return false;
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_rows_.size() == 0 && simp_stats.brs_calls == 1 &&
				simp_stats.brs_proposals == 1 &&
				simp_stats.brs_removed_rows == 0 && simp_stats.brs_commits == 0;
	}

	bool brsCannotBeAblated(rs::Lit literal) {
		return singleCommitAndRollback(literal);
	}

	bool sharedChecks() const {
		return simp_stats.brs_calls > 0 && simp_stats.brs_reused > 0 &&
				simp_stats.brs_scans == 0;
	}

	bool overlayIsNotMother(bool stronger) {
		if (rows_.size() != 1) return false;
		decide(1);
		if (runPropagationWithoutLearnt(true)) return false;
		PBconstraint staged = rows_.front().content;
		if (stronger) {
			for (size_t i = 0; i < staged.lits.size(); ++i)
				if (staged.lits[i] == 1) staged.coeffs[i] = 1;
		} else {
			staged.rhs = 1;
		}
		staged.sortDescendingCoeff();
		// Deliberately different row state: test source selection, not a proof.
		if (!simp_rows_.set(rows_.front(), staged, true, decisionLevel())) return false;
		const auto reasons = Reason;
		const auto allocator = ca.at;
		const auto result = simplifyNode();
		const auto* overlay = simp_rows_.find(rows_.front().version);
		if (overlay == nullptr || simp_stats.brs_reused != 0 ||
				simp_stats.brs_scans != 1 || reasons != Reason || allocator != ca.at)
			return false;
		return stronger
				? result.status == GPMC::SimpStatus::UNCHANGED && overlay->active &&
					simp_stats.brs_open == 1 && simp_stats.brs_satisfied == 0 &&
					simp_stats.brs_commits == 0
				: result.status == GPMC::SimpStatus::ROW_REMOVED && !overlay->active &&
					simp_stats.brs_open == 0 && simp_stats.brs_satisfied == 1 &&
					simp_stats.brs_commits == 1;
	}

	bool implicationStartsNewCheck() {
		config.ablation.erase(GPMC::SimpRule::BICP);
		if (simplifyNode().status != GPMC::SimpStatus::IMPLIED ||
				simp_stats.brs_calls != 1 || simp_stats.brs_open != 2)
			return false;
		if (runPropagationWithoutLearnt(true)) return false;
		return simplifyNode().status == GPMC::SimpStatus::ROW_REMOVED &&
				simp_stats.brs_satisfied == 2 && sharedChecks();
	}

	bool siblingStartsNewCheck() {
		decide(1);
		if (runPropagationWithoutLearnt(true) ||
				simplifyNode().status != GPMC::SimpStatus::UNCHANGED)
			return false;
		backjumpTo(0);
		decide(-1);
		if (runPropagationWithoutLearnt(true)) return false;
		return simplifyNode().status == GPMC::SimpStatus::ROW_REMOVED &&
				simp_stats.brs_open == 1 && simp_stats.brs_satisfied == 1 &&
				sharedChecks();
	}

	bool incrementalChecks() {
		if (simplifyNode().status != GPMC::SimpStatus::UNCHANGED ||
				simp_stats.brs_rows != 2) return false;
		if (simplifyNode().status != GPMC::SimpStatus::UNCHANGED ||
				simp_stats.brs_rows != 2) return false;
		decide(5); // No incident input row.
		if (runPropagationWithoutLearnt(true) ||
				simplifyNode().status != GPMC::SimpStatus::UNCHANGED ||
				simp_stats.brs_rows != 2) return false;
		decide(1);
		if (runPropagationWithoutLearnt(true) ||
				simplifyNode().status != GPMC::SimpStatus::ROW_REMOVED ||
				simp_stats.brs_rows != 3) return false; // Only the first row changed.
		backjumpTo(0);
		if (runPropagationWithoutLearnt(true) ||
				simplifyNode().status != GPMC::SimpStatus::UNCHANGED ||
				simp_stats.brs_rows <= 3) return false;
		const auto scans = simp_stats.brs_rows;
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.brs_rows == scans && simp_stats.norm_wakes == 0 &&
				simp_stats.cs_calls == 0 && simp_stats.gcd_calls == 0 && simp_stats.card_calls == 0;
	}

	bool rewriteWakesCheck() {
		if (simplifyNode().status != GPMC::SimpStatus::UNCHANGED ||
				simp_stats.brs_rows != 1) return false;
		PBconstraint changed = rows_.front().content;
		for (Int& coefficient : changed.coeffs) coefficient *= 2;
		changed.rhs *= 2;
		if (!simp_rows_.set(rows_.front(), changed, true, decisionLevel()) ||
				simplifyNode().status != GPMC::SimpStatus::UNCHANGED ||
				simp_stats.brs_rows != 2 || simp_stats.brs_scans != 1) return false;
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED && simp_stats.brs_rows == 2;
	}

	bool pendingSatisfiedRows() {
		decide(1);
		decide(3);
		if (runPropagationWithoutLearnt(true) ||
				simplifyNode().status != GPMC::SimpStatus::ROW_REMOVED ||
				simplifyNode().status != GPMC::SimpStatus::UNCHANGED) return false;
		return simp_stats.brs_rows == 2 && simp_stats.brs_commits == 2;
	}
};

constexpr const char* kPositive =
		"* #variable= 3 #constraint= 1\n"
		"+2 x1 +1 x2 +1 x3 >= 2 ;\n";
constexpr const char* kNegative =
		"* #variable= 3 #constraint= 1\n"
		"+2 ~x1 +1 x2 +1 x3 >= 2 ;\n";
constexpr const char* kOpen =
		"* #variable= 3 #constraint= 1\n"
		"+1 x1 +1 x2 +1 x3 >= 2 ;\n";
constexpr const char* kEquality =
		"* #variable= 2 #constraint= 1\n"
		"+1 x1 +1 x2 = 1 ;\n";

GPMC::Configuration config(GPMC::CacheMode cache) {
	GPMC::Configuration result;
	result.cm.cacheMode = cache;
	result.cntr.ablation.insert(GPMC::SimpRule::BICP);
	result.cntr.ablation.insert(GPMC::SimpRule::CSGCD);
	result.cntr.ablation.insert(GPMC::SimpRule::SC);
	result.cntr.ablation.insert(GPMC::SimpRule::CARD);
	result.cntr.ablation.insert(GPMC::SimpRule::RPR);
	result.cntr.ablation.insert(GPMC::SimpRule::RSR);
	result.cntr.ablation.insert(GPMC::SimpRule::RUP);
	result.cntr.ablation.insert(GPMC::SimpRule::SBLP);
	result.cntr.ablation.insert(GPMC::SimpRule::SCLP);
	result.cntr.ablation.insert(GPMC::SimpRule::RIRLP);
	return result;
}

int main() {
	{
		GPMC::Configuration options = config(GPMC::CacheMode::BYPASS);
		BrsCounter counter(options);
		counter.init();
		if (!counter.prepare(kPositive) || !counter.singleCommitAndRollback(1) ||
				!counter.sharedChecks())
			return 1;
	}
	{
		GPMC::Configuration options = config(GPMC::CacheMode::RESIDUAL);
		BrsCounter counter(options);
		counter.init();
		if (!counter.prepare(kNegative) || !counter.singleCommitAndRollback(-1))
			return 2;
	}
	{
		GPMC::Configuration options = config(GPMC::CacheMode::BYPASS);
		BrsCounter counter(options);
		counter.init();
		if (!counter.prepare(kEquality) || !counter.equalityReasonAndRollback())
			return 3;
	}
	{
		GPMC::Configuration options = config(GPMC::CacheMode::BYPASS);
		BrsCounter counter(options);
		counter.init();
		if (!counter.prepare(kOpen) || !counter.unchanged(1)) return 4;
	}
	{
		GPMC::Configuration options = config(GPMC::CacheMode::LEGACY);
		BrsCounter counter(options);
		counter.init();
		if (!counter.prepare(kPositive) || !counter.legacyProposal(1)) return 5;
	}
	{
		GPMC::Configuration options = config(GPMC::CacheMode::BYPASS);
		BrsCounter counter(options);
		counter.init();
		if (!counter.prepare(kPositive) || !counter.brsCannotBeAblated(1)) return 6;
	}
	for (GPMC::CacheMode cache : {GPMC::CacheMode::BYPASS,
			GPMC::CacheMode::RESIDUAL, GPMC::CacheMode::LEGACY}) {
		GPMC::Configuration options = config(cache);
		BrsCounter counter(options);
		counter.init();
		if (!counter.prepare(kPositive)) return 7;
		if (cache == GPMC::CacheMode::LEGACY) {
			if (!counter.legacyProposal(1)) return 7;
		} else if (!counter.singleCommitAndRollback(1)) return 7;
		if (!counter.sharedChecks()) return 7;
	}
	{
		GPMC::Configuration options = config(GPMC::CacheMode::RESIDUAL);
		BrsCounter counter(options);
		counter.init();
		if (!counter.prepare(kEquality) || !counter.equalityReasonAndRollback() ||
				!counter.sharedChecks()) return 8;
	}
	for (bool stronger : {false, true}) {
		GPMC::Configuration options = config(GPMC::CacheMode::RESIDUAL);
		BrsCounter counter(options);
		counter.init();
		if (!counter.prepare(stronger ? kPositive : kOpen) ||
				!counter.overlayIsNotMother(stronger)) return 9;
	}
	{
		GPMC::Configuration options = config(GPMC::CacheMode::RESIDUAL);
		BrsCounter counter(options);
		counter.init();
		if (!counter.prepare("* #variable= 3 #constraint= 2\n"
				"+1 x1 +1 x2 >= 1 ;\n"
				"+1 x1 +1 ~x2 >= 1 ;\n") ||
				!counter.implicationStartsNewCheck()) return 10;
	}
	{
		GPMC::Configuration options = config(GPMC::CacheMode::RESIDUAL);
		BrsCounter counter(options);
		counter.init();
		if (!counter.prepare(kOpen) || !counter.siblingStartsNewCheck()) return 11;
	}
	const std::string disjoint = "* #variable= 5 #constraint= 2\n"
			"+1 x1 +1 x2 >= 1 ;\n+1 x3 +1 x4 >= 1 ;\n";
	{
		auto options = config(GPMC::CacheMode::RESIDUAL);
		BrsCounter counter(options); counter.init();
		if (!counter.prepare(disjoint) || !counter.incrementalChecks()) return 12;
	}
	{
		auto options = config(GPMC::CacheMode::RESIDUAL);
		BrsCounter counter(options); counter.init();
		if (!counter.prepare(kOpen) || !counter.rewriteWakesCheck()) return 13;
	}
	{
		auto options = config(GPMC::CacheMode::RESIDUAL);
		BrsCounter counter(options); counter.init();
		if (!counter.prepare(disjoint) || !counter.pendingSatisfiedRows()) return 14;
	}
	return 0;
}
