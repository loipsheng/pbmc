#include <gmpxx.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>
#include <memory>
#include <numeric>
#include <set>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "core/Counter.h"
#include "utils/System.h"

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

// Compute the coefficient-stage threshold once from the original input.
void RootK::compute(const RootStats& root, const std::vector<PBconstraint>& input) {
	if (state != State::OFF)
		throw std::logic_error("root K must be computed only once per input");
	SimpClock clock(seconds);
	n = root.vars;
	rows = root.rows;
	const mpz_class m(std::to_string(rows));
	pairs = m * (m - 1) / 2;
	if (rows < 2 || root.max_degree < 2 || root.nnz == 0) {
		k = n;
		state = State::COMPLETE;
		return;
	}

	std::uint64_t entries = 0;
	auto track = [&](std::uint64_t count = 1) {
		entries += count;
		peak_entries = std::max(peak_entries, entries);
	};
	std::vector<std::vector<Int>> supports;
	std::unordered_map<Int, std::vector<std::size_t>> occ;
	for (const PBconstraint& row : input) {
		checkStop();
		std::unordered_map<Int, mpz_class> net;
		for (std::size_t i = 0; i < row.lits.size(); ++i) {
			++work;
			const Int variable = std::abs(row.lits[i]);
			auto found = net.find(variable);
			if (found == net.end()) {
				track();
				found = net.emplace(variable, 0).first;
			}
			if (row.lits[i] > 0) found->second += row.coeffs[i];
			else found->second -= row.coeffs[i];
		}
		std::vector<Int> support;
		for (const auto& term : net) {
			++work;
			if (term.second == 0) continue;
			track();
			support.push_back(term.first);
		}
		entries -= net.size();
		net.clear();
		if (support.empty()) continue;
		track();
		supports.push_back(std::move(support));
		for (Int variable : supports.back()) {
			++work;
			auto found = occ.find(variable);
			if (found == occ.end()) {
				track();
				found = occ.emplace(variable, std::vector<std::size_t>{}).first;
			}
			track();
			found->second.push_back(supports.size() - 1);
		}
	}

	mpq_class sum = 0;
	for (std::size_t row = 0; row < supports.size(); ++row) {
		checkStop();
		std::unordered_map<std::size_t, std::size_t> intersections;
		for (Int variable : supports[row]) {
			++work;
			for (std::size_t other : occ.at(variable)) {
				if (other >= row) break;
				++work;
				auto found = intersections.find(other);
				if (found == intersections.end()) {
					track();
					found = intersections.emplace(other, 0).first;
				}
				++found->second;
			}
		}
		for (const auto& pair : intersections) {
			++work;
			const std::size_t size = supports[row].size() + supports[pair.first].size() - pair.second;
			mpq_class term(pair.second, size);
			term.canonicalize();
			sum += term;
			++overlaps;
		}
		entries -= intersections.size();
	}
	const mpq_class score = sum / mpq_class(pairs + 1);
	const mpq_class scaled = (1 - score) * mpz_class(std::to_string(n));
	const mpz_class rounded = (2 * scaled.get_num() + scaled.get_den()) / (2 * scaled.get_den());
	k = n == 0 ? 0 : std::max<std::uint64_t>(1, std::min<std::uint64_t>(n, rounded.get_ui()));
	jreg = score;
	state = State::COMPLETE;
}

void RootK::print() const {
	if (state == State::OFF) return;
	printf("c o [Root K diagnostics]\n");
	printf("c o Root K state           = complete\n");
	printf("c o Root K policy          = SC/SC-LP\n");
	printf("c o Root K n0              = %"PRIu64"\n", n);
	printf("c o Root K m0              = %"PRIu64"\n", rows);
	printf("c o Root K all pairs       = %s\n", pairs.get_str().c_str());
	printf("c o Root K overlap pairs   = %"PRIu64"\n", overlaps);
	printf("c o Root K work            = %"PRIu64"\n", work);
	printf("c o Root K entries         = %"PRIu64"\n", peak_entries);
	printf("c o Root K seconds         = %.9f\n", seconds);
	printf("c o Root K Jreg            = %s\n", jreg.get_str().c_str());
	printf("c o Root K value           = %s\n", std::to_string(k).c_str());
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

enum class MipState : std::uint8_t { OPTIMAL, INFEASIBLE, UNKNOWN };

struct MipResult {
	MipState state = MipState::UNKNOWN;
	double objective = 0.0;
};

static bool exactDouble(rs::BigVal value) {
	static const rs::BigVal limit("9007199254740992");
	if (value < 0) value = -value;
	return value <= limit;
}

struct MipVariables {
	std::vector<rs::Var> variables;
	std::unordered_map<rs::Var, int> columns;

	MipVariables(Component& component, const std::vector<int>& positions) {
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

struct MipRow {
	std::map<int, rs::BigVal> terms;
	rs::BigVal degree = 0;
};

static bool mipRow(const PBconstraint& row,
		const std::unordered_map<rs::Var, int>& columns,
		MipRow& result, const char* rule) {
	result = {};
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

using MipPtr = std::unique_ptr<glp_prob, decltype(&glp_delete_prob)>;

static MipPtr mipModel(
		const std::vector<MipRow>& rows, size_t variables) {
	MipPtr lp(nullptr, &glp_delete_prob);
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
	int target_row = 0;
	for (size_t i = 0; i < rows.size(); ++i) {
		checkStop();
		++target_row;
		glp_set_row_bnds(lp.get(), target_row, GLP_LO,
				rows[i].degree.template convert_to<double>(), 0.0);
	}
	glp_add_cols(lp.get(), variables);
	for (size_t column = 0; column < variables; ++column) {
		// Assigned variables were substituted into the residual RHS.
		glp_set_col_bnds(lp.get(), column + 1, GLP_DB, 0.0, 1.0);
		glp_set_col_kind(lp.get(), column + 1, GLP_IV);
	}

	std::vector<int> row_index(1, 0);
	std::vector<int> column_index(1, 0);
	std::vector<double> values(1, 0.0);
	row_index.reserve(nonzeros + 1);
	column_index.reserve(nonzeros + 1);
	values.reserve(nonzeros + 1);
	target_row = 0;
	for (size_t i = 0; i < rows.size(); ++i) {
		checkStop();
		++target_row;
		for (const auto& term : rows[i].terms) {
			row_index.push_back(target_row);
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

static void stopMip(glp_tree* tree, void*) {
	if (stopped()) glp_ios_terminate(tree);
}

struct MipParameters {
	glp_smcp simplex;
	glp_iocp integer;

	MipParameters() {
		glp_init_smcp(&simplex);
		simplex.msg_lev = GLP_MSG_OFF;
		glp_init_iocp(&integer);
		integer.msg_lev = GLP_MSG_OFF;
		integer.cb_func = stopMip;
	}
};

static MipResult optimize(
		glp_prob* lp, MipParameters& parameters, int direction,
		double& seconds) {
	SimpClock clock(seconds);
	checkStop();
	MipResult result;
	glp_set_obj_dir(lp, direction);
	const int simplex_result = glp_simplex(lp, &parameters.simplex);
	if (simplex_result == GLP_EBOUND)
		throw std::logic_error("GLPK glp_simplex: GLP_EBOUND (invalid model bounds)");
	checkStop();
	if (simplex_result == GLP_ENOPFS || simplex_result == GLP_ENOFEAS ||
			glp_get_status(lp) == GLP_NOFEAS) {
		result.state = MipState::INFEASIBLE;
		return result;
	}
	if (simplex_result != 0 || glp_get_status(lp) != GLP_OPT) return result;

	const int integer_result = glp_intopt(lp, &parameters.integer);
	if (integer_result == GLP_EBOUND)
		throw std::logic_error("GLPK glp_intopt: GLP_EBOUND (invalid model bounds)");
	checkStop();
	if (integer_result == GLP_ENOPFS || integer_result == GLP_ENOFEAS ||
			glp_mip_status(lp) == GLP_NOFEAS) {
		result.state = MipState::INFEASIBLE;
		return result;
	}
	if (integer_result != 0 || glp_mip_status(lp) != GLP_OPT) return result;
	result.state = MipState::OPTIMAL;
	result.objective = glp_mip_obj_val(lp);
	return result;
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
	undo_.reserve(undo_.size() + 2);
	rows_.reserve(rows_.size() + 2);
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

void Simplifier::deactivate(
		PBcounter& counter, const RowInfo& row) {
	if (row.group == NO_EQUALITY_GROUP) {
		const CurrentRow staged = effective(counter, row);
		if (!staged.active || !counter.simp_rows_.set(
				row, staged.content, false, counter.decisionLevel()))
			throw std::logic_error("failed to deactivate a simplification row");
		return;
	}

	const EqGroup& group = findGroup(counter, row.group);
	const RowInfo& lower_info = counter.rowInfo(group.lower);
	const RowInfo& upper_info = counter.rowInfo(group.upper);
	CurrentRow lower = effective(counter, lower_info);
	CurrentRow upper = effective(counter, upper_info);
	if (row.side == RowSide::LOWER) {
		if (!lower.active) throw std::logic_error("inactive equality lower row");
		lower.active = false;
	} else if (row.side == RowSide::UPPER) {
		if (!upper.active) throw std::logic_error("inactive equality upper row");
		upper.active = false;
	} else {
		throw std::logic_error("invalid equality row side");
	}
	if (!counter.simp_rows_.setGroup(group,
			lower.content, lower.active, upper.content, upper.active,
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
		auto lower = effective(counter, counter.rowInfo(group.lower));
		auto upper = effective(counter, counter.rowInfo(group.upper));
		if (row.side == RowSide::LOWER) lower.content = std::move(changed);
		else if (row.side == RowSide::UPPER) upper.content = std::move(changed);
		else throw std::logic_error("invalid equality target side");
		published = counter.simp_rows_.setGroup(group, lower.content, lower.active,
				upper.content, upper.active, level);
	}
	if (!published) throw std::logic_error("failed to publish a changed residual row");
}

typename Simplifier::CurrentRow Simplifier::effective(
		PBcounter& counter, const RowInfo& row, bool overlay) {
	CurrentRow result;
	const SimpRow* changed = overlay
			? counter.simp_rows_.find(row.version) : nullptr;
	if (changed != nullptr) {
		if (changed->group != row.group || changed->side != row.side)
			throw std::logic_error("residual overlay changed the row identity");
		result.content = changed->content;
		result.active = changed->active;
	} else {
		result.content = row.state == RowState::ATTACHED
				? counter.contentOf(
						counter.ca[counter.solverRef(row.version)], row.source)
				: row.content;
		result.active = row.state == RowState::ATTACHED;
	}
	return result;
}

typename Simplifier::CurrentRow Simplifier::current(
		PBcounter& counter, const RowInfo& row, bool overlay) {
	CurrentRow result = effective(counter, row, overlay);
	if (!result.active) return result;

	rs::BigVal gap(result.content.rhs);
	rs::BigVal available = 0;
	rs::CeArb residual = counter.cePools.takeArb();
	for (size_t i = 0; i < result.content.lits.size(); ++i) {
		const rs::Lit literal = static_cast<rs::Lit>(result.content.lits[i]);
		const rs::BigCoef coefficient(result.content.coeffs[i]);
		if (rs::isTrue(counter.Level, literal)) {
			gap -= coefficient;
		} else if (!rs::isFalse(counter.Level, literal)) {
			available += coefficient;
			residual->addLhs(coefficient, literal);
		}
	}
	if (gap <= 0) return result;
	if (available < gap)
		throw std::logic_error(
				"simplification found a conflict missed by native propagation");
	residual->addRhs(gap);
	if (residual->getDegree() != gap)
		throw std::logic_error("simplification built a residual row with the wrong gap");
	result.content = counter.contentOf(residual, row.source);
	result.open = true;
	return result;
}

// Explicit diagnostic entry point; release BRS never calls this full audit.
void Simplifier::auditPropagation(PBcounter& counter) {
	if (counter.qhead != static_cast<int>(counter.trail.size()))
		throw std::logic_error("BRS audit requires a RoundingSat propagation fixpoint");
	for (const RowInfo* info : scopedRows(counter)) {
		checkStop();
		const RowInfo& row = *info;
		const rs::Constr& constraint = counter.ca[counter.solverRef(row.version)];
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

std::vector<const RowInfo*> Simplifier::scopedRows(PBcounter& counter) {
	Component& component = counter.cmpmgr.topComponent();
	std::vector<const RowInfo*> rows;
	rows.reserve(component.nlongCls());
	for (int i = component.nVars() + 1;
			i < component.nVars() + component.nlongCls() + 1; ++i) {
		const auto version = counter.cmpmgr.rowVersion(component[i]);
		if (version != NO_ROW_VERSION) rows.push_back(&counter.rowInfo(version));
	}
	return rows;
}

// Native UP handles original rows; changed overlay rows need their own UP.
SimpResult Simplifier::brs(PBcounter& counter) {
	if (counter.qhead != static_cast<int>(counter.trail.size()))
		throw std::logic_error("BRS requires a RoundingSat propagation fixpoint");
#ifndef NDEBUG
	auditPropagation(counter);
#endif
	counter.simp_stats.brs_calls++;

	std::vector<const RowInfo*> satisfied;
	std::vector<rs::Lit> implications;
	std::unordered_map<rs::Lit, RowVersionID> sources;
	bool open = false;
	for (const RowInfo* info : scopedRows(counter)) {
		checkStop();
		const RowInfo& row = *info;
		const SimpRow* overlay = counter.simp_rows_.find(row.version);
		if (overlay != nullptr && !overlay->active) continue;
		auto& dirty = counter.simp_dirty_.rows.at(counter.cmpmgr.rowBind(row.version).clid);
		if (!dirty.brs_pending) {
			// Reuse the previous BRS status until its premises change.
			if (dirty.brs_satisfied) satisfied.push_back(&row);
			else open = true;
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
			counter.simp_stats.brs_scans++;
		} else {
			const rs::Constr& constraint = counter.ca[counter.solverRef(row.version)];
			gap = constraint.degree();
			for (size_t i = 0; gap > 0 && i < constraint.size(); ++i)
				if (rs::isTrue(counter.Level, constraint.lit(i))) gap -= constraint.coef(i);
			counter.simp_stats.brs_reused++;
		}
		counter.simp_stats.brs_rows++;
		counter.simp_stats.brs_active++;
		if (row.group != NO_EQUALITY_GROUP) counter.simp_stats.brs_equality_rows++;
		dirty.brs_satisfied = gap <= 0;
		dirty.brs_pending = false;
		if (dirty.brs_satisfied) {
			counter.simp_stats.brs_satisfied++;
			satisfied.push_back(&row);
		} else {
			open = true;
			counter.simp_stats.brs_open++;
			if (overlay != nullptr && available < gap) {
				counter.simp_stats.brs_conflicts++;
				return {SimpStatus::CONFLICT, {row.version}};
			}
			if (overlay != nullptr && largest > available - gap) {
				const rs::BigVal slack = available - gap;
				for (size_t i = 0; i < overlay->content.lits.size(); ++i) {
					if (rs::BigVal(overlay->content.coeffs[i]) <= slack) continue;
					const rs::Lit literal = overlay->content.lits[i];
					if (counter.Pos[rs::toVar(literal)] != rs::INF) continue;
					const auto opposite = sources.find(-literal);
					if (opposite != sources.end()) {
						++counter.simp_stats.brs_conflicts;
						return {SimpStatus::CONFLICT, {opposite->second, row.version}};
					}
					if (sources.emplace(literal, row.version).second) implications.push_back(literal);
				}
			}
		}
	}
	if (!implications.empty()) {
		for (rs::Lit literal : implications) imply(counter, literal);
		counter.simp_stats.brs_implied += implications.size();
		return {SimpStatus::IMPLIED};
	}
	if (satisfied.empty()) return {SimpStatus::UNCHANGED, {}, !open};
	counter.simp_stats.brs_proposals++;

	std::unordered_set<RowVersionID> removed;
	for (const auto* row : satisfied) removed.insert(row->version);
	std::unordered_set<EqualityGroupID> groups;
	for (const auto* target : satisfied) {
		if (target->group == NO_EQUALITY_GROUP) {
			deactivate(counter, *target);
		} else {
			if (!groups.insert(target->group).second) continue;
			const EqGroup& group = findGroup(counter, target->group);
			CurrentRow lower = effective(counter, counter.rowInfo(group.lower));
			CurrentRow upper = effective(counter, counter.rowInfo(group.upper));
			if (removed.count(group.lower)) lower.active = false;
			if (removed.count(group.upper)) upper.active = false;
			if (!counter.simp_rows_.setGroup(group, lower.content, lower.active,
					upper.content, upper.active, counter.decisionLevel()))
				throw std::logic_error("BRS failed to publish an equality transaction");
		}
		counter.simp_stats.brs_commits++;
	}
	counter.simp_stats.brs_removed_rows += satisfied.size();
	return {SimpStatus::ROW_REMOVED, {}, !open};
}

SimpResult Simplifier::imply(
		PBcounter& counter, rs::Lit literal) {
	if (literal == 0 || counter.Pos[rs::toVar(literal)] != rs::INF)
		throw std::logic_error(
				"simplification tried to submit a non-new implication");

	rs::CeArb reason = counter.cePools.takeArb();
	for (int position : counter.trail_lim)
		reason->addLhs(rs::BigCoef(1), -counter.trail[position]);
	reason->addLhs(rs::BigCoef(1), literal);
	reason->addRhs(rs::BigCoef(1));
	reason->orig = rs::Origin::LEARNED;
	reason->postProcess(counter.Level, counter.Pos, true, rs::stats);
	if (reason->isTautology() || reason->isInconsistency())
		throw std::logic_error("simplification produced an invalid guarded reason");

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

// Variable stages return only after their submitted assignments are closed.
SimpResult Simplifier::bicp(PBcounter& counter, rs::CeSuper& native_conflict) {
	return finishAssignments(counter, native_conflict, probeVariables(counter));
}

SimpResult Simplifier::sblp(PBcounter& counter, rs::CeSuper& native_conflict) {
	return finishAssignments(counter, native_conflict, optimizeVariableBounds(counter));
}

// BICP (AP + FLP)
SimpResult Simplifier::probeVariables(PBcounter& counter) {
	enum class ProbeState : std::uint8_t { COMPLETE, CONFLICT };
	struct ProbeResult {
		ProbeState state = ProbeState::COMPLETE;
		std::vector<rs::Lit> implied;
		std::uint64_t work = 0;
	};

	if (counter.config.disabled(SimpRule::BICP)) return {};
	if (counter.qhead != static_cast<int>(counter.trail.size()))
		throw std::logic_error("BICP requires a RoundingSat propagation fixpoint");

	counter.simp_stats.bicp_calls++;
	Component& component = counter.cmpmgr.topComponent();
	std::vector<rs::Var> candidates;
	std::unordered_set<rs::Var> component_vars;
	candidates.reserve(component.nVars());
	component_vars.reserve(component.nVars());
	for (int i = 0; i < component.nVars(); ++i) {
		const rs::Var variable = component[i] + 1;
		component_vars.insert(variable);
		if (counter.Pos[variable] == rs::INF) candidates.push_back(variable);
	}
	if (candidates.empty()) return {};
	checkStop();
	// All probes use the same unchanged real node; save its baseline once.
	const int base_level = counter.decisionLevel();
	const size_t base_size = counter.trail.size();
	const auto reasons_before = counter.Reason;
	const auto phase_before = counter.phase;
#ifndef NDEBUG
	const auto trail_before = counter.trail;
	const auto limits_before = counter.trail_lim;
	const auto levels_before = counter._Level;
	const auto pos_before = counter.Pos;
	const auto activity_before = counter.activity;
	const size_t constraints_before = counter.constraints.size();
	const size_t external_before = counter.external.size();
	const size_t learned_before = counter.learnedStack.size();
	const uint32_t allocator_at = counter.ca.at;
	const uint32_t allocator_wasted = counter.ca.wasted;
#endif
	auto restore = [&]() {
		while (counter.trail.size() > base_size) {
			const rs::Var variable = rs::toVar(counter.trail.back());
			counter.removeLastAssignment();
			counter.Reason[variable] = reasons_before[variable];
			counter.phase[variable] = phase_before[variable];
		}
	};
	struct ProbeScope {
		decltype(restore)& restoreState;
		~ProbeScope() { restoreState(); }
	};
	auto probe = [&](rs::Lit assumption) {
		ProbeResult result;
		const auto work_before = rs::stats.getDetTime();
		bool conflict = false;
		{
			ProbeScope scope{restore};
			counter.decide(assumption);
			counter.simp_stats.bicp_probes++;
			conflict = static_cast<bool>(counter.runPropagationWithoutLearnt(true, true));
			if (!conflict)
				for (size_t i = base_size + 1; i < counter.trail.size(); ++i)
					result.implied.push_back(counter.trail[i]);
		}
		const long long elapsed = rs::stats.getDetTime() - work_before;
		result.work = static_cast<std::uint64_t>(std::max(1LL, elapsed));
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
		result.state = conflict ? ProbeState::CONFLICT : ProbeState::COMPLETE;
		return result;
	};

	std::vector<rs::Lit> implications;
	std::unordered_set<rs::Lit> pending;
	auto collect = [&](rs::Lit literal) {
		if (pending.count(-literal)) return false;
		if (pending.insert(literal).second) implications.push_back(literal);
		return true;
	};
	for (rs::Var variable : candidates) {
		checkStop();
		counter.simp_stats.bicp_candidates++;
		ProbeResult negative = probe(-variable);
		counter.simp_stats.bicp_work += negative.work;
		if (negative.state == ProbeState::COMPLETE) counter.simp_stats.bicp_complete++;
		else counter.simp_stats.bicp_conflicts++;
		ProbeResult positive = probe(variable);
		counter.simp_stats.bicp_work += positive.work;
		if (positive.state == ProbeState::COMPLETE) counter.simp_stats.bicp_complete++;
		else counter.simp_stats.bicp_conflicts++;

		const bool negative_conflict = negative.state == ProbeState::CONFLICT;
		const bool positive_conflict = positive.state == ProbeState::CONFLICT;
		if (negative_conflict && positive_conflict) {
			++counter.simp_stats.bicp_unsat;
			++counter.simp_stats.bicp_implied;
			return imply(counter, variable); // expose the contradiction in native UP
		}
		if (negative_conflict || positive_conflict) {
			++counter.simp_stats.bicp_failed;
			if (!collect(negative_conflict ? variable : -variable))
				return {SimpStatus::CONFLICT};
			continue;
		}
		const std::unordered_set<rs::Lit> left(negative.implied.begin(), negative.implied.end());
		for (rs::Lit literal : positive.implied) {
			if (!left.count(literal)) continue;
			++counter.simp_stats.bicp_common;
			if (component_vars.count(rs::toVar(literal)) && !collect(literal))
				return {SimpStatus::CONFLICT};
		}
	}
	for (rs::Lit literal : implications) imply(counter, literal);
	counter.simp_stats.bicp_implied += implications.size();
	return {implications.empty() ? SimpStatus::UNCHANGED : SimpStatus::IMPLIED};
}

// SB-LP
SimpResult Simplifier::optimizeVariableBounds(PBcounter& counter) {
	if (counter.config.disabled(SimpRule::SBLP)) return {};

	if (counter.qhead != static_cast<int>(counter.trail.size()))
		throw std::logic_error("SB-LP requires a RoundingSat propagation fixpoint");
	counter.simp_stats.sblp_calls++;
	SimpClock clock(counter.simp_stats.sblp_seconds);

	const MipVariables local(counter.cmpmgr.topComponent(), counter.Pos);
	const auto& [variables, columns] = local;
	counter.simp_stats.sblp_variables += variables.size();
	if (variables.empty()) return {};

	std::vector<PBconstraint> residual_rows;
	std::vector<RowVersionID> premises;
	std::uint64_t input_work = variables.size() + counter.trail.size();
	for (const RowInfo* info : scopedRows(counter)) {
		const CurrentRow residual = current(counter, *info);
		if (!residual.active || !residual.open) continue;
		residual_rows.push_back(residual.content);
		premises.push_back(info->version);
		input_work += residual_rows.back().lits.size();
	}
	counter.simp_stats.sblp_rows += residual_rows.size();
	counter.simp_stats.sblp_work += input_work;
	if (residual_rows.empty()) return {};

	std::vector<MipRow> model;
	model.reserve(residual_rows.size());
	bool numeric_rejected = false;
	for (const PBconstraint& row : residual_rows) {
		MipRow converted;
		if (!mipRow(row, columns, converted, "SB-LP")) {
			numeric_rejected = true;
			break;
		}
		model.push_back(std::move(converted));
	}
	if (numeric_rejected) {
		counter.simp_stats.sblp_numeric_rejected++;
		return {};
	}

	MipPtr lp = mipModel(model, variables.size());
	if (!lp) {
		counter.simp_stats.sblp_numeric_rejected++;
		return {};
	}
	GlpkOutput glpk_output;

	MipParameters parameters;

	// Each feasible incumbent can witness both bounds for other columns.
	// Witnesses only skip checks. Fixing a variable still needs an optimum.
	constexpr unsigned char zero = 1, one = 2;
	std::vector<unsigned char> witnessed(variables.size(), 0);
	std::vector<rs::Lit> implications;
	for (size_t index = 0; index < variables.size(); ++index) {
		checkStop();
		++counter.simp_stats.sblp_targets;
		if (witnessed[index] == (zero | one)) continue;
		const int column = static_cast<int>(index) + 1;
		glp_set_obj_coef(lp.get(), column, 1.0);
		for (int direction : {GLP_MIN, GLP_MAX}) {
			const bool minimizing = direction == GLP_MIN;
			if (witnessed[index] & (minimizing ? zero : one)) continue;
			++counter.simp_stats.sblp_mip_calls;
			const MipResult result = optimize(lp.get(), parameters, direction,
					counter.simp_stats.sblp_glpk_seconds);
			if (result.state == MipState::INFEASIBLE) {
				++counter.simp_stats.sblp_conflicts;
				return {SimpStatus::CONFLICT, std::move(premises)};
			}
			if (result.state == MipState::UNKNOWN) {
				++counter.simp_stats.sblp_unknown;
				break;
			}
			rs::BigVal optimum;
			if (!integerObjective(result.objective, optimum) || (optimum != 0 && optimum != 1))
				continue;
			if (optimum == (minimizing ? 1 : 0)) {
				++counter.simp_stats.sblp_candidates;
				const rs::Var variable = variables[index];
				implications.push_back(minimizing ? variable : -variable);
				const double value = minimizing ? 1.0 : 0.0;
				glp_set_col_bnds(lp.get(), column, GLP_FX, value, value);
				break;
			}
			for (size_t other = index + 1; other < variables.size(); ++other) {
				if (witnessed[other] == (zero | one)) continue;
				const double value = glp_mip_col_val(lp.get(), static_cast<int>(other) + 1);
				if (std::fabs(value) <= 1e-7) witnessed[other] |= zero;
				if (std::fabs(value - 1.0) <= 1e-7) witnessed[other] |= one;
			}
		}
		glp_set_obj_coef(lp.get(), column, 0.0);
	}
	for (rs::Lit literal : implications) imply(counter, literal);
	counter.simp_stats.sblp_implied += implications.size();
	return {implications.empty() ? SimpStatus::UNCHANGED : SimpStatus::IMPLIED};
}

void Simplifier::syncDirty(PBcounter& counter) {
	const bool normalizing = !counter.config.disabled(SimpRule::CSGCD) ||
			!counter.config.disabled(SimpRule::CARD);
	auto& dirty = counter.simp_dirty_;
	dirty.rows.resize(counter.cmpmgr.rowCount());
	auto wake = [&](SimpDirty::Row& row) {
		row.brs_pending = true;
		if (row.pending == SimpDirty::ALL) return;
		row.pending = SimpDirty::ALL;
		if (normalizing) counter.simp_stats.norm_wakes++;
	};
	// Publications and undo both report exact row IDs, without polling every row.
	for (RowVersionID version : counter.simp_rows_.touched())
		if (counter.cmpmgr.hasRowBind(version))
			wake(dirty.rows.at(counter.cmpmgr.rowBind(version).clid));
	counter.simp_rows_.acknowledgeTouches();

	size_t common = 0;
	while (common < dirty.trail.size() && common < counter.trail.size() &&
			dirty.trail[common] == counter.trail[common]) ++common;
	auto assigned = [&](const std::vector<int>& trail) {
		for (size_t i = common; i < trail.size(); ++i) {
			for (const int* occurrence = counter.cmpmgr.rowOccurrences(
					rs::toVar(trail[i]) - 1); *occurrence != clid_Undef; ++occurrence) {
				if (normalizing) counter.simp_stats.norm_occurrences++;
				wake(dirty.rows.at(*occurrence));
			}
		}
	};
	assigned(dirty.trail);
	assigned(counter.trail);
	dirty.trail = counter.trail;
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

// CS+GCD is one pass and one ablation switch; Cardinality remains separate.
SimpResult Simplifier::normalize(PBcounter& counter, unsigned stage) {
	const bool combined = stage == (SimpDirty::CS | SimpDirty::GCD);
	if (counter.config.disabled(combined ? SimpRule::CSGCD : SimpRule::CARD)) return {};
	if (counter.qhead != static_cast<int>(counter.trail.size()))
		throw std::logic_error("normalization requires a RoundingSat propagation fixpoint");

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
			result.row = effective(counter, info); // preserve a clean equality sibling
			return result;
		}
		result.row = current(counter, info);
		if (!result.row.active) return result;
		for (size_t i = first; i < end; ++i) {
			++metrics[i].rows;
			if (info.group != NO_EQUALITY_GROUP) ++metrics[i].equality_rows;
		}
		if (!result.row.open) return result;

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
	std::unordered_set<EqualityGroupID> groups;
	for (const RowInfo* info : scopedRows(counter)) {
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
			if (!groups.insert(row.group).second) continue;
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

// SC
SimpResult Simplifier::sc(PBcounter& counter) {
	struct Term {
		rs::Lit literal = 0;
		rs::BigCoef coefficient = 0;
	};
	struct ResidualRow {
		RowVersionID version = NO_ROW_VERSION;
		PBconstraint content;
		std::vector<Term> terms;
		std::vector<size_t> order; // variable order; content retains coefficient order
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

	if (counter.config.disabled(SimpRule::SC)) return {};
	if (counter.qhead != static_cast<int>(counter.trail.size()))
		throw std::logic_error("SC requires a RoundingSat propagation fixpoint");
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
		result.order.resize(result.terms.size());
		std::iota(result.order.begin(), result.order.end(), size_t{0});
		std::sort(result.order.begin(), result.order.end(), [&](size_t left, size_t right) {
			return rs::toVar(result.terms[left].literal) < rs::toVar(result.terms[right].literal);
		});
		return result;
	};

	std::vector<RowViews> rows;
	std::vector<RowVersionID> scope;
	for (const RowInfo* info : scopedRows(counter)) {
		checkStop();
		const RowInfo& row = *info;
		RowViews views;
		views.version = row.version;
		const auto target = current(counter, row);
		if (target.open) {
			views.target = build(row, target, true);
			if (counter.simp_rows_.find(row.version))
				views.helper = build(row, current(counter, row, false), false);
			else
				views.helper = build(row, target, false);
		}
		counter.simp_stats.sc_rows += views.target.version != NO_ROW_VERSION ||
				views.helper.version != NO_ROW_VERSION;
		scope.push_back(row.version);
		rows.emplace_back(std::move(views));
	}

	auto& tasks = counter.simp_sc_;
	if (tasks.scope != scope || tasks.epoch == std::numeric_limits<std::uint64_t>::max()) {
		tasks.clear();
		tasks.scope = std::move(scope);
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
	std::unordered_map<rs::Var, std::vector<size_t>> occurrences, recent;
	for (size_t i = 0; i < rows.size(); ++i) {
		if (rows[i].helper.version == NO_ROW_VERSION) continue;
		const bool changed = tasks.rows.at(rows[i].version).helper_epoch > oldest;
		if (!all_helpers && !changed) continue;
		for (const auto& term : rows[i].helper.terms) {
			++work;
			const rs::Var variable = rs::toVar(term.literal);
			if (all_helpers) occurrences[variable].push_back(i);
			if (changed) recent[variable].push_back(i);
		}
	}

	SimpStatus status = SimpStatus::UNCHANGED;
	for (RowViews& target_views : rows) {
		checkStop();
		ResidualRow& target = target_views.target;
		if (target.version == NO_ROW_VERSION) continue;
		auto& task = tasks.rows.at(target_views.version);
		if (task.checked == tasks.epoch) continue;
		const auto& index = task.checked == 0 ? occurrences : recent;
		std::unordered_map<size_t, size_t> overlap;
		for (const Term& term : target.terms) {
			const auto found = index.find(rs::toVar(term.literal));
			if (found == index.end()) continue;
			for (size_t other : found->second) {
				++work;
				counter.simp_stats.sc_occurrences++;
				const auto& helper = rows[other].helper;
				if (helper.version == target.version ||
						tasks.rows.at(rows[other].version).helper_epoch <= task.checked) continue;
				++overlap[other]; // this incidence contains the actual mother residual support
			}
		}
		std::vector<std::pair<size_t, size_t>> candidates(overlap.begin(), overlap.end());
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
		size_t shortened = 0;
		std::vector<RowVersionID> supporting_rows;
		auto conflict = [&](RowVersionID helper) -> SimpResult {
			supporting_rows.push_back(target.version);
			supporting_rows.push_back(helper);
			counter.simp_stats.sc_work += work;
			++counter.simp_stats.sc_conflicts;
			return {SimpStatus::CONFLICT, std::move(supporting_rows)};
		};
		for (const auto& candidate : candidates) {
			checkStop();
			const ResidualRow& helper = rows[candidate.first].helper;
			counter.simp_stats.sc_pairs++;
			// Match literals once per pair, reused for every excluded term.
			std::vector<const Term*> matching(target.terms.size(), nullptr);
			size_t ti = 0, hi = 0;
			while (ti < target.order.size() && hi < helper.order.size()) {
				const size_t index = target.order[ti];
				const Term& left = target.terms[index];
				const Term& right = helper.terms[helper.order[hi]];
				++work;
				if (rs::toVar(left.literal) < rs::toVar(right.literal)) ++ti;
				else if (rs::toVar(right.literal) < rs::toVar(left.literal)) ++hi;
				else {
					if (left.literal == right.literal) matching[index] = &right;
					++ti;
					++hi;
				}
			}

			bool used_helper = false;

			// For multiplier p/q, min(q*S - p*H) starts at -p*sum(H).
			// Each shared identical literal adds min(q*a, p*b); opposing
			// literals add zero. Excluding a term only removes its own bonus.
			std::map<Ratio, Bound> bounds;
			bounds[Ratio{}].count = 2; // 1/1 is always available
			std::vector<size_t> shared;
			for (size_t i = 0; i < matching.size(); ++i) {
				if (!matching[i]) continue;
				shared.push_back(i);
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
			for (size_t excluded = 0; excluded < target.terms.size(); ++excluded) {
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
				// Leave saturation to CS and row removal to the row stages.
				if (best <= 0 || best >= target.gap) continue;
				const rs::BigVal replacement = target.gap - best;
				if (replacement >= target.terms[excluded].coefficient) continue;
				auto& coefficient = target.terms[excluded].coefficient;
				const auto previous = coefficient;
				coefficient = replacement.convert_to<Int>();
				target.content.coeffs[excluded] = coefficient.convert_to<Int>();
				target.slack -= rs::BigVal(previous) - replacement;
				if (target.slack < 0) return conflict(helper.version);
				++shortened;
				used_helper = true;
				if (matching[excluded]) {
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
			if (used_helper) supporting_rows.push_back(helper.version);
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

// SC-LP
SimpResult Simplifier::sclp(PBcounter& counter) {
	if (counter.config.disabled(SimpRule::SCLP)) return {};

	if (counter.qhead != static_cast<int>(counter.trail.size()))
		throw std::logic_error("SC-LP requires a RoundingSat propagation fixpoint");
	counter.simp_stats.sclp_calls++;
	SimpClock clock(counter.simp_stats.sclp_seconds);

	const MipVariables local(counter.cmpmgr.topComponent(), counter.Pos);
	const auto& [variables, columns] = local;
	if (variables.empty()) return {};

	struct Row {
		RowVersionID version = NO_ROW_VERSION;
		PBconstraint residual;
	};
	std::vector<Row> rows;
	std::uint64_t input_work = variables.size() + counter.trail.size();
	for (const RowInfo* metadata : scopedRows(counter)) {
		const RowInfo& info = *metadata;
		const CurrentRow residual = current(counter, info);
		if (!residual.active || !residual.open || residual.content.coeffs.empty())
			continue;
		Row row;
		row.version = info.version;
		row.residual = residual.content;
		input_work += row.residual.lits.size();
		rows.emplace_back(std::move(row));
	}
	counter.simp_stats.sclp_rows += rows.size();
	counter.simp_stats.sclp_work += input_work;
	if (rows.size() < 2) return {};

	std::vector<MipRow> model;
	model.reserve(rows.size());
	for (const Row& row : rows) {
		MipRow converted;
		if (!mipRow(row.residual, columns, converted, "SC-LP")) {
			++counter.simp_stats.sclp_numeric_rejected;
			return {};
		}
		model.emplace_back(std::move(converted));
	}

	GlpkOutput glpk_output;
	MipPtr lp = mipModel(model, variables.size());
	if (!lp) {
		++counter.simp_stats.sclp_numeric_rejected;
		return {};
	}
	MipParameters parameters;

	SimpStatus status = SimpStatus::UNCHANGED;
	std::vector<int> matrix_columns(1);
	std::vector<double> matrix_values(1);
	auto conflict = [&](size_t excluded) -> SimpResult {
		std::vector<RowVersionID> premises;
		for (size_t i = 0; i < rows.size(); ++i)
			if (i != excluded) premises.push_back(rows[i].version);
		++counter.simp_stats.sclp_conflicts;
		return {SimpStatus::CONFLICT, std::move(premises)};
	};

	for (size_t target = 0; target < rows.size(); ++target) {
		checkStop();
		++counter.simp_stats.sclp_targets;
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
		for (size_t excluded = 0; excluded < residual.lits.size(); ++excluded) {
			++counter.simp_stats.sclp_terms;
			const rs::Lit literal = residual.lits[excluded];
			const rs::BigVal coefficient(residual.coeffs[excluded]);
			const rs::BigVal constant = literal > 0 ? offset : rs::BigVal(offset - coefficient);
			const rs::BigVal total = full_total - coefficient;
			if (!exactDouble(total + constant)) {
				++counter.simp_stats.sclp_numeric_rejected;
				continue;
			}
			const int column = columns.at(rs::toVar(literal));
			auto& objective_coefficient = objective.terms.at(column);
			glp_set_obj_coef(lp.get(), column, 0.0);
			++counter.simp_stats.sclp_mip_calls;
			const MipResult minimum = optimize(lp.get(), parameters, GLP_MIN,
					counter.simp_stats.sclp_glpk_seconds);
			glp_set_obj_coef(lp.get(), column, objective_coefficient.convert_to<double>());
			if (minimum.state == MipState::INFEASIBLE) return conflict(target);
			if (minimum.state != MipState::OPTIMAL) {
				++counter.simp_stats.sclp_unknown;
				continue;
			}
			rs::BigVal lower = 0;
			if (!integerObjective(minimum.objective + constant.convert_to<double>(), lower) ||
					lower < 0 || lower > total) {
				++counter.simp_stats.sclp_numeric_rejected;
				continue;
			}
			if (lower <= 0 || lower >= gap || gap - lower >= coefficient) continue;
			++counter.simp_stats.sclp_candidates;

			// Keep the target excluded for the entire sweep. The next
			// coefficient must be checked against the newly reduced objective.
			const rs::BigVal replacement = gap - lower;
			const rs::BigVal decrease = coefficient - replacement;
			residual.coeffs[excluded] = replacement.convert_to<Int>();
			full_total -= decrease;
			if (full_total < gap) return conflict(rows.size());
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
			counter.simp_stats.sclp_coefficients += shortened;
			rewrite(counter, counter.rowInfo(target_row.version), residual);
			++counter.simp_stats.sclp_commits;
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

// RPR
SimpResult Simplifier::rpr(PBcounter& counter) {
	if (counter.config.disabled(SimpRule::RPR)) return {};
	if (counter.qhead != static_cast<int>(counter.trail.size()))
		throw std::logic_error("RPR requires a RoundingSat propagation fixpoint");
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
		if (!row.active || !row.open || row.content.coeffs.empty()) return false;
		if (row.content.lits.size() != row.content.coeffs.size() ||
				row.content.rhs <= 0)
			throw std::logic_error("RPR found a malformed residual row");

		Int divisor = 0;
		for (Int coefficient : row.content.coeffs) {
			if (coefficient <= 0)
				throw std::logic_error("RPR found a non-positive coefficient");
			divisor = std::gcd(divisor, coefficient);
		}
		if (divisor <= 0)
			throw std::logic_error("RPR failed to normalize a residual row");

		result = {};
		result.version = info.version;
		result.group = info.group;
		result.helper_safe = counter.simp_rows_.find(info.version) == nullptr;
		result.terms.reserve(row.content.lits.size());
		for (size_t i = 0; i < row.content.lits.size(); ++i)
			result.terms.emplace_back(
					row.content.lits[i], row.content.coeffs[i] / divisor);
		std::sort(result.terms.begin(), result.terms.end(),
				[](const auto& left, const auto& right) {
					return std::abs(left.first) < std::abs(right.first);
				});
		result.degree = row.content.rhs / divisor +
				(row.content.rhs % divisor == 0 ? 0 : 1);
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
	for (const RowInfo* metadata : scopedRows(counter)) {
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
				return {SimpStatus::CONFLICT, {strongest[0]->version, strongest[1]->version}};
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

// RSR
SimpResult Simplifier::rsr(PBcounter& counter) {
	if (counter.config.disabled(SimpRule::RSR)) return {};
	if (counter.qhead != static_cast<int>(counter.trail.size()))
		throw std::logic_error("RSR requires a RoundingSat propagation fixpoint");
	counter.simp_stats.rsr_calls++;

	struct Row {
		RowVersionID version = NO_ROW_VERSION;
		EqualityGroupID group = NO_EQUALITY_GROUP;
		std::vector<std::pair<Int, Int>> terms;
		rs::BigVal degree = 0, slack = 0;
		bool active = true, helper_safe = false;
	};
	auto build = [&](const RowInfo& info, Row& result) {
		const CurrentRow current_row = current(counter, info);
		if (!current_row.active || !current_row.open ||
				current_row.content.coeffs.empty())
			return false;
		result.version = info.version;
		result.group = info.group;
		result.terms.clear();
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
	for (const RowInfo* metadata : scopedRows(counter)) {
		checkStop();
		const RowInfo& info = *metadata;
		Row row;
		if (!build(info, row)) continue;
		counter.simp_stats.rsr_rows++;
		if (info.group != NO_EQUALITY_GROUP)
			counter.simp_stats.rsr_equality_rows++;
		rows.emplace_back(std::move(row));
	}

	// Accumulate overlap directly from signed-literal postings. Each matching
	// pair of terms contributes min(a_i, b_i), once for both directions.
	struct Posting {
		size_t row;
		Int coefficient;
	};
	std::unordered_map<Int, std::vector<Posting>> occurrences;
	for (size_t i = 0; i < rows.size(); ++i)
		for (const auto& [lit, coefficient] : rows[i].terms)
			occurrences[lit].push_back({i, coefficient});

	std::vector<size_t> seen(rows.size(), rows.size());
	std::vector<rs::BigVal> overlap(rows.size());
	std::vector<size_t> candidates;
	std::uint64_t work = 0;
	bool changed = false;
	auto canHelp = [&](const Row& row) {
		return row.helper_safe && (row.group == NO_EQUALITY_GROUP ||
				counter.simp_rows_.find(row.version) == nullptr);
	};
	for (size_t i = 0; i < rows.size(); ++i) {
		checkStop();
		if (!rows[i].active) continue;
		candidates.clear();
		for (const auto& [lit, coefficient] : rows[i].terms) {
			const auto& list = occurrences.at(lit);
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
		}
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
			deactivate(counter, counter.rowInfo(target.version));
			target.active = false;
			changed = true;
			++counter.simp_stats.rsr_proposals;
			++counter.simp_stats.rsr_revalidations;
			++counter.simp_stats.rsr_removed_rows;
			++counter.simp_stats.rsr_commits;
			if (!rows[i].active) break;
		}
	}
	counter.simp_stats.rsr_work += work;
	return {changed ? SimpStatus::ROW_REMOVED : SimpStatus::UNCHANGED};
}

// RUP
SimpResult Simplifier::rup(PBcounter& counter) {
	if (counter.config.disabled(SimpRule::RUP)) return {};
	if (counter.qhead != static_cast<int>(counter.trail.size()))
		throw std::logic_error("RUP requires a RoundingSat propagation fixpoint");
	counter.simp_stats.rup_calls++;

	struct Row {
		RowVersionID version = NO_ROW_VERSION;
		EqualityGroupID group = NO_EQUALITY_GROUP;
		PBconstraint target;
	};

	const Component* component = &counter.cmpmgr.topComponent();
	const auto trail_before = counter.trail;
	auto revision = counter.simp_rows_.nextRevision();
	const auto undos = counter.simp_rows_.undos();
	const auto level = counter.decisionLevel();

	std::vector<Row> rows;
	std::set<size_t> helpers;
	for (const RowInfo* info : scopedRows(counter)) {
		checkStop();
		auto target = current(counter, *info);
		if (!target.open || target.content.lits.empty()) continue;
		if (!counter.simp_rows_.find(info->version)) helpers.insert(rows.size());
		rows.push_back({info->version, info->group, std::move(target.content)});
	}
	std::unordered_map<rs::Var, rs::Var> local_variables;
	auto remap = [&](PBconstraint& row) {
		for (Int& term : row.lits) {
			const rs::Lit literal = static_cast<rs::Lit>(term);
			const auto inserted = local_variables.emplace(rs::toVar(literal), local_variables.size() + 1);
			term = literal > 0 ? inserted.first->second : -inserted.first->second;
		}
	};
	auto prove = [&](size_t target) {
		struct RestoreStats {
			rs::Stats saved;
			~RestoreStats() { rs::stats = saved; }
		} restore{rs::stats};
		ProofSolver proof;
		proof.setNbVars(static_cast<int>(local_variables.size()), true);
		// Attach the negated target first. A small subset of helpers can
		// then close the proof before the rest are materialized.
		counter.simp_stats.rup_work += rows[target].target.lits.size();
		if (proof.conflict(rows[target].target, true)) return true;
		for (size_t i : helpers) {
			checkStop();
			if (i == target) continue;
			const Row& helper = rows[i];
			if (helper.group != NO_EQUALITY_GROUP && counter.simp_rows_.find(helper.version))
				continue;
			counter.simp_stats.rup_work += helper.target.lits.size();
			if (proof.conflict(helper.target, false)) return true;
		}
		return false;
	};

	for (Row& row : rows) {
		counter.simp_stats.rup_rows++;
		if (row.group != NO_EQUALITY_GROUP) counter.simp_stats.rup_equality_rows++;
		remap(row.target);
	}
	counter.simp_stats.rup_variables = std::max<std::uint64_t>(
			counter.simp_stats.rup_variables, local_variables.size());
	bool changed = false;
	size_t remaining = rows.size();
	for (size_t i = 0; i < rows.size(); ++i) {
		checkStop();
		++counter.simp_stats.rup_targets;
		++counter.simp_stats.rup_checks;
		if (!prove(i)) continue;
		++counter.simp_stats.rup_proofs;
		++counter.simp_stats.rup_revalidations;
		if (&counter.cmpmgr.topComponent() != component || counter.trail != trail_before ||
				counter.qhead != static_cast<int>(counter.trail.size()) ||
				counter.decisionLevel() != level ||
				counter.simp_rows_.nextRevision() != revision || counter.simp_rows_.undos() != undos)
			break;

		deactivate(counter, counter.rowInfo(rows[i].version));
		helpers.erase(i);
		revision = counter.simp_rows_.nextRevision();
		++counter.simp_stats.rup_removed_rows;
		++counter.simp_stats.rup_commits;
		changed = true;
		if (--remaining == 1) break;
	}
	return {changed ? SimpStatus::ROW_REMOVED : SimpStatus::UNCHANGED};
}

// RIR-LP
SimpResult Simplifier::rirlp(PBcounter& counter) {
	if (counter.config.disabled(SimpRule::RIRLP)) return {};

	if (counter.qhead != static_cast<int>(counter.trail.size()))
		throw std::logic_error("RIR-LP requires a RoundingSat propagation fixpoint");
	counter.simp_stats.rirlp_calls++;
	SimpClock clock(counter.simp_stats.rirlp_seconds);

	const MipVariables local(counter.cmpmgr.topComponent(), counter.Pos);
	const auto& [variables, columns] = local;
	if (variables.empty()) return {};

	struct Row {
		RowVersionID version = NO_ROW_VERSION;
		PBconstraint residual;
	};
	std::vector<Row> rows;
	std::uint64_t input_work = variables.size() + counter.trail.size();
	for (const RowInfo* metadata : scopedRows(counter)) {
		const RowInfo& info = *metadata;
		const CurrentRow residual = current(counter, info);
		if (!residual.active || !residual.open || residual.content.coeffs.empty())
			continue;
		rows.push_back({info.version, residual.content});
		input_work += residual.content.lits.size();
		if (info.group != NO_EQUALITY_GROUP)
			counter.simp_stats.rirlp_equality_rows++;
	}
	counter.simp_stats.rirlp_rows += rows.size();
	counter.simp_stats.rirlp_work += input_work;
	if (rows.size() < 2) return {};

	std::vector<MipRow> model;
	model.reserve(rows.size());
	for (const Row& row : rows) {
		MipRow converted;
		if (!mipRow(row.residual, columns, converted, "RIR-LP")) {
			counter.simp_stats.rirlp_numeric_rejected++;
			return {};
		}
		model.push_back(std::move(converted));
	}

	GlpkOutput glpk_output;
	MipPtr lp = mipModel(model, variables.size());
	if (!lp) {
		++counter.simp_stats.rirlp_numeric_rejected;
		return {};
	}
	MipParameters parameters;
	std::vector<bool> removed(rows.size(), false);
	bool changed = false;
	size_t remaining = rows.size();
	for (size_t target = 0; target < rows.size(); ++target) {
		checkStop();
		counter.simp_stats.rirlp_targets++;
		const Row& target_row = rows[target];

		const MipRow& objective_row = model[target];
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
			counter.simp_stats.rirlp_numeric_rejected++;
			continue;
		}

		glp_set_row_bnds(lp.get(), target + 1, GLP_FR, 0.0, 0.0);
		for (const auto& [column, value] : objective_row.terms)
			glp_set_obj_coef(lp.get(), column, value.convert_to<double>());
		auto restore = [&]() {
			glp_set_row_bnds(lp.get(), target + 1, GLP_LO,
					objective_row.degree.convert_to<double>(), 0.0);
		};
		auto clearObjective = [&]() {
			for (const auto& term : objective_row.terms) glp_set_obj_coef(lp.get(), term.first, 0.0);
		};

		counter.simp_stats.rirlp_mip_calls++;
		const MipResult minimum = optimize(lp.get(), parameters, GLP_MIN,
				counter.simp_stats.rirlp_glpk_seconds);
		bool infeasible = minimum.state == MipState::INFEASIBLE;
		bool include_target = false;
		bool redundant = false;
		const double offset = constant.convert_to<double>();
		const rs::BigVal gap(target_row.residual.rhs);
		rs::BigVal lower = 0;
		if (minimum.state == MipState::UNKNOWN) {
			++counter.simp_stats.rirlp_unknown;
		} else if (minimum.state == MipState::OPTIMAL) {
			if (!integerObjective(minimum.objective + offset, lower) || lower < 0 || lower > total) {
				++counter.simp_stats.rirlp_numeric_rejected;
			} else if (lower >= gap) {
				redundant = true;
			} else {
				++counter.simp_stats.rirlp_mip_calls;
				const MipResult maximum = optimize(lp.get(), parameters, GLP_MAX,
						counter.simp_stats.rirlp_glpk_seconds);
				rs::BigVal upper = 0;
				if (maximum.state == MipState::UNKNOWN) {
					++counter.simp_stats.rirlp_unknown;
				} else if (maximum.state == MipState::INFEASIBLE) {
					infeasible = true;
				} else if (!integerObjective(maximum.objective + offset, upper) ||
						upper < lower || upper > total) {
					++counter.simp_stats.rirlp_numeric_rejected;
				} else if (upper < gap) {
					infeasible = include_target = true;
				}
			}
		}

		if (infeasible) {
			std::vector<RowVersionID> premises;
			for (size_t i = 0; i < rows.size(); ++i)
				if (!removed[i] && (i != target || include_target)) premises.push_back(rows[i].version);
			counter.simp_stats.rirlp_conflicts++;
			return {SimpStatus::CONFLICT, std::move(premises)};
		}
		clearObjective();
		if (!redundant) {
			restore();
			continue;
		}

		++counter.simp_stats.rirlp_candidates;
		++counter.simp_stats.rirlp_revalidations;
		deactivate(counter, counter.rowInfo(target_row.version));
		removed[target] = true; // row remains free in the reused GLPK model
		++counter.simp_stats.rirlp_removed_rows;
		++counter.simp_stats.rirlp_commits;
		changed = true;
		if (--remaining == 1) break;
	}
	return {changed ? SimpStatus::ROW_REMOVED : SimpStatus::UNCHANGED};
}

SimpResult Simplifier::strengthenCoefficients(PBcounter& counter) {
	if (counter.config.disabled(SimpRule::SC)) return sclp(counter);
	if (counter.config.disabled(SimpRule::SCLP)) return sc(counter);

	assert(counter.root_k.state == RootK::State::COMPLETE);
	const auto threshold = counter.root_k.k;
	Component& component = counter.cmpmgr.topComponent();
	if (static_cast<std::uint64_t>(component.nVars()) <= threshold) return sc(counter);
	std::uint64_t unfixed = 0;
	for (int i = 0; i < component.nVars(); ++i)
		if (counter.Pos[component[i] + 1] == rs::INF && ++unfixed > threshold)
			return sclp(counter);
	return sc(counter);
}

// Each phase consumes the entire current subsystem.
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
	auto result = finishAssignments(counter, native_conflict, brs(counter));
	if (record(result)) return result;
	checkStop();
	result = bicp(counter, native_conflict);
	if (record(result)) return result;
	checkStop();
	result = sblp(counter, native_conflict);
	if (record(result)) return result;

	using Phase = SimpResult (*)(PBcounter&);
	static constexpr Phase phases[] = {
		[](PBcounter& c) { return normalize(c, SimpDirty::CS | SimpDirty::GCD); },
		[](PBcounter& c) { return normalize(c, SimpDirty::CARD); },
		strengthenCoefficients, rpr, rsr, rup, rirlp
	};
	for (auto phase : phases) {
		checkStop();
		result = phase(counter);
		if (record(result)) return result;
	}
	// Units in retained rows can be propagated on the next node visit.
	return {rows};
}

} // namespace GPMC
