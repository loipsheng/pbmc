#include "core/Counter.h"

#include <gmpxx.h>
#include <sstream>
#include <string>
#include <vector>

class RprCounter final : public GPMC::PBcounter {
public:
	explicit RprCounter(GPMC::Configuration& config) : PBcounter(config) {}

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
		return !runPropagationWithoutLearnt(true);
	}

	GPMC::ReferenceKey key() {
		syncAssign();
		return cmpmgr.referenceKey(cmpmgr.topComponent(), assigns);
	}

	bool active(RowVersionID version) const {
		const GPMC::SimpRow* row = simp_rows_.find(version);
		return row == nullptr || row->active;
	}

	bool exactChain() {
		if (rows_.size() != 3) return false;
		std::vector<rs::CRef> refs;
		std::vector<rs::ID> ids;
		for (const RowInfo& row : rows_) {
			refs.push_back(solverRef(row.version));
			ids.push_back(ca[refs.back()].id);
		}
		const std::vector<rs::CRef> reasons = Reason;
		const uint32_t allocator = ca.at;
		if (simplifyNode().status != GPMC::SimpStatus::ROW_REMOVED ||
				simplifyNode().status != GPMC::SimpStatus::ROW_REMOVED ||
				simplifyNode().status != GPMC::SimpStatus::UNCHANGED)
			return false;
		if (simp_stats.rpr_calls != 3 || simp_stats.rpr_proposals != 2 ||
				simp_stats.rpr_revalidations != 2 ||
				simp_stats.rpr_removed_rows != 2 || simp_stats.rpr_commits != 2)
			return false;
		int active_rows = 0;
		for (const RowInfo& row : rows_) active_rows += active(row.version);
		if (active_rows != 1 || Reason != reasons || ca.at != allocator)
			return false;
		for (size_t i = 0; i < rows_.size(); ++i)
			if (solverRef(rows_[i].version) != refs[i] || ca[refs[i]].id != ids[i])
				return false;
		return true;
	}

	bool differentCoefficients() {
		return rows_.size() == 2 &&
				simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.rpr_rows == 2 && simp_stats.rpr_pairs == 0 &&
				simp_stats.rpr_proposals == 0 && simp_rows_.size() == 0;
	}

	bool singleRemoval() {
		if (rows_.size() != 2 ||
				simplifyNode().status != GPMC::SimpStatus::ROW_REMOVED ||
				simplifyNode().status != GPMC::SimpStatus::UNCHANGED)
			return false;
		return !active(rows_[0].version) && active(rows_[1].version) &&
				simp_stats.rpr_proposals == 1 &&
				simp_stats.rpr_revalidations == 1 &&
				simp_stats.rpr_removed_rows == 1 && simp_stats.rpr_commits == 1;
	}

	bool scopedRollback() {
		if (rows_.size() != 2 ||
				simplifyNode().status != GPMC::SimpStatus::UNCHANGED)
			return false;
		const GPMC::ReferenceKey root = key();
		decide(-1);
		if (runPropagationWithoutLearnt(true)) return false;
		const GPMC::ReferenceKey before = key();
		const std::vector<rs::CRef> reasons = Reason;
		const uint32_t allocator = ca.at;
		if (simplifyNode().status != GPMC::SimpStatus::ROW_REMOVED) return false;
		const GPMC::ReferenceKey after = key();
		const RowVersionID target = rows_[1].version;
		const rs::CRef attached = solverRef(target);
		const rs::ID id = ca[attached].id;
		const GPMC::SimpRow* removed = simp_rows_.find(target);
		if (removed == nullptr || removed->active ||
				removed->level != decisionLevel() || before == after ||
				Reason != reasons || ca.at != allocator)
			return false;
		backjumpTo(0);
		return simp_rows_.find(target) == nullptr && key() == root &&
				solverRef(target) == attached && ca[attached].id == id;
	}

	bool liveReasonRollback() {
		if (rows_.size() != 2) return false;
		const RowVersionID target = rows_[0].version;
		const rs::CRef attached = solverRef(target);
		const rs::ID id = ca[attached].id;
		decide(-1);
		if (runPropagationWithoutLearnt(true) || !rs::isTrue(Level, 2) ||
				Reason[2] != attached)
			return false;
		const std::vector<rs::CRef> reasons = Reason;
		const uint32_t allocator = ca.at;
		if (simplifyNode().status != GPMC::SimpStatus::ROW_REMOVED) return false;
		const GPMC::SimpRow* removed = simp_rows_.find(target);
		if (removed == nullptr || removed->active || Reason != reasons ||
				Reason[2] != attached || ca.at != allocator || ca[attached].id != id)
			return false;
		backjumpTo(0);
		return simp_rows_.find(target) == nullptr && solverRef(target) == attached &&
				ca[attached].id == id;
	}

	bool overlayHelperBlocked() {
		if (rows_.size() != 2) return false;
		const RowInfo& helper = rows_[1];
		const PBconstraint content = contentOf(
				ca[solverRef(helper.version)], helper.source);
		if (!simp_rows_.set(helper, content, true, decisionLevel())) return false;
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.rpr_proposals == 0 && simp_stats.rpr_commits == 0 &&
				simp_rows_.find(rows_[0].version) == nullptr;
	}

	bool parallelOverlayScan(bool safe_last) {
		// A long parallel bucket with no usable helper used to compare all
		// preceding rows before either stopping or finding the final helper.
		if (rows_.size() != 128) return false;
		for (size_t i = 0; i < rows_.size() - unsigned(safe_last); ++i)
			if (!simp_rows_.set(rows_[i], rows_[i].content, true, decisionLevel()))
				return false;
		const auto before = models();
		const auto result = simplifyNode();
		return result.status == (safe_last ? GPMC::SimpStatus::ROW_REMOVED :
				GPMC::SimpStatus::UNCHANGED) && models() == before &&
				simp_stats.rpr_rows == rows_.size() &&
				simp_stats.rpr_pairs == unsigned(safe_last) &&
				simp_stats.rpr_commits == unsigned(safe_last);
	}

	bool equalityGroups() {
		if (groups_.size() != 2 || rows_.size() != 4) return false;
		if (simplifyNode().status != GPMC::SimpStatus::ROW_REMOVED ||
				simplifyNode().status != GPMC::SimpStatus::ROW_REMOVED ||
				simplifyNode().status != GPMC::SimpStatus::UNCHANGED)
			return false;
		const EqGroup& keep = groups_[0];
		const EqGroup& drop = groups_[1];
		const GPMC::SimpRow* lower = simp_rows_.find(drop.lower);
		const GPMC::SimpRow* upper = simp_rows_.find(drop.upper);
		return simp_rows_.find(keep.lower) == nullptr &&
				simp_rows_.find(keep.upper) == nullptr && lower != nullptr &&
				upper != nullptr && !lower->active && !upper->active &&
				lower->transaction != 0 &&
				lower->transaction == upper->transaction &&
				simp_stats.rpr_equality_rows >= 4 &&
				simp_stats.rpr_removed_rows == 2 && simp_stats.rpr_commits == 2;
	}

	bool legacyProposal() {
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.rpr_calls == 1 && simp_stats.rpr_proposals == 1 &&
				simp_stats.rpr_revalidations == 0 &&
				simp_stats.rpr_commits == 0 && simp_rows_.size() == 0;
	}

	bool ablationSkipsRpr() {
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.rpr_calls == 0 && simp_rows_.size() == 0;
	}

	std::vector<unsigned> models() const {
		std::vector<unsigned> result;
		for (unsigned mask = 0; mask < (1u << nVars()); ++mask) {
			auto value = [&](rs::Lit literal) {
				const bool bit = (mask >> (rs::toVar(literal) - 1)) & 1;
				return literal > 0 ? bit : !bit;
			};
			bool model = true;
			for (rs::Lit literal : trail) model &= value(literal);
			for (const auto& info : rows_) {
				const auto* overlay = simp_rows_.find(info.version);
				if (overlay != nullptr && !overlay->active) continue;
				const auto& row = overlay == nullptr ? info.content : overlay->content;
				rs::BigVal lhs = 0;
				for (size_t i = 0; i < row.lits.size(); ++i)
					if (value(row.lits[i])) lhs += row.coeffs[i];
				model &= lhs >= row.rhs;
			}
			if (model) result.push_back(mask);
		}
		return result;
	}

	bool opposite(bool conflict, bool overlays = false, bool inactive = false) {
		if (overlays) {
			for (const auto& info : rows_) {
				PBconstraint scaled = info.content;
				for (Int& coefficient : scaled.coeffs) coefficient *= 2;
				scaled.rhs = 2 * scaled.rhs - 1; // 2*L >= 2*d-1 iff L >= d
				if (!simp_rows_.set(info, scaled, true, decisionLevel())) return false;
			}
		}
		if (inactive && !simp_rows_.set(rows_[0], rows_[0].content, false,
				decisionLevel())) return false;
		const auto before = models();
		const auto reasons = Reason;
		const auto assigned = trail;
		const auto allocator = ca.at;
		const auto revision = simp_rows_.nextRevision();
		const auto baseline_removed = simp_stats.brs_removed_rows;
		const auto conflicts = simp_stats.rpr_conflicts;
		const auto all_conflicts = simp_stats.conflicts;
		const auto result = simplifyNode();
		return result.status == (conflict ? GPMC::SimpStatus::CONFLICT :
				(simp_stats.brs_removed_rows > baseline_removed ? GPMC::SimpStatus::ROW_REMOVED :
				 GPMC::SimpStatus::UNCHANGED)) &&
				simp_stats.rpr_conflicts == conflicts + unsigned(conflict) &&
				simp_stats.conflicts == all_conflicts + unsigned(conflict) &&
				(conflict ? before.empty() && simp_stats.rpr_opposite_pairs > 0 : !before.empty()) &&
				models() == before && Reason == reasons && trail == assigned &&
				ca.at == allocator && simp_rows_.nextRevision() ==
					revision + simp_stats.brs_removed_rows - baseline_removed;
	}

	bool scopedConflict() {
		if (simplifyNode().status != GPMC::SimpStatus::UNCHANGED) return false;
		const auto root = key();
		decide(1);
		if (runPropagationWithoutLearnt(true) || Reason[7] == rs::CRef_Undef) return false;
		const auto reason = Reason[7];
		const auto id = ca[reason].id;
		if (!opposite(true) || simp_stats.rpr_commits != 0) return false;
		backjumpTo(0);
		if (key() != root || ca[reason].id != id) return false;
		decide(-1);
		return !runPropagationWithoutLearnt(true) && opposite(false) &&
				simp_stats.rpr_conflicts == 1;
	}

	bool subsetSumHole() {
		return models().empty() && simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.rpr_opposite_pairs > 0 && simp_stats.rpr_conflicts == 0 &&
				simp_stats.rpr_commits == 0 && simp_rows_.size() == 0;
	}
};

constexpr const char* kChain =
		"* #variable= 4 #constraint= 3\n"
		"+1 x1 +1 x2 +1 x3 +1 x4 >= 1 ;\n"
		"+1 x1 +1 x2 +1 x3 +1 x4 >= 2 ;\n"
		"+1 x1 +1 x2 +1 x3 +1 x4 >= 3 ;\n";
constexpr const char* kProportionalNegative =
		"* #variable= 5 #constraint= 2\n"
		"+2 ~x1 +2 x2 +2 ~x3 +2 x4 +2 x5 >= 5 ;\n"
		"+3 x5 +3 x4 +3 ~x3 +3 x2 +3 ~x1 >= 10 ;\n";
constexpr const char* kDifferentCoefficients =
		"* #variable= 4 #constraint= 2\n"
		"+2 x1 +1 x2 +1 x3 +1 x4 >= 2 ;\n"
		"+1 x1 +2 x2 +1 x3 +1 x4 >= 2 ;\n";
constexpr const char* kScoped =
		"* #variable= 3 #constraint= 2\n"
		"+1 x1 +1 x2 +1 x3 >= 1 ;\n"
		"+1 x2 +1 x3 >= 1 ;\n";
constexpr const char* kLiveReason =
		"* #variable= 6 #constraint= 2\n"
		"+2 x1 +3 x2 +1 x3 +1 x4 +1 x5 +1 x6 >= 5 ;\n"
		"+2 x1 +3 x2 +1 x3 +1 x4 +1 x5 +1 x6 >= 6 ;\n";
constexpr const char* kOverlayHelper =
		"* #variable= 4 #constraint= 2\n"
		"+1 x1 +1 x2 +1 x3 +1 x4 >= 1 ;\n"
		"+1 x1 +1 x2 +1 x3 +1 x4 >= 2 ;\n";
constexpr const char* kEquality =
		"* #variable= 4 #constraint= 2\n"
		"+1 x1 +1 x2 +1 x3 +1 x4 = 2 ;\n"
		"+1 x1 +1 x2 +1 x3 +1 x4 = 2 ;\n";

GPMC::Configuration config(GPMC::CacheMode cache, bool disable_rpr = false) {
	GPMC::Configuration result;
	result.cm.cacheMode = cache;
	result.cntr.ablation.insert(GPMC::SimpRule::BICP);
	result.cntr.ablation.insert(GPMC::SimpRule::CSGCD);
	result.cntr.ablation.insert(GPMC::SimpRule::SC);
	result.cntr.ablation.insert(GPMC::SimpRule::CARD);
	if (disable_rpr) result.cntr.ablation.insert(GPMC::SimpRule::RPR);
	result.cntr.ablation.insert(GPMC::SimpRule::RSR);
	result.cntr.ablation.insert(GPMC::SimpRule::RUP);
	result.cntr.ablation.insert(GPMC::SimpRule::SBLP);
	result.cntr.ablation.insert(GPMC::SimpRule::SCLP);
	result.cntr.ablation.insert(GPMC::SimpRule::RIRLP);
	return result;
}

int main() {
	for (bool safe_last : {false, true}) {
		GPMC::Configuration options = config(GPMC::CacheMode::RESIDUAL);
		RprCounter counter(options);
		counter.init();
		std::string formula = "* #variable= 4 #constraint= 128\n";
		for (int i = 0; i < 128; ++i)
			formula += "+1 x1 +1 x2 +1 x3 +1 x4 >= 2 ;\n";
		if (!counter.prepare(formula) || !counter.parallelOverlayScan(safe_last)) return 17;
	}
	{
		GPMC::Configuration options = config(GPMC::CacheMode::BYPASS);
		RprCounter counter(options);
		counter.init();
		if (!counter.prepare(kChain) || !counter.exactChain()) return 1;
	}
	{
		GPMC::Configuration options = config(GPMC::CacheMode::RESIDUAL);
		RprCounter counter(options);
		counter.init();
		if (!counter.prepare(kProportionalNegative) || !counter.singleRemoval())
			return 2;
	}
	{
		GPMC::Configuration options = config(GPMC::CacheMode::BYPASS);
		RprCounter counter(options);
		counter.init();
		if (!counter.prepare(kDifferentCoefficients) || !counter.differentCoefficients())
			return 3;
	}
	{
		GPMC::Configuration options = config(GPMC::CacheMode::RESIDUAL);
		RprCounter counter(options);
		counter.init();
		if (!counter.prepare(kScoped) || !counter.scopedRollback()) return 4;
	}
	{
		GPMC::Configuration options = config(GPMC::CacheMode::BYPASS);
		RprCounter counter(options);
		counter.init();
		if (!counter.prepare(kLiveReason) || !counter.liveReasonRollback()) return 5;
	}
	{
		GPMC::Configuration options = config(GPMC::CacheMode::BYPASS);
		RprCounter counter(options);
		counter.init();
		if (!counter.prepare(kOverlayHelper) || !counter.overlayHelperBlocked())
			return 6;
	}
	{
		GPMC::Configuration options = config(GPMC::CacheMode::BYPASS);
		RprCounter counter(options);
		counter.init();
		if (!counter.prepare(kEquality) || !counter.equalityGroups()) return 7;
	}
	{
		GPMC::Configuration options = config(GPMC::CacheMode::LEGACY);
		RprCounter counter(options);
		counter.init();
		if (!counter.prepare(kChain) || !counter.legacyProposal()) return 8;
	}
	{
		GPMC::Configuration options = config(GPMC::CacheMode::BYPASS, true);
		RprCounter counter(options);
		counter.init();
		if (!counter.prepare(kChain) || !counter.ablationSkipsRpr()) return 9;
	}
	const std::string lhs = "+1 ~x1 +1 x2 +1 ~x3 +1 x4 +1 x5";
	const std::string reverse = "+1 x1 +1 ~x2 +1 x3 +1 ~x4 +1 ~x5";
	for (auto cache : {GPMC::CacheMode::LEGACY, GPMC::CacheMode::BYPASS,
			GPMC::CacheMode::RESIDUAL}) {
		for (bool swapped : {false, true}) {
			GPMC::Configuration options = config(cache);
			RprCounter counter(options);
			counter.init();
			if (!counter.prepare("* #variable= 5 #constraint= 2\n" +
					(swapped ? reverse : lhs) + " >= 3 ;\n" +
					(swapped ? lhs : reverse) + " >= 3 ;\n") ||
					!counter.opposite(true)) return 10;
		}
		for (const std::string& formula : {
				"* #variable= 5 #constraint= 2\n" + lhs + " >= 2 ;\n" + reverse + " >= 2 ;\n",
				"* #variable= 5 #constraint= 1\n" + lhs + " = 3 ;\n"}) {
			GPMC::Configuration options = config(cache);
			RprCounter counter(options);
			counter.init();
			if (!counter.prepare(formula) || !counter.opposite(false)) return 11;
		}
		GPMC::Configuration options = config(cache);
		RprCounter counter(options);
		counter.init();
		if (!counter.prepare("* #variable= 5 #constraint= 1\n"
				"+2 ~x1 +2 x2 +2 ~x3 +2 x4 +2 x5 = 5 ;\n") ||
				!counter.opposite(true)) return 12;
	}
	for (bool inactive : {false, true}) {
		GPMC::Configuration options = config(GPMC::CacheMode::RESIDUAL);
		RprCounter counter(options);
		counter.init();
		if (!counter.prepare("* #variable= 5 #constraint= 2\n" + lhs +
				" >= 3 ;\n" + reverse + " >= 3 ;\n") ||
				!counter.opposite(!inactive, !inactive, inactive)) return 13;
	}
	{
		GPMC::Configuration options = config(GPMC::CacheMode::RESIDUAL);
		RprCounter counter(options);
		counter.init();
		if (!counter.prepare("* #variable= 7 #constraint= 3\n"
				"+3 ~x1 +1 x2 +1 x3 +1 x4 +1 x5 +1 x6 >= 3 ;\n"
				"+3 ~x1 +1 ~x2 +1 ~x3 +1 ~x4 +1 ~x5 +1 ~x6 >= 3 ;\n"
				"+1 x1 +1 x7 = 1 ;\n") || !counter.scopedConflict()) return 14;
	}
	{
		GPMC::Configuration options = config(GPMC::CacheMode::BYPASS);
		RprCounter counter(options);
		counter.init();
		if (!counter.prepare("* #variable= 4 #constraint= 2\n"
				"+4000000000000000000 x1 +3000000000000000000 ~x2 "
				"+2000000000000000000 x3 +999999999999999999 x4 >= 5000000000000000000 ;\n"
				"+4000000000000000000 ~x1 +3000000000000000000 x2 "
				"+2000000000000000000 ~x3 +999999999999999999 ~x4 >= 4999999999999999999 ;\n") ||
				!counter.opposite(false)) return 15;
	}
	{
		GPMC::Configuration options = config(GPMC::CacheMode::RESIDUAL);
		RprCounter counter(options);
		counter.init();
		if (!counter.prepare("* #variable= 5 #constraint= 1\n"
				"+4 x1 +4 ~x2 +4 x3 +7 x4 +7 ~x5 = 9 ;\n") ||
				!counter.subsetSumHole()) return 16;
	}
	return 0;
}
