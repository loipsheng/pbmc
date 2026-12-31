#include "core/Counter.h"

#include <gmpxx.h>
#include <sstream>
#include <string>
#include <vector>

class TestCounter final : public GPMC::PBcounter {
public:
	explicit TestCounter(GPMC::Configuration& config) : PBcounter(config) {}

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
		if (pbins.unsat) return false;
		pbins.computeVarCoeffScore(config.coef_tdscore, false);
		setNbVars(pbins.vars, true);
		copyPBInsPhase();
		if (!addRows()) return false;
		import();
		cmpmgr.init(nVars(), constraints, ca, rows_);
		validateRows(true);
		return true;
	}

	bool failedLiteralAndRollback() {
		decide(-1);
		if (runPropagationWithoutLearnt(true)) return false;
		if (!rs::isTrue(Level, 2) || !rs::isTrue(Level, 3)) return false;
		garbage_collect();
		validateRows(true);

		const std::vector<rs::Lit> trail_before = trail;
		const std::vector<int> limits_before = trail_lim;
		const std::vector<rs::CRef> reasons_before = Reason;
		const std::vector<rs::Lit> phase_before = phase;
		const uint32_t allocator_before = ca.at;
		const std::uint64_t failed_before = simp_stats.bicp_failed;

		const auto result = simplifyNode();
		if (result.status != GPMC::SimpStatus::ROW_REMOVED || !result.solved ||
				qhead != static_cast<int>(trail.size())) return false;
		if (trail.size() != trail_before.size() + 1 || trail.back() != 4 ||
				trail_lim != limits_before ||
				Reason[2] != reasons_before[2] || Reason[3] != reasons_before[3] ||
				phase != phase_before || ca.at <= allocator_before)
			return false;
		if (simp_stats.bicp_failed <= failed_before ||
				simp_stats.bicp_probes == 0 || simp_stats.bicp_work == 0 ||
				simp_stats.bicp_implied != 1 || Reason[4] == rs::CRef_Undef ||
				ca[Reason[4]].getOrigin() != rs::Origin::LEARNED)
			return false;

		if (simp_stats.brs_removed_rows != 3) return false;
		return rs::isTrue(Level, 4) && Reason[4] != rs::CRef_Undef;
	}

	bool commonImplication() {
		const auto result = simplifyNode();
		return result.status == GPMC::SimpStatus::ROW_REMOVED &&
				qhead == static_cast<int>(trail.size()) &&
				rs::isTrue(Level, 2) && rs::isTrue(Level, 4) &&
				simp_stats.bicp_common >= 2 && simp_stats.bicp_implied == 2 &&
				simp_stats.bicp_calls == 2;
	}

	bool probeFixpoint() {
		const auto result = simplifyNode();
		// Each pair exposes the next one. The last open row requires a
		// final, unproductive scan which must preserve the earlier removals.
		return result.status == GPMC::SimpStatus::ROW_REMOVED && !result.solved &&
				qhead == static_cast<int>(trail.size()) && trail.size() == 3 &&
				rs::isTrue(Level, 2) && rs::isTrue(Level, 4) && rs::isTrue(Level, 6) &&
				simp_stats.bicp_calls == 4 && simp_stats.bicp_implied == 3 &&
				simp_stats.brs_removed_rows == 6;
	}

	bool reportsNativeConflict() {
		if (runPropagationWithoutLearnt(true) || !trail.empty()) return false;
		rs::CeSuper conflict;
		const auto result = simplifyNode(conflict);
		return result.status == GPMC::SimpStatus::CONFLICT && conflict &&
				simp_stats.bicp_unsat == 1 && simp_stats.conflicts == 0;
	}

	bool equalityDirections() {
		if (groups_.size() != 1 || rows_.size() < 2) return false;
		// Undo leaves a nonempty historical reason for an unassigned variable.
		// Repeated speculative writes must preserve it, even across GC.
		decide(1);
		if (runPropagationWithoutLearnt(true) || Reason[2] == rs::CRef_Undef) return false;
		backjumpTo(0);
		garbage_collect();
		if (Pos[2] != rs::INF || Reason[2] == rs::CRef_Undef) return false;
		const std::vector<rs::Lit> trail_before = trail;
		const std::vector<rs::CRef> reasons_before = Reason;
		const std::vector<rs::Lit> phase_before = phase;
		const auto* original = Reason.data();
		if (simplifyNode().status != GPMC::SimpStatus::UNCHANGED) return false;
		const auto* scratch = bicp_reasons_.data();
		if (simplifyNode().status != GPMC::SimpStatus::UNCHANGED) return false;
		return original == Reason.data() && scratch == bicp_reasons_.data() && scratch != original &&
				std::all_of(bicp_reasons_.begin(), bicp_reasons_.end(),
						[](rs::CRef ref) { return ref == rs::CRef_Undef; }) &&
				trail == trail_before && Reason == reasons_before &&
				phase == phase_before && simp_stats.bicp_probes > 0 &&
				validGroup(groups_.front(), rows_);
	}

	bool scanAll() {
		const auto saved_trail = trail;
		const auto saved_reasons = Reason;
		const auto saved_phase = phase;
		const auto saved_activity = activity;
		for (unsigned round = 1; round <= 3; ++round) {
			const auto before = simp_stats.bicp_probes;
			if (simplifyNode().status != GPMC::SimpStatus::UNCHANGED ||
					simp_stats.bicp_candidates != 40 * round ||
					// This positive clause has no watches for positive decisions.
					simp_stats.bicp_probes <= before || simp_stats.bicp_probes > before + 40 ||
					simp_stats.bicp_complete != simp_stats.bicp_probes ||
					trail != saved_trail || Reason != saved_reasons ||
					phase != saved_phase || activity != saved_activity)
				return false;
		}
		return true;
	}
};

GPMC::Configuration bicpConfig() {
	GPMC::Configuration config;
	config.cntr.ablation.insert(GPMC::SimpRule::CSGCD);
	config.cntr.ablation.insert(GPMC::SimpRule::CARD);
	config.cntr.ablation.insert(GPMC::SimpRule::SC);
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
		GPMC::Configuration config = bicpConfig();
		TestCounter counter(config);
		counter.init();
		const std::string formula =
				"* #variable= 5 #constraint= 3\n"
				"+2 x1 +2 x2 +1 x3 >= 3 ;\n"
				"+1 x4 +1 x5 >= 1 ;\n"
				"+1 x4 +1 ~x5 >= 1 ;\n";
		if (!counter.prepare(formula, true) || !counter.failedLiteralAndRollback())
			return 1;
	}
	{
		GPMC::Configuration config = bicpConfig();
		TestCounter counter(config);
		counter.init();
		const std::string formula =
				"* #variable= 4 #constraint= 3\n"
				"+1 x1 +1 x2 >= 1 ;\n"
				"+1 ~x1 +1 x2 +1 x3 >= 2 ;\n"
				"+1 ~x2 +1 x4 >= 1 ;\n";
		if (!counter.prepare(formula) || !counter.commonImplication()) return 2;
	}
	{
		GPMC::Configuration config = bicpConfig();
		TestCounter counter(config);
		counter.init();
		const std::string formula =
				"* #variable= 7 #constraint= 7\n"
				"x1 x2 >= 1 ;\n~x1 x2 >= 1 ;\n"
				"~x2 x3 x4 >= 1 ;\n~x2 ~x3 x4 >= 1 ;\n"
				"~x4 x5 x6 >= 1 ;\n~x4 ~x5 x6 >= 1 ;\n"
				"x1 x7 >= 1 ;\n";
		if (!counter.prepare(formula) || !counter.probeFixpoint()) return 6;
	}
	{
		GPMC::Configuration config = bicpConfig();
		TestCounter counter(config);
		counter.init();
		const std::string formula =
				"* #variable= 3 #constraint= 4\n"
				"+1 x1 +1 x2 >= 1 ;\n"
				"+1 x1 +1 ~x2 >= 1 ;\n"
				"+1 ~x1 +1 x3 >= 1 ;\n"
				"+1 ~x1 +1 ~x3 >= 1 ;\n";
		if (!counter.prepare(formula) || !counter.reportsNativeConflict()) return 5;
	}
	{
		GPMC::Configuration config = bicpConfig();
		TestCounter counter(config);
		counter.init();
		const std::string formula =
				"* #variable= 3 #constraint= 2\n"
				"+1 x1 +1 x2 = 1 ;\n"
				"+1 x2 +1 x3 >= 1 ;\n";
		if (!counter.prepare(formula) || !counter.equalityDirections()) return 3;
	}
	{
		GPMC::Configuration config = bicpConfig();
		TestCounter counter(config);
		counter.init();
		std::ostringstream formula;
		formula << "* #variable= 40 #constraint= 1\n";
		for (int variable = 1; variable <= 40; ++variable)
			formula << "+1 x" << variable << ' ';
		formula << ">= 1 ;\n";
		if (!counter.prepare(formula.str()) || !counter.scanAll()) return 4;
	}
	return 0;
}
