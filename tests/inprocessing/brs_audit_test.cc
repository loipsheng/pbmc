#include "core/Counter.h"

#include <gmpxx.h>
#include <sstream>
#include <stdexcept>
#include <string>

class BrsAuditCounter final : public GPMC::PBcounter {
public:
	explicit BrsAuditCounter(GPMC::Configuration& config) : PBcounter(config) {}

	bool prepare(const std::string& formula, bool move_on_gc = false) {
		if (move_on_gc) {
			const uint32_t padding = static_cast<uint32_t>(
					rs::ConstraintAllocator::alignedWordSize(17));
			ca.capacity(padding);
			ca.at = padding;
		}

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
		cmpmgr.init(nVars(), constraints, ca, rows_);
		validateRows(true);
		return true;
	}

	bool nativeReasonAndGC() {
		// Legacy BRS observes satisfaction without publishing row removals.
		if (!cmpmgr.cache().legacy()) return false;
		if (rows_.size() != 1) return false;
		decide(-1);
		if (runPropagationWithoutLearnt(true)) return false;
		if (!rs::isTrue(Level, 2) || !rs::isTrue(Level, 3)) return false;
		const rs::CRef reason2 = Reason[2];
		const rs::CRef reason3 = Reason[3];
		if (reason2 == rs::CRef_Undef || reason2 != reason3) return false;
		const rs::ID reason_id = ca[reason2].id;
		const size_t trail_size = trail.size();

		if (simplifyNode().status != GPMC::SimpStatus::UNCHANGED) return false;
		if (trail.size() != trail_size || Reason[2] != reason2 || Reason[3] != reason3)
			return false;
		if (simp_stats.brs_calls != 1 || simp_stats.brs_rows != 1 ||
				simp_stats.brs_open != 0 || simp_stats.brs_satisfied != 1)
			return false;

		garbage_collect();
		validateRows(true);
		if (Reason[2] == reason2 || Reason[2] != Reason[3]) return false;
		if (ca[Reason[2]].id != reason_id) return false;
		if (simplifyNode().status != GPMC::SimpStatus::UNCHANGED) return false;
		return simp_stats.brs_calls == 2 && simp_stats.brs_rows == 1 &&
				simp_stats.brs_satisfied == 1; // GC does not change satisfaction
	}

	bool detectsMissedPropagation() {
		decide(-1);
		qhead = trail.size(); // Deliberately simulate a broken native propagation call.
		try {
			GPMC::Simplifier::auditPropagation(*this);
		} catch (const std::logic_error& error) {
			return std::string(error.what()) ==
					"BRS found an implication missed by native propagation";
		}
		return false;
	}

	bool automaticAuditPolicy() {
		decide(-1);
		qhead = trail.size(); // Deliberately omit native propagation.
#ifdef NDEBUG
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.brs_calls == 1 && simp_stats.brs_open == 1;
#else
		try {
			(void)simplifyNode();
		} catch (const std::logic_error& error) {
			return std::string(error.what()) ==
					"BRS found an implication missed by native propagation";
		}
		return false;
#endif
	}

	bool auditDoesNotPublish() {
		decide(1); // Satisfy the first row, but deliberately skip UP in the second.
		qhead = trail.size();
		try {
			GPMC::Simplifier::auditPropagation(*this);
		} catch (const std::logic_error& error) {
			return std::string(error.what()) ==
					"BRS found an implication missed by native propagation" &&
					simp_stats.brs_calls == 0 && simp_stats.brs_rows == 0 &&
					simp_stats.brs_commits == 0 && simp_rows_.size() == 0;
		}
		return false;
	}

	bool brsCannotBeAblated() {
		decide(-1);
		if (runPropagationWithoutLearnt(true)) return false;
		if (simplifyNode().status != GPMC::SimpStatus::ROW_REMOVED) return false;
		return simp_stats.calls == 1 && simp_stats.brs_calls == 1 &&
				simp_stats.brs_removed_rows == 1 && rs::isTrue(Level, 2) &&
				rs::isTrue(Level, 3);
	}

	bool keepsFormulaDuringCleanup() {
		if (rows_.size() != 1 || rows_.front().state != RowState::ATTACHED)
			return false;
		const rs::ID row_id = rows_.front().solver_id;
		if (addUnitConstraint(1, rs::Origin::FORMULA).second == rs::ID_Unsat)
			return false;
		const rs::CRef before = solverRef(rows_.front().version);
		if (!ca[before].isSatisfiedAtRoot(Level)) return false;
		reduceDB(true);
		validateRows(true);
		return ca[solverRef(rows_.front().version)].id == row_id;
	}
};

constexpr const char* kPropagationFormula =
		"* #variable= 3 #constraint= 1\n"
		"+2 x1 +2 x2 +1 x3 >= 3 ;\n";

constexpr const char* kCleanupFormula =
		"* #variable= 2 #constraint= 1\n"
		"+1 x1 +1 x2 >= 1 ;\n";

int main() {
	{
		GPMC::Configuration config;
		config.cm.cacheMode = GPMC::CacheMode::LEGACY;
		config.cntr.ablation.insert(GPMC::SimpRule::BICP);
		config.cntr.ablation.insert(GPMC::SimpRule::CSGCD);
		config.cntr.ablation.insert(GPMC::SimpRule::CARD);
		config.cntr.ablation.insert(GPMC::SimpRule::SC);
		config.cntr.ablation.insert(GPMC::SimpRule::RPR);
		config.cntr.ablation.insert(GPMC::SimpRule::RSR);
		config.cntr.ablation.insert(GPMC::SimpRule::RUP);
		config.cntr.ablation.insert(GPMC::SimpRule::SBLP);
		config.cntr.ablation.insert(GPMC::SimpRule::SCLP);
		config.cntr.ablation.insert(GPMC::SimpRule::RIRLP);
		BrsAuditCounter counter(config);
		counter.init();
		if (!counter.prepare(kPropagationFormula, true) || !counter.nativeReasonAndGC())
			return 1;
	}
	{
		GPMC::Configuration config;
		config.cntr.ablation.insert(GPMC::SimpRule::BICP);
		config.cntr.ablation.insert(GPMC::SimpRule::CSGCD);
		config.cntr.ablation.insert(GPMC::SimpRule::CARD);
		config.cntr.ablation.insert(GPMC::SimpRule::SC);
		config.cntr.ablation.insert(GPMC::SimpRule::RPR);
		config.cntr.ablation.insert(GPMC::SimpRule::RSR);
		config.cntr.ablation.insert(GPMC::SimpRule::RUP);
		config.cntr.ablation.insert(GPMC::SimpRule::SBLP);
		config.cntr.ablation.insert(GPMC::SimpRule::SCLP);
		config.cntr.ablation.insert(GPMC::SimpRule::RIRLP);
		BrsAuditCounter counter(config);
		counter.init();
		if (!counter.prepare(kPropagationFormula) || !counter.detectsMissedPropagation())
			return 2;
	}
	{
		GPMC::Configuration config;
		config.cntr.ablation.insert(GPMC::SimpRule::BICP);
		config.cntr.ablation.insert(GPMC::SimpRule::CSGCD);
		config.cntr.ablation.insert(GPMC::SimpRule::CARD);
		config.cntr.ablation.insert(GPMC::SimpRule::SC);
		config.cntr.ablation.insert(GPMC::SimpRule::RPR);
		config.cntr.ablation.insert(GPMC::SimpRule::RSR);
		config.cntr.ablation.insert(GPMC::SimpRule::RUP);
		config.cntr.ablation.insert(GPMC::SimpRule::SBLP);
		config.cntr.ablation.insert(GPMC::SimpRule::SCLP);
		config.cntr.ablation.insert(GPMC::SimpRule::RIRLP);
		BrsAuditCounter counter(config);
		counter.init();
		if (!counter.prepare(kPropagationFormula) || !counter.brsCannotBeAblated())
			return 3;
	}
	{
		GPMC::Configuration config;
		config.cntr.ablation.insert(GPMC::SimpRule::BICP);
		config.cntr.ablation.insert(GPMC::SimpRule::CSGCD);
		config.cntr.ablation.insert(GPMC::SimpRule::CARD);
		config.cntr.ablation.insert(GPMC::SimpRule::SC);
		config.cntr.ablation.insert(GPMC::SimpRule::RPR);
		config.cntr.ablation.insert(GPMC::SimpRule::RSR);
		config.cntr.ablation.insert(GPMC::SimpRule::RUP);
		config.cntr.ablation.insert(GPMC::SimpRule::SBLP);
		config.cntr.ablation.insert(GPMC::SimpRule::SCLP);
		config.cntr.ablation.insert(GPMC::SimpRule::RIRLP);
		BrsAuditCounter counter(config);
		counter.init();
		if (!counter.prepare(kCleanupFormula) || !counter.keepsFormulaDuringCleanup())
			return 4;
	}
	{
		GPMC::Configuration config;
		config.cm.cacheMode = GPMC::CacheMode::RESIDUAL;
		for (int id = 1; id <= 10; ++id)
			config.cntr.ablation.insert(static_cast<GPMC::SimpRule>(id));
		BrsAuditCounter counter(config);
		counter.init();
		if (!counter.prepare("* #variable= 3 #constraint= 2\n"
				"+1 x1 +1 x2 >= 1 ;\n"
				"+1 ~x1 +1 x3 >= 1 ;\n") || !counter.auditDoesNotPublish())
			return 5;
	}
	{
		GPMC::Configuration config;
		config.cm.cacheMode = GPMC::CacheMode::RESIDUAL;
		for (int id = 1; id <= 10; ++id)
			config.cntr.ablation.insert(static_cast<GPMC::SimpRule>(id));
		BrsAuditCounter counter(config);
		counter.init();
		if (!counter.prepare(kPropagationFormula) || !counter.automaticAuditPolicy()) return 6;
	}
	return 0;
}
