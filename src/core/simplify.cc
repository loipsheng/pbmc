#include <gmpxx.h>
#include <boost/dynamic_bitset.hpp>

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <map>
#include <memory>
#include <numeric>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "core/Counter.h"
#include "utils/System.h"
#include "utils/Output.h"

#include <glpk.h>

namespace GPMC {

struct SimpClock {
	double& seconds;
	double start = Glucose::cpuTime();
	explicit SimpClock(double& total) : seconds(total) {}
	~SimpClock() { seconds += Glucose::cpuTime() - start; }
	SimpClock(const SimpClock&) = delete;
	SimpClock& operator=(const SimpClock&) = delete;
};

static bool stopped() {
	return rs::asynch_interrupt || (rs::options.time_limit.get() >= 0 &&
			rs::stats.getTime() > rs::options.time_limit.get());
}

static void checkStop() {
	if (stopped()) throw rs::asynchInterrupt;
}

// Evaluate the half-up threshold directly. Only diagnostic output needs fractions.
template<class Integer>
static Integer rootThreshold(Integer n, Integer m, Integer s, const Integer& w) {
	// Every active variable has 1 <= d <= m, hence
	// sum(d-1) <= sum(C(d,2)) <= m * sum(d-1) / 2.
	if (s < n || s > n * m || w < s - n || 2 * w > m * (s - n))
		throw std::logic_error("inconsistent root K support statistics");
	if (!w) return n;
	const Integer pairs = m * (m - 1) / 2;
	const Integer den = (pairs + 1) * ((m - 1) * s - w);
	const Integer rounded = (n * (den - pairs * w) + den / 2) / den;
	return rounded == 0 ? Integer(1) : rounded;
}

void RootK::compute(const RootStats& root) {
	if (state != State::OFF)
		throw std::logic_error("root K must be computed only once per input");
	checkStop();
	using Clock = std::chrono::steady_clock;
	const auto start = detailedOutput() ? Clock::now() : Clock::time_point{};
	const auto n = root.active_vars, m = root.rows, s = root.nnz;
	const auto& w = root.incidence_wedges;
	// For m <= 2^20 and n,s < 2^32 the numerator is below 2^125.
	// Fall back to the same formula in GMP for larger inputs.
	if (m <= (1u << 20) && n <= UINT32_MAX && s <= UINT32_MAX && w.fits_ulong_p())
		k = rootThreshold<__uint128_t>(n, m, s, w.get_ui());
	else
		k = rootThreshold<mpz_class>(n, m, s, w).get_ui();
	if (detailedOutput()) seconds = std::chrono::duration<double>(Clock::now() - start).count();
	state = State::COMPLETE;
}

void RootK::print(const RootStats& root) const {
	if (state == State::OFF) return;
	const mpz_class m(root.rows);
	const mpz_class pairs = m * (m - 1) / 2;
	const auto& intersection_sum = root.incidence_wedges;
	const mpz_class union_sum = (m - 1) * root.nnz - intersection_sum;
	const mpq_class shrink(pairs, pairs + 1);
	mpq_class jpool = 0;
	if (union_sum > 0) {
		jpool = mpq_class(intersection_sum, union_sum);
		jpool.canonicalize();
	}
	const mpq_class jreg = shrink * jpool;
	printf("c o [Root K diagnostics]\n");
	printf("c o Root K state           = complete\n");
	printf("c o Root K policy          = SC/SC-LP + SB-LP\n");
	printf("c o Root K formula         = pooled-shrink\n");
	printf("c o Root K n0              = %"PRIu64"\n", root.active_vars);
	printf("c o Root K m0              = %"PRIu64"\n", root.rows);
	printf("c o Root K s0              = %"PRIu64"\n", root.nnz);
	printf("c o Root K all pairs       = %s\n", pairs.get_str().c_str());
	printf("c o Root K W               = %s\n", intersection_sum.get_str().c_str());
	printf("c o Root K D               = %s\n", union_sum.get_str().c_str());
	printf("c o Root K shrink          = %s\n", shrink.get_str().c_str());
	printf("c o Root K Jpool           = %s\n", jpool.get_str().c_str());
	printf("c o Root K Jreg            = %s\n", jreg.get_str().c_str());
	printf("c o Root K value           = %"PRIu64"\n", k);
	printf("c o Root K seconds         = %.9f\n", seconds);
}

struct ProofSolver final : rs::Solver {
	ProofSolver() = default;
	ProofSolver(const ProofSolver&) = delete;
	ProofSolver& operator=(const ProofSolver&) = delete;
	~ProofSolver() {
		// reduceDB() frees erased constraints; this vector owns those remaining.
		for (rs::CRef reference : constraints) ca[reference].freeUp();
		std::free(ca.memory);
		ca.memory = nullptr;
	}
	const std::vector<rs::Lit>& assignments() const { return trail; }

	bool conflict(const PBconstraint& row, bool negate) {
		rs::CeArb constraint = cePools.takeArb();
		rs::BigCoef degree(row.rhs);
		if (negate) {
			rs::BigCoef total = 0;
			for (Int coefficient : row.coeffs) total += coefficient;
			degree = total - degree + 1;
		}
		for (size_t i = 0; i < row.lits.size(); ++i)
			constraint->addLhs(rs::BigCoef(row.coeffs[i]),
					negate ? -static_cast<rs::Lit>(row.lits[i])
					       : static_cast<rs::Lit>(row.lits[i]));
		constraint->addRhs(degree);
		constraint->orig = rs::Origin::FORMULA;
		constraint->postProcess(Level, Pos, true, rs::stats);
		if (constraint->isTautology()) return false;
		if (constraint->hasNegativeSlack(Level)) return true;
		attachConstraint(constraint, true);
		return static_cast<bool>(runPropagation(true));
	}
};

struct GlpkOutput {
	int previous = glp_term_out(GLP_OFF);
	~GlpkOutput() { glp_term_out(previous); }
};

enum class LpState : std::uint8_t { BOUNDED, INFEASIBLE, UNKNOWN };

struct LpResult {
	LpState state = LpState::UNKNOWN;
	// Integer lower (MIN) / upper (MAX) bound from the LP.
	double objective = 0.0;
};

static bool exactDouble(rs::BigVal value) {
	static const rs::BigVal limit("9007199254740992");
	if (value < 0) value = -value;
	return value <= limit;
}

struct LpVariables {
	std::vector<rs::Var> variables;
	std::unordered_map<rs::Var, int> columns;

	LpVariables(Component& component, const std::vector<int>& positions) {
		variables.reserve(component.nVars());
		columns.reserve(component.nVars());
		for (int i = 0; i < component.nVars(); ++i) {
			const rs::Var variable = component[i] + 1;
			if (positions[variable] != rs::INF) continue;
			columns.emplace(variable, static_cast<int>(variables.size()) + 1);
			variables.push_back(variable);
		}
	}
};

struct LpRow {
	std::map<int, rs::BigVal> terms;
	rs::BigVal degree = 0;
};

static bool lpRow(const PBconstraint& row,
		const std::unordered_map<rs::Var, int>& columns,
		LpRow& result, const char* rule) {
	result.degree = row.rhs;
	for (size_t i = 0; i < row.lits.size(); ++i) {
		const rs::Lit literal = static_cast<rs::Lit>(row.lits[i]);
		const auto found = columns.find(rs::toVar(literal));
		if (found == columns.end())
			throw std::logic_error(std::string(rule) +
					" residual row escaped its component");
		const rs::BigVal coefficient(row.coeffs[i]);
		if (!exactDouble(coefficient)) return false;
		if (literal > 0) {
			result.terms[found->second] += coefficient;
		} else {
			result.terms[found->second] -= coefficient;
			result.degree -= coefficient;
		}
	}

	rs::BigVal magnitude_sum = 0;
	for (auto it = result.terms.begin(); it != result.terms.end();) {
		if (it->second == 0) {
			it = result.terms.erase(it);
			continue;
		}
		rs::BigVal magnitude = it->second;
		if (magnitude < 0) magnitude = -magnitude;
		magnitude_sum += magnitude;
		if (!exactDouble(it->second) || !exactDouble(magnitude_sum)) return false;
		++it;
	}
	return exactDouble(result.degree);
}

using LpPtr = std::unique_ptr<glp_prob, decltype(&glp_delete_prob)>;

static LpPtr lpModel(
		const std::vector<LpRow>& rows, size_t variables) {
	LpPtr lp(nullptr, &glp_delete_prob);
	const size_t row_count = rows.size();
	// GLPK 4.65 API dimensions; full scans must not overflow or call xerror().
	if (row_count == 0 || variables == 0 || row_count > 100000000 || variables > 100000000)
		return lp;
	std::uint64_t nonzeros = 0;
	for (size_t i = 0; i < rows.size(); ++i) {
		checkStop();
		nonzeros += rows[i].terms.size();
		if (nonzeros > 500000000) return lp;
	}
	lp.reset(glp_create_prob());
	glp_add_rows(lp.get(), row_count);
	for (size_t i = 0; i < rows.size(); ++i) {
		checkStop();
		glp_set_row_bnds(lp.get(), i + 1, GLP_LO,
				rows[i].degree.template convert_to<double>(), 0.0);
	}
	glp_add_cols(lp.get(), variables);
	for (size_t column = 0; column < variables; ++column) {
		// Assigned variables were substituted into the residual RHS.
		glp_set_col_bnds(lp.get(), column + 1, GLP_DB, 0.0, 1.0);
		glp_set_col_kind(lp.get(), column + 1, GLP_CV);
	}

	std::vector<int> row_index(1, 0);
	std::vector<int> column_index(1, 0);
	std::vector<double> values(1, 0.0);
	row_index.reserve(nonzeros + 1);
	column_index.reserve(nonzeros + 1);
	values.reserve(nonzeros + 1);
	for (size_t i = 0; i < rows.size(); ++i) {
		checkStop();
		for (const auto& term : rows[i].terms) {
			row_index.push_back(i + 1);
			column_index.push_back(term.first);
			values.push_back(term.second.template convert_to<double>());
		}
	}
	glp_load_matrix(lp.get(), nonzeros,
			row_index.data(), column_index.data(), values.data());
	return lp;
}

static bool integerObjective(double value, rs::BigVal& result) {
	constexpr double tolerance = 1e-7;
	constexpr double limit = 9007199254740992.0;
	if (!std::isfinite(value) || std::fabs(value) > limit) return false;
	const double rounded = std::round(value);
	if (std::fabs(value - rounded) > tolerance) return false;
	result = static_cast<long long>(rounded);
	return true;
}

struct LpParameters {
	glp_smcp simplex;

	LpParameters() {
		glp_init_smcp(&simplex);
		simplex.msg_lev = GLP_MSG_OFF;
	}
};

// Certify a bound on min sign*c*x, with sign=-1 for maximization. GLPK's
// prices are only suggestions. For any sign-compatible row weights y,
//   sign*c*x >= y*b + min_{l <= z <= u} (sign*c - y*A)*z.
// The box correction covers all dual residuals, even for an inaccurate basis.
// All model data are exactly representable integers; GMP also represents the
// chosen binary floating-point prices exactly. Round only the final bound.
static LpResult relaxationBound(glp_prob* lp, int direction, double trivial) {
	const int sign = direction == GLP_MIN ? 1 : -1;
	// A floating-point estimate can only skip work and keep a known box bound.
	if (sign * glp_get_obj_val(lp) <= sign * trivial)
		return {LpState::BOUNDED, trivial};
	const int n = glp_get_num_cols(lp);
	std::vector<mpq_class> residual(n + 1);
	for (int j = 1; j <= n; ++j)
		residual[j] = sign * glp_get_obj_coef(lp, j);
	mpq_class bound = sign * glp_get_obj_coef(lp, 0);
	std::vector<int> columns(n + 1);
	std::vector<double> values(n + 1);
	for (int i = 1; i <= glp_get_num_rows(lp); ++i) {
		const double price = sign * glp_get_row_dual(lp, i);
		if (!std::isfinite(price)) return {};
		const int type = glp_get_row_type(lp, i);
		// In particular, never use a disabled target or a deleted row.
		if (!((type == GLP_LO && price > 0) || (type == GLP_UP && price < 0))) continue;
		const mpq_class y(price);
		bound += y * mpq_class(price > 0 ? glp_get_row_lb(lp, i) : glp_get_row_ub(lp, i));
		const int length = glp_get_mat_row(lp, i, columns.data(), values.data());
		for (int k = 1; k <= length; ++k)
			residual[columns[k]] -= y * mpq_class(values[k]);
	}
	for (int j = 1; j <= n; ++j) {
		// Columns are either [0,1] or fixed by an earlier SB-LP proof.
		const double endpoint = residual[j] < 0 ? glp_get_col_ub(lp, j) : glp_get_col_lb(lp, j);
		if (endpoint == 1) bound += residual[j];
		else if (endpoint != 0) return {};
	}
	mpz_class rounded;
	mpz_cdiv_q(rounded.get_mpz_t(), bound.get_num_mpz_t(), bound.get_den_mpz_t());
	if (mpz_sizeinbase(rounded.get_mpz_t(), 2) > 54) return {};
	const double value = rounded.get_d();
	if (std::fabs(value) > 9007199254740992.0 || mpz_class(value) != rounded) return {};
	return {LpState::BOUNDED, sign * std::max(value, sign * trivial)};
}

static LpResult optimize(
		glp_prob* lp, LpParameters& parameters, int direction,
		double& seconds, double trivial) {
	SimpClock clock(seconds);
	checkStop();
	LpResult result;
	glp_set_obj_dir(lp, direction);
	const int simplex_result = glp_simplex(lp, &parameters.simplex);
	if (simplex_result == GLP_EBOUND)
		throw std::logic_error("GLPK glp_simplex: GLP_EBOUND (invalid model bounds)");
	checkStop();
	if (simplex_result == GLP_ENOPFS || simplex_result == GLP_ENOFEAS ||
			(simplex_result == 0 && glp_get_status(lp) == GLP_NOFEAS)) {
		// Only exact LP infeasibility may justify a conflict or a row deletion.
		if (glp_exact(lp, &parameters.simplex) != 0 ||
				glp_get_status(lp) != GLP_NOFEAS) return {};
		result.state = LpState::INFEASIBLE;
		return result;
	}
	if (simplex_result != 0 || glp_get_status(lp) != GLP_OPT) return result;
	return relaxationBound(lp, direction, trivial);
}

bool SimpRows::same(
		const SimpRow& row, const PBconstraint& content, bool active) {
	return row.active == active && row.content.lits == content.lits &&
			row.content.coeffs == content.coeffs && row.content.rhs == content.rhs &&
			row.content.equals == content.equals &&
			row.content.constraintId == content.constraintId;
}

void SimpRows::checkContent(const PBconstraint& content) {
	if (content.lits.size() != content.coeffs.size() || content.equals)
		throw std::invalid_argument("invalid simplification row content");
	for (Int coefficient : content.coeffs)
		if (coefficient <= 0)
			throw std::invalid_argument(
					"simplification row has a non-positive coefficient");
}

void SimpRows::clear() {
	rows_.clear();
	undo_.clear();
	touched_.clear();
	next_revision_ = 1;
	next_transaction_ = 1;
	changes_ = 0;
	undos_ = 0;
}

void SimpRows::setOne(RowVersionID row, EqualityGroupID group, RowSide side,
		const PBconstraint& content, bool active, int level,
		std::uint64_t transaction) {
	auto current = rows_.find(row);
	if (current != rows_.end() &&
			(current->second.group != group || current->second.side != side))
		throw std::logic_error("simplification row changed equality identity");

	SimpUndo change;
	change.row = row;
	change.level = level;
	change.transaction = transaction;
	change.existed = current != rows_.end();
	if (change.existed) change.previous = current->second;
	undo_.emplace_back(std::move(change));

	SimpRow replacement;
	replacement.row = row;
	replacement.group = group;
	replacement.side = side;
	replacement.content = content;
	replacement.active = active;
	replacement.revision = next_revision_++;
	replacement.transaction = transaction;
	replacement.level = level;
	rows_[row] = std::move(replacement);
	touched_.push_back(row);
	changes_++;
}

bool SimpRows::set(const RowInfo& row, const PBconstraint& content,
		bool active, int level) {
	if (row.version == NO_ROW_VERSION || level < 0)
		throw std::invalid_argument("invalid simplification row update");
	if (row.group != NO_EQUALITY_GROUP || row.side != RowSide::SINGLE)
		throw std::invalid_argument(
				"an equality row requires an atomic group update");
	checkContent(content);
	if (!undo_.empty() && undo_.back().level > level)
		throw std::logic_error("simplification row update escaped its decision scope");

	auto current = rows_.find(row.version);
	if (current != rows_.end() && same(current->second, content, active))
		return false;
	setOne(row.version, NO_EQUALITY_GROUP, RowSide::SINGLE,
			content, active, level, 0);
	return true;
}

bool SimpRows::setGroup(const EqGroup& group,
		const PBconstraint& lower, bool lower_active,
		const PBconstraint& upper, bool upper_active, int level) {
	if (group.id == NO_EQUALITY_GROUP || group.lower == NO_ROW_VERSION ||
			group.upper == NO_ROW_VERSION || group.lower == group.upper || level < 0)
		throw std::invalid_argument("invalid simplification equality update");
	checkContent(lower);
	checkContent(upper);
	if (!undo_.empty() && undo_.back().level > level)
		throw std::logic_error("simplification equality update escaped its decision scope");

	auto low = rows_.find(group.lower);
	auto high = rows_.find(group.upper);
	if ((low == rows_.end()) != (high == rows_.end()))
		throw std::logic_error("half-published simplification equality group");
	if (low != rows_.end()) {
		if (low->second.group != group.id || low->second.side != RowSide::LOWER ||
				high->second.group != group.id || high->second.side != RowSide::UPPER ||
				low->second.transaction == 0 ||
				low->second.transaction != high->second.transaction)
			throw std::logic_error("invalid simplification equality identity");
		if (same(low->second, lower, lower_active) &&
				same(high->second, upper, upper_active))
			return false;
	}

	const std::uint64_t transaction = next_transaction_++;
	setOne(group.lower, group.id, RowSide::LOWER,
			lower, lower_active, level, transaction);
	setOne(group.upper, group.id, RowSide::UPPER,
			upper, upper_active, level, transaction);
	return true;
}

void SimpRows::undo(int level) {
	if (level < 0)
		throw std::invalid_argument("invalid simplification undo level");
	while (!undo_.empty() && undo_.back().level > level) {
		const std::uint64_t transaction = undo_.back().transaction;
		const int count = transaction == 0 ? 1 : 2;
		for (int i = 0; i < count; ++i) {
			if (undo_.empty() || undo_.back().level <= level ||
					undo_.back().transaction != transaction)
				throw std::logic_error(
						"split simplification equality transaction on undo");
			SimpUndo change = std::move(undo_.back());
			touched_.push_back(change.row);
			if (change.existed)
				rows_[change.row] = std::move(change.previous);
			else
				rows_.erase(change.row);
			undo_.pop_back();
			undos_++;
		}
	}
}

const SimpRow* SimpRows::find(RowVersionID row) const {
	auto found = rows_.find(row);
	return found == rows_.end() ? nullptr : &found->second;
}

RowView effectiveRow(const RowInfo& row, const SimpRows* overlays) {
	const auto* changed = overlays && row.version ? overlays->find(row.version) : nullptr;
	if (!changed) return {row.content, row.state == RowState::ATTACHED};
	if (changed->group != row.group || changed->side != row.side)
		throw std::logic_error("residual overlay changed the row identity");
	return {changed->content, changed->active};
}

void SimpRows::validate(int level) const {
	if (level < 0)
		throw std::logic_error("invalid simplification validation level");
	int previous_level = 0;
	std::unordered_map<std::uint64_t, int> undo_transactions;
	for (const SimpUndo& change : undo_) {
		if (change.row == NO_ROW_VERSION || change.level < previous_level ||
				change.level > level)
			throw std::logic_error("invalid simplification undo stack");
		if (change.transaction != 0) undo_transactions[change.transaction]++;
		previous_level = change.level;
	}
	for (const auto& entry : undo_transactions)
		if (entry.second != 2)
			throw std::logic_error("split simplification equality undo transaction");

	struct GroupState {
		const SimpRow* lower = nullptr;
		const SimpRow* upper = nullptr;
	};
	std::unordered_map<EqualityGroupID, GroupState> groups;
	for (const auto& entry : rows_) {
		const SimpRow& row = entry.second;
		if (entry.first != row.row || row.row == NO_ROW_VERSION ||
				row.revision == 0 || row.revision >= next_revision_ ||
				row.level < 0 || row.level > level || row.content.equals ||
				row.content.lits.size() != row.content.coeffs.size())
			throw std::logic_error("invalid active simplification row");
		if (row.group == NO_EQUALITY_GROUP) {
			if (row.side != RowSide::SINGLE || row.transaction != 0)
				throw std::logic_error("invalid standalone simplification row identity");
		} else {
			if (row.side == RowSide::SINGLE || row.transaction == 0 ||
					row.transaction >= next_transaction_)
				throw std::logic_error("invalid equality simplification row identity");
			GroupState& group = groups[row.group];
			const SimpRow*& side = row.side == RowSide::LOWER
					? group.lower : group.upper;
			if (side != nullptr)
				throw std::logic_error("duplicate equality simplification side");
			side = &row;
		}
		for (Int coefficient : row.content.coeffs)
			if (coefficient <= 0)
				throw std::logic_error("invalid active simplification coefficient");
	}
	for (const auto& entry : groups) {
		const GroupState& group = entry.second;
		if (group.lower == nullptr || group.upper == nullptr ||
				group.lower->transaction != group.upper->transaction ||
				group.lower->level != group.upper->level)
			throw std::logic_error("half-published simplification equality group");
	}
}

void PBcounter::backjumpTo(int level) {
	if (level < 0 || level > decisionLevel())
		throw std::invalid_argument("invalid PBCSim backjump level");
	if (!simp_active_ && level < decisionLevel()) simp_node_.clear();
	rs::Solver::backjumpTo(level);
	simp_rows_.undo(level);
	if (level < numeric_overlay_level_) numeric_overlay_level_ = rs::INF;
#ifndef NDEBUG
	simp_rows_.validate(level);
#endif
}

const EqGroup& Simplifier::findGroup(
		PBcounter& counter, EqualityGroupID id) {
	// addEq() assigns immutable, consecutive one-based group IDs.
	if (id == NO_EQUALITY_GROUP || id > counter.groups_.size() ||
			counter.groups_[id - 1].id != id)
		throw std::logic_error("unknown or misplaced simplification equality group");
	return counter.groups_[id - 1];
}

void Simplifier::deactivate(PBcounter& counter, const RowInfo& row, bool both_sides) {
	if (row.group == NO_EQUALITY_GROUP) {
		const auto& content = effectiveRow(row, &counter.simp_rows_).content;
		if (!counter.simp_rows_.set(row, content, false, counter.decisionLevel()))
			throw std::logic_error("failed to deactivate a simplification row");
		return;
	}

	const EqGroup& group = findGroup(counter, row.group);
	const auto lower = effectiveRow(counter.rowInfo(group.lower), &counter.simp_rows_);
	const auto upper = effectiveRow(counter.rowInfo(group.upper), &counter.simp_rows_);
	if (!counter.simp_rows_.setGroup(group,
			lower.content, lower.active && !both_sides && row.side != RowSide::LOWER,
			upper.content, upper.active && !both_sides && row.side != RowSide::UPPER,
			counter.decisionLevel()))
		throw std::logic_error("failed to publish an equality transaction");
}

void Simplifier::rewrite(PBcounter& counter, const RowInfo& row, PBconstraint changed) {
	changed.sortDescendingCoeff();
	bool published;
	const int level = counter.decisionLevel();
	if (row.group == NO_EQUALITY_GROUP) {
		published = counter.simp_rows_.set(row, changed, true, level);
	} else {
		const EqGroup& group = findGroup(counter, row.group);
		const auto lower = effectiveRow(counter.rowInfo(group.lower), &counter.simp_rows_);
		const auto upper = effectiveRow(counter.rowInfo(group.upper), &counter.simp_rows_);
		published = counter.simp_rows_.setGroup(group,
				row.side == RowSide::LOWER ? changed : lower.content, lower.active,
				row.side == RowSide::UPPER ? changed : upper.content, upper.active, level);
	}
	if (!published) throw std::logic_error("failed to publish a changed residual row");
}

Simplifier::CurrentRow Simplifier::current(
		PBcounter& counter, const RowInfo& row, bool overlay) {
	const auto view = effectiveRow(row, overlay ? &counter.simp_rows_ : nullptr);
	if (!view.active) return {view.content, false, false};

	rs::BigVal gap(view.content.rhs);
	rs::BigVal available = 0;
	rs::CeArb residual = counter.cePools.takeArb();
	for (size_t i = 0; i < view.content.lits.size(); ++i) {
		const rs::Lit literal = static_cast<rs::Lit>(view.content.lits[i]);
		const rs::BigCoef coefficient(view.content.coeffs[i]);
		if (rs::isTrue(counter.Level, literal)) {
			gap -= coefficient;
		} else if (!rs::isFalse(counter.Level, literal)) {
			available += coefficient;
			residual->addLhs(coefficient, literal);
		}
	}
	if (gap <= 0) return {view.content, true, false};
	if (available < gap)
		throw std::logic_error(
				"simplification found a conflict missed by native propagation");
	residual->addRhs(gap);
	if (residual->getDegree() != gap)
		throw std::logic_error("simplification built a residual row with the wrong gap");
	return {counter.contentOf(residual, row.source), true, true};
}

void Simplifier::auditPropagation(PBcounter& counter) {
	if (counter.qhead != static_cast<int>(counter.trail.size()))
		throw std::logic_error("BRS audit requires a RoundingSat propagation fixpoint");
	Component& component = counter.cmpmgr.topComponent();
	for (int i = 0; i < component.nlongCls(); ++i) {
		checkStop();
		const auto version = counter.cmpmgr.rowVersion(component[component.nVars() + 1 + i]);
		if (version == NO_ROW_VERSION) continue;
		const rs::Constr& constraint = counter.ca[counter.solverRef(version)];
		rs::BigVal gap = constraint.degree(), available = 0;
		rs::BigCoef largest = 0;
		for (size_t i = 0; i < constraint.size(); ++i) {
			const rs::BigCoef coefficient = constraint.coef(i);
			const rs::Lit literal = constraint.lit(i);
			if (coefficient <= 0)
				throw std::logic_error("BRS found a non-positive canonical coefficient");
			if (rs::isTrue(counter.Level, literal)) gap -= coefficient;
			else if (!rs::isFalse(counter.Level, literal)) {
				available += coefficient;
				if (coefficient > largest) largest = coefficient;
			}
		}
		if (gap <= 0) continue;
		if (available < gap)
			throw std::logic_error("BRS found a conflict missed by native propagation");
		if (largest > available - gap)
			throw std::logic_error("BRS found an implication missed by native propagation");
	}
}

void Simplifier::selectScope(PBcounter& counter) {
	auto& dirty = counter.simp_dirty_;
	auto& component = counter.cmpmgr.topComponent();
	const int* first = component.rowsBegin();
	const int* last = component.rowsEnd();
	// A recycled Component address or cache ID cannot identify the row set.
	if (std::equal(first, last, dirty.scope_ids.begin(), dirty.scope_ids.end())) return;

	for (int id : dirty.scope_ids) dirty.rows[id].in_scope = false;
	dirty.scope_ids.assign(first, last);
	dirty.scope_rows.clear();
	dirty.brs_queue.clear();
	dirty.open = 0;
	for (int id : dirty.scope_ids) {
		const auto version = counter.cmpmgr.rowVersion(id);
		if (version == NO_ROW_VERSION) continue;
		dirty.scope_rows.push_back(&counter.rowInfo(version));
		auto& row = dirty.rows[id];
		row.in_scope = true;
		if (row.brs == SimpDirty::Brs::OPEN) ++dirty.open;
		else if (row.queued()) dirty.brs_queue.push_back(id);
	}
}

// Native UP handles original rows; changed overlay rows need their own UP.
SimpResult Simplifier::brs(PBcounter& counter) {
	if (counter.qhead != static_cast<int>(counter.trail.size()))
		throw std::logic_error("BRS requires a RoundingSat propagation fixpoint");
#ifndef NDEBUG
	auditPropagation(counter);
#endif
	auto& stats = counter.simp_stats;
	stats.brs_calls++;

	std::vector<int> satisfied;
	struct Inference {
		rs::Lit literal;
		const SimpRow* source;
		Int margin;
	};
	std::vector<Inference> implications;
	std::unordered_map<rs::Var, size_t> sources;
	using Brs = SimpDirty::Brs;
	auto& dirty = counter.simp_dirty_;
	auto& queue = dirty.brs_queue;
	// On an early return keep deferred deletions and unfinished implications.
	auto retainPending = [&] {
		queue.erase(std::remove_if(queue.begin(), queue.end(), [&](int id) {
			return !dirty.rows[id].queued();
		}), queue.end());
	};
	for (int id : queue) {
		checkStop();
		const auto& row = counter.rowInfo(counter.cmpmgr.rowVersion(id));
		auto& state = dirty.rows[id].brs;
		if (state == Brs::SATISFIED) {
			satisfied.push_back(id);
			continue;
		}
		const auto* overlay = counter.simp_rows_.find(row.version);
		if (overlay && !overlay->active) {
			state = Brs::INACTIVE;
			continue;
		}
		rs::BigVal gap, available = 0;
		rs::BigCoef largest = 0;
		if (overlay != nullptr) {
			gap = overlay->content.rhs;
			for (size_t i = 0; gap > 0 && i < overlay->content.lits.size(); ++i) {
				const auto literal = static_cast<rs::Lit>(overlay->content.lits[i]);
				const rs::BigCoef coefficient(overlay->content.coeffs[i]);
				if (rs::isTrue(counter.Level, literal)) gap -= coefficient;
				else if (!rs::isFalse(counter.Level, literal)) {
					available += coefficient;
					if (coefficient > largest) largest = coefficient;
				}
			}
			stats.brs_scans++;
		} else {
			const rs::Constr& constraint = counter.ca[counter.solverRef(row.version)];
			gap = constraint.degree();
			for (size_t i = 0; gap > 0 && i < constraint.size(); ++i)
				if (rs::isTrue(counter.Level, constraint.lit(i))) gap -= constraint.coef(i);
			stats.brs_reused++;
		}
		stats.brs_rows++;
		stats.brs_active++;
		if (row.group != NO_EQUALITY_GROUP) stats.brs_equality_rows++;
		if (gap <= 0) {
			state = Brs::SATISFIED;
			stats.brs_satisfied++;
			satisfied.push_back(id);
		} else {
			stats.brs_open++;
			if (overlay != nullptr && available < gap) {
				retainPending();
				stats.brs_conflicts++;
				return SimpResult::failure(ConflictKind::BrsRow, {row.version});
			}
			if (overlay != nullptr && largest > available - gap) {
				// 0 <= slack < largest, so it fits in the input coefficient type.
				const Int slack = (available - gap).convert_to<Int>();
				for (size_t i = 0; i < overlay->content.lits.size(); ++i) {
					const Int margin = overlay->content.coeffs[i] - slack;
					if (margin <= 0) continue;
					const rs::Lit literal = overlay->content.lits[i];
					if (counter.Pos[rs::toVar(literal)] != rs::INF) continue;
					const auto [it, fresh] = sources.try_emplace(rs::toVar(literal), implications.size());
					if (fresh) {
						implications.push_back({literal, overlay, margin});
					} else if (implications[it->second].literal == -literal) {
						retainPending();
						++stats.brs_conflicts;
						auto conflict = SimpResult::failure(ConflictKind::BrsOpposite,
								{implications[it->second].source->row, row.version});
						conflict.pivot = -literal;
						return conflict;
					}
				}
			} else {
				state = Brs::OPEN;
				++dirty.open;
			}
		}
	}
	if (!implications.empty()) {
		retainPending();
		const bool shorten = canShorten(counter) && !counter.numeric_reasons_ &&
				counter.numeric_overlay_level_ == rs::INF;
		const auto base = counter.trail.size();
		std::vector<rs::Lit> guard;
		for (size_t first = 0; first < implications.size();) {
			const auto& row = *implications[first].source;
			Int margin = implications[first].margin;
			size_t end = first + 1;
			while (end < implications.size() && implications[end].source == &row) {
				margin = std::min(margin, implications[end].margin);
				++end;
			}
			guard.clear();
			if (shorten && row.level + 1 < counter.decisionLevel()) {
				// A shared reason must still force the weakest conclusion. Release
				// light false terms while their total weight stays below its margin.
				std::vector<rs::Lit> facts;
				for (size_t i = row.content.lits.size(); i-- > 0;) {
					const rs::Lit l = row.content.lits[i];
					if (!rs::isFalse(counter.Level, l) || counter.Level[-l] <= row.level ||
							counter.Pos[rs::toVar(l)] >= base) continue;
					const Int weight = row.content.coeffs[i];
					if (weight < margin) margin -= weight;
					else facts.push_back(-l);
				}
				if (!counter.decisionSupport(std::move(facts), row.level, guard) ||
						!prepareGuard(counter, counter.decisionLevel(), guard)) guard.clear();
			}
			for (; first < end; ++first) imply(counter, implications[first].literal, guard);
		}
		stats.brs_implied += implications.size();
		return {SimpStatus::IMPLIED};
	}
	queue.clear();
	if (satisfied.empty()) return {SimpStatus::UNCHANGED, {}, dirty.open == 0};
	stats.brs_proposals++;

	for (int id : satisfied) {
		auto& state = dirty.rows[id].brs;
		if (state == Brs::INACTIVE) continue; // committed with the other equality side
		const auto& row = counter.rowInfo(counter.cmpmgr.rowVersion(id));
		bool both = false;
		if (row.group != NO_EQUALITY_GROUP) {
			const int mate = counter.cmpmgr.rowBind(row.version).equality_mate;
			both = mate != clid_Undef && dirty.rows[mate].in_scope &&
					dirty.rows[mate].brs == Brs::SATISFIED;
			if (both) dirty.rows[mate].brs = Brs::INACTIVE;
		}
		deactivate(counter, row, both);
		state = Brs::INACTIVE;
		++stats.brs_commits;
	}
	stats.brs_removed_rows += satisfied.size();
	return {SimpStatus::ROW_REMOVED, {}, dirty.open == 0};
}

bool Simplifier::canShorten(const PBcounter& counter) {
	return counter.decisionLevel() >= 2 && counter.config.simplify_learning;
}

// A stronger clause could have asserted earlier. Keep the current real decision
// so undoing this level also removes the reason's unit status.
bool Simplifier::prepareGuard(const PBcounter& counter, int depth, std::vector<rs::Lit>& decisions) {
	const auto current = counter.trail[counter.trail_lim[depth - 1]];
	if (std::find(decisions.begin(), decisions.end(), current) == decisions.end())
		decisions.push_back(current);
	return decisions.size() < static_cast<size_t>(depth);
}

SimpResult Simplifier::imply(PBcounter& counter, rs::Lit literal,
		const std::vector<rs::Lit>& guard) {
	if (literal == 0 || counter.Pos[rs::toVar(literal)] != rs::INF)
		throw std::logic_error(
				"simplification tried to submit a non-new implication");

	// A learned reason may survive the overlay that supplied the implication.
	if (counter.numeric_overlay_level_ != rs::INF) counter.numeric_reasons_ = true;
	// Decisions are distinct and the conclusion is fresh. All coefficients
	// and the degree are one, so the clause is already sorted and saturated.
	auto reason = counter.cePools.take32();
	if (guard.empty()) {
		for (int position : counter.trail_lim) reason->addLhs(1, -counter.trail[position]);
	} else {
		for (auto decision : guard) reason->addLhs(1, -decision);
		++counter.simp_stats.reason_shortened;
		counter.simp_stats.reason_removed += counter.decisionLevel() - guard.size();
	}
	reason->addLhs(1, literal);
	counter.simp_stats.reason_terms += reason->vars.size();
	reason->addRhs(1);
	reason->orig = rs::Origin::LEARNED;
	const rs::CRef cref = counter.attachConstraint(reason, false);
	rs::Constr& attached = counter.ca[cref];
	attached.setLBD(attached.size());
	if (!rs::isTrue(counter.Level, literal))
		throw std::logic_error(
				"simplification reason did not propagate its implication");
	if (counter.decisionLevel() > 0 &&
			counter.Reason[rs::toVar(literal)] != cref)
		throw std::logic_error(
				"simplification implication has no live RoundingSat Reason");
	return {SimpStatus::IMPLIED};
}

SimpResult Simplifier::finishAssignments(PBcounter& counter, rs::CeSuper& native_conflict,
		SimpResult result) {
	while (result.status == SimpStatus::IMPLIED) {
		checkStop();
		native_conflict = counter.runPropagationWithoutLearnt(true);
		if (native_conflict) return {SimpStatus::CONFLICT};
		syncDirty(counter);
		result = brs(counter);
	}
	return result;
}

SimpResult Simplifier::bicp(PBcounter& counter, rs::CeSuper& native_conflict) {
	bool removed = false;
	for (;;) {
		// Each batch probes the same base trail. Only committed assignments
		// (including UP/BRS consequences) can enable another round.
		const auto before = counter.trail.size();
		auto result = finishAssignments(counter, native_conflict, probeVariables(counter));
		if (result.solved || result.status == SimpStatus::CONFLICT) return result;
		removed |= result.status == SimpStatus::ROW_REMOVED;
		if (counter.trail.size() == before)
			return {removed ? SimpStatus::ROW_REMOVED : SimpStatus::UNCHANGED};
	}
}

SimpResult Simplifier::sblp(PBcounter& counter, rs::CeSuper& native_conflict) {
	return finishAssignments(counter, native_conflict, optimizeVariableBounds(counter));
}

struct Simplifier::ProbeBatch {
	struct Mark {
		rs::Lit negative_stamp = 0, pending = 0, source = 0;
		rs::CRef negative_reason = rs::CRef_Undef;
		int negative_pos = 0;
		rs::Lit visited_for = 0;
	};
	PBcounter& counter;
	Component& component = counter.cmpmgr.topComponent();
	std::vector<Mark> marks = std::vector<Mark>(component.nVars());
	std::vector<rs::Lit> chain{};
	Mark* lookup(rs::Var v) {
		const auto slot = counter.bicp_index_[v];
		return slot < marks.size() && component[slot] == v - 1 ? &marks[slot] : nullptr;
	}
	const int base_level = counter.decisionLevel();
	const size_t base_size = counter.trail.size();
	// Keep the proof before adding the assertion-level decision. A later
	// opposite conclusion may need it to jump past that decision.
	std::unordered_map<rs::Lit, std::vector<rs::Lit>> supports{};
#ifndef NDEBUG
	const decltype(counter.Reason) reasons_before = counter.Reason;
	const decltype(counter.phase) phase_before = counter.phase;
	const decltype(counter.trail) trail_before = counter.trail;
	const decltype(counter.trail_lim) limits_before = counter.trail_lim;
	const decltype(counter._Level) levels_before = counter._Level;
	const decltype(counter.Pos) pos_before = counter.Pos;
	const decltype(counter.activity) activity_before = counter.activity;
	const size_t constraints_before = counter.constraints.size();
	const size_t external_before = counter.external.size();
	const size_t learned_before = counter.learnedStack.size();
	const uint32_t allocator_at = counter.ca.at;
	const uint32_t allocator_wasted = counter.ca.wasted;
#endif
	void restore() {
		while (counter.trail.size() > base_size) {
			const rs::Var variable = rs::toVar(counter.trail.back());
			// Only removeLastAssignment changes phase during a probe.
			const auto phase = counter.phase[variable];
			counter.removeLastAssignment();
			counter.Reason[variable] = rs::CRef_Undef;
			counter.phase[variable] = phase;
		}
		counter.Reason.swap(counter.bicp_reasons_);
	}

	struct ProbeScope {
		ProbeBatch& batch;
		explicit ProbeScope(ProbeBatch& owner) : batch(owner) {
			auto& c = batch.counter;
			c.Reason.swap(c.bicp_reasons_);
		}
		~ProbeScope() { batch.restore(); }
	};

	template<class Visitor>
	bool run(rs::Lit assumption, Visitor&& visit) {
		const auto work_before = rs::stats.getDetTime();
		bool result;
		{
			ProbeScope scope{*this};
			counter.decide(assumption);
			result = visit(counter.propagateWatched(true));
		}
		const long long elapsed = rs::stats.getDetTime() - work_before;
		counter.simp_stats.bicp_work += std::max(1LL, elapsed);
		// Keep NTRAILPOPS monotone: watched constraints use it to invalidate scans.
		if (counter.decisionLevel() != base_level || counter.qhead != static_cast<int>(base_size))
			throw std::logic_error("BICP failed to restore the trail");
#ifndef NDEBUG
		if (counter.trail != trail_before || counter.trail_lim != limits_before ||
				counter._Level != levels_before || counter.Pos != pos_before ||
				counter.Reason != reasons_before || counter.phase != phase_before ||
				counter.activity != activity_before ||
				counter.constraints.size() != constraints_before ||
				counter.external.size() != external_before ||
				counter.learnedStack.size() != learned_before ||
				counter.ca.at != allocator_at || counter.ca.wasted != allocator_wasted)
			throw std::logic_error("BICP failed to restore the RoundingSat probe state");
#endif
		return result;
	}

	// Negative and positive probes use different trails. Follow the earlier
	// negative edges by stamp and position, without restoring any assignment.
	bool negativeFacts(rs::Lit assumption, rs::Lit conclusion, std::vector<rs::Lit>& facts) {
		chain.clear();
		chain.push_back(conclusion);
		while (!chain.empty()) {
			const auto p = chain.back();
			chain.pop_back();
			const auto& mark = *lookup(rs::toVar(p));
			if (mark.negative_reason == rs::CRef_Undef) return false;
			const auto& row = counter.ca[mark.negative_reason];
			if (!counter.reasonForces(row, p, [&](rs::Lit l) {
				if (l == assumption) return true;
				const auto v = rs::toVar(l);
				if (counter.Pos[v] < base_size) {
					if (!rs::isFalse(counter.Level, l)) return false;
					facts.push_back(-l);
					return true;
				}
				auto* prev = lookup(v);
				if (!prev || prev->negative_stamp != (l < 0 ? assumption : -assumption) ||
						prev->negative_pos >= mark.negative_pos) return false;
				// Each signed conclusion is collected at most once per batch.
				if (prev->visited_for != conclusion) {
					prev->visited_for = conclusion;
					chain.push_back(-l);
				}
				return true;
			})) return false;
		}
		return true;
	}

	void remember(rs::Lit literal, rs::Lit assumption, rs::CRef conflict = rs::CRef_Undef) {
		std::vector<rs::Lit> facts, proof;
		if (conflict != rs::CRef_Undef) {
			if (!counter.appendReasonFacts(counter.ca[conflict], 0, rs::INF, facts)) return;
		} else {
			if (!negativeFacts(assumption, literal, facts)) return;
			facts.push_back(literal); // resolve the live positive side as well
		}
		if (counter.appendDecisionFacts(std::move(facts), proof, 0, assumption) &&
				proof.size() < static_cast<size_t>(base_level))
			supports.emplace(literal, std::move(proof));
	}

	SimpResult submit(rs::Lit literal) {
		auto it = supports.find(literal);
		if (it != supports.end() && prepareGuard(counter, base_level, it->second))
			return imply(counter, literal, it->second);
		return imply(counter, literal);
	}

	void shorten(SimpResult& opposite) {
		const auto first = supports.find(opposite.pivot), second = supports.find(-opposite.pivot);
		if (first == supports.end() || second == supports.end()) return;
		auto decisions = std::move(first->second);
		decisions.insert(decisions.end(), second->second.begin(), second->second.end());
		counter.simp_stats.bicp_reused += 2;
		std::sort(decisions.begin(), decisions.end(),
				[&](rs::Lit a, rs::Lit b) { return counter.Level[a] < counter.Level[b]; });
		decisions.erase(std::unique(decisions.begin(), decisions.end()), decisions.end());
		if (decisions.empty() || decisions.size() >= static_cast<size_t>(base_level)) return;
		++counter.simp_stats.bicp_shortened;
		counter.simp_stats.bicp_removed += base_level - decisions.size();
		opposite.probe_decisions = std::move(decisions);
	}
};

SimpResult Simplifier::probeVariables(PBcounter& counter) {
	if (counter.config.disabled(SimpRule::BICP)) return {};

	counter.simp_stats.bicp_calls++;
	ProbeBatch probes{counter};
	auto& component = probes.component;
	auto& index = counter.bicp_index_;
	index.resize(counter.Pos.size());
	counter.bicp_reasons_.resize(counter.Reason.size(), rs::CRef_Undef);
	for (int i = 0; i < component.nVars(); ++i) index[component[i] + 1] = i;
	checkStop();
	std::vector<rs::Lit> implications;
	const bool shortReasons = canShorten(counter);
	SimpResult opposite;
	auto collect = [&](rs::Lit literal, rs::Lit source) {
		auto& mark = probes.marks[index[rs::toVar(literal)]];
		if (mark.pending == -literal) {
			opposite = SimpResult::failure(ConflictKind::BicpOpposite);
			opposite.pivot = mark.pending;
			opposite.first_probe = mark.source;
			opposite.second_probe = source;
			return false;
		}
		if (!mark.pending) {
			mark.pending = literal;
			mark.source = source;
			implications.push_back(literal);
		}
		return true;
	};
	rs::Var marked = 0;
	auto recordProbe = [&](rs::Lit assumption) {
		// A positive trail cannot produce a common consequence without
		// an in-component implication from the matching negative probe.
		if (assumption > 0 && marked != assumption) return;
		for (size_t i = probes.base_size + 1; i < counter.trail.size(); ++i) {
			const rs::Lit literal = counter.trail[i];
			const auto v = rs::toVar(literal);
			auto* mark = probes.lookup(v);
			if (!mark) continue;
			const rs::Lit stamp = literal > 0 ? rs::toVar(assumption) : -rs::toVar(assumption);
			if (assumption < 0) {
				marked = -assumption;
				mark->negative_stamp = stamp;
				if (shortReasons) {
					mark->negative_reason = counter.Reason[v];
					mark->negative_pos = i;
				}
			} else if (mark->negative_stamp == stamp) {
				++counter.simp_stats.bicp_common;
				if (shortReasons && mark->pending != literal) probes.remember(literal, assumption);
				if (!collect(literal, assumption)) return;
			}
		}
	};
	auto probeConflicts = [&](rs::Lit assumption) {
		if (counter.adj[-assumption].empty()) return false;
		++counter.simp_stats.bicp_probes;
		return probes.run(assumption, [&](rs::CRef conflict) {
			if (conflict != rs::CRef_Undef) {
				++counter.simp_stats.bicp_conflicts;
				if (shortReasons && probes.marks[index[rs::toVar(assumption)]].pending != -assumption)
					probes.remember(-assumption, assumption, conflict);
				return true;
			}
			++counter.simp_stats.bicp_complete;
			recordProbe(assumption);
			return false;
		});
	};

	for (int i = 0; i < component.nVars(); ++i) {
		checkStop();
		const rs::Var variable = component[i] + 1;
		if (counter.Pos[variable] != rs::INF) continue;
		++counter.simp_stats.bicp_candidates;
		const bool negative_conflict = probeConflicts(-variable);
		const bool positive_conflict = probeConflicts(variable);
		if (opposite.status == SimpStatus::CONFLICT) break;
		if (negative_conflict && positive_conflict) {
			++counter.simp_stats.bicp_unsat;
			++counter.simp_stats.bicp_implied;
			return probes.submit(variable); // expose the contradiction in native UP
		}
		if (negative_conflict || positive_conflict) {
			++counter.simp_stats.bicp_failed;
			const rs::Lit implied = negative_conflict ? variable : -variable;
			if (!collect(implied, -implied)) break;
		}
	}
	if (opposite.status == SimpStatus::CONFLICT) {
		if (shortReasons) probes.shorten(opposite);
		return opposite;
	}
	for (rs::Lit literal : implications) probes.submit(literal);
	counter.simp_stats.bicp_implied += implications.size();
	return {implications.empty() ? SimpStatus::UNCHANGED : SimpStatus::IMPLIED};
}

// Share the construction code only. Each stage reads the latest residual rows.
struct Simplifier::LpSystem {
	struct Row {
		RowVersionID version;
		PBconstraint residual;
	};
	LpVariables local;
	std::vector<Row> rows;
	std::vector<LpRow> model;
	LpPtr lp{nullptr, &glp_delete_prob};

	std::vector<RowVersionID> premises(size_t exclude = SIZE_MAX,
			const std::vector<bool>& removed = {}) const {
		std::vector<RowVersionID> ids;
		ids.reserve(rows.size());
		for (size_t i = 0; i < rows.size(); ++i)
			if (i != exclude && (removed.empty() || !removed[i])) ids.push_back(rows[i].version);
		return ids;
	}

	// Read the current residual system once, before creating GLPK state.
	static std::vector<Row> rowsForModel(PBcounter& counter, std::uint64_t limit = UINT64_MAX) {
		const auto& scope = counter.simp_dirty_.scope_rows;
		if (scope.size() < 2) return {};
		std::vector<Row> open_rows;
		for (const RowInfo* info : scope) {
			checkStop();
			auto row = current(counter, *info);
			if (!row.open) continue;
			if (open_rows.size() >= limit) return {};
			open_rows.push_back({info->version, std::move(row.content)});
		}
		if (open_rows.size() < 2) return {};
		return open_rows;
	}

	LpSystem(PBcounter& counter, const char* rule, std::vector<Row> open_rows,
			std::uint64_t& row_count, std::uint64_t& work, std::uint64_t& rejected,
			std::uint64_t* equalities = nullptr)
		: local(counter.cmpmgr.topComponent(), counter.Pos), rows(std::move(open_rows)) {
		if (local.variables.empty()) return;
		work += local.variables.size() + counter.trail.size();
		for (const auto& row : rows) {
			work += row.residual.lits.size();
			if (equalities && counter.rowInfo(row.version).group != NO_EQUALITY_GROUP) ++*equalities;
		}
		row_count += rows.size();

		model.resize(rows.size());
		for (size_t i = 0; i < rows.size(); ++i) {
			if (!lpRow(rows[i].residual, local.columns, model[i], rule)) {
				++rejected;
				return;
			}
		}
		lp = lpModel(model, local.variables.size());
		if (!lp) ++rejected;
	}
};

SimpResult Simplifier::optimizeVariableBounds(PBcounter& counter) {
	if (counter.config.disabled(SimpRule::SBLP) || !aboveRootK(counter)) return {};

	auto& stats = counter.simp_stats;
	SimpClock clock(stats.sblp_seconds);
	auto open_rows = LpSystem::rowsForModel(counter);
	if (open_rows.empty()) return {};
	++stats.sblp_calls;
	// Substitution can lower the degree after native saturation. For Boolean
	// literals any weight >= the residual degree suffices on its own. Cap
	// only the SB-LP model copy before GLPK sees an oversized coefficient.
	for (auto& row : open_rows)
		for (Int& weight : row.residual.coeffs)
			weight = std::min(weight, row.residual.rhs);
	{
		// At x=1/2, moving any one variable to either endpoint loses at
		// most half the largest weight per row. If all rows tolerate that,
		// every column already has both LP witnesses.
		const bool both_endpoints = std::all_of(open_rows.begin(), open_rows.end(), [](const auto& row) {
			const auto& weights = row.residual.coeffs;
			rs::BigVal sum = 0;
			for (Int weight : weights) sum += weight;
			return sum - *std::max_element(weights.begin(), weights.end()) >=
					2 * rs::BigVal(row.residual.rhs);
		});
		if (both_endpoints) return {};
	}
	GlpkOutput glpk_output;
	LpSystem system(counter, "SB-LP", std::move(open_rows), stats.sblp_rows,
			stats.sblp_work, stats.sblp_numeric_rejected);
	auto& [local, rows, model, lp] = system;
	const auto& variables = local.variables;
	stats.sblp_variables += variables.size();
	if (!lp) return {};
	LpParameters parameters;

	// Only build the integer certificate if an optimum fixes a column.
	// Its other forced signs already hold in every feasible solution.
	std::unordered_map<rs::Var, rs::Lit> forced;
	std::vector<rs::Lit> guard;
	auto collectBounds = [&] {
		std::vector<rs::Lit> facts;
		int prefix = 0;
		if (!counter.collectRowSumFacts(system.premises(), prefix, facts, false, &forced)) return;
		if (canShorten(counter) && (!counter.decisionSupport(std::move(facts), prefix, guard) ||
				!prepareGuard(counter, counter.decisionLevel(), guard))) guard.clear();
	};

	// Feasible solutions can witness endpoints for other columns.
	constexpr unsigned char zero = 1, one = 2;
	std::vector<unsigned char> witnessed(variables.size(), 0);
	std::vector<rs::Lit> implications;
	auto fix = [&](int column, rs::Lit literal) {
		implications.push_back(literal);
		const double value = literal > 0 ? 1.0 : 0.0;
		glp_set_col_bnds(lp.get(), column, GLP_FX, value, value);
		// Rounding can fix a Boolean variable that was fractional in a prior
		// LP solution, so its other endpoints may no longer be attainable.
		std::fill(witnessed.begin() + column, witnessed.end(), 0);
		++stats.sblp_candidates;
	};
	for (size_t index = 0; index < variables.size(); ++index) {
		checkStop();
		++stats.sblp_targets;
		const auto variable = variables[index];
		const int column = static_cast<int>(index) + 1;
		if (const auto it = forced.find(variable); it != forced.end()) {
			fix(column, it->second);
			++stats.sblp_sum_fixed;
			continue;
		}
		if (witnessed[index] == (zero | one)) continue;
		glp_set_obj_coef(lp.get(), column, 1.0);
		for (int direction : {GLP_MIN, GLP_MAX}) {
			const bool minimizing = direction == GLP_MIN;
			if (witnessed[index] & (minimizing ? zero : one)) continue;
			++stats.sblp_lp_calls;
			const LpResult result = optimize(lp.get(), parameters, direction,
					stats.sblp_glpk_seconds, minimizing ? 0.0 : 1.0);
			if (result.state == LpState::INFEASIBLE) {
				++stats.sblp_conflicts;
				return SimpResult::failure(ConflictKind::SbModel, system.premises());
			}
			if (result.state == LpState::UNKNOWN) {
				++stats.sblp_unknown;
				break;
			}
			rs::BigVal optimum;
			if (!integerObjective(result.objective, optimum) || (optimum != 0 && optimum != 1))
				continue;
			if (optimum == (minimizing ? 1 : 0)) {
				if (implications.empty()) collectBounds();
				const auto literal = minimizing ? variable : -variable;
				if (const auto it = forced.find(variable); it != forced.end() && it->second != literal) {
					++stats.sblp_numeric_rejected;
					return {};
				}
				fix(column, literal);
				break;
			}
			for (size_t other = index + 1; other < variables.size(); ++other) {
				if (witnessed[other] == (zero | one)) continue;
				// A primal endpoint only skips a later query. It never fixes a variable.
				const int j = static_cast<int>(other) + 1;
				const double value = glp_get_col_prim(lp.get(), j);
				if (std::fabs(value) <= 1e-7) witnessed[other] |= zero;
				if (std::fabs(value - 1.0) <= 1e-7) witnessed[other] |= one;
			}
		}
		glp_set_obj_coef(lp.get(), column, 0.0);
	}
	for (rs::Lit literal : implications) {
		if (forced.count(rs::toVar(literal))) imply(counter, literal, guard);
		else {
			counter.numeric_reasons_ = true;
			imply(counter, literal);
		}
	}
	stats.sblp_implied += implications.size();
	return {implications.empty() ? SimpStatus::UNCHANGED : SimpStatus::IMPLIED};
}

void Simplifier::syncDirty(PBcounter& counter) {
	const bool normalizing = !counter.config.disabled(SimpRule::CSGCD) ||
			!counter.config.disabled(SimpRule::CARD);
	auto& dirty = counter.simp_dirty_;
	dirty.rows.resize(counter.cmpmgr.rowCount());
	auto wake = [&](int id) {
		auto& row = dirty.rows[id];
		if (row.in_scope && !row.queued()) {
			if (row.brs == SimpDirty::Brs::OPEN) --dirty.open;
			dirty.brs_queue.push_back(id);
		}
		row.brs = SimpDirty::Brs::PENDING;
		if (row.pending == SimpDirty::ALL) return;
		row.pending = SimpDirty::ALL;
		if (normalizing) counter.simp_stats.norm_wakes++;
	};
	// Publications and undo both report exact row IDs, without polling every row.
	for (RowVersionID version : counter.simp_rows_.touched())
		if (counter.cmpmgr.hasRowBind(version))
			wake(counter.cmpmgr.rowBind(version).clid);
	counter.simp_rows_.acknowledgeTouches();

	size_t common = 0;
	while (common < dirty.trail.size() && common < counter.trail.size() &&
			dirty.trail[common] == counter.trail[common]) ++common;
	auto assigned = [&](const std::vector<int>& trail) {
		for (size_t i = common; i < trail.size(); ++i) {
			for (const int* occurrence = counter.cmpmgr.rowOccurrences(
					rs::toVar(trail[i]) - 1); *occurrence != clid_Undef; ++occurrence) {
				if (normalizing) counter.simp_stats.norm_occurrences++;
				wake(*occurrence);
			}
		}
	};
	assigned(dirty.trail);
	assigned(counter.trail);
	if (common == dirty.trail.size() && common == counter.trail.size()) return;
	dirty.trail.resize(common);
	dirty.trail.insert(dirty.trail.end(), counter.trail.begin() + common, counter.trail.end());
}

bool Simplifier::needs(
		PBcounter& counter, const RowInfo& row, unsigned stage) {
	return row.state == RowState::ATTACHED &&
			(counter.simp_dirty_.rows.at(counter.cmpmgr.rowBind(row.version).clid).pending & stage);
}

void Simplifier::done(
		PBcounter& counter, const RowInfo& row, unsigned stage) {
	if (row.state == RowState::ATTACHED)
		counter.simp_dirty_.rows.at(counter.cmpmgr.rowBind(row.version).clid).pending &= ~stage;
}

SimpResult Simplifier::normalize(PBcounter& counter, unsigned stage) {
	const bool combined = stage == (SimpDirty::CS | SimpDirty::GCD);
	if (counter.config.disabled(combined ? SimpRule::CSGCD : SimpRule::CARD)) return {};

	struct Metrics {
		unsigned flag;
		std::uint64_t &calls, &rows, &skipped, &equality_rows, &changed_rows, &commits;
	};
	auto& stats = counter.simp_stats;
	const Metrics metrics[] = {
		{SimpDirty::CS, stats.cs_calls, stats.cs_rows, stats.cs_skipped,
			stats.cs_equality_rows, stats.cs_changed_rows, stats.cs_commits},
		{SimpDirty::GCD, stats.gcd_calls, stats.gcd_rows, stats.gcd_skipped,
			stats.gcd_equality_rows, stats.gcd_changed_rows, stats.gcd_commits},
		{SimpDirty::CARD, stats.card_calls, stats.card_rows, stats.card_skipped,
			stats.card_equality_rows, stats.card_changed_rows, stats.card_commits}
	};
	const size_t first = combined ? 0 : 2, end = combined ? 2 : 3;
	for (size_t i = first; i < end; ++i) ++metrics[i].calls;

	struct Candidate {
		CurrentRow row;
		unsigned changed = 0;
	};
	auto skip = [&](unsigned count) {
		for (size_t i = first; i < end; ++i) metrics[i].skipped += count;
	};
	auto build = [&](const RowInfo& info) {
		Candidate result;
		if (!needs(counter, info, stage)) {
			if (info.state == RowState::ATTACHED) skip(1);
			const auto view = effectiveRow(info, &counter.simp_rows_);
			result.row = {view.content, view.active, false}; // preserve a clean equality sibling
			return result;
		}
		result.row = current(counter, info);
		if (!result.row.active) return result;
		for (size_t i = first; i < end; ++i) {
			++metrics[i].rows;
			if (info.group != NO_EQUALITY_GROUP) ++metrics[i].equality_rows;
		}
		if (!result.row.open) return result;
		// current() returns positive coefficients in descending order.
		// An all-unit row is already saturated, primitive and cardinal.
		if (result.row.content.coeffs.front() == 1) return result;

		rs::CeArb residual = counter.makeCe(result.row.content);
		if (combined) {
			std::uint64_t coefficients = 0;
			const rs::BigVal gap = residual->getDegree();
			for (rs::Var variable : residual->vars)
				coefficients += residual->getCoef(residual->getLit(variable)) > gap;
			if (coefficients != 0) {
				residual->saturate();
				result.changed |= SimpDirty::CS;
				stats.cs_coefficients += coefficients;
			}
			if (residual->divideByGCD()) result.changed |= SimpDirty::GCD;
		} else {
			// Private saturation supplies the library precondition, even if
			// CS+GCD is ablated. Publish only an equivalent cardinality row.
			const bool already_cardinality = residual->isCardinality();
			residual->saturate();
			residual->sortInDecreasingCoefOrder();
			const bool recognized = residual->simplifyToCardinality(true);
			if (recognized || (!already_cardinality && residual->isCardinality()))
				result.changed = SimpDirty::CARD;
			if (result.changed && !residual->isCardinality())
				throw std::logic_error("RoundingSat produced an invalid cardinality row");
		}
		if (!residual->isSaturated())
			throw std::logic_error("normalization produced a non-saturated residual row");
		if (result.changed) result.row.content = counter.contentOf(residual, info.source);
		return result;
	};
	auto record = [&](const Candidate& candidate) {
		for (size_t i = first; i < end; ++i)
			if (candidate.changed & metrics[i].flag) ++metrics[i].changed_rows;
	};

	bool published = false;
	for (const RowInfo* info : counter.simp_dirty_.scope_rows) {
		checkStop();
		const RowInfo& row = *info;
		unsigned changed = 0;
		if (row.group == NO_EQUALITY_GROUP) {
			if (!needs(counter, row, stage)) { skip(1); continue; }
			Candidate candidate = build(row);
			done(counter, row, stage);
			changed = candidate.changed;
			if (changed == 0) continue;
			record(candidate);

			if (!counter.simp_rows_.set(row, candidate.row.content,
					candidate.row.active, counter.decisionLevel()))
				throw std::logic_error("normalization failed to publish a residual row");
		} else {
			// Both sides use the same transaction. A missing lower side
			// leaves the upper side responsible for this group.
			if (row.side == RowSide::UPPER) {
				const int mate = counter.cmpmgr.rowBind(row.version).equality_mate;
				if (mate != clid_Undef && counter.simp_dirty_.rows[mate].in_scope) continue;
			}
			const EqGroup& group = findGroup(counter, row.group);
			const RowInfo& lower = counter.rowInfo(group.lower);
			const RowInfo& upper = counter.rowInfo(group.upper);
			if (!needs(counter, lower, stage) && !needs(counter, upper, stage)) {
				skip((lower.state == RowState::ATTACHED) + (upper.state == RowState::ATTACHED));
				continue;
			}
			Candidate low = build(lower), high = build(upper);
			done(counter, lower, stage);
			done(counter, upper, stage);
			changed = low.changed | high.changed;
			if (changed == 0) continue;
			record(low); record(high);

			if (!counter.simp_rows_.setGroup(group,
					low.row.content, low.row.active, high.row.content, high.row.active,
					counter.decisionLevel()))
				throw std::logic_error("normalization failed to publish an equality transaction");
		}
		for (size_t i = first; i < end; ++i)
			if (changed & metrics[i].flag) ++metrics[i].commits;
		published = true;
	}
	return {published ? SimpStatus::ROW_CHANGED : SimpStatus::UNCHANGED};
}

// For a*l + S >= gap and S >= lower, keep saturation and deletion separate.
static Int reducedCoefficient(Int a, const rs::BigVal& gap, const rs::BigVal& lower) {
	if (lower <= 0 || lower >= gap) return a;
	const rs::BigVal replacement = gap - lower;
	return replacement < a ? replacement.convert_to<Int>() : a;
}

SimpResult Simplifier::sc(PBcounter& counter) {
	struct Term {
		rs::Lit literal = 0;
		rs::BigCoef coefficient = 0;
	};
	struct ResidualRow {
		RowVersionID version = NO_ROW_VERSION;
		PBconstraint content{};
		std::vector<Term> terms;
		rs::BigVal gap = 0, slack = 0;
	};
	struct RowViews {
		RowVersionID version = NO_ROW_VERSION;
		ResidualRow target;
		ResidualRow helper;
	};
	struct Ratio {
		rs::BigVal numerator = 1, denominator = 1;
		bool operator<(const Ratio& other) const {
			return numerator * other.denominator < other.numerator * denominator;
		}
	};
	struct Bound {
		size_t source = 0, count = 0;
		bool ready = false;
		rs::BigVal numerator = 0;
	};

	counter.simp_stats.sc_calls++;

	std::uint64_t work = 0;
	auto build = [&](const RowInfo& info, const CurrentRow& view, bool target) {
		ResidualRow result;
		if (!view.open) return result;

		result.version = info.version;
		result.content = view.content;
		result.gap = view.content.rhs;
		result.slack = -result.gap;
		result.terms.reserve(view.content.lits.size());
		for (size_t i = 0; i < view.content.lits.size(); ++i) {
			++work;
			rs::BigCoef coefficient(view.content.coeffs[i]);
			// A helper may be saturated privately for the bound. Keep target
			// coefficients intact: SC must also work when CS is ablated.
			if (!target && coefficient > result.gap) coefficient = result.gap;
			result.slack += coefficient;
			result.terms.push_back({
					static_cast<rs::Lit>(view.content.lits[i]), coefficient});
		}
		if (target && result.slack == 0) return ResidualRow{};
		return result;
	};

	// A rewrite lies in [1, gap-1] and must strictly lower a coefficient.
	auto canShrink = [](const PBconstraint& row) {
		return row.rhs > 1 && std::any_of(row.coeffs.begin(), row.coeffs.end(),
				[](Int coefficient) { return coefficient > 1; });
	};
	// Substitution can only lower the gap or remove terms. When no stored
	// row can shrink, skip residual construction and all helper indexing.
	const auto& scoped = counter.simp_dirty_.scope_rows;
	std::vector<RowVersionID> scope;
	scope.reserve(scoped.size());
	bool has_target = false;
	for (const RowInfo* info : scoped) {
		scope.push_back(info->version);
		if (has_target) continue;
		const auto* overlay = counter.simp_rows_.find(info->version);
		if (overlay && !overlay->active) continue;
		has_target = canShrink(overlay ? overlay->content : info->content);
	}
	auto& tasks = counter.simp_sc_;
	if (tasks.scope != scope || tasks.epoch == std::numeric_limits<std::uint64_t>::max()) {
		tasks.clear();
		tasks.scope = std::move(scope);
	}
	if (!has_target) return {};

	std::vector<RowViews> rows;
	rows.reserve(scoped.size());
	for (const RowInfo* info : scoped) {
		checkStop();
		const RowInfo& row = *info;
		RowViews views;
		views.version = row.version;
		const auto target = current(counter, row);
		if (target.open) {
			// Even a row with no such target terms can be a useful helper.
			if (canShrink(target.content)) views.target = build(row, target, true);
			if (counter.simp_rows_.find(row.version))
				views.helper = build(row, current(counter, row, false), false);
			else
				views.helper = build(row, target, false);
		}
		counter.simp_stats.sc_rows += views.target.version != NO_ROW_VERSION ||
				views.helper.version != NO_ROW_VERSION;
		rows.emplace_back(std::move(views));
	}

	auto same = [](const PBconstraint& left, const PBconstraint& right) {
		return left.rhs == right.rhs && left.lits == right.lits && left.coeffs == right.coeffs;
	};
	// Only a target change invalidates all of its old pair checks. A helper
	// change wakes unchanged targets through its epoch, including reactivation.
	bool helper_changed = false;
	for (const auto& views : rows) {
		auto& task = tasks.rows[views.version];
		const bool target_open = views.target.version != NO_ROW_VERSION;
		const bool helper_open = views.helper.version != NO_ROW_VERSION;
		if (target_open != task.target_open || (target_open && !same(views.target.content, task.target))) {
			task.target_open = target_open;
			task.target = target_open ? views.target.content : PBconstraint{};
			task.checked = 0;
		}
		if (helper_open != task.helper_open || (helper_open && !same(views.helper.content, task.helper))) {
			task.helper_open = helper_open;
			task.helper = helper_open ? views.helper.content : PBconstraint{};
			task.helper_epoch = tasks.epoch + 1;
			helper_changed = true;
		}
	}
	if (helper_changed) ++tasks.epoch;

	// New/changed targets need every helper. Previously completed targets
	// need only helpers newer than their last complete sweep. Build both
	// incidence views in one pass, without retaining a quadratic pair table.
	bool all_helpers = false;
	std::uint64_t oldest = tasks.epoch;
	for (const auto& views : rows) {
		if (views.target.version == NO_ROW_VERSION) continue;
		const auto checked = tasks.rows.at(views.version).checked;
		if (checked == 0) all_helpers = true;
		else oldest = std::min(oldest, checked);
	}
	if (!all_helpers && oldest == tasks.epoch) {
		counter.simp_stats.sc_work += work;
		return {};
	}
	struct Occurrence {
		size_t row;
		const Term* term;
	};
	std::unordered_map<rs::Var, std::vector<Occurrence>> occurrences, recent;
	for (size_t i = 0; i < rows.size(); ++i) {
		const auto& helper = rows[i].helper;
		if (helper.version == NO_ROW_VERSION) continue;
		const bool changed = tasks.rows.at(helper.version).helper_epoch > oldest;
		if (!all_helpers && !changed) continue;
		for (const auto& term : helper.terms) {
			++work;
			const rs::Var variable = rs::toVar(term.literal);
			if (all_helpers) occurrences[variable].push_back({i, &term});
			if (changed) recent[variable].push_back({i, &term});
		}
	}

	struct Overlap {
		size_t count = 0;
		rs::BigVal same_sign_weight = 0;
	};
	std::vector<Overlap> overlap(rows.size());
	std::vector<size_t> target_position(counter.Pos.size());
	std::vector<size_t> touched;
	std::vector<std::pair<size_t, size_t>> candidates;
	SimpStatus status = SimpStatus::UNCHANGED;
	for (RowViews& target_views : rows) {
		checkStop();
		ResidualRow& target = target_views.target;
		if (target.version == NO_ROW_VERSION) continue;
		auto& task = tasks.rows.at(target_views.version);
		if (task.checked == tasks.epoch) continue;
		const auto& index = task.checked == 0 ? occurrences : recent;
		touched.clear();
		for (const Term& term : target.terms) {
			const auto found = index.find(rs::toVar(term.literal));
			if (found == index.end()) continue;
			for (const auto& hit : found->second) {
				++work;
				++counter.simp_stats.sc_occurrences;
				const auto& helper = rows[hit.row].helper;
				if (helper.version == target.version) continue;
				if (task.checked && tasks.rows.at(helper.version).helper_epoch <= task.checked) continue;
				auto& match = overlap[hit.row];
				if (match.count == 0) touched.push_back(hit.row);
				++match.count;
				if (term.literal == hit.term->literal)
					match.same_sign_weight += hit.term->coefficient;
			}
		}
		candidates.clear();
		for (size_t other : touched) {
			auto& match = overlap[other];
			// Each bonus is at most p*b. If their sum cannot exceed
			// p*slack, no multiplier or excluded term can give a positive bound.
			if (match.same_sign_weight > rows[other].helper.slack)
				candidates.emplace_back(other, match.count);
			match = {};
		}
		if (candidates.empty()) {
			task.checked = tasks.epoch;
			continue;
		}
		counter.simp_stats.sc_candidates += candidates.size();
		auto better = [&](const auto& left, const auto& right) {
			const size_t left_union = target.terms.size() +
					rows[left.first].helper.terms.size() - left.second;
			const size_t right_union = target.terms.size() +
					rows[right.first].helper.terms.size() - right.second;
			const uint64_t lhs = uint64_t(left.second) * right_union;
			const uint64_t rhs = uint64_t(right.second) * left_union;
			if (lhs != rhs) return lhs > rhs;
			return rows[left.first].helper.version < rows[right.first].helper.version;
		};
		std::sort(candidates.begin(), candidates.end(), better);
		// The literal comparison below also rejects stale positions from prior targets.
		for (size_t i = 0; i < target.terms.size(); ++i)
			target_position[rs::toVar(target.terms[i].literal)] = i;
		std::vector<const Term*> matching(target.terms.size());
		std::vector<size_t> shared;
		size_t shortened = 0;
		for (const auto& candidate : candidates) {
			checkStop();
			const ResidualRow& helper = rows[candidate.first].helper;
			counter.simp_stats.sc_pairs++;
			for (size_t i : shared) matching[i] = nullptr;
			shared.clear();
			for (const auto& term : helper.terms) {
				++work;
				const size_t i = target_position[rs::toVar(term.literal)];
				if (i < target.terms.size() && target.terms[i].literal == term.literal) {
					matching[i] = &term;
					shared.push_back(i);
				}
			}

			// For multiplier p/q, min(q*S - p*H) starts at -p*sum(H).
			// Each shared identical literal adds min(q*a, p*b); opposing
			// literals add zero. Excluding a term only removes its own bonus.
			std::map<Ratio, Bound> bounds;
			bounds[Ratio{}].count = 2; // 1/1 is always available
			for (size_t i : shared) {
				const rs::BigVal a(target.terms[i].coefficient), b(matching[i]->coefficient);
				const rs::BigVal divisor = rs::aux::gcd(a, b);
				auto& entry = bounds[{a / divisor, b / divisor}];
				entry.source = i;
				++entry.count;
			}
			auto bonus = [&](size_t i, const Ratio& ratio) -> rs::BigVal {
				const rs::BigVal a = ratio.denominator * target.terms[i].coefficient;
				const rs::BigVal b = ratio.numerator * matching[i]->coefficient;
				return std::min(a, b);
			};
			// Excluding any unmatched term leaves exactly the same bound.
			rs::BigVal unmatched_bound = -1;
			auto lowerBound = [&](size_t excluded) {
				if (!matching[excluded] && unmatched_bound >= 0) return unmatched_bound;
				rs::BigVal best = 0;
				for (auto& [ratio, bound] : bounds) {
					if (bound.count == 1 && bound.source == excluded) continue;
					counter.simp_stats.sc_lambdas++;
					++work;
					if (!bound.ready) {
						bound.numerator = -ratio.numerator * helper.slack;
						for (size_t i : shared) bound.numerator += bonus(i, ratio);
						work += shared.size();
						bound.ready = true;
					}
					rs::BigVal numerator = bound.numerator;
					if (matching[excluded]) numerator -= bonus(excluded, ratio);
					const rs::BigVal lower = rs::aux::ceildiv_safe(numerator, ratio.denominator);
					if (lower > best) best = lower;
				}
				if (!matching[excluded]) unmatched_bound = best;
				return best;
			};
			for (size_t excluded = 0; excluded < target.terms.size(); ++excluded) {
				const Int previous = target.content.coeffs[excluded];
				if (previous == 1) continue;
				const Int replacement = reducedCoefficient(previous, target.gap, lowerBound(excluded));
				if (replacement == previous) continue;
				target.content.coeffs[excluded] = replacement;
				target.terms[excluded].coefficient = replacement;
				target.slack -= previous - replacement;
				assert(target.slack >= 0);
				++shortened;
				if (target.slack == 0) break;
				if (matching[excluded]) {
					unmatched_bound = -1;
					// Retain the current ratio set for this pair. Each
					// ratio remains a valid bound multiplier after a rewrite.
					for (auto& [ratio, bound] : bounds) {
						if (!bound.ready) continue;
						const rs::BigVal old_left = ratio.denominator * previous;
						const rs::BigVal right = ratio.numerator * matching[excluded]->coefficient;
						bound.numerator += bonus(excluded, ratio) - std::min(old_left, right);
						++work;
					}
				}
			}
			if (target.slack == 0) break;
		}
		if (shortened == 0) {
			task.checked = tasks.epoch;
			continue;
		}

		rewrite(counter, counter.rowInfo(target.version), target.content);
		counter.simp_stats.sc_proposals += shortened;
		counter.simp_stats.sc_revalidations += shortened;
		counter.simp_stats.sc_coefficients += shortened;
		++counter.simp_stats.sc_changed_rows;
		++counter.simp_stats.sc_commits;
		status = SimpStatus::ROW_CHANGED;
		task.checked = 0; // the new coefficients can introduce different ratios
	}
	counter.simp_stats.sc_work += work;
	return {status};
}

SimpResult Simplifier::sclp(PBcounter& counter) {
	auto& stats = counter.simp_stats;
	SimpClock clock(stats.sclp_seconds);
	auto open_rows = LpSystem::rowsForModel(counter);
	if (open_rows.empty()) return {};
	++stats.sclp_calls;
	// Unit coefficients cannot be shortened. Keep these rows as helpers
	// whenever another row has a non-unit coefficient.
	if (std::all_of(open_rows.begin(), open_rows.end(),
			[](const auto& row) { return row.residual.coeffs.front() == 1; })) return {};
	GlpkOutput glpk_output;
	LpSystem system(counter, "SC-LP", std::move(open_rows), stats.sclp_rows,
			stats.sclp_work, stats.sclp_numeric_rejected);
	auto& [local, rows, model, lp] = system;
	const auto& columns = local.columns;
	if (!lp) return {};
	LpParameters parameters;

	SimpStatus status = SimpStatus::UNCHANGED;
	std::vector<int> matrix_columns(1);
	std::vector<double> matrix_values(1);
	for (size_t target = 0; target < rows.size(); ++target) {
		checkStop();
		++stats.sclp_targets;
		auto& target_row = rows[target];
		auto& residual = target_row.residual;
		auto& objective = model[target];
		const rs::BigVal gap(residual.rhs);
		rs::BigVal offset = gap - objective.degree;
		rs::BigVal full_total = 0;
		for (Int coefficient : residual.coeffs) full_total += coefficient;
		glp_set_row_bnds(lp.get(), target + 1, GLP_FR, 0.0, 0.0);
		for (const auto& [column, value] : objective.terms)
			glp_set_obj_coef(lp.get(), column, value.convert_to<double>());

		size_t shortened = 0;
		bool helpers_feasible = false;
		for (size_t excluded = 0; excluded < residual.lits.size(); ++excluded) {
			if (helpers_feasible && full_total == gap) break;
			++stats.sclp_terms;
			if (gap == 1 || residual.coeffs[excluded] == 1) continue;
			const rs::Lit literal = residual.lits[excluded];
			const Int coefficient = residual.coeffs[excluded];
			const int column = columns.at(rs::toVar(literal));
			const rs::BigVal constant = literal > 0 ? offset : rs::BigVal(offset - coefficient);
			const rs::BigVal total = full_total - coefficient;
			if (!exactDouble(total + constant)) {
				++stats.sclp_numeric_rejected;
				continue;
			}
			auto& objective_coefficient = objective.terms.at(column);
			glp_set_obj_coef(lp.get(), column, 0.0);
			++stats.sclp_lp_calls;
			const LpResult minimum = optimize(lp.get(), parameters, GLP_MIN,
					stats.sclp_glpk_seconds, -constant.convert_to<double>());
			glp_set_obj_coef(lp.get(), column, objective_coefficient.convert_to<double>());
			if (minimum.state == LpState::INFEASIBLE) {
				if (helpers_feasible) {
					++stats.sclp_numeric_rejected;
					return {status}; // same feasible region, only the objective changed
				}
				++stats.sclp_conflicts;
				return SimpResult::failure(ConflictKind::ScHelpers, system.premises(target));
			}
			if (minimum.state != LpState::BOUNDED) {
				++stats.sclp_unknown;
				continue;
			}
			helpers_feasible = true;
			rs::BigVal lower = 0;
			if (!integerObjective(minimum.objective + constant.convert_to<double>(), lower) ||
					lower < 0 || lower > total) {
				++stats.sclp_numeric_rejected;
				continue;
			}
			const Int replacement = reducedCoefficient(coefficient, gap, lower);
			if (replacement == coefficient) continue;
			++stats.sclp_candidates;

			const Int decrease = coefficient - replacement;
			residual.coeffs[excluded] = replacement;
			full_total -= decrease;
			assert(full_total >= gap);
			if (literal > 0) objective_coefficient -= decrease;
			else {
				objective_coefficient += decrease;
				offset -= decrease;
			}
			glp_set_obj_coef(lp.get(), column, objective_coefficient.convert_to<double>());
			++shortened;
		}

		for (const auto& term : objective.terms) glp_set_obj_coef(lp.get(), term.first, 0.0);
		if (shortened != 0) {
			stats.sclp_coefficients += shortened;
			rewrite(counter, counter.rowInfo(target_row.version), residual);
			counter.numeric_overlay_level_ = std::min(counter.numeric_overlay_level_,
					counter.decisionLevel());
			++stats.sclp_commits;
			status = SimpStatus::ROW_CHANGED;

			objective.degree = gap - offset;
			matrix_columns.resize(1);
			matrix_values.resize(1);
			for (const auto& [column, coefficient] : objective.terms) {
				matrix_columns.push_back(column);
				matrix_values.push_back(coefficient.convert_to<double>());
			}
			glp_set_mat_row(lp.get(), target + 1, objective.terms.size(),
					matrix_columns.data(), matrix_values.data());
		}
		glp_set_row_bnds(lp.get(), target + 1, GLP_LO, objective.degree.convert_to<double>(), 0.0);
	}
	return {status};
}

SimpResult Simplifier::rpr(PBcounter& counter) {
	if (counter.config.disabled(SimpRule::RPR)) return {};
	counter.simp_stats.rpr_calls++;

	struct NormalizedRow {
		RowVersionID version = NO_ROW_VERSION;
		EqualityGroupID group = NO_EQUALITY_GROUP;
		std::vector<std::pair<Int, Int>> terms;
		rs::BigVal degree = 0; // lower/upper bound on the oriented primitive LHS
		std::uint64_t hash = 1469598103934665603ULL;
		bool upper = false;
		bool helper_safe = false;
	};
	auto normalize = [&](const RowInfo& info, NormalizedRow& result) {
		const CurrentRow row = current(counter, info);
		if (!row.open) return false;
		result.version = info.version;
		result.group = info.group;
		result.helper_safe = counter.simp_rows_.find(info.version) == nullptr;
		result.terms.reserve(row.content.lits.size());
		for (size_t i = 0; i < row.content.lits.size(); ++i)
			result.terms.emplace_back(row.content.lits[i], row.content.coeffs[i]);
		result.degree = normalizePrimitiveRow(result.terms, row.content.rhs);
		// Orient the smallest variable positively. Complementing all literals
		// turns g*L >= d into L' <= sum(a/g) - ceil(d/g).
		result.upper = result.terms.front().first < 0;
		if (result.upper) {
			rs::BigVal total = 0;
			for (auto& term : result.terms) {
				term.first = -term.first;
				total += term.second;
			}
			result.degree = total - result.degree;
		}

		auto mix = [&](std::uint64_t value) {
			result.hash ^= value;
			result.hash *= 1099511628211ULL;
		};
		mix(result.terms.size());
		for (const auto& term : result.terms) {
			mix(static_cast<std::uint64_t>(term.first));
			mix(static_cast<std::uint64_t>(term.second));
		}
		return true;
	};
	std::vector<NormalizedRow> rows;
	for (const RowInfo* metadata : counter.simp_dirty_.scope_rows) {
		checkStop();
		const RowInfo& info = *metadata;
		NormalizedRow row;
		if (!normalize(info, row)) continue;
		counter.simp_stats.rpr_rows++;
		if (info.group != NO_EQUALITY_GROUP) counter.simp_stats.rpr_equality_rows++;
		rows.emplace_back(std::move(row));
	}
	// rows is now complete and never resized: pointer keys stay valid.
	// Full direction equality makes fingerprint collisions harmless.
	struct DirectionHash {
		size_t operator()(const NormalizedRow* row) const { return row->hash; }
	};
	struct DirectionEqual {
		bool operator()(const NormalizedRow* left, const NormalizedRow* right) const {
			return left == right || left->terms == right->terms;
		}
	};
	std::unordered_map<const NormalizedRow*, size_t, DirectionHash, DirectionEqual> directions;
	std::vector<std::vector<const NormalizedRow*>> groups;
	directions.reserve(rows.size());
	for (const auto& row : rows) {
		checkStop();
		const auto inserted = directions.emplace(&row, groups.size());
		if (inserted.second) groups.emplace_back();
		groups[inserted.first->second].push_back(&row);
	}
	auto stronger = [](const NormalizedRow& left, const NormalizedRow& right) {
		if (left.degree != right.degree)
			return left.upper ? left.degree < right.degree : left.degree > right.degree;
		return left.version < right.version;
	};
	auto sameGroup = [](const NormalizedRow& left, const NormalizedRow& right) {
		return left.group != NO_EQUALITY_GROUP && left.group == right.group;
	};
	std::vector<const NormalizedRow*> deletions;
	std::unordered_set<const NormalizedRow*> removed, retained;
	// Preserve input order between groups rather than hash-table iteration order.
	for (const auto& group : groups) {
		checkStop();
		if (group.size() < 2) continue;
		// One strongest bound per side suffices for an interval conflict.
		// Deletion additionally needs a safe helper outside the target's group.
		const NormalizedRow* strongest[2] = {};
		const NormalizedRow* safe[2] = {};
		const NormalizedRow* alternate[2] = {};
		for (const auto* member : group) {
			const auto& row = *member;
			const unsigned side = row.upper;
			if (!strongest[side] || stronger(row, *strongest[side])) strongest[side] = &row;
			if (row.helper_safe && (!safe[side] || stronger(row, *safe[side]))) safe[side] = &row;
		}
		if (strongest[0] && strongest[1]) {
			counter.simp_stats.rpr_pairs++;
			counter.simp_stats.rpr_opposite_pairs++;
			if (strongest[0]->degree > strongest[1]->degree) {
				++counter.simp_stats.rpr_proposals;
				++counter.simp_stats.rpr_revalidations;
				++counter.simp_stats.rpr_conflicts;
				return SimpResult::failure(ConflictKind::RprBounds,
						{strongest[0]->version, strongest[1]->version});
			}
		}
		for (const auto* member : group) {
			const auto& row = *member;
			const unsigned side = row.upper;
			if (!row.helper_safe || &row == safe[side] || sameGroup(row, *safe[side])) continue;
			if (!alternate[side] || stronger(row, *alternate[side])) alternate[side] = &row;
		}
		for (const auto* member : group) {
			const auto& target = *member;
			const auto* helper = safe[target.upper];
			if (helper && (&target == helper || sameGroup(target, *helper)))
				helper = alternate[target.upper];
			if (!helper || retained.count(&target) || removed.count(helper)) continue;
			counter.simp_stats.rpr_pairs++;
			if (!stronger(*helper, target) && helper->degree != target.degree) continue;
			if (helper->degree == target.degree && target.helper_safe &&
					helper->version > target.version) continue;
			deletions.push_back(&target);
			removed.insert(&target);
			retained.insert(helper);
		}
	}
	// Each deleted row has a witness that survives this batch.
	for (const auto* target : deletions) {
		checkStop();
		deactivate(counter, counter.rowInfo(target->version));
		++counter.simp_stats.rpr_proposals;
		++counter.simp_stats.rpr_revalidations;
		++counter.simp_stats.rpr_removed_rows;
		++counter.simp_stats.rpr_commits;
	}
	return {deletions.empty() ? SimpStatus::UNCHANGED : SimpStatus::ROW_REMOVED};
}

using RowBits = boost::dynamic_bitset<std::uint64_t>;

// Keep dense literal postings within linear space on sparse inputs.
static bool fitsPostings(size_t rows, size_t literals, size_t terms) {
	return rows && literals <= terms / ((rows + 63) / 64);
}

SimpResult Simplifier::rsr(PBcounter& counter) {
	if (counter.config.disabled(SimpRule::RSR)) return {};
	counter.simp_stats.rsr_calls++;

	struct Row {
		RowVersionID version = NO_ROW_VERSION;
		EqualityGroupID group = NO_EQUALITY_GROUP;
		std::vector<std::pair<Int, Int>> terms;
		rs::BigVal degree = 0, slack = 0;
		bool active = true, helper_safe = false, indexed = false;
	};
	auto build = [&](const RowInfo& info, Row& result) {
		const CurrentRow current_row = current(counter, info);
		if (!current_row.open) return false;
		result.version = info.version;
		result.group = info.group;
		result.terms.reserve(current_row.content.lits.size());
		result.degree = current_row.content.rhs;
		result.slack = -result.degree;
		for (size_t i = 0; i < current_row.content.lits.size(); ++i) {
			result.terms.emplace_back(current_row.content.lits[i], current_row.content.coeffs[i]);
			result.slack += current_row.content.coeffs[i];
		}
		result.helper_safe = counter.simp_rows_.find(info.version) == nullptr;
		return true;
	};
	std::vector<Row> rows;
	for (const RowInfo* metadata : counter.simp_dirty_.scope_rows) {
		checkStop();
		const RowInfo& info = *metadata;
		Row row;
		if (!build(info, row)) continue;
		counter.simp_stats.rsr_rows++;
		if (info.group != NO_EQUALITY_GROUP)
			counter.simp_stats.rsr_equality_rows++;
		rows.emplace_back(std::move(row));
	}

	bool changed = false;
	auto remove = [&](Row& target) {
		deactivate(counter, counter.rowInfo(target.version));
		target.active = false;
		changed = true;
		++counter.simp_stats.rsr_proposals;
		++counter.simp_stats.rsr_revalidations;
		++counter.simp_stats.rsr_removed_rows;
		++counter.simp_stats.rsr_commits;
	};
	if (counter.config.indexed_redundancy) {
		// A single true literal suffices iff every weight reaches the
		// positive degree. Intersect signed postings to get all supersets.
		// Keep original weights for mixed PB pairs and preserve output order.
		std::vector<size_t> ids;
		std::unordered_map<Int, RowBits> postings;
		size_t terms = 0;
		for (size_t i = 0; i < rows.size(); ++i) {
			const auto& row = rows[i];
			if (!row.helper_safe || row.group != NO_EQUALITY_GROUP ||
					row.terms.empty() || row.degree <= 0) continue;
			if (!std::all_of(row.terms.begin(), row.terms.end(),
					[&](const auto& term) { return term.second >= row.degree; })) continue;
			ids.push_back(i);
			terms += row.terms.size();
			for (const auto& term : row.terms) postings.try_emplace(term.first);
		}
		// Bound index storage to two 64-bit words per term. If the index
		// would be larger, the general PB pass below handles these rows.
		if (ids.size() > 1 && fitsPostings(ids.size(), postings.size(), 2 * terms)) {
			std::sort(ids.begin(), ids.end(), [&](size_t i, size_t j) {
				if (rows[i].terms.size() != rows[j].terms.size())
					return rows[i].terms.size() < rows[j].terms.size();
				return rows[i].version < rows[j].version;
			});
			for (auto& entry : postings) entry.second.resize(ids.size());
			for (size_t i = 0; i < ids.size(); ++i) {
				auto& row = rows[ids[i]];
				row.indexed = true;
				for (const auto& term : row.terms) postings.at(term.first).set(i);
			}
			RowBits pending(ids.size()), supersets;
			pending.set();
			for (size_t i = 0; i < ids.size(); ++i) {
				checkStop();
				if (!pending[i]) continue;
				// Shorter clauses and the first copy of a duplicate win.
				pending.reset(i);
				const auto& clause = rows[ids[i]].terms;
				supersets = postings.at(clause.front().first);
				supersets &= pending;
				for (size_t k = 1; k < clause.size() && supersets.any(); ++k)
					supersets &= postings.at(clause[k].first);
				pending -= supersets;
				for (size_t j = supersets.find_first(); j != RowBits::npos; j = supersets.find_next(j))
					remove(rows[ids[j]]);
			}
			if (ids.size() == rows.size())
				return {changed ? SimpStatus::ROW_REMOVED : SimpStatus::UNCHANGED};
		}
	}

	// Accumulate overlap directly from signed-literal postings. Each matching
	// pair of terms contributes min(a_i, b_i), once for both directions.
	struct Posting {
		size_t row;
		Int coefficient;
	};
	std::unordered_map<Int, std::vector<Posting>> general_postings, clause_postings;
	for (size_t i = 0; i < rows.size(); ++i) {
		if (!rows[i].active) continue;
		for (const auto& [lit, coefficient] : rows[i].terms)
			(rows[i].indexed ? clause_postings : general_postings)[lit].push_back({i, coefficient});
	}

	std::vector<size_t> seen(rows.size(), rows.size());
	std::vector<rs::BigVal> overlap(rows.size());
	std::vector<size_t> candidates;
	std::uint64_t work = 0;
	auto canHelp = [&](const Row& row) {
		return row.helper_safe && (row.group == NO_EQUALITY_GROUP ||
				counter.simp_rows_.find(row.version) == nullptr);
	};
	for (size_t i = 0; i < rows.size(); ++i) {
		checkStop();
		if (!rows[i].active) continue;
		candidates.clear();
		auto accumulate = [&](const auto& index, Int lit, Int coefficient) {
			const auto found = index.find(lit);
			if (found == index.end()) return;
			const auto& list = found->second;
			for (auto it = std::upper_bound(list.begin(), list.end(), i,
					[](size_t index, const Posting& entry) { return index < entry.row; });
					it != list.end(); ++it) {
				++work;
				const size_t j = it->row;
				if (!rows[j].active) continue;
				if (seen[j] != i) {
					seen[j] = i;
					overlap[j] = 0;
					candidates.push_back(j);
				}
				overlap[j] += std::min(coefficient, it->coefficient);
			}
		};
		for (const auto& [lit, coefficient] : rows[i].terms) {
			accumulate(general_postings, lit, coefficient);
			// Only indexed/indexed pairs have already been settled.
			if (!rows[i].indexed && !clause_postings.empty()) accumulate(clause_postings, lit, coefficient);
		}
		if (!std::is_sorted(candidates.begin(), candidates.end()))
			std::sort(candidates.begin(), candidates.end());
		for (size_t j : candidates) {
			checkStop();
			if (rows[i].group != NO_EQUALITY_GROUP && rows[i].group == rows[j].group)
				continue;
			++counter.simp_stats.rsr_pairs;
			const bool left = canHelp(rows[i]), right = canHelp(rows[j]);
			counter.simp_stats.rsr_checks += left + right;
			const bool first = left && overlap[j] >= rows[j].degree + rows[i].slack;
			const bool second = right && overlap[j] >= rows[i].degree + rows[j].slack;
			if (!first && !second) continue;
			// Each deletion uses a currently active witness. Subsequent
			// deletions may remove witnesses only after their own check.
			const bool keep_first = first && (!second || rows[i].version < rows[j].version);
			Row& target = rows[keep_first ? j : i];
			remove(target);
			if (!rows[i].active) break;
		}
	}
	counter.simp_stats.rsr_work += work;
	return {changed ? SimpStatus::ROW_REMOVED : SimpStatus::UNCHANGED};
}

// Positive clauses, optionally with a single global sum(x) <= bound.
// A witness refutes redundancy only. Failure always leaves the original
// proof enabled. Local variables are dense, and residual rows canonical.
template<class Rows>
static void clauseWitnesses(const Rows& rows, size_t n, bool try_rir,
		std::vector<bool>& skip_rup, std::unordered_set<RowVersionID>& skip_lp) {
	size_t bound = n, cap = rows.size(), terms = 0;
	bool half_feasible = true;
	for (size_t i = 0; i < rows.size(); ++i) {
		const auto& row = rows[i].target;
		if (row.lits.empty() || !std::all_of(row.coeffs.begin(), row.coeffs.end(),
				[](Int weight) { return weight == 1; })) return;
		if (row.rhs == 1 && std::all_of(row.lits.begin(), row.lits.end(), [](Int x) { return x > 0; })) {
			terms += row.lits.size();
			if (row.lits.size() < 2) half_feasible = false;
		} else {
			if (cap != rows.size() || row.lits.size() != n || row.rhs <= 0 ||
					static_cast<size_t>(row.rhs) > n ||
					!std::all_of(row.lits.begin(), row.lits.end(), [](Int x) { return x < 0; })) return;
			cap = i;
			bound = n - row.rhs;
		}
	}
	if (!fitsPostings(rows.size(), n, terms)) return;
	// RIR-LP can also discover global conflict. Only bypass that test
	// when x = 1/2 satisfies the entire relaxation, including the cap.
	const bool use_lp = try_rir && half_feasible && n <= 2 * bound;
	std::vector<RowBits> hits(n + 1, RowBits(rows.size()));
	RowBits clauses(rows.size());
	for (size_t i = 0; i < rows.size(); ++i) {
		if (i == cap) continue;
		clauses.set(i);
		for (Int x : rows[i].target.lits) hits[x].set(i);
	}
	std::vector<bool> forbidden(n + 1);
	RowBits missing, once(rows.size()), fresh;
	auto allowed = [&](size_t j) {
		for (Int x : rows[j].target.lits)
			if (!forbidden[x]) return x;
		return Int(0);
	};
	for (size_t i = 0; i < rows.size(); ++i) {
		checkStop();
		if (i == cap) {
			// All ones violate only the upper bound.
			skip_rup[i] = true;
			if (use_lp) skip_lp.insert(rows[i].version);
			continue;
		}
		const auto& target = rows[i].target.lits;
		for (Int x : target) forbidden[x] = true;
		// Set the target to zero. Greedily cover each remaining clause
		// with one true variable, leaving all unselected variables false.
		missing = clauses;
		missing.reset(i);
		for (size_t used = 0; used < bound; ++used) {
			const size_t j = missing.find_first();
			if (j == RowBits::npos) break;
			const Int x = allowed(j);
			if (!x) break;
			missing -= hits[x];
		}
		skip_rup[i] = missing.none();
		bool witness = skip_rup[i];
		if (!witness && use_lp) {
			// Only for LP: give each outside variable 1/2. Helpers with
			// exactly one outside variable force it to 1. Count it once
			// even if many helpers force it. Check the cap in half units.
			missing = clauses;
			missing.reset(i);
			once.reset();
			for (size_t x = 1; x <= n; ++x) {
				if (forbidden[x]) continue;
				once -= hits[x];
				fresh = missing;
				fresh &= hits[x];
				once |= fresh;
				missing -= hits[x];
			}
			size_t twice_sum = n - target.size();
			while (twice_sum <= 2 * bound && once.any()) {
				const Int x = allowed(once.find_first());
				once -= hits[x];
				++twice_sum;
			}
			witness = missing.none() && twice_sum <= 2 * bound;
		}
		if (witness && use_lp) skip_lp.insert(rows[i].version);
		for (Int x : target) forbidden[x] = false;
	}
}

// E-W uses the number of rows at the end of RUP for the whole LP pass.
// A narrow row can still be a premise for every eligible target.
struct Simplifier::RirInput {
	std::vector<LpSystem::Row> rows;
	std::unordered_set<RowVersionID> witnessed;

	static bool eligible(size_t m, std::uint64_t kc, size_t width) {
		return m >= 2 && (m <= kc || m <= width);
	}
};

SimpResult Simplifier::rup(PBcounter& counter, RirInput& input) {
	if (counter.config.disabled(SimpRule::RUP)) return {};
	counter.simp_stats.rup_calls++;

	struct Row {
		RowVersionID version = NO_ROW_VERSION;
		EqualityGroupID group = NO_EQUALITY_GROUP;
		PBconstraint target;
		rs::BigVal threshold = 0, remaining = 0;
		size_t last_proof = SIZE_MAX;
		bool removed = false;
	};

#ifndef NDEBUG
	const Component* component = &counter.cmpmgr.topComponent();
	const auto trail_before = counter.trail;
	auto revision = counter.simp_rows_.nextRevision();
	const auto undos = counter.simp_rows_.undos();
	const auto level = counter.decisionLevel();
#endif

	std::vector<Row> rows;
	std::unordered_map<rs::Var, rs::Var> local_variables;
	size_t max_width = 0;
	for (const RowInfo* info : counter.simp_dirty_.scope_rows) {
		checkStop();
		auto target = current(counter, *info);
		if (!target.open) continue;
		max_width = std::max(max_width, target.content.lits.size());
		++counter.simp_stats.rup_rows;
		if (info->group != NO_EQUALITY_GROUP) ++counter.simp_stats.rup_equality_rows;
		for (Int& term : target.content.lits) {
			const rs::Lit literal = static_cast<rs::Lit>(term);
			const auto inserted = local_variables.emplace(rs::toVar(literal), local_variables.size() + 1);
			term = literal > 0 ? inserted.first->second : -inserted.first->second;
		}
		rows.push_back({info->version, info->group, std::move(target.content)});
	}
	counter.simp_stats.rup_variables = std::max<std::uint64_t>(
			counter.simp_stats.rup_variables, local_variables.size());

	size_t remaining = rows.size();
	const auto kc = counter.pbins.root.kc;
	const bool enable_rir = !counter.config.disabled(SimpRule::RIRLP);
	// RUP only deactivates rows. Hand off the surviving residuals in their
	// original order, undoing the private dense numbering only if needed.
	auto publish = [&]() {
		if (!enable_rir || !RirInput::eligible(remaining, kc, max_width)) return;
		std::vector<rs::Var> original(local_variables.size() + 1);
		for (const auto& [variable, local] : local_variables) original[local] = variable;
		input.rows.reserve(remaining);
		for (auto& row : rows) {
			if (row.removed) continue;
			checkStop();
			for (Int& lit : row.target.lits)
				lit = lit > 0 ? original[lit] : -original[-lit];
			input.rows.push_back({row.version, std::move(row.target)});
		}
		assert(input.rows.size() == remaining);
	};
	std::vector<bool> skip_rup;
	if (counter.config.indexed_redundancy && rows.size() > 1) {
		skip_rup.resize(rows.size());
		// Do not spend time constructing LP-only witnesses on a large
		// system. RUP may still shrink it below Kc, so decide again after RUP.
		const bool try_rir = enable_rir && RirInput::eligible(remaining, kc, max_width);
		clauseWitnesses(rows, local_variables.size(), try_rir, skip_rup, input.witnessed);
		if (std::all_of(skip_rup.begin(), skip_rup.end(), [](bool skip) { return skip; })) {
			counter.simp_stats.rup_targets += rows.size();
			publish();
			return {};
		}
	}

	// A PB row cannot propagate until its remaining slack falls below
	// its largest coefficient. Index the literals that can cause this.
	struct Posting {
		size_t row;
		Int weight;
	};
	const auto n = static_cast<int>(local_variables.size());
	std::vector<std::vector<Posting>> falsified(2 * local_variables.size() + 1);
	std::vector<size_t> initial;
	for (size_t i = 0; i < rows.size(); ++i) {
		checkStop();
		Row& row = rows[i];
		if (counter.simp_rows_.find(row.version)) continue;
		const auto& constraint = row.target;
		row.threshold = -rs::BigVal(constraint.rhs) - constraint.coeffs.front();
		for (Int weight : constraint.coeffs) row.threshold += weight;
		if (row.threshold < 0) {
			initial.push_back(i);
			continue;
		}
		for (size_t k = 0; k < constraint.lits.size(); ++k)
			falsified[n - constraint.lits[k]].push_back({i, constraint.coeffs[k]});
	}
	auto prove = [&](size_t target) {
		// Negating sum(a*l) >= b gives a row with slack b-1. Without
		// any initial unit on either side, propagation cannot start.
		const auto& target_row = rows[target].target;
		if (initial.empty() && target_row.coeffs.front() < target_row.rhs) return false;
		struct RestoreStats {
			rs::Stats saved;
			~RestoreStats() { rs::stats = saved; }
		} restore{rs::stats};
		ProofSolver proof;
		proof.setNbVars(n, true);
		counter.simp_stats.rup_work += target_row.lits.size();
		if (proof.conflict(target_row, true)) return true;
		auto attach = [&](size_t i) {
			const Row& helper = rows[i];
			if (i == target || helper.removed) return false;
			if (helper.group != NO_EQUALITY_GROUP && counter.simp_rows_.find(helper.version))
				return false;
			counter.simp_stats.rup_work += helper.target.lits.size();
			return proof.conflict(helper.target, false);
		};
		for (size_t i : initial) {
			checkStop();
			if (attach(i)) return true;
		}
		// Attaching a helper can append assignments. Read by index so a
		// growing proof trail never invalidates an iterator.
		const auto& trail = proof.assignments();
		for (size_t k = 0; k < trail.size(); ++k) {
			checkStop();
			for (const auto& hit : falsified[n + trail[k]]) {
				Row& row = rows[hit.row];
				if (row.last_proof != target) {
					row.last_proof = target;
					row.remaining = row.threshold;
				}
				if (row.remaining < 0) continue; // already handled in this proof
				row.remaining -= hit.weight;
				if (row.remaining < 0 && attach(hit.row)) return true;
			}
		}
		return false;
	};

	bool changed = false;
	// Track only survivors, including rows skipped by a Boolean witness.
	max_width = 0;
	for (size_t i = 0; i < rows.size(); ++i) {
		checkStop();
		++counter.simp_stats.rup_targets;
		const bool check = skip_rup.empty() || !skip_rup[i];
		if (check) ++counter.simp_stats.rup_checks;
		if (!check || !prove(i)) {
			max_width = std::max(max_width, rows[i].target.lits.size());
			continue;
		}
		++counter.simp_stats.rup_proofs;
		++counter.simp_stats.rup_revalidations;
#ifndef NDEBUG
		if (&counter.cmpmgr.topComponent() != component || counter.trail != trail_before ||
				counter.qhead != static_cast<int>(counter.trail.size()) ||
				counter.decisionLevel() != level ||
				counter.simp_rows_.nextRevision() != revision || counter.simp_rows_.undos() != undos)
			throw std::logic_error("RUP proof changed the search node");
#endif
		deactivate(counter, counter.rowInfo(rows[i].version));
		rows[i].removed = true;
#ifndef NDEBUG
		revision = counter.simp_rows_.nextRevision();
#endif
		++counter.simp_stats.rup_removed_rows;
		++counter.simp_stats.rup_commits;
		changed = true;
		if (--remaining == 1) break;
	}
	publish();
	return {changed ? SimpStatus::ROW_REMOVED : SimpStatus::UNCHANGED};
}

SimpResult Simplifier::rirlp(PBcounter& counter, RirInput& input) {
	if (counter.config.disabled(SimpRule::RIRLP)) return {};
	const auto& root = counter.pbins.root;
	if (counter.config.disabled(SimpRule::RUP)) {
		// Substitution and strengthening cannot widen the original support.
		input.rows = LpSystem::rowsForModel(counter, root.max_support);
	}
	auto& open_rows = input.rows;
	const size_t m = open_rows.size();
	if (m < 2) return {};
	const auto& skip_lp = input.witnessed;
	auto eligible = [&](const LpSystem::Row& row) {
		return RirInput::eligible(m, root.kc, row.residual.lits.size());
	};
	auto& stats = counter.simp_stats;
	SimpClock clock(stats.rirlp_seconds);
	// Do not allocate a GLPK model if every eligible target has a witness.
	size_t witnessed = 0;
	bool needs_model = false;
	for (const auto& row : open_rows) {
		if (!eligible(row)) continue;
		if (!skip_lp.count(row.version)) {
			needs_model = true;
			break;
		}
		++witnessed;
	}
	if (!needs_model) {
		if (witnessed) ++stats.rirlp_calls;
		stats.rirlp_targets += witnessed;
		return {};
	}
	++stats.rirlp_calls;
	GlpkOutput glpk_output;
	LpSystem system(counter, "RIR-LP", std::move(open_rows), stats.rirlp_rows,
			stats.rirlp_work, stats.rirlp_numeric_rejected, &stats.rirlp_equality_rows);
	auto& [local, rows, model, lp] = system;
	if (!lp) return {};
	LpParameters parameters;
	// Consecutive tests change one row bound. Reuse the basis with dual
	// simplex and let GLPK fall back to primal if needed.
	parameters.simplex.meth = GLP_DUALP;
	std::vector<bool> removed(rows.size(), false);
	// A witness satisfying every active row survives all later deletions.
	bool system_feasible = !skip_lp.empty();
	bool changed = false;
	size_t remaining = rows.size();
	for (size_t target = 0; target < rows.size(); ++target) {
		checkStop();
		const auto& target_row = rows[target];
		if (!eligible(target_row)) continue;
		stats.rirlp_targets++;
		if (!skip_lp.empty() && skip_lp.count(target_row.version)) continue;

		const LpRow& objective_row = model[target];
		rs::BigVal total = 0;
		for (Int coefficient : target_row.residual.coeffs)
			total += coefficient;
		const rs::BigVal constant = rs::BigVal(target_row.residual.rhs) -
				objective_row.degree;
		rs::BigVal objective_range = constant;
		if (objective_range < 0) objective_range = -objective_range;
		for (const auto& term : objective_row.terms) {
			rs::BigVal magnitude = term.second;
			if (magnitude < 0) magnitude = -magnitude;
			objective_range += magnitude;
		}
		if (!exactDouble(total) || !exactDouble(constant) ||
				!exactDouble(objective_range)) {
			stats.rirlp_numeric_rejected++;
			continue;
		}

		auto solve = [&](int direction, double trivial) {
			++stats.rirlp_lp_calls;
			return optimize(lp.get(), parameters, direction, stats.rirlp_glpk_seconds, trivial);
		};
		const auto degree = objective_row.degree.convert_to<double>();
		const rs::BigVal violation_bound = objective_row.degree - 1;
		if (system_feasible && exactDouble(violation_bound)) {
			// With a full witness, only redundancy remains to be tested.
			// For integral terms, the negation of L >= d is L <= d-1.
			glp_set_row_bnds(lp.get(), target + 1, GLP_UP, 0.0, violation_bound.convert_to<double>());
			const auto result = solve(GLP_MIN, 0.0);
			if (result.state != LpState::INFEASIBLE) {
				if (result.state == LpState::UNKNOWN) ++stats.rirlp_unknown;
				glp_set_row_bnds(lp.get(), target + 1, GLP_LO, degree, 0.0);
				continue;
			}
			glp_set_row_bnds(lp.get(), target + 1, GLP_FR, 0.0, 0.0);
		} else {
			glp_set_row_bnds(lp.get(), target + 1, GLP_FR, 0.0, 0.0);
			for (const auto& [column, value] : objective_row.terms)
				glp_set_obj_coef(lp.get(), column, value.convert_to<double>());

			const double offset = constant.convert_to<double>();
			const auto minimum = solve(GLP_MIN, -offset);
			// A witness of the full system also satisfies any subset of its rows.
			bool infeasible = minimum.state == LpState::INFEASIBLE && !system_feasible;
			if (minimum.state == LpState::INFEASIBLE && system_feasible)
				++stats.rirlp_numeric_rejected;
			bool include_target = false;
			bool redundant = false;
			const rs::BigVal gap(target_row.residual.rhs);
			rs::BigVal lower = 0;
			if (minimum.state == LpState::UNKNOWN) {
				++stats.rirlp_unknown;
			} else if (minimum.state == LpState::BOUNDED) {
				if (!integerObjective(minimum.objective + offset, lower) || lower < 0 || lower > total) {
					++stats.rirlp_numeric_rejected;
				} else if (lower >= gap) {
					redundant = true;
					system_feasible = true;
				} else if (!system_feasible) {
					const auto maximum = solve(GLP_MAX, total.convert_to<double>() - offset);
					rs::BigVal upper = 0;
					if (maximum.state == LpState::UNKNOWN) {
						++stats.rirlp_unknown;
					} else if (maximum.state == LpState::INFEASIBLE) {
						// The minimum already witnessed feasibility of the same helpers.
						++stats.rirlp_numeric_rejected;
					} else if (!integerObjective(maximum.objective + offset, upper) ||
							upper < lower || upper > total) {
						++stats.rirlp_numeric_rejected;
					} else if (upper < gap) {
						infeasible = include_target = true;
					} else {
						system_feasible = true;
					}
				}
			}

			if (infeasible) {
				stats.rirlp_conflicts++;
				return SimpResult::failure(include_target ? ConflictKind::RirUpper :
						ConflictKind::RirHelpers, system.premises(include_target ? SIZE_MAX : target, removed));
			}
			for (const auto& term : objective_row.terms)
				glp_set_obj_coef(lp.get(), term.first, 0.0);
			if (!redundant) {
				glp_set_row_bnds(lp.get(), target + 1, GLP_LO, degree, 0.0);
				continue;
			}
		}

		++stats.rirlp_candidates;
		++stats.rirlp_revalidations;
		deactivate(counter, counter.rowInfo(target_row.version));
		removed[target] = true; // row remains free in the reused GLPK model
		++stats.rirlp_removed_rows;
		++stats.rirlp_commits;
		changed = true;
		if (--remaining == 1) break;
	}
	return {changed ? SimpStatus::ROW_REMOVED : SimpStatus::UNCHANGED};
}

bool Simplifier::aboveRootK(PBcounter& counter) {
	if (!counter.config.adaptive_k) return true;
	if (counter.root_k.state != RootK::State::COMPLETE)
		throw std::logic_error("adaptive simplification requires a completed root K");
	const auto threshold = counter.root_k.k;
	const Component& component = counter.cmpmgr.topComponent();
	const auto size = static_cast<std::uint64_t>(component.nVars());
	const auto assigned = counter.trail.size();
	// A component contains at most all globally free variables, and at
	// most 'assigned' of its variables can already be fixed.
	if (size <= threshold || counter.nVars() <= threshold + assigned) return false;
	if (size - threshold > assigned) return true;

	std::uint64_t unfixed = 0;
	for (int i = 0; i < component.nVars(); ++i)
		if (counter.Pos[component[i] + 1] == rs::INF && ++unfixed > threshold)
			return true;
	return false;
}

SimpResult Simplifier::strengthenCoefficients(PBcounter& counter) {
	const bool use_sc = !counter.config.disabled(SimpRule::SC);
	const bool use_lp = !counter.config.disabled(SimpRule::SCLP);
	if (!use_sc) return use_lp ? sclp(counter) : SimpResult{};
	if (!use_lp) return sc(counter);
	return aboveRootK(counter) ? sclp(counter) : sc(counter);
}

SimpResult Simplifier::run(PBcounter& counter, rs::CeSuper& native_conflict) {
	SimpStatus rows = SimpStatus::UNCHANGED;
	auto record = [&](const SimpResult& result) {
		if (result.status == SimpStatus::ROW_CHANGED ||
				(rows == SimpStatus::UNCHANGED && result.status == SimpStatus::ROW_REMOVED))
			rows = result.status;
		const bool terminal = result.solved || result.status == SimpStatus::CONFLICT;
		if (!terminal && result.status != SimpStatus::UNCHANGED) syncDirty(counter);
		return terminal;
	};
	syncDirty(counter);
	selectScope(counter);
	auto result = finishAssignments(counter, native_conflict, brs(counter));
	if (record(result)) return result;
	checkStop();
	result = bicp(counter, native_conflict);
	if (record(result)) return result;
	checkStop();
	result = sblp(counter, native_conflict);
	if (record(result)) return result;

	using Phase = SimpResult (*)(PBcounter&);
	constexpr Phase cardinality = [](PBcounter& c) { return normalize(c, SimpDirty::CARD); };
	const Phase phases[] = {
		[](PBcounter& c) { return normalize(c, SimpDirty::CS | SimpDirty::GCD); },
		strengthenCoefficients, cardinality,
		rpr, rsr
	};
	for (auto phase : phases) {
		checkStop();
		result = phase(counter);
		if (record(result)) return result;
	}
	// RUP only removes rows, so a counterexample for a surviving row
	// remains valid in RIR-LP. Never carry witnesses across passes.
	RirInput rir_input;
	checkStop();
	result = rup(counter, rir_input);
	if (record(result)) return result;
	checkStop();
	result = rirlp(counter, rir_input);
	if (record(result)) return result;
	// Units in retained rows can be propagated on the next node visit.
	return {rows};
}

} // namespace GPMC
