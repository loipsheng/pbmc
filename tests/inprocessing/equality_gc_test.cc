#include "core/Counter.h"

#include <gmpxx.h>
#include <sstream>
#include <utility>
#include <vector>

class TestCounter final : public GPMC::PBcounter {
public:
	explicit TestCounter(GPMC::Configuration& config) : PBcounter(config) {}

	void reservePrefix() {
		const uint32_t padding = static_cast<uint32_t>(
				rs::ConstraintAllocator::alignedWordSize(17));
		ca.capacity(padding);
		ca.at = padding;
	}

	bool compactAndCheck() {
		if (groups_.size() != 1 || !validGroup(groups_.front(), rows_)) return false;
		std::vector<std::pair<RowVersionID, rs::CRef>> before;
		for (const RowInfo& row : rows_) {
			if (row.state == RowState::ATTACHED)
				before.emplace_back(row.version, solverRef(row.version));
		}
		if (before.size() != 2) return false;

		// A cached vector slot must survive changes in constraint ordering.
		std::swap(constraints.front(), constraints.back());
		for (const auto& old : before)
			if (solverRef(old.first) != old.second) return false;
		// Bind in reversed solver order. Add a root unit with no RowInfo,
		// just like the inferred assignments imported after the formula.
		if (addUnitConstraint(-3, rs::Origin::FORMULA).second == rs::ID_Unsat) return false;
		import();
		cmpmgr.init(nVars(), constraints, ca, rows_, &simp_rows_);
		validateRows(true);
		if (cmpmgr.rowCount() != 3 || cmpmgr.rowVersion(2) != NO_ROW_VERSION) return false;
		for (const auto& row : rows_)
			if (cmpmgr.rowBind(row.version).row != &row) return false;
		syncAssign();
		const auto key = cmpmgr.referenceKey(cmpmgr.topComponent(), assigns);
		std::swap(constraints.front(), constraints[1]);
		garbage_collect();
		validateRows(true);
		if (cmpmgr.referenceKey(cmpmgr.topComponent(), assigns) != key) return false;
		bool moved = false;
		for (const auto& old : before) {
			const rs::CRef current = solverRef(old.first);
			if (current != old.second) moved = true;
		}
		return moved;
	}
};

int main() {
	GPMC::Configuration config;
	TestCounter counter(config);
	counter.init();
	counter.reservePrefix();

	std::istringstream input(
			"* #variable= 3 #constraint= 1\n"
			"+1 x1 +1 x2 +1 x3 = 1 ;\n");
	counter.load(input);
	counter.pbins.prepareRows();
	counter.pbins.preprocessRows();
	if (counter.pbins.inferredUnsat) return 1;
	counter.pbins.computeVarCoeffScore(counter.config.coef_tdscore, false);
	counter.setNbVars(counter.pbins.vars, true);

	counter.copyPBInsPhase();
	if (!counter.addRows()) return 1;
	return counter.compactAndCheck() ? 0 : 1;
}
