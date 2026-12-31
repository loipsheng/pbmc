#include "pbsim.h"

#include <cstdlib>
#include "core/Counter.h"

namespace PBSim {
namespace {

using namespace GPMC;

Result known(const mpz_class& count) {
	return {count == 0 ? Status::Unsat : Status::DirectCount, count};
}

// Ignore changes in term order, including ties reordered by native propagation.
bool sameTerms(const PBconstraint& a, const PBconstraint& b, bool invert = false) {
	if (a.lits.size() != b.lits.size()) return false;
	auto terms = [](const PBconstraint& row, Int sign) {
		std::vector<std::pair<Int, Int>> result;
		result.reserve(row.lits.size());
		for (size_t i = 0; i < row.lits.size(); ++i)
			result.emplace_back(sign * row.lits[i], row.coeffs[i]);
		std::sort(result.begin(), result.end());
		return result;
	};
	return terms(a, 1) == terms(b, invert ? -1 : 1);
}

bool complementary(const PBconstraint& lower, const PBconstraint& upper) {
	if (lower.constraintId != upper.constraintId || !sameTerms(lower, upper, true))
		return false;
	// sum(a_i * l_i) = d iff the opposite direction has degree sum(a_i) - d.
	rs::BigVal degree = -rs::BigVal(lower.rhs);
	for (Int coefficient : lower.coeffs) degree += coefficient;
	return degree == upper.rhs;
}

class RootPass final : private PBcounter {
public:
	explicit RootPass(Configuration& options) : PBcounter(options) {}
	RootPass(const RootPass&) = delete;
	RootPass& operator=(const RootPass&) = delete;
	~RootPass() {
		// Like ProofSolver, release RoundingSat's arena between instances.
		for (auto ref : constraints) ca[ref].freeUp();
		std::free(ca.memory);
	}

	Result run(std::istream& input) {
		init();
		load(input);
		if (pbins.unsat) return known(0);
		if (pbins.clauses.empty()) return known(mpz_class(1) << nVars());
		pbins.prepareRows();
		setNbVars(nVars(), true);
		if (!addRows()) return known(0);

		cmpmgr.init(nVars(), constraints, ca, rows_, &simp_rows_);
		auto conflict = runPropagationWithoutLearnt(true);
		if (conflict || simplifyNode(conflict).status == SimpStatus::CONFLICT)
			return known(0);

		const int remaining = nVars() - static_cast<int>(trail.size());
		auto rows = residualRows();
		if (rows.empty()) return known(mpz_class(1) << remaining);

		// addEq stores adjacent directions. A deleted or independently
		// strengthened side must never be reconstructed from its sibling.
		size_t kept = 0;
		for (size_t i = 0; i < rows.size(); ++i) {
			const bool merge = i + 1 < rows.size() && complementary(rows[i], rows[i + 1]);
			if (i != kept) rows[kept] = std::move(rows[i]);
			rows[kept++].equals = merge;
			if (merge) ++i;
		}
		rows.resize(kept);
		if (trail.empty() && rows.size() == pbins.root.rows &&
				std::equal(rows.begin(), rows.end(), pbins.preparedRows.begin(), pbins.preparedRows.end(),
					[](const PBconstraint& a, const PBconstraint& b) {
						return a.constraintId == b.constraintId && a.equals == b.equals &&
							a.rhs == b.rhs && sameTerms(a, b);
					}))
			return {Status::Unchanged};

		// Only fixed variables disappear. Unmentioned free variables still
		// contribute a factor of two each, even if they have no residual row.
		if (!trail.empty()) {
			std::vector<int> ids(nVars() + 1);
			int next = 0;
			for (int v = 1; v <= nVars(); ++v)
				if (Pos[v] == rs::INF) ids[v] = ++next;
			for (auto& row : rows) {
				for (Int& literal : row.lits) {
					const int id = ids.at(std::abs(literal));
					if (!id) throw std::logic_error("fixed variable in residual row");
					literal = literal < 0 ? -id : id;
				}
			}
		}
		return {Status::Simplified, 0, remaining, std::move(rows)};
	}
};

} // namespace

Result preprocess(std::istream& input) {
	if (auto count = GPMC::readKnownCount(input)) return known(*count);
	GPMC::Configuration options;
	options.cm.cacheMaxCells = 0;
	options.cm.heuristic = GPMC::BranchHeuristic::Legacy;
	// Kv controls SB-LP and SC versus SC-LP. RIR-LP uses Kc independently.
	options.cntr.adaptive_k = true;
	options.cntr.ablation.clear();
	return RootPass(options).run(input);
}

} // namespace PBSim
