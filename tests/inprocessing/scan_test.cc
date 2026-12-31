#include "core/Counter.h"

#include <gmpxx.h>
#include <iostream>
#include <sstream>
#include <stdexcept>

class ScanCounter final : public GPMC::PBcounter {
public:
	explicit ScanCounter(GPMC::Configuration& options) : PBcounter(options) {}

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
		return !runPropagationWithoutLearnt(true);
	}

	bool scPairs() {
		simp_stats.sc_work = 200000;
		if (!(simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.sc_pairs == 65 * 64 && simp_stats.sc_work > 200000 &&
				simp_stats.sc_commits == 0)) return false;
		const auto lambdas = simp_stats.sc_lambdas;
		const auto occurrences = simp_stats.sc_occurrences;
		if (simplifyNode().status != GPMC::SimpStatus::UNCHANGED ||
				simp_stats.sc_pairs != 65 * 64 || simp_stats.sc_lambdas != lambdas ||
				simp_stats.sc_occurrences != occurrences) return false;
		PBconstraint scaled = rows_[10].content;
		for (Int& coefficient : scaled.coeffs) coefficient *= 2;
		scaled.rhs *= 2;
		if (!simp_rows_.set(rows_[10], scaled, true, decisionLevel()) ||
				simplifyNode().status != GPMC::SimpStatus::UNCHANGED ||
				simp_stats.sc_pairs != 65 * 64 + 64) return false;
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.sc_pairs == 65 * 64 + 64;
	}

	bool noReducibleTargets() {
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.sc_calls == 1 && simp_stats.sc_occurrences == 0 &&
				simp_stats.sc_pairs == 0 && simp_stats.sc_lambdas == 0;
	}

	bool rsrPairs() {
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.rsr_pairs == 4950 && simp_stats.rsr_checks == 9900 &&
				simp_stats.rsr_commits == 0;
	}

	bool scRatios() {
		return simplifyNode().status == GPMC::SimpStatus::ROW_CHANGED &&
				simp_stats.sc_calls == 1 && simp_stats.sc_pairs == 2 && simp_stats.sc_lambdas == 60 &&
				simp_stats.sc_commits == 2;
	}

	bool visits() {
		if (simplifyNode().status != GPMC::SimpStatus::UNCHANGED || simp_stats.nodes != 1)
			return false;
		decide(1);
		if (runPropagationWithoutLearnt(true)) return false;
		simplifyNode();
		if (simp_stats.nodes != 2) return false;
		backjumpTo(0);
		simplifyNode();
		return simp_stats.nodes == 3;
	}
};

std::string star(int rows) {
	std::ostringstream out;
	out << "* #variable= " << rows + 1 << " #constraint= " << rows << '\n';
	for (int variable = 2; variable <= rows + 1; ++variable)
		out << "+1 x1 +1 x" << variable << " >= 1 ;\n";
	return out.str();
}

int main() {
	GPMC::Component first(0, 0), second(0, 0);
	GPMC::SimpNode node;
	// Compare the exact decision prefix, ignoring intervening implications.
	if (!node.begin(&first, {1, 2, -3}, {0, 2}) || node.begin(&first, {1, -3}, {0, 1}) ||
			!node.begin(&second, {1, -3}, {0, 1}) || !node.begin(&second, {-1, -3}, {0, 1}))
		return 1;
	node.clear();
	if (!node.begin(&second, {-1, -3}, {0, 1})) return 2;
	for (auto rule : {GPMC::SimpRule::SC, GPMC::SimpRule::RSR}) {
		GPMC::Configuration options;
		options.cm.cacheMaxCells = 0;
		// The reference RSR scan must still cover every pair without the bitset.
		if (rule == GPMC::SimpRule::RSR) options.cntr.indexed_redundancy = false;
		for (int id = 1; id <= 10; ++id)
			if (id != static_cast<int>(rule))
				options.cntr.ablation.insert(static_cast<GPMC::SimpRule>(id));
		ScanCounter counter(options);
		counter.init();
		if (!counter.prepare(star(rule == GPMC::SimpRule::SC ? 65 : 100))) return 3;
		if (rule == GPMC::SimpRule::SC) {
			if (!counter.noReducibleTargets() || !counter.visits()) return 4;
			// Keep the full sweep and single-target invalidation checks on
			// weighted rows for which all directed pairs pass the slack bound.
			ScanCounter weighted(options);
			weighted.init();
			std::string input = "* #variable= 3 #constraint= 65\n";
			for (int i = 0; i < 65; ++i) input += "+2 x1 +1 x2 +1 x3 >= 2 ;\n";
			if (!weighted.prepare(input) || !weighted.scPairs()) return 7;
		} else if (!counter.rsrPairs()) return 5;
	}
	{
		GPMC::Configuration options;
		options.cm.cacheMaxCells = 0;
		for (int id = 1; id <= 10; ++id)
			if (id != static_cast<int>(GPMC::SimpRule::SC))
				options.cntr.ablation.insert(static_cast<GPMC::SimpRule>(id));
		ScanCounter counter(options);
		counter.init();
		if (!counter.prepare("* #variable= 6 #constraint= 2\n"
				"+1 x1 +2 x2 +3 x3 +4 x4 +5 x5 +6 x6 >= 6 ;\n"
				"+6 x1 +5 x2 +4 x3 +3 x4 +2 x5 +1 x6 >= 6 ;\n") ||
				!counter.scRatios()) return 6;
	}
	std::cout << "All SC helpers/pairs, RSR pairs and visit statistics passed\n";
	return 0;
}
