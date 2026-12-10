#include <gmpxx.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>
#include <memory>
#include <numeric>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "mpfr/mpreal.h"
#include "core/Counter.h"

#ifdef PBMC_USE_GLPK
#include <glpk.h>
#endif

namespace GPMC {

struct SimpClock {
	double& seconds;
	double start = Glucose::cpuTime();
	explicit SimpClock(double& total) : seconds(total) {}
	~SimpClock() { seconds += Glucose::cpuTime() - start; }
	SimpClock(const SimpClock&) = delete;
	SimpClock& operator=(const SimpClock&) = delete;
};

// Root Jaccard/K statistics only; no stage selection.
void RootK::compute(const RootStats& root, const std::vector<PBconstraint>& input,
		std::uint64_t max_work, std::uint64_t max_entries, std::size_t max_bits) {
	if (state != State::OFF)
		throw std::logic_error("root K must be computed only once per input");
	SimpClock clock(seconds);
	state = State::BUDGET;
	n = root.vars;
	rows = root.rows;
	const mpz_class m(std::to_string(rows));
	pairs = m * (m - 1) / 2;
	if (rows < 2 || root.max_degree < 2 || root.nnz == 0) {
		k = n;
		state = State::COMPLETE;
		return;
	}
	const mpz_class degree(std::to_string(root.max_degree));
	if (root.terms > max_work || degree * (degree - 1) / 2 > mpz_class(std::to_string(max_work)))
		return;

	std::uint64_t entries = 0;
	auto claim = [&](std::uint64_t count = 1) {
		if (count > max_entries - entries) return false;
		entries += count;
		peak_entries = std::max(peak_entries, entries);
		return true;
	};
	auto spend = [&]() {
		if (work == max_work) return false;
		++work;
		return true;
	};
	std::vector<std::vector<Int>> supports;
	std::unordered_map<Int, std::vector<std::size_t>> occ;
	for (const PBconstraint& row : input) {
		std::unordered_map<Int, mpz_class> net;
		for (std::size_t i = 0; i < row.lits.size(); ++i) {
			if (!spend()) return;
			const Int variable = std::abs(row.lits[i]);
			auto found = net.find(variable);
			if (found == net.end()) {
				if (!claim()) return;
				found = net.emplace(variable, 0).first;
			}
			if (row.lits[i] > 0) found->second += row.coeffs[i];
			else found->second -= row.coeffs[i];
		}
		std::vector<Int> support;
		for (const auto& term : net) {
			if (!spend()) return;
			if (term.second == 0) continue;
			if (!claim()) return;
			support.push_back(term.first);
		}
		entries -= net.size();
		net.clear();
		if (support.empty()) continue;
		if (!claim()) return;
		supports.push_back(std::move(support));
		for (Int variable : supports.back()) {
			if (!spend()) return;
			auto found = occ.find(variable);
			if (found == occ.end()) {
				if (!claim()) return;
				found = occ.emplace(variable, std::vector<std::size_t>{}).first;
			}
			if (!claim()) return;
			found->second.push_back(supports.size() - 1);
		}
	}

	mpq_class sum = 0;
	for (std::size_t row = 0; row < supports.size(); ++row) {
		std::unordered_map<std::size_t, std::size_t> intersections;
		for (Int variable : supports[row]) {
			if (!spend()) return;
			for (std::size_t other : occ.at(variable)) {
				if (other >= row) break;
				if (!spend()) return;
				auto found = intersections.find(other);
				if (found == intersections.end()) {
					if (!claim()) return;
					found = intersections.emplace(other, 0).first;
				}
				++found->second;
			}
		}
		for (const auto& pair : intersections) {
			if (!spend()) return;
			const std::size_t size = supports[row].size() + supports[pair.first].size() - pair.second;
			mpq_class term(pair.second, size);
			term.canonicalize();
			sum += term;
			++overlaps;
			if (mpz_sizeinbase(mpq_numref(sum.get_mpq_t()), 2) > max_bits ||
					mpz_sizeinbase(mpq_denref(sum.get_mpq_t()), 2) > max_bits)
				return;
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
	printf("c o Root K state           = %s\n", state == State::COMPLETE ? "complete" : "budget");
	printf("c o Root K policy          = unchanged\n");
	printf("c o Root K n0              = %"PRIu64"\n", n);
	printf("c o Root K m0              = %"PRIu64"\n", rows);
	printf("c o Root K all pairs       = %s\n", pairs.get_str().c_str());
	printf("c o Root K overlap pairs   = %"PRIu64"\n", overlaps);
	printf("c o Root K work            = %"PRIu64"\n", work);
	printf("c o Root K entries         = %"PRIu64"\n", peak_entries);
	printf("c o Root K seconds         = %.9f\n", seconds);
	printf("c o Root K Jreg            = %s\n", state == State::COMPLETE ? jreg.get_str().c_str() : "unavailable");
	printf("c o Root K value           = %s\n", state == State::COMPLETE ? std::to_string(k).c_str() : "unavailable");
}

#ifdef PBMC_USE_GLPK
enum class MipState : std::uint8_t { OPTIMAL, INFEASIBLE, UNKNOWN };

struct MipResult {
	MipState state = MipState::UNKNOWN;
	double objective = 0.0;
};

enum class ExactState : std::uint8_t {
	PROVED,
	REJECTED,
	BASE_UNSAT,
	UNKNOWN
};

struct ExactResult {
	ExactState state = ExactState::UNKNOWN;
	std::uint64_t work = 0;
};

static bool exactDouble(rs::BigVal value) {
	static const rs::BigVal limit("9007199254740992");
	if (value < 0) value = -value;
	return value <= limit;
}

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
		const std::vector<MipRow>& rows, size_t variables, size_t excluded) {
	MipPtr lp(nullptr, &glp_delete_prob);
	const bool skip = excluded < rows.size();
	const size_t row_count = rows.size() - (skip ? 1 : 0);
	// GLPK 4.65 API dimensions; full scans must not overflow or call xerror().
	if (row_count == 0 || variables == 0 || row_count > 100000000 || variables > 100000000)
		return lp;
	std::uint64_t nonzeros = 0;
	for (size_t i = 0; i < rows.size(); ++i) {
		if (i == excluded) continue;
		nonzeros += rows[i].terms.size();
		if (nonzeros > 500000000) return lp;
	}
	lp.reset(glp_create_prob());
	glp_add_rows(lp.get(), row_count);
	int target_row = 0;
	for (size_t i = 0; i < rows.size(); ++i) {
		if (i == excluded) continue;
		++target_row;
		glp_set_row_bnds(lp.get(), target_row, GLP_LO,
				rows[i].degree.template convert_to<double>(), 0.0);
	}
	glp_add_cols(lp.get(), variables);
	for (size_t column = 0; column < variables; ++column) {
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
		if (i == excluded) continue;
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

static MipResult optimize(
		glp_prob* lp, glp_smcp& simplex, glp_iocp& integer, int direction,
		double& seconds) {
	SimpClock clock(seconds);
	MipResult result;
	glp_set_obj_dir(lp, direction);
	const int simplex_result = glp_simplex(lp, &simplex);
	if (simplex_result == GLP_ENOPFS || simplex_result == GLP_ENOFEAS ||
			glp_get_status(lp) == GLP_NOFEAS) {
		result.state = MipState::INFEASIBLE;
		return result;
	}
	if (simplex_result != 0 || glp_get_status(lp) != GLP_OPT) return result;

	const int integer_result = glp_intopt(lp, &integer);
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

struct ExactSolver final : rs::Solver {
	bool add(const PBconstraint& row) {
		rs::CeArb constraint = cePools.takeArb();
		for (size_t i = 0; i < row.lits.size(); ++i)
			constraint->addLhs(rs::BigCoef(row.coeffs[i]),
					static_cast<rs::Lit>(row.lits[i]));
		constraint->addRhs(rs::BigCoef(row.rhs));
		constraint->orig = rs::Origin::FORMULA;
		return addInputConstraint(constraint).second != rs::ID_Unsat;
	}
};

static ExactResult exactCheck(const std::vector<PBconstraint>& rows,
		const std::vector<rs::Lit>& trail, int variables,
		rs::Lit assumption, double seconds, double& check_seconds, double& solve_seconds) {
	SimpClock clock(check_seconds);
	ExactResult result;
	if (variables <= 0 || assumption == 0 || rs::toVar(assumption) > variables)
		return result;

	struct RestoreGlobals {
		rs::Stats stats = rs::stats;
		double time_limit = rs::options.time_limit.get();
		~RestoreGlobals() {
			rs::stats = stats;
			rs::options.time_limit.get() = time_limit;
		}
	} restore;
	const double deadline = restore.stats.getTime() + seconds;
	rs::Stats proof_stats{};
	proof_stats.STARTTIME = restore.stats.STARTTIME;
	proof_stats.RUNSTARTTIME = Glucose::cpuTime();
	rs::stats = proof_stats;
	if (restore.time_limit < 0 || deadline < restore.time_limit)
		rs::options.time_limit.get() = deadline;

	try {
		ExactSolver proof;
		proof.setNbVars(variables, true);
		for (const PBconstraint& row : rows)
			if (!proof.add(row)) {
				result.state = ExactState::BASE_UNSAT;
				result.work = rs::stats.getDetTime();
				return result;
			}
		for (rs::Lit literal : trail)
			if (proof.addUnitConstraint(literal, rs::Origin::FORMULA).second ==
					rs::ID_Unsat) {
				result.state = ExactState::BASE_UNSAT;
				result.work = rs::stats.getDetTime();
				return result;
			}

		rs::IntSet assumptions(variables, {assumption});
		proof.setAssumptions(assumptions);
		while (true) {
			rs::SolveState state;
			{
				SimpClock solve_clock(solve_seconds);
				state = proof.solve().state;
			}
			if (state == rs::SolveState::INPROCESSED ||
					state == rs::SolveState::RESTARTED)
				continue;
			if (state == rs::SolveState::INCONSISTENT)
				result.state = ExactState::PROVED;
			else if (state == rs::SolveState::SAT)
				result.state = ExactState::REJECTED;
			else if (state == rs::SolveState::UNSAT)
				result.state = ExactState::BASE_UNSAT;
			break;
		}
	} catch (const rs::AsynchronousInterrupt&) {
		if (rs::asynch_interrupt) throw;
		result.state = ExactState::UNKNOWN;
	}
	result.work = rs::stats.getDetTime();
	return result;
}
#endif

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
			const SimpUndo change = undo_.back();
			if (change.existed)
				rows_[change.row] = change.previous;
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

template <typename T_data>
void PBcounter<T_data>::backjumpTo(int level) {
	if (level < 0 || level > decisionLevel())
		throw std::invalid_argument("invalid PBMC backjump level");
	if (!simp_active_ && level < decisionLevel()) simp_budget_.clear();
	rs::Solver::backjumpTo(level);
	simp_rows_.undo(level);
#ifndef NDEBUG
	simp_rows_.validate(level);
#endif
}

template <typename T_data>
const RowInfo& Simplifier<T_data>::findRow(
		PBcounter<T_data>& counter, RowVersionID version) {
	const RowInfo* result = nullptr;
	for (const RowInfo& row : counter.rows_) {
		if (row.version != version) continue;
		if (result != nullptr)
			throw std::logic_error("duplicate simplification row version");
		result = &row;
	}
	if (result == nullptr)
		throw std::logic_error("unknown simplification row version");
	return *result;
}

template <typename T_data>
const EqGroup& Simplifier<T_data>::findGroup(
		PBcounter<T_data>& counter, EqualityGroupID id) {
	const EqGroup* result = nullptr;
	for (const EqGroup& group : counter.groups_) {
		if (group.id != id) continue;
		if (result != nullptr)
			throw std::logic_error("duplicate simplification equality group");
		result = &group;
	}
	if (result == nullptr)
		throw std::logic_error("unknown simplification equality group");
	return *result;
}

template <typename T_data>
void Simplifier<T_data>::deactivate(
		PBcounter<T_data>& counter, const RowInfo& row) {
	if (row.group == NO_EQUALITY_GROUP) {
		const CurrentRow staged = effective(counter, row);
		if (!staged.active || !counter.simp_rows_.set(
				row, staged.content, false, counter.decisionLevel()))
			throw std::logic_error("failed to deactivate a simplification row");
		return;
	}

	const EqGroup& group = findGroup(counter, row.group);
	const RowInfo& lower_info = findRow(counter, group.lower);
	const RowInfo& upper_info = findRow(counter, group.upper);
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

template <typename T_data>
typename Simplifier<T_data>::CurrentRow Simplifier<T_data>::effective(
		PBcounter<T_data>& counter, const RowInfo& row, bool overlay) {
	CurrentRow result;
	const SimpRow* changed = overlay
			? counter.simp_rows_.find(row.version) : nullptr;
	if (changed != nullptr) {
		if (counter.cmpmgr.cache().legacy())
			throw std::logic_error("legacy cache cannot consume a residual overlay");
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

template <typename T_data>
typename Simplifier<T_data>::CurrentRow Simplifier<T_data>::current(
		PBcounter<T_data>& counter, const RowInfo& row, bool overlay) {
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

// BRS (basic + RIR)
template <typename T_data>
SimpResult Simplifier<T_data>::brs(PBcounter<T_data>& counter) {
	if (counter.config.disabled(SimpRule::BRS)) return {};
	if (counter.qhead != static_cast<int>(counter.trail.size()))
		throw std::logic_error("BRS requires a RoundingSat propagation fixpoint");
	counter.simp_stats.brs_calls++;
	Component& component = counter.cmpmgr.topComponent();
	std::unordered_set<ClID> current_rows;
	for (int i = component.nVars() + 1;
			i < component.nVars() + component.nlongCls() + 1; ++i)
		current_rows.insert(component[i]);

	std::vector<const RowInfo*> satisfied;
	for (const RowInfo& row : counter.rows_) {
		if (row.state != RowState::ATTACHED ||
				!current_rows.count(counter.cmpmgr.rowBind(row.version).clid)) continue;
		counter.simp_stats.brs_rows++;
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
		const bool mother_satisfied = gap <= 0;
		if (mother_satisfied) counter.simp_stats.brs_satisfied++;
		else {
			if (available < gap)
				throw std::logic_error("BRS found a conflict missed by native propagation");
			if (largest > available - gap)
				throw std::logic_error("BRS found an implication missed by native propagation");
			counter.simp_stats.brs_open++;
		}

		const SimpRow* overlay = counter.simp_rows_.find(row.version);
		bool row_satisfied = mother_satisfied;
		if (overlay != nullptr) {
			const CurrentRow residual = current(counter, row);
			if (!residual.active) continue;
			counter.simp_stats.brs_scans++;
			row_satisfied = !residual.open;
		} else counter.simp_stats.brs_reused++;
		counter.simp_stats.brs_active++;
		if (row.group != NO_EQUALITY_GROUP) counter.simp_stats.brs_equality_rows++;
		if (row_satisfied) satisfied.push_back(&row);
	}
	if (satisfied.empty()) return {};
	counter.simp_stats.brs_proposals++;
	if (counter.cmpmgr.cache().legacy()) return {};

	const RowInfo& target = *satisfied.front();
	std::uint64_t removed = 1;
	if (target.group == NO_EQUALITY_GROUP) deactivate(counter, target);
	else {
		const EqGroup& group = findGroup(counter, target.group);
		CurrentRow lower = effective(counter, findRow(counter, group.lower));
		CurrentRow upper = effective(counter, findRow(counter, group.upper));
		removed = 0;
		for (const RowInfo* row : satisfied) {
			if (row->version == group.lower && lower.active) {
				lower.active = false; ++removed;
			}
			if (row->version == group.upper && upper.active) {
				upper.active = false; ++removed;
			}
		}
		if (!counter.simp_rows_.setGroup(group, lower.content, lower.active,
				upper.content, upper.active, counter.decisionLevel()))
			throw std::logic_error("BRS failed to publish an equality transaction");
	}
	counter.simp_stats.brs_removed_rows += removed;
	counter.simp_stats.brs_commits++;
	return {SimpStatus::ROW_REMOVED};
}

template <typename T_data>
SimpResult Simplifier<T_data>::imply(
		PBcounter<T_data>& counter, rs::Lit literal) {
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

// BICP (AP + FLP)
template <typename T_data>
SimpResult Simplifier<T_data>::bicp(PBcounter<T_data>& counter) {
	const std::uint64_t max_candidates = counter.simp_budget_.left(
			counter.simp_stats, &SimpStats::bicp_candidates, 32);
	constexpr std::uint64_t max_probe_work = 50000;
	const std::uint64_t max_node_work = counter.simp_budget_.left(
			counter.simp_stats, &SimpStats::bicp_work, 200000);
	enum class ProbeState : std::uint8_t { COMPLETE, CONFLICT, UNKNOWN };
	struct ProbeResult {
		ProbeState state = ProbeState::UNKNOWN;
		std::vector<rs::Lit> implied;
		std::uint64_t work = 0;
	};

	if (counter.config.disabled(SimpRule::BICP)) return {};
	if (counter.qhead != static_cast<int>(counter.trail.size()))
		throw std::logic_error("BICP requires a RoundingSat propagation fixpoint");

	counter.simp_stats.bicp_calls++;
	if (max_candidates == 0 || max_node_work == 0) {
		counter.simp_stats.optional_skips++;
		return {SimpStatus::BUDGET};
	}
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
	const bool candidate_limited = candidates.size() > max_candidates;
	if (candidate_limited) candidates.resize(max_candidates);

	std::uint64_t node_work = 0;
	bool budget_limited = candidate_limited;
	for (rs::Var variable : candidates) {
		if (node_work >= max_node_work) {
			budget_limited = true;
			break;
		}
		counter.simp_stats.bicp_candidates++;

		auto probe = [&](rs::Lit assumption) {
			ProbeResult result;
			const int base_level = counter.decisionLevel();
			const int base_qhead = counter.qhead;
			const std::vector<rs::Lit> trail_before = counter.trail;
			const std::vector<int> limits_before = counter.trail_lim;
			const std::vector<int> levels_before = counter._Level;
			const std::vector<int> pos_before = counter.Pos;
			const std::vector<rs::CRef> reasons_before = counter.Reason;
			const std::vector<rs::Lit> phase_before = counter.phase;
			const std::vector<rs::ActValV> activity_before = counter.activity;
			const size_t constraints_before = counter.constraints.size();
			const size_t external_before = counter.external.size();
			const size_t learned_before = counter.learnedStack.size();
			const uint32_t allocator_at = counter.ca.at;
			const uint32_t allocator_wasted = counter.ca.wasted;
			const rs::ActValC activity_inc = counter.c_vsids_inc;
			const rs::Stats stats_before = rs::stats;

			struct ConstraintState {
				rs::CRef cref;
				rs::ActValC activity;
				unsigned lbd;
			};
			std::vector<ConstraintState> constraint_state;
			constraint_state.reserve(counter.constraints.size());
			for (rs::CRef cref : counter.constraints) {
				const rs::Constr& constraint = counter.ca[cref];
				constraint_state.push_back({cref, constraint.act, constraint.lbd()});
			}

			bool conflict = false;
			try {
				counter.decide(assumption);
				counter.simp_stats.bicp_probes++;
				conflict = static_cast<bool>(counter.runPropagationWithoutLearnt(true));
				if (!conflict) {
					for (size_t i = trail_before.size() + 1;
							i < counter.trail.size(); ++i)
						result.implied.push_back(counter.trail[i]);
				}
			} catch (...) {
				counter.backjumpTo(base_level);
				counter.Reason = reasons_before;
				counter.phase = phase_before;
				counter.activity = activity_before;
				counter.c_vsids_inc = activity_inc;
				for (const ConstraintState& saved : constraint_state) {
					counter.ca[saved.cref].act = saved.activity;
					counter.ca[saved.cref].setLBD(saved.lbd);
				}
				throw;
			}

			counter.backjumpTo(base_level);
			const long long elapsed = rs::stats.getDetTime() - stats_before.getDetTime();
			result.work = static_cast<std::uint64_t>(std::max(1LL, elapsed));
			counter.Reason = reasons_before;
			counter.phase = phase_before;
			counter.activity = activity_before;
			counter.c_vsids_inc = activity_inc;
			for (const ConstraintState& saved : constraint_state) {
				counter.ca[saved.cref].act = saved.activity;
				counter.ca[saved.cref].setLBD(saved.lbd);
			}
			// NTRAILPOPS is a monotone propagation generation used by watched
			// constraints to invalidate their internal scan index.  Probe work is
			// therefore retained in RoundingSat's counters instead of rewinding it.

			if (counter.decisionLevel() != base_level || counter.qhead != base_qhead ||
					counter.trail != trail_before || counter.trail_lim != limits_before ||
					counter._Level != levels_before || counter.Pos != pos_before ||
					counter.Reason != reasons_before || counter.phase != phase_before ||
					counter.activity != activity_before ||
					counter.constraints.size() != constraints_before ||
					counter.external.size() != external_before ||
					counter.learnedStack.size() != learned_before ||
					counter.ca.at != allocator_at || counter.ca.wasted != allocator_wasted)
				throw std::logic_error("BICP failed to restore the RoundingSat probe state");

			if (result.work > max_probe_work ||
					result.work > max_node_work - std::min(node_work, max_node_work)) {
				result.state = ProbeState::UNKNOWN;
				result.implied.clear();
			} else {
				result.state = conflict ? ProbeState::CONFLICT : ProbeState::COMPLETE;
			}
			return result;
		};

		ProbeResult negative = probe(-variable);
		node_work += negative.work;
		counter.simp_stats.bicp_work += negative.work;
		if (negative.state == ProbeState::COMPLETE)
			counter.simp_stats.bicp_complete++;
		else if (negative.state == ProbeState::CONFLICT)
			counter.simp_stats.bicp_conflicts++;
		else {
			counter.simp_stats.bicp_unknown++;
			budget_limited = true;
		}

		ProbeResult positive;
		if (node_work < max_node_work) {
			positive = probe(variable);
			node_work += positive.work;
			counter.simp_stats.bicp_work += positive.work;
			if (positive.state == ProbeState::COMPLETE)
				counter.simp_stats.bicp_complete++;
			else if (positive.state == ProbeState::CONFLICT)
				counter.simp_stats.bicp_conflicts++;
			else {
				counter.simp_stats.bicp_unknown++;
				budget_limited = true;
			}
		} else {
			budget_limited = true;
		}

		const bool negative_conflict = negative.state == ProbeState::CONFLICT;
		const bool positive_conflict = positive.state == ProbeState::CONFLICT;
		rs::Lit implied = 0;
		if (negative_conflict && positive_conflict) {
			counter.simp_stats.bicp_unsat++;
			implied = variable;
		} else if (negative_conflict || positive_conflict) {
			counter.simp_stats.bicp_failed++;
			implied = negative_conflict ? variable : -variable;
		}
		if (negative.state == ProbeState::COMPLETE &&
				positive.state == ProbeState::COMPLETE) {
			std::unordered_set<rs::Lit> left(
					negative.implied.begin(), negative.implied.end());
			for (rs::Lit literal : positive.implied) {
				if (!left.count(literal)) continue;
				counter.simp_stats.bicp_common++;
				if (implied == 0 && component_vars.count(rs::toVar(literal)) &&
						counter.Pos[rs::toVar(literal)] == rs::INF)
					implied = literal;
			}
		}
		if (implied != 0) {
			counter.simp_stats.bicp_implied++;
			return imply(counter, implied);
		}

		if (budget_limited && node_work >= max_node_work) break;
	}
	return {budget_limited ? SimpStatus::BUDGET : SimpStatus::UNCHANGED};
}

// SB-LP
template <typename T_data>
SimpResult Simplifier<T_data>::sblp(PBcounter<T_data>& counter) {
	if (counter.config.disabled(SimpRule::SBLP)) return {};
#ifndef PBMC_USE_GLPK
	return {};
#else
	const std::uint64_t max_candidates = counter.simp_budget_.left(
			counter.simp_stats, &SimpStats::sblp_targets, 16, counter.config.lp_full);
	const std::uint64_t max_mip_calls = counter.simp_budget_.left(
			counter.simp_stats, &SimpStats::sblp_mip_calls, 32, counter.config.lp_full);
	const std::uint64_t max_input_work = counter.config.lp_full ? UINT64_MAX : 50000;
	std::uint64_t max_exact_work = counter.simp_budget_.left(
			counter.simp_stats, &SimpStats::sblp_work, 200000, counter.config.lp_full);
	const size_t max_exact_variables = counter.config.lp_full ? INT_MAX - 1 : 64;
	constexpr double exact_seconds = 0.05;

	if (counter.qhead != static_cast<int>(counter.trail.size()))
		throw std::logic_error("SB-LP requires a RoundingSat propagation fixpoint");
	counter.simp_stats.sblp_calls++;
	if (max_candidates == 0 || max_mip_calls < 2 || max_exact_work == 0) {
		counter.simp_stats.optional_skips++;
		counter.simp_stats.sblp_budgets++;
		return {SimpStatus::BUDGET};
	}
	SimpClock clock(counter.simp_stats.sblp_seconds);

	Component& component = counter.cmpmgr.topComponent();
	std::unordered_set<ClID> current_rows;
	current_rows.reserve(component.nlongCls());
	for (int i = component.nVars() + 1;
			i < component.nVars() + component.nlongCls() + 1; ++i)
		current_rows.insert(component[i]);

	std::vector<rs::Var> variables;
	std::unordered_map<rs::Var, int> columns;
	variables.reserve(component.nVars());
	for (int i = 0; i < component.nVars(); ++i) {
		const rs::Var variable = component[i] + 1;
		if (counter.Pos[variable] != rs::INF) continue;
		columns.emplace(variable, static_cast<int>(variables.size()) + 1);
		variables.push_back(variable);
	}
	counter.simp_stats.sblp_variables += variables.size();
	if (variables.empty()) return {};

	std::vector<PBconstraint> residual_rows;
	std::vector<PBconstraint> proof_rows;
	std::uint64_t input_work = variables.size() + counter.trail.size();
	for (const RowInfo& info : counter.rows_) {
		if (info.state != RowState::ATTACHED) continue;
		const ComponentBind& bind = counter.cmpmgr.rowBind(info.version);
		if (!current_rows.count(bind.clid)) continue;

		const CurrentRow mother = effective(counter, info, false);
		if (mother.active) {
			proof_rows.push_back(mother.content);
			input_work += mother.content.lits.size();
		}
		const CurrentRow residual = current(counter, info);
		if (!residual.active || !residual.open) continue;
		residual_rows.push_back(residual.content);
		input_work += residual.content.lits.size();
	}
	counter.simp_stats.sblp_rows += residual_rows.size();
	counter.simp_stats.sblp_work += input_work;
	if (residual_rows.empty()) return {};
	if (input_work > max_input_work || input_work > max_exact_work) {
		counter.simp_stats.sblp_budgets++;
		return {SimpStatus::BUDGET};
	}

	max_exact_work -= input_work;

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

	std::unordered_map<rs::Var, rs::Var> local_variable;
	for (const PBconstraint& row : proof_rows)
		for (Int literal : row.lits) {
			const rs::Var variable = rs::toVar(static_cast<rs::Lit>(literal));
			if (!local_variable.count(variable))
				local_variable.emplace(variable, local_variable.size() + 1);
		}
	std::vector<PBconstraint> local_rows = proof_rows;
	for (PBconstraint& row : local_rows)
		for (Int& literal : row.lits) {
			const rs::Lit global = static_cast<rs::Lit>(literal);
			const rs::Var local = local_variable.at(rs::toVar(global));
			literal = global > 0 ? local : -local;
		}
	std::vector<rs::Lit> local_trail;
	for (rs::Lit literal : counter.trail) {
		const auto found = local_variable.find(rs::toVar(literal));
		if (found != local_variable.end())
			local_trail.push_back(literal > 0 ? found->second : -found->second);
	}

	auto exact = [&](rs::Lit implied) {
		ExactResult result;
		const auto local = local_variable.find(rs::toVar(implied));
		if (local == local_variable.end() || local_variable.size() > max_exact_variables)
			return result;
		const rs::Lit opposite = implied > 0 ? -local->second : local->second;
		return exactCheck(local_rows, local_trail,
				static_cast<int>(local_variable.size()), opposite, exact_seconds,
				counter.simp_stats.sblp_check_seconds, counter.simp_stats.sblp_check_solve_seconds);
	};

	MipPtr lp = mipModel(model, variables.size(), model.size());
	if (!lp) {
		counter.simp_stats.sblp_numeric_rejected++;
		return {};
	}
	struct GlpkOutput {
		int previous = glp_term_out(GLP_OFF);
		~GlpkOutput() { glp_term_out(previous); }
	} glpk_output;

	glp_smcp simplex;
	glp_init_smcp(&simplex);
	simplex.msg_lev = GLP_MSG_OFF;
	simplex.tm_lim = 50;
	glp_iocp integer;
	glp_init_iocp(&integer);
	integer.msg_lev = GLP_MSG_OFF;
	integer.tm_lim = 50;

	std::vector<rs::Var> candidates = variables;
	bool budget = candidates.size() > max_candidates;
	if (budget) candidates.resize(max_candidates);
	std::uint64_t mip_calls = 0;
	std::uint64_t exact_work = 0;
	for (rs::Var variable : candidates) {
		if (mip_calls + 2 > max_mip_calls || exact_work >= max_exact_work) {
			budget = true;
			break;
		}
		counter.simp_stats.sblp_targets++;
		const int column = columns.at(variable);
		glp_set_obj_coef(lp.get(), column, 1.0);

		mip_calls++;
		counter.simp_stats.sblp_mip_calls++;
		const MipResult minimum = optimize(lp.get(), simplex, integer, GLP_MIN,
				counter.simp_stats.sblp_glpk_seconds);
		rs::Lit implied = 0;
		if (minimum.state == MipState::INFEASIBLE) {
			counter.simp_stats.sblp_unknown++;
			glp_set_obj_coef(lp.get(), column, 0.0);
			break;
		}
		if (minimum.state == MipState::UNKNOWN) {
			counter.simp_stats.sblp_unknown++;
			glp_set_obj_coef(lp.get(), column, 0.0);
			continue;
		}
		rs::BigVal objective = 0;
		if (integerObjective(minimum.objective, objective) && objective == 1) {
			implied = variable;
		} else {
			mip_calls++;
			counter.simp_stats.sblp_mip_calls++;
			const MipResult maximum = optimize(lp.get(), simplex, integer, GLP_MAX,
					counter.simp_stats.sblp_glpk_seconds);
			objective = 0;
			if (maximum.state == MipState::OPTIMAL &&
					integerObjective(maximum.objective, objective) && objective == 0)
				implied = -variable;
			else if (maximum.state != MipState::OPTIMAL)
				counter.simp_stats.sblp_unknown++;
		}
		glp_set_obj_coef(lp.get(), column, 0.0);
		if (implied == 0) continue;

		counter.simp_stats.sblp_candidates++;
		counter.simp_stats.sblp_exact_checks++;
		const ExactResult checked = exact(implied);
		exact_work += checked.work;
		counter.simp_stats.sblp_work += checked.work;
		if (checked.work > max_exact_work || exact_work > max_exact_work)
			budget = true;
		if (checked.state == ExactState::PROVED) {
			counter.simp_stats.sblp_exact_passed++;
			counter.simp_stats.sblp_implied++;
			return imply(counter, implied);
		}
		if (checked.state == ExactState::REJECTED)
			counter.simp_stats.sblp_exact_rejected++;
		else {
			counter.simp_stats.sblp_unknown++;
			if (checked.state == ExactState::UNKNOWN) budget = true;
		}
	}
	if (budget) {
		counter.simp_stats.sblp_budgets++;
		return {SimpStatus::BUDGET};
	}
	return {};
#endif
}

template <typename T_data>
void Simplifier<T_data>::syncDirty(PBcounter<T_data>& counter) {
	if (counter.config.disabled(SimpRule::CS) &&
			counter.config.disabled(SimpRule::GCD) &&
			counter.config.disabled(SimpRule::CARD)) return;
	auto& dirty = counter.simp_dirty_;
	auto wake = [&](SimpDirty::Row& row) {
		if (row.pending == SimpDirty::ALL) return;
		row.pending = SimpDirty::ALL;
		counter.simp_stats.norm_wakes++;
	};
	const bool restored = dirty.undos != counter.simp_rows_.undos();
	for (const RowInfo& info : counter.rows_) {
		if (info.state != RowState::ATTACHED) continue;
		const ClID clid = counter.cmpmgr.rowBind(info.version).clid;
		if (dirty.rows.size() <= static_cast<size_t>(clid)) dirty.rows.resize(clid + 1);
		auto& row = dirty.rows[clid];
		const SimpRow* overlay = counter.simp_rows_.find(info.version);
		const std::uint64_t revision = overlay == nullptr ? 0 : overlay->revision;
		if (restored || row.revision != revision) wake(row);
		row.revision = revision;
	}

	size_t common = 0;
	while (common < dirty.trail.size() && common < counter.trail.size() &&
			dirty.trail[common] == counter.trail[common]) ++common;
	auto assigned = [&](const std::vector<int>& trail) {
		for (size_t i = common; i < trail.size(); ++i) {
			for (const int* occurrence = counter.cmpmgr.rowOccurrences(
					rs::toVar(trail[i]) - 1); *occurrence != clid_Undef; ++occurrence) {
				counter.simp_stats.norm_occurrences++;
				if (static_cast<size_t>(*occurrence) < dirty.rows.size())
					wake(dirty.rows[*occurrence]);
			}
		}
	};
	assigned(dirty.trail); // undone assignments also change the residual
	assigned(counter.trail);
	dirty.trail = counter.trail;
	dirty.undos = counter.simp_rows_.undos();
}

template <typename T_data>
bool Simplifier<T_data>::needs(
		PBcounter<T_data>& counter, const RowInfo& row, unsigned stage) {
	return row.state == RowState::ATTACHED &&
			(counter.simp_dirty_.rows.at(counter.cmpmgr.rowBind(row.version).clid).pending & stage);
}

template <typename T_data>
void Simplifier<T_data>::done(
		PBcounter<T_data>& counter, const RowInfo& row, unsigned stage) {
	if (row.state == RowState::ATTACHED)
		counter.simp_dirty_.rows.at(counter.cmpmgr.rowBind(row.version).clid).pending &= ~stage;
}

// CS
template <typename T_data>
SimpResult Simplifier<T_data>::cs(PBcounter<T_data>& counter) {
	if (counter.config.disabled(SimpRule::CS)) return {};
	if (counter.qhead != static_cast<int>(counter.trail.size()))
		throw std::logic_error("CS requires a RoundingSat propagation fixpoint");

	struct Candidate {
		CurrentRow row;
		std::uint64_t coefficients = 0;
	};

	counter.simp_stats.cs_calls++;
	Component& component = counter.cmpmgr.topComponent();
	std::unordered_set<ClID> current_rows;
	current_rows.reserve(component.nlongCls());
	for (int i = component.nVars() + 1;
			i < component.nVars() + component.nlongCls() + 1; ++i)
		current_rows.insert(component[i]);

	auto build = [&](const RowInfo& info) {
		Candidate result;
		if (!needs(counter, info, SimpDirty::CS)) {
			if (info.state == RowState::ATTACHED) counter.simp_stats.cs_skipped++;
			result.row = effective(counter, info); // preserve the clean equality sibling
			return result;
		}
		result.row = current(counter, info);
		if (!result.row.active) return result;

		counter.simp_stats.cs_rows++;
		if (info.group != NO_EQUALITY_GROUP)
			counter.simp_stats.cs_equality_rows++;
		if (!result.row.open) return result;

		rs::CeArb residual = counter.makeCe(result.row.content);
		const rs::BigVal gap = residual->getDegree();
		for (rs::Var variable : residual->vars) {
			const rs::Lit literal = residual->getLit(variable);
			if (residual->getCoef(literal) > gap) result.coefficients++;
		}
		if (result.coefficients != 0) residual->saturate();
		if (!residual->isSaturated())
			throw std::logic_error("RoundingSat failed to saturate the CS residual row");
		if (result.coefficients != 0)
			result.row.content = counter.contentOf(residual, info.source);
		return result;
	};

	std::unordered_set<EqualityGroupID> groups;
	for (const RowInfo& row : counter.rows_) {
		if (row.state != RowState::ATTACHED) continue;
		const ComponentBind& bind = counter.cmpmgr.rowBind(row.version);
		if (!current_rows.count(bind.clid)) continue;

		if (row.group == NO_EQUALITY_GROUP) {
			if (!needs(counter, row, SimpDirty::CS)) {
				counter.simp_stats.cs_skipped++;
				continue;
			}
			Candidate candidate = build(row);
			done(counter, row, SimpDirty::CS);
			if (candidate.coefficients == 0) continue;
			counter.simp_stats.cs_changed_rows++;
			counter.simp_stats.cs_coefficients += candidate.coefficients;
			if (counter.cmpmgr.cache().legacy()) continue;
			if (!counter.simp_rows_.set(
					row, candidate.row.content, candidate.row.active,
					counter.decisionLevel()))
				throw std::logic_error("CS failed to publish a changed residual row");
			counter.simp_stats.cs_commits++;
			return {SimpStatus::ROW_CHANGED};
		}

		if (!groups.insert(row.group).second) continue;
		const EqGroup& group = findGroup(counter, row.group);
		const RowInfo& lower = findRow(counter, group.lower);
		const RowInfo& upper = findRow(counter, group.upper);
		if (!needs(counter, lower, SimpDirty::CS) &&
				!needs(counter, upper, SimpDirty::CS)) {
			counter.simp_stats.cs_skipped += (lower.state == RowState::ATTACHED) +
					(upper.state == RowState::ATTACHED);
			continue;
		}
		Candidate low = build(lower);
		Candidate high = build(upper);
		done(counter, lower, SimpDirty::CS);
		done(counter, upper, SimpDirty::CS);
		const std::uint64_t changed_rows =
				(low.coefficients != 0) + (high.coefficients != 0);
		if (changed_rows == 0) continue;
		counter.simp_stats.cs_changed_rows += changed_rows;
		counter.simp_stats.cs_coefficients +=
				low.coefficients + high.coefficients;
		if (counter.cmpmgr.cache().legacy()) continue;
		if (!counter.simp_rows_.setGroup(group,
				low.row.content, low.row.active,
				high.row.content, high.row.active,
				counter.decisionLevel()))
			throw std::logic_error("CS failed to publish an equality transaction");
		counter.simp_stats.cs_commits++;
		return {SimpStatus::ROW_CHANGED};
	}
	return {};
}

// GCD
template <typename T_data>
SimpResult Simplifier<T_data>::gcd(PBcounter<T_data>& counter) {
	if (counter.config.disabled(SimpRule::GCD)) return {};
	if (counter.qhead != static_cast<int>(counter.trail.size()))
		throw std::logic_error("GCD requires a RoundingSat propagation fixpoint");

	struct Candidate {
		CurrentRow row;
		bool changed = false;
	};

	counter.simp_stats.gcd_calls++;
	Component& component = counter.cmpmgr.topComponent();
	std::unordered_set<ClID> current_rows;
	current_rows.reserve(component.nlongCls());
	for (int i = component.nVars() + 1;
			i < component.nVars() + component.nlongCls() + 1; ++i)
		current_rows.insert(component[i]);

	auto build = [&](const RowInfo& info) {
		Candidate result;
		if (!needs(counter, info, SimpDirty::GCD)) {
			if (info.state == RowState::ATTACHED) counter.simp_stats.gcd_skipped++;
			result.row = effective(counter, info); // preserve the clean equality sibling
			return result;
		}
		result.row = current(counter, info);
		if (!result.row.active) return result;
		counter.simp_stats.gcd_rows++;
		if (info.group != NO_EQUALITY_GROUP)
			counter.simp_stats.gcd_equality_rows++;
		if (!result.row.open) return result;

		rs::CeArb residual = counter.makeCe(result.row.content);
		if (!residual->isSaturated()) return result;
		if (!residual->divideByGCD()) return result;
		if (!residual->isSaturated())
			throw std::logic_error("RoundingSat produced a non-saturated GCD row");
		result.row.content = counter.contentOf(residual, info.source);
		result.changed = true;
		return result;
	};

	std::unordered_set<EqualityGroupID> groups;
	for (const RowInfo& row : counter.rows_) {
		if (row.state != RowState::ATTACHED) continue;
		const ComponentBind& bind = counter.cmpmgr.rowBind(row.version);
		if (!current_rows.count(bind.clid)) continue;

		if (row.group == NO_EQUALITY_GROUP) {
			if (!needs(counter, row, SimpDirty::GCD)) {
				counter.simp_stats.gcd_skipped++;
				continue;
			}
			Candidate candidate = build(row);
			done(counter, row, SimpDirty::GCD);
			if (!candidate.changed) continue;
			counter.simp_stats.gcd_changed_rows++;
			if (counter.cmpmgr.cache().legacy()) continue;
			if (!counter.simp_rows_.set(
					row, candidate.row.content, candidate.row.active,
					counter.decisionLevel()))
				throw std::logic_error("GCD failed to publish a changed residual row");
			counter.simp_stats.gcd_commits++;
			return {SimpStatus::ROW_CHANGED};
		}

		if (!groups.insert(row.group).second) continue;
		const EqGroup& group = findGroup(counter, row.group);
		const RowInfo& lower = findRow(counter, group.lower);
		const RowInfo& upper = findRow(counter, group.upper);
		if (!needs(counter, lower, SimpDirty::GCD) &&
				!needs(counter, upper, SimpDirty::GCD)) {
			counter.simp_stats.gcd_skipped += (lower.state == RowState::ATTACHED) +
					(upper.state == RowState::ATTACHED);
			continue;
		}
		Candidate low = build(lower);
		Candidate high = build(upper);
		done(counter, lower, SimpDirty::GCD);
		done(counter, upper, SimpDirty::GCD);
		const std::uint64_t changed_rows = low.changed + high.changed;
		if (changed_rows == 0) continue;
		counter.simp_stats.gcd_changed_rows += changed_rows;
		if (counter.cmpmgr.cache().legacy()) continue;
		if (!counter.simp_rows_.setGroup(group,
				low.row.content, low.row.active,
				high.row.content, high.row.active,
				counter.decisionLevel()))
			throw std::logic_error("GCD failed to publish an equality transaction");
		counter.simp_stats.gcd_commits++;
		return {SimpStatus::ROW_CHANGED};
	}
	return {};
}

// Cardinality
template <typename T_data>
SimpResult Simplifier<T_data>::card(PBcounter<T_data>& counter) {
	if (counter.config.disabled(SimpRule::CARD)) return {};
	if (counter.qhead != static_cast<int>(counter.trail.size()))
		throw std::logic_error(
				"Cardinality normalization requires a RoundingSat propagation fixpoint");

	struct Candidate {
		CurrentRow row;
		bool changed = false;
	};

	counter.simp_stats.card_calls++;
	Component& component = counter.cmpmgr.topComponent();
	std::unordered_set<ClID> current_rows;
	current_rows.reserve(component.nlongCls());
	for (int i = component.nVars() + 1;
			i < component.nVars() + component.nlongCls() + 1; ++i)
		current_rows.insert(component[i]);

	auto build = [&](const RowInfo& info) {
		Candidate result;
		if (!needs(counter, info, SimpDirty::CARD)) {
			if (info.state == RowState::ATTACHED) counter.simp_stats.card_skipped++;
			result.row = effective(counter, info); // preserve the clean equality sibling
			return result;
		}
		result.row = current(counter, info);
		if (!result.row.active) return result;
		counter.simp_stats.card_rows++;
		if (info.group != NO_EQUALITY_GROUP)
			counter.simp_stats.card_equality_rows++;
		if (!result.row.open) return result;

		rs::CeArb residual = counter.makeCe(result.row.content);
		if (!residual->isSaturated()) return result;
		residual->sortInDecreasingCoefOrder();
		if (!residual->simplifyToCardinality(true)) return result;
		if (!residual->isCardinality() || !residual->isSaturated())
			throw std::logic_error(
					"RoundingSat produced an invalid cardinality residual row");
		result.row.content = counter.contentOf(residual, info.source);
		result.changed = true;
		return result;
	};

	std::unordered_set<EqualityGroupID> groups;
	for (const RowInfo& row : counter.rows_) {
		if (row.state != RowState::ATTACHED) continue;
		const ComponentBind& bind = counter.cmpmgr.rowBind(row.version);
		if (!current_rows.count(bind.clid)) continue;

		if (row.group == NO_EQUALITY_GROUP) {
			if (!needs(counter, row, SimpDirty::CARD)) {
				counter.simp_stats.card_skipped++;
				continue;
			}
			Candidate candidate = build(row);
			done(counter, row, SimpDirty::CARD);
			if (!candidate.changed) continue;
			counter.simp_stats.card_changed_rows++;
			if (counter.cmpmgr.cache().legacy()) continue;
			if (!counter.simp_rows_.set(
					row, candidate.row.content, candidate.row.active,
					counter.decisionLevel()))
				throw std::logic_error(
						"Cardinality normalization failed to publish a residual row");
			counter.simp_stats.card_commits++;
			return {SimpStatus::ROW_CHANGED};
		}

		if (!groups.insert(row.group).second) continue;
		const EqGroup& group = findGroup(counter, row.group);
		const RowInfo& lower = findRow(counter, group.lower);
		const RowInfo& upper = findRow(counter, group.upper);
		if (!needs(counter, lower, SimpDirty::CARD) &&
				!needs(counter, upper, SimpDirty::CARD)) {
			counter.simp_stats.card_skipped += (lower.state == RowState::ATTACHED) +
					(upper.state == RowState::ATTACHED);
			continue;
		}
		Candidate low = build(lower);
		Candidate high = build(upper);
		done(counter, lower, SimpDirty::CARD);
		done(counter, upper, SimpDirty::CARD);
		const std::uint64_t changed_rows = low.changed + high.changed;
		if (changed_rows == 0) continue;
		counter.simp_stats.card_changed_rows += changed_rows;
		if (counter.cmpmgr.cache().legacy()) continue;
		if (!counter.simp_rows_.setGroup(group,
				low.row.content, low.row.active,
				high.row.content, high.row.active,
				counter.decisionLevel()))
			throw std::logic_error(
					"Cardinality normalization failed to publish an equality transaction");
		counter.simp_stats.card_commits++;
		return {SimpStatus::ROW_CHANGED};
	}
	return {};
}

// SC
template <typename T_data>
SimpResult Simplifier<T_data>::sc(PBcounter<T_data>& counter) {
	const std::uint64_t max_pairs = counter.simp_budget_.left(
			counter.simp_stats, &SimpStats::sc_pairs, 128);
	const std::uint64_t max_work = counter.simp_budget_.left(
			counter.simp_stats, &SimpStats::sc_work, 200000);
	constexpr size_t max_helpers = 8;
	constexpr size_t max_ratios = 4;
	struct Term {
		rs::Lit literal = 0;
		rs::BigCoef coefficient = 0;
	};
	struct ResidualRow {
		RowVersionID version = NO_ROW_VERSION;
		PBconstraint content;
		std::vector<Term> terms;
		rs::BigVal gap = 0;
	};
	struct RowViews {
		ResidualRow target;
		ResidualRow helper;
	};
	struct Ratio {
		rs::BigVal numerator = 0;
		rs::BigVal denominator = 1;
	};
	struct Proposal {
		bool found = false;
		RowVersionID target = NO_ROW_VERSION;
		RowVersionID helper = NO_ROW_VERSION;
		rs::Lit literal = 0;
		Ratio ratio;
	};

	if (counter.config.disabled(SimpRule::SC)) return {};
	if (counter.qhead != static_cast<int>(counter.trail.size()))
		throw std::logic_error("SC requires a RoundingSat propagation fixpoint");
	counter.simp_stats.sc_calls++;
	if (max_pairs == 0 || max_work == 0) {
		counter.simp_stats.optional_skips++;
		counter.simp_stats.sc_budgets++;
		return {SimpStatus::BUDGET};
	}

	Component& component = counter.cmpmgr.topComponent();
	std::unordered_set<ClID> current_rows;
	current_rows.reserve(component.nlongCls());
	for (int i = component.nVars() + 1;
			i < component.nVars() + component.nlongCls() + 1; ++i)
		current_rows.insert(component[i]);

	std::uint64_t work = 0;
	bool budget = false;
	auto build = [&](const RowInfo& info, bool overlay, bool target) {
		ResidualRow result;
		const CurrentRow live = current(counter, info);
		if (!live.active || !live.open) return result;
		const CurrentRow view = overlay ? live : current(counter, info, false);
		if (!view.active || !view.open) return result;

		result.version = info.version;
		result.content = view.content;
		result.gap = view.content.rhs;
		for (size_t i = 0; i < view.content.lits.size(); ++i) {
			if (++work > max_work) {
				budget = true;
				return ResidualRow{};
			}
			rs::BigCoef coefficient(view.content.coeffs[i]);
			if (coefficient > result.gap) {
				if (target) return ResidualRow{};
				coefficient = result.gap;
			}
			result.terms.push_back({
					static_cast<rs::Lit>(view.content.lits[i]), coefficient});
		}
		return result;
	};

	std::vector<RowViews> rows;
	std::unordered_map<ClID, size_t> row_index;
	for (const RowInfo& row : counter.rows_) {
		if (row.state != RowState::ATTACHED) continue;
		const ComponentBind& bind = counter.cmpmgr.rowBind(row.version);
		if (!current_rows.count(bind.clid)) continue;
		RowViews views;
		views.target = build(row, true, true);
		if (budget) break;
		if (views.target.version == NO_ROW_VERSION) continue;
		views.helper = build(row, false, false);
		if (budget) break;
		row_index.emplace(bind.clid, rows.size());
		rows.emplace_back(std::move(views));
	}
	counter.simp_stats.sc_rows += rows.size();

	auto add_ratio = [](std::vector<Ratio>& ratios,
			rs::BigVal numerator, rs::BigVal denominator) {
		if (numerator <= 0 || denominator <= 0) return;
		const rs::BigVal divisor = rs::aux::gcd(numerator, denominator);
		numerator /= divisor;
		denominator /= divisor;
		for (const Ratio& ratio : ratios) {
			if (ratio.numerator == numerator && ratio.denominator == denominator)
				return;
		}
		ratios.push_back({numerator, denominator});
	};

	auto lower_bound = [&](const ResidualRow& target, size_t excluded,
			const ResidualRow& helper, const Ratio& ratio) {
		std::map<rs::Var, rs::BigVal> coefficients;
		rs::BigVal constant = 0;
		auto add_literal = [&](const Term& term, const rs::BigVal& multiplier) {
			const rs::BigVal value = multiplier * term.coefficient;
			const rs::Var variable = rs::toVar(term.literal);
			if (term.literal > 0) {
				coefficients[variable] += value;
			} else {
				constant += value;
				coefficients[variable] -= value;
			}
		};
		for (size_t i = 0; i < target.terms.size(); ++i) {
			if (i == excluded) continue;
			add_literal(target.terms[i], ratio.denominator);
			work++;
		}
		for (const Term& term : helper.terms) {
			add_literal(term, -ratio.numerator);
			work++;
		}
		for (const auto& entry : coefficients) {
			if (entry.second < 0) constant += entry.second;
		}
		const rs::BigVal numerator =
				ratio.numerator * helper.gap + constant;
		rs::BigVal bound = rs::aux::ceildiv_safe(
				numerator, ratio.denominator);
		if (bound < 0) bound = 0;
		return bound;
	};

	std::uint64_t pairs = 0;
	Proposal proposal;
	for (const RowViews& target_views : rows) {
		const ResidualRow& target = target_views.target;
		// The frozen incidence is a hypergraph index, not a proof premise.
		// Recheck mother-residual support before ranking bounded helper pairs.
		std::unordered_map<size_t, size_t> overlap;
		for (const Term& term : target.terms) {
			const rs::Var variable = rs::toVar(term.literal);
			for (const int* occurrence = counter.cmpmgr.rowOccurrences(variable - 1);
					*occurrence != clid_Undef; ++occurrence) {
				if (++work > max_work) { budget = true; break; }
				counter.simp_stats.sc_occurrences++;
				const auto found = row_index.find(*occurrence);
				if (found == row_index.end()) continue;
				const ResidualRow& helper = rows[found->second].helper;
				if (helper.version == NO_ROW_VERSION || helper.version == target.version)
					continue;
				for (const Term& other : helper.terms) {
					if (++work > max_work) { budget = true; break; }
					if (rs::toVar(other.literal) == variable) {
						++overlap[found->second];
						break;
					}
				}
				if (budget) break;
			}
			if (budget) break;
		}
		if (budget) break;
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
		const size_t count = std::min(max_helpers, candidates.size());
		std::partial_sort(candidates.begin(), candidates.begin() + count,
				candidates.end(), better);
		candidates.resize(count);
		for (const auto& candidate : candidates) {
			const ResidualRow& helper = rows[candidate.first].helper;
			if (pairs >= max_pairs || work >= max_work) {
				budget = true;
				break;
			}
			pairs++;
			counter.simp_stats.sc_pairs++;

			for (size_t excluded = 0; excluded < target.terms.size(); ++excluded) {
				std::vector<Ratio> ratios;
				add_ratio(ratios, 1, 1);
				for (size_t i = 0; i < target.terms.size(); ++i) {
					if (i == excluded) continue;
					for (const Term& term : helper.terms) {
						if (++work > max_work) { budget = true; break; }
						if (target.terms[i].literal == term.literal)
							add_ratio(ratios, target.terms[i].coefficient,
									term.coefficient);
					}
					if (budget) break;
				}
				if (budget) break;
				std::sort(ratios.begin(), ratios.end(),
						[](const Ratio& left, const Ratio& right) {
							return left.numerator * right.denominator <
									right.numerator * left.denominator;
						});
				if (ratios.size() > max_ratios) ratios.resize(max_ratios);

				rs::BigVal best = 0;
				Ratio best_ratio;
				bool have_bound = false;
				for (const Ratio& ratio : ratios) {
					if (work >= max_work ||
							target.terms.size() + helper.terms.size() > max_work - work) {
						budget = true;
						break;
					}
					counter.simp_stats.sc_lambdas++;
					const rs::BigVal bound = lower_bound(
							target, excluded, helper, ratio);
					if (!have_bound || bound > best) {
						best = bound;
						best_ratio = ratio;
						have_bound = true;
					}
				}
				if (budget) break;
				if (best >= target.gap) continue;
				const rs::BigVal replacement = target.gap - best;
				if (replacement < target.terms[excluded].coefficient) {
					counter.simp_stats.sc_proposals++;
					counter.simp_stats.sc_coefficients++;
					proposal.found = true;
					proposal.target = target.version;
					proposal.helper = helper.version;
					proposal.literal = target.terms[excluded].literal;
					proposal.ratio = best_ratio;
					break;
				}
			}
			if (budget || proposal.found) break;
		}
		if (budget || proposal.found) break;
	}
	if (!proposal.found) {
		counter.simp_stats.sc_work += work;
		if (!budget) return {};
		counter.simp_stats.sc_budgets++;
		return {SimpStatus::BUDGET};
	}
	if (counter.cmpmgr.cache().legacy()) {
		counter.simp_stats.sc_work += work;
		return {};
	}

	counter.simp_stats.sc_revalidations++;
	const RowInfo& target_info = findRow(counter, proposal.target);
	const RowInfo& helper_info = findRow(counter, proposal.helper);
	ResidualRow target = build(target_info, true, true);
	ResidualRow helper = build(helper_info, false, false);
	if (budget || target.version == NO_ROW_VERSION ||
			helper.version == NO_ROW_VERSION || target.version == helper.version) {
		counter.simp_stats.sc_work += work;
		if (budget) {
			counter.simp_stats.sc_budgets++;
			return {SimpStatus::BUDGET};
		}
		return {};
	}

	size_t excluded = target.terms.size();
	for (size_t i = 0; i < target.terms.size(); ++i)
		if (target.terms[i].literal == proposal.literal) excluded = i;
	if (excluded == target.terms.size() ||
			work + target.terms.size() + helper.terms.size() > max_work) {
		counter.simp_stats.sc_work += work;
		if (excluded != target.terms.size()) {
			counter.simp_stats.sc_budgets++;
			return {SimpStatus::BUDGET};
		}
		return {};
	}

	const rs::BigVal bound = lower_bound(
			target, excluded, helper, proposal.ratio);
	if (bound >= target.gap) {
		counter.simp_stats.sc_work += work;
		return {};
	}
	const rs::BigVal replacement = target.gap - bound;
	if (replacement >= target.terms[excluded].coefficient) {
		counter.simp_stats.sc_work += work;
		return {};
	}

	PBconstraint changed = target.content;
	if (excluded >= changed.coeffs.size() ||
			changed.lits[excluded] != proposal.literal)
		throw std::logic_error("SC target content changed during revalidation");
	changed.coeffs[excluded] = replacement.convert_to<Int>();
	changed.sortDescendingCoeff();

	if (target_info.group == NO_EQUALITY_GROUP) {
		if (!counter.simp_rows_.set(
				target_info, changed, true, counter.decisionLevel()))
			throw std::logic_error("SC failed to publish a changed residual row");
	} else {
		const EqGroup& group = findGroup(counter, target_info.group);
		const RowInfo& lower_info = findRow(counter, group.lower);
		const RowInfo& upper_info = findRow(counter, group.upper);
		CurrentRow lower = current(counter, lower_info);
		CurrentRow upper = current(counter, upper_info);
		if (target_info.side == RowSide::LOWER)
			lower.content = changed;
		else if (target_info.side == RowSide::UPPER)
			upper.content = changed;
		else
			throw std::logic_error("SC found an invalid equality target side");
		if (!counter.simp_rows_.setGroup(group,
				lower.content, lower.active, upper.content, upper.active,
				counter.decisionLevel()))
			throw std::logic_error("SC failed to publish an equality transaction");
	}
	counter.simp_stats.sc_changed_rows++;
	counter.simp_stats.sc_commits++;
	counter.simp_stats.sc_work += work;
	return {SimpStatus::ROW_CHANGED};
}

// SC-LP
template <typename T_data>
SimpResult Simplifier<T_data>::sclp(PBcounter<T_data>& counter) {
	if (counter.config.disabled(SimpRule::SCLP)) return {};
#ifndef PBMC_USE_GLPK
	return {};
#else
	const std::uint64_t max_targets = counter.simp_budget_.left(
			counter.simp_stats, &SimpStats::sclp_targets, 8, counter.config.lp_full);
	const std::uint64_t max_terms = counter.simp_budget_.left(
			counter.simp_stats, &SimpStats::sclp_terms, 32, counter.config.lp_full);
	const std::uint64_t max_mip_calls = counter.simp_budget_.left(
			counter.simp_stats, &SimpStats::sclp_mip_calls, 32, counter.config.lp_full);
	const std::uint64_t max_input_work = counter.config.lp_full ? UINT64_MAX : 50000;
	std::uint64_t max_exact_work = counter.simp_budget_.left(
			counter.simp_stats, &SimpStats::sclp_work, 200000, counter.config.lp_full);
	const size_t max_exact_variables = counter.config.lp_full ? INT_MAX - 1 : 64;
	constexpr double exact_seconds = 0.05;

	if (counter.qhead != static_cast<int>(counter.trail.size()))
		throw std::logic_error("SC-LP requires a RoundingSat propagation fixpoint");
	counter.simp_stats.sclp_calls++;
	if (max_targets == 0 || max_terms == 0 || max_mip_calls == 0 || max_exact_work == 0) {
		counter.simp_stats.optional_skips++;
		counter.simp_stats.sclp_budgets++;
		return {SimpStatus::BUDGET};
	}
	SimpClock clock(counter.simp_stats.sclp_seconds);

	Component& component = counter.cmpmgr.topComponent();
	std::unordered_set<ClID> current_rows;
	current_rows.reserve(component.nlongCls());
	for (int i = component.nVars() + 1;
			i < component.nVars() + component.nlongCls() + 1; ++i)
		current_rows.insert(component[i]);

	std::vector<rs::Var> variables;
	std::unordered_map<rs::Var, int> columns;
	variables.reserve(component.nVars());
	for (int i = 0; i < component.nVars(); ++i) {
		const rs::Var variable = component[i] + 1;
		if (counter.Pos[variable] != rs::INF) continue;
		columns.emplace(variable, static_cast<int>(variables.size()) + 1);
		variables.push_back(variable);
	}
	if (variables.empty()) return {};
	if (variables.size() > max_exact_variables) {
		counter.simp_stats.sclp_budgets++;
		return {SimpStatus::BUDGET};
	}

	struct Row {
		RowVersionID version = NO_ROW_VERSION;
		EqualityGroupID group = NO_EQUALITY_GROUP;
		PBconstraint residual;
		PBconstraint mother;
	};
	std::vector<Row> rows;
	std::uint64_t input_work = variables.size() + counter.trail.size();
	for (const RowInfo& info : counter.rows_) {
		if (info.state != RowState::ATTACHED) continue;
		const ComponentBind& bind = counter.cmpmgr.rowBind(info.version);
		if (!current_rows.count(bind.clid)) continue;
		const CurrentRow residual = current(counter, info);
		if (!residual.active || !residual.open || residual.content.coeffs.empty())
			continue;
		const CurrentRow mother = effective(counter, info, false);
		if (!mother.active)
			throw std::logic_error("SC-LP lost an active attached mother row");
		Row row;
		row.version = info.version;
		row.group = info.group;
		row.residual = residual.content;
		row.mother = mother.content;
		input_work += row.residual.lits.size() + row.mother.lits.size();
		rows.emplace_back(std::move(row));
	}
	counter.simp_stats.sclp_rows += rows.size();
	counter.simp_stats.sclp_work += input_work;
	if (rows.size() < 2) return {};
	if (input_work > max_input_work || input_work > max_exact_work) {
		counter.simp_stats.sclp_budgets++;
		return {SimpStatus::BUDGET};
	}
	max_exact_work -= input_work;

	std::vector<MipRow> model;
	model.reserve(rows.size());
	bool numeric_rejected = false;
	for (const Row& row : rows) {
		MipRow converted;
		if (!mipRow(row.residual, columns, converted, "SC-LP")) {
			numeric_rejected = true;
			break;
		}
		model.emplace_back(std::move(converted));
	}
	if (numeric_rejected) {
		counter.simp_stats.sclp_numeric_rejected++;
		return {};
	}

	struct GlpkOutput {
		int previous = glp_term_out(GLP_OFF);
		~GlpkOutput() { glp_term_out(previous); }
	} glpk_output;
	const bool truncated = rows.size() > max_targets;
	bool budget = false;
	const size_t targets = std::min<std::uint64_t>(rows.size(), max_targets);
	std::uint64_t terms = 0;
	std::uint64_t mip_calls = 0;
	std::uint64_t exact_work = 0;
	for (size_t target = 0; target < targets; ++target) {
		counter.simp_stats.sclp_targets++;
		const Row& target_row = rows[target];
		if (target_row.residual.lits.size() > max_terms -
				std::min<std::uint64_t>(terms, max_terms)) {
			budget = true;
			break;
		}

		MipPtr lp = mipModel(model, variables.size(), target);
		if (!lp) {
			counter.simp_stats.sclp_numeric_rejected++;
			return {};
		}

		glp_smcp simplex;
		glp_init_smcp(&simplex);
		simplex.msg_lev = GLP_MSG_OFF;
		simplex.tm_lim = 50;
		glp_iocp integer;
		glp_init_iocp(&integer);
		integer.msg_lev = GLP_MSG_OFF;
		integer.tm_lim = 50;

		for (size_t excluded = 0;
				excluded < target_row.residual.lits.size(); ++excluded) {
			terms++;
			counter.simp_stats.sclp_terms++;
			if (terms > max_terms || mip_calls >= max_mip_calls ||
					exact_work >= max_exact_work) {
				budget = true;
				break;
			}

			for (size_t column = 0; column < variables.size(); ++column)
				glp_set_obj_coef(lp.get(), column + 1, 0.0);
			std::map<int, rs::BigVal> objective;
			rs::BigVal constant = 0;
			rs::BigVal total = 0;
			for (size_t i = 0; i < target_row.residual.lits.size(); ++i) {
				if (i == excluded) continue;
				const rs::Lit literal =
						static_cast<rs::Lit>(target_row.residual.lits[i]);
				const rs::BigVal coefficient(target_row.residual.coeffs[i]);
				total += coefficient;
				const int column = columns.at(rs::toVar(literal));
				if (literal > 0) {
					objective[column] += coefficient;
				} else {
					objective[column] -= coefficient;
					constant += coefficient;
				}
			}
			rs::BigVal objective_range = constant;
			if (objective_range < 0) objective_range = -objective_range;
			for (const auto& term : objective) {
				rs::BigVal magnitude = term.second;
				if (magnitude < 0) magnitude = -magnitude;
				objective_range += magnitude;
			}
			if (!exactDouble(total) || !exactDouble(constant) ||
					!exactDouble(objective_range)) {
				counter.simp_stats.sclp_numeric_rejected++;
				continue;
			}
			for (const auto& term : objective)
				glp_set_obj_coef(lp.get(), term.first,
						term.second.template convert_to<double>());

			mip_calls++;
			counter.simp_stats.sclp_mip_calls++;
			const MipResult minimum = optimize(lp.get(), simplex, integer, GLP_MIN,
					counter.simp_stats.sclp_glpk_seconds);
			if (minimum.state != MipState::OPTIMAL) {
				counter.simp_stats.sclp_unknown++;
				continue;
			}
			rs::BigVal lower = 0;
			if (!integerObjective(minimum.objective +
					constant.template convert_to<double>(), lower) ||
					lower < 0 || lower > total) {
				counter.simp_stats.sclp_numeric_rejected++;
				continue;
			}

			const rs::BigVal gap(target_row.residual.rhs);
			const rs::BigVal coefficient(target_row.residual.coeffs[excluded]);
			if (lower <= 0 || (lower < gap && gap - lower >= coefficient))
				continue;
			counter.simp_stats.sclp_candidates++;
			if (lower >= gap) counter.simp_stats.sclp_redundant++;

			std::vector<PBconstraint> proof_rows;
			proof_rows.reserve(rows.size());
			for (size_t i = 0; i < rows.size(); ++i)
				if (i != target) proof_rows.push_back(rows[i].mother);

			PBconstraint query = target_row.residual;
			query.lits.clear();
			query.coeffs.clear();
			for (size_t i = 0; i < target_row.residual.lits.size(); ++i) {
				if (i == excluded) continue;
				query.lits.push_back(-target_row.residual.lits[i]);
				query.coeffs.push_back(target_row.residual.coeffs[i]);
			}
			const rs::BigVal query_degree = total - lower + 1;
			if (query_degree <= 0 || !exactDouble(query_degree)) {
				counter.simp_stats.sclp_numeric_rejected++;
				continue;
			}
			query.rhs = query_degree.convert_to<Int>();
			query.equals = false;
			const rs::Var guard = counter.getNbVars() + 1;
			query.lits.push_back(-guard);
			query.coeffs.push_back(query.rhs);
			proof_rows.push_back(query);

			std::uint64_t check_cost = counter.trail.size();
			for (const PBconstraint& row : proof_rows)
				check_cost += row.lits.size();
			if (check_cost > max_exact_work ||
					exact_work > max_exact_work - check_cost) {
				budget = true;
				break;
			}
			counter.simp_stats.sclp_exact_checks++;
			const ExactResult checked = exactCheck(proof_rows, counter.trail,
					guard, guard, exact_seconds, counter.simp_stats.sclp_check_seconds,
					counter.simp_stats.sclp_check_solve_seconds);
			exact_work += check_cost + checked.work;
			counter.simp_stats.sclp_work += check_cost + checked.work;
			if (exact_work > max_exact_work) budget = true;
			if (checked.state != ExactState::PROVED) {
				if (checked.state == ExactState::REJECTED)
					counter.simp_stats.sclp_exact_rejected++;
				else
					counter.simp_stats.sclp_unknown++;
				if (checked.state == ExactState::UNKNOWN) budget = true;
				continue;
			}
			counter.simp_stats.sclp_exact_passed++;

			const RowInfo& target_info = findRow(counter, target_row.version);
			const CurrentRow latest = current(counter, target_info);
			if (!latest.active || !latest.open ||
					latest.content.lits != target_row.residual.lits ||
					latest.content.coeffs != target_row.residual.coeffs ||
					latest.content.rhs != target_row.residual.rhs)
				return {};
			if (counter.cmpmgr.cache().legacy()) return {};

			if (lower >= gap) {
				deactivate(counter, target_info);
				counter.simp_stats.sclp_removed_rows++;
				counter.simp_stats.sclp_commits++;
				return {SimpStatus::ROW_REMOVED};
			}

			PBconstraint changed = latest.content;
			const rs::BigVal replacement = gap - lower;
			changed.coeffs[excluded] = replacement.convert_to<Int>();
			changed.sortDescendingCoeff();
			if (target_info.group == NO_EQUALITY_GROUP) {
				if (!counter.simp_rows_.set(target_info, changed, true,
						counter.decisionLevel()))
					throw std::logic_error(
							"SC-LP failed to publish a changed residual row");
			} else {
				const EqGroup& group = findGroup(counter, target_info.group);
				const RowInfo& lower_info = findRow(counter, group.lower);
				const RowInfo& upper_info = findRow(counter, group.upper);
				CurrentRow lower_row = current(counter, lower_info);
				CurrentRow upper_row = current(counter, upper_info);
				if (target_info.side == RowSide::LOWER)
					lower_row.content = changed;
				else if (target_info.side == RowSide::UPPER)
					upper_row.content = changed;
				else
					throw std::logic_error(
							"SC-LP found an invalid equality target side");
				if (!counter.simp_rows_.setGroup(group,
						lower_row.content, lower_row.active,
						upper_row.content, upper_row.active,
						counter.decisionLevel()))
					throw std::logic_error(
							"SC-LP failed to publish an equality transaction");
			}
			counter.simp_stats.sclp_coefficients++;
			counter.simp_stats.sclp_commits++;
			return {SimpStatus::ROW_CHANGED};
		}
		if (budget && !counter.config.lp_full) break;
	}
	if (budget || truncated) {
		counter.simp_stats.sclp_budgets++;
		return {SimpStatus::BUDGET};
	}
	return {};
#endif
}


// RPR
template <typename T_data>
SimpResult Simplifier<T_data>::rpr(PBcounter<T_data>& counter) {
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
	struct Proposal {
		RowVersionID target = NO_ROW_VERSION;
		RowVersionID helper = NO_ROW_VERSION;
		bool conflict = false;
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
	auto sameLhs = [](const NormalizedRow& left,
			const NormalizedRow& right) {
		return left.terms == right.terms;
	};

	Component& component = counter.cmpmgr.topComponent();
	std::unordered_set<ClID> current_rows;
	current_rows.reserve(component.nlongCls());
	for (int i = component.nVars() + 1;
			i < component.nVars() + component.nlongCls() + 1; ++i)
		current_rows.insert(component[i]);

	std::vector<NormalizedRow> rows;
	std::unordered_map<std::uint64_t, std::vector<size_t>> buckets;
	Proposal proposal;
	for (const RowInfo& info : counter.rows_) {
		if (info.state != RowState::ATTACHED) continue;
		const ComponentBind& bind = counter.cmpmgr.rowBind(info.version);
		if (!current_rows.count(bind.clid)) continue;

		NormalizedRow row;
		if (!normalize(info, row)) continue;
		counter.simp_stats.rpr_rows++;
		if (info.group != NO_EQUALITY_GROUP)
			counter.simp_stats.rpr_equality_rows++;

		std::vector<size_t>& bucket = buckets[row.hash];
		for (size_t index : bucket) {
			const NormalizedRow& previous = rows[index];
			counter.simp_stats.rpr_pairs++;
			if (!sameLhs(previous, row)) continue;
			if (previous.upper != row.upper) {
				counter.simp_stats.rpr_opposite_pairs++;
				const auto& lower = previous.upper ? row : previous;
				const auto& upper = previous.upper ? previous : row;
				if (lower.degree <= upper.degree) continue;
				proposal = {row.version, previous.version, true};
				counter.simp_stats.rpr_proposals++;
				break;
			}
			if (previous.group != NO_EQUALITY_GROUP && previous.group == row.group)
				continue;

			const bool previous_stronger = row.upper
					? previous.degree < row.degree : previous.degree > row.degree;
			const bool row_stronger = row.upper
					? row.degree < previous.degree : row.degree > previous.degree;
			if (previous_stronger && previous.helper_safe) {
				proposal.target = row.version;
				proposal.helper = previous.version;
			} else if (row_stronger && row.helper_safe) {
				proposal.target = previous.version;
				proposal.helper = row.version;
			} else if (previous.degree == row.degree &&
					(previous.helper_safe || row.helper_safe)) {
				const bool keep_previous = previous.helper_safe &&
						(!row.helper_safe || previous.version < row.version);
				proposal.target = keep_previous ? row.version : previous.version;
				proposal.helper = keep_previous ? previous.version : row.version;
			}
			if (proposal.target != NO_ROW_VERSION) {
				counter.simp_stats.rpr_proposals++;
				break;
			}
		}
		if (proposal.target != NO_ROW_VERSION) break;
		bucket.push_back(rows.size());
		rows.emplace_back(std::move(row));
	}
	if (proposal.target == NO_ROW_VERSION ||
			(counter.cmpmgr.cache().legacy() && !proposal.conflict))
		return {};

	counter.simp_stats.rpr_revalidations++;
	const RowInfo& target_info = findRow(counter, proposal.target);
	const RowInfo& helper_info = findRow(counter, proposal.helper);
	NormalizedRow target;
	NormalizedRow helper;
	if (!current_rows.count(counter.cmpmgr.rowBind(target_info.version).clid) ||
			!current_rows.count(counter.cmpmgr.rowBind(helper_info.version).clid) ||
			!normalize(target_info, target) || !normalize(helper_info, helper) ||
			target.version == helper.version || !sameLhs(target, helper))
		return {};
	if (proposal.conflict) {
		if (target.upper == helper.upper) return {};
		const auto& lower = target.upper ? helper : target;
		const auto& upper = target.upper ? target : helper;
		if (lower.degree <= upper.degree) return {};
		// Both active premises are in this component; neither is deleted.
		counter.simp_stats.rpr_conflicts++;
		return {SimpStatus::CONFLICT, {target.version, helper.version}};
	}
	if (target.upper != helper.upper ||
			(target.group != NO_EQUALITY_GROUP && target.group == helper.group) ||
			!helper.helper_safe ||
			(target.upper ? helper.degree > target.degree : helper.degree < target.degree) ||
			(helper.degree == target.degree && target.helper_safe &&
			 helper.version > target.version))
		return {};

	deactivate(counter, target_info);
	counter.simp_stats.rpr_removed_rows++;
	counter.simp_stats.rpr_commits++;
	return {SimpStatus::ROW_REMOVED};
}

// RSR
template <typename T_data>
SimpResult Simplifier<T_data>::rsr(PBcounter<T_data>& counter) {
	const std::uint64_t max_pairs = counter.simp_budget_.left(
			counter.simp_stats, &SimpStats::rsr_pairs, 4096);
	const std::uint64_t max_work = counter.simp_budget_.left(
			counter.simp_stats, &SimpStats::rsr_work, 200000);
	if (counter.config.disabled(SimpRule::RSR)) return {};
	if (counter.qhead != static_cast<int>(counter.trail.size()))
		throw std::logic_error("RSR requires a RoundingSat propagation fixpoint");
	counter.simp_stats.rsr_calls++;
	if (max_pairs == 0 || max_work == 0) {
		counter.simp_stats.optional_skips++;
		counter.simp_stats.rsr_budgets++;
		return {SimpStatus::BUDGET};
	}

	struct Row {
		RowVersionID version = NO_ROW_VERSION;
		EqualityGroupID group = NO_EQUALITY_GROUP;
		PBconstraint content;
		bool helper_safe = false;
	};
	struct Proposal {
		RowVersionID target = NO_ROW_VERSION;
		RowVersionID helper = NO_ROW_VERSION;
	};

	auto build = [&](const RowInfo& info, Row& result) {
		const CurrentRow current_row = current(counter, info);
		if (!current_row.active || !current_row.open ||
				current_row.content.coeffs.empty())
			return false;
		result.version = info.version;
		result.group = info.group;
		result.content = current_row.content;
		result.helper_safe = counter.simp_rows_.find(info.version) == nullptr;
		return true;
	};
	auto entails = [&](const Row& helper, const Row& target,
			std::uint64_t& work, bool& budget) {
		const std::uint64_t cost = helper.content.lits.size() +
				target.content.lits.size();
		if (cost > max_work || work > max_work - cost) {
			budget = true;
			return false;
		}
		std::map<rs::Var, rs::BigVal> difference;
		rs::BigVal constant = 0;
		auto add = [&](const PBconstraint& row, int sign) {
			for (size_t i = 0; i < row.lits.size(); ++i) {
				const rs::Lit literal = static_cast<rs::Lit>(row.lits[i]);
				const rs::BigVal value = sign * rs::BigVal(row.coeffs[i]);
				const rs::Var variable = rs::toVar(literal);
				if (literal > 0) {
					difference[variable] += value;
				} else {
					constant += value;
					difference[variable] -= value;
				}
			}
		};
		add(target.content, 1);
		add(helper.content, -1);
		work += cost;
		counter.simp_stats.rsr_checks++;

		rs::BigVal minimum = constant;
		for (const auto& entry : difference)
			if (entry.second < 0) minimum += entry.second;
		return minimum >= rs::BigVal(target.content.rhs) -
				rs::BigVal(helper.content.rhs);
	};

	Component& component = counter.cmpmgr.topComponent();
	std::unordered_set<ClID> current_rows;
	current_rows.reserve(component.nlongCls());
	for (int i = component.nVars() + 1;
			i < component.nVars() + component.nlongCls() + 1; ++i)
		current_rows.insert(component[i]);

	std::vector<Row> rows;
	for (const RowInfo& info : counter.rows_) {
		if (info.state != RowState::ATTACHED) continue;
		const ComponentBind& bind = counter.cmpmgr.rowBind(info.version);
		if (!current_rows.count(bind.clid)) continue;
		Row row;
		if (!build(info, row)) continue;
		counter.simp_stats.rsr_rows++;
		if (info.group != NO_EQUALITY_GROUP)
			counter.simp_stats.rsr_equality_rows++;
		rows.emplace_back(std::move(row));
	}

	std::uint64_t work = 0;
	std::uint64_t pairs = 0;
	bool budget = false;
	Proposal proposal;
	for (size_t i = 0; i < rows.size() && !budget; ++i) {
		for (size_t j = i + 1; j < rows.size(); ++j) {
			if (rows[i].group != NO_EQUALITY_GROUP &&
					rows[i].group == rows[j].group)
				continue;
			if (pairs >= max_pairs) {
				budget = true;
				break;
			}
			pairs++;
			counter.simp_stats.rsr_pairs++;
			const bool first = rows[i].helper_safe &&
					entails(rows[i], rows[j], work, budget);
			if (budget) break;
			const bool second = rows[j].helper_safe &&
					entails(rows[j], rows[i], work, budget);
			if (budget) break;
			if (!first && !second) continue;

			if (first && second) {
				const bool keep_first = rows[i].version < rows[j].version;
				proposal.helper = keep_first ? rows[i].version : rows[j].version;
				proposal.target = keep_first ? rows[j].version : rows[i].version;
			} else if (first) {
				proposal.helper = rows[i].version;
				proposal.target = rows[j].version;
			} else {
				proposal.helper = rows[j].version;
				proposal.target = rows[i].version;
			}
			counter.simp_stats.rsr_proposals++;
			break;
		}
		if (proposal.target != NO_ROW_VERSION) break;
	}
	counter.simp_stats.rsr_work += work;
	if (proposal.target == NO_ROW_VERSION) {
		if (!budget) return {};
		counter.simp_stats.rsr_budgets++;
		return {SimpStatus::BUDGET};
	}
	if (counter.cmpmgr.cache().legacy()) return {};

	counter.simp_stats.rsr_revalidations++;
	const RowInfo& target_info = findRow(counter, proposal.target);
	const RowInfo& helper_info = findRow(counter, proposal.helper);
	Row target;
	Row helper;
	if (!build(target_info, target) || !build(helper_info, helper) ||
			target.version == helper.version || !helper.helper_safe ||
			(target.group != NO_EQUALITY_GROUP && target.group == helper.group))
		return {};
	std::uint64_t verify_work = work;
	bool verify_budget = false;
	if (!entails(helper, target, verify_work, verify_budget)) {
		counter.simp_stats.rsr_work += verify_work - work;
		if (verify_budget) {
			counter.simp_stats.rsr_budgets++;
			return {SimpStatus::BUDGET};
		}
		return {};
	}
	counter.simp_stats.rsr_work += verify_work - work;

	deactivate(counter, target_info);
	counter.simp_stats.rsr_removed_rows++;
	counter.simp_stats.rsr_commits++;
	return {SimpStatus::ROW_REMOVED};
}

// RUP
template <typename T_data>
SimpResult Simplifier<T_data>::rup(PBcounter<T_data>& counter) {
	const std::uint64_t max_targets = counter.simp_budget_.left(
			counter.simp_stats, &SimpStats::rup_targets, 32);
	const std::uint64_t max_work = counter.simp_budget_.left(
			counter.simp_stats, &SimpStats::rup_work, 200000);
	if (counter.config.disabled(SimpRule::RUP)) return {};
	if (counter.qhead != static_cast<int>(counter.trail.size()))
		throw std::logic_error("RUP requires a RoundingSat propagation fixpoint");
	counter.simp_stats.rup_calls++;
	if (max_targets == 0 || max_work == 0) {
		counter.simp_stats.optional_skips++;
		counter.simp_stats.rup_budgets++;
		return {SimpStatus::BUDGET};
	}

	struct Row {
		RowVersionID version = NO_ROW_VERSION;
		EqualityGroupID group = NO_EQUALITY_GROUP;
		PBconstraint target;
		PBconstraint mother;
		bool helper_safe = false;
	};
	struct ProofSolver final : rs::Solver {
		ProofSolver() = default;
		ProofSolver(const ProofSolver&) = delete;
		ProofSolver& operator=(const ProofSolver&) = delete;
		~ProofSolver() {
			// Propagation-only proofs never reduce/compact the database, so
			// every attached constraint is still owned by this vector. Safe
			// large-coefficient constraints also own heap objects outside ca.
			for (rs::CRef reference : constraints) ca[reference].freeUp();
			std::free(ca.memory);
			ca.memory = nullptr;
		}
		bool add(const PBconstraint& row, bool negate) {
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

	Component& component = counter.cmpmgr.topComponent();
	std::unordered_set<ClID> current_rows;
	current_rows.reserve(component.nlongCls());
	for (int i = component.nVars() + 1;
			i < component.nVars() + component.nlongCls() + 1; ++i)
		current_rows.insert(component[i]);

	auto collect = [&]() {
		std::vector<Row> result;
		for (const RowInfo& info : counter.rows_) {
			if (info.state != RowState::ATTACHED) continue;
			const ComponentBind& bind = counter.cmpmgr.rowBind(info.version);
			if (!current_rows.count(bind.clid)) continue;
			const CurrentRow target = current(counter, info);
			if (!target.active || !target.open || target.content.coeffs.empty())
				continue;
			Row row;
			row.version = info.version;
			row.group = info.group;
			row.target = target.content;
			row.helper_safe = counter.simp_rows_.find(info.version) == nullptr;
			if (row.helper_safe) row.mother = effective(counter, info, false).content;
			result.emplace_back(std::move(row));
		}
		return result;
	};
	auto cost = [&](const std::vector<Row>& rows, size_t target) {
		std::uint64_t result = counter.trail.size() + rows[target].target.lits.size();
		for (size_t i = 0; i < rows.size(); ++i) {
			if (i == target || !rows[i].helper_safe) continue;
			if (rows[i].mother.lits.size() > max_work ||
					result > max_work - rows[i].mother.lits.size())
				return max_work + 1;
			result += rows[i].mother.lits.size();
		}
		return result;
	};
	auto prove = [&](const std::vector<Row>& rows, size_t target) {
		struct RestoreStats {
			rs::Stats saved;
			~RestoreStats() { rs::stats = saved; }
		} restore{rs::stats};
		ProofSolver proof;
		proof.setNbVars(counter.getNbVars(), true);
		for (rs::Lit literal : counter.trail)
			if (proof.addUnitConstraint(literal, rs::Origin::FORMULA).second ==
					rs::ID_Unsat)
				throw std::logic_error("RUP copied an inconsistent current trail");
		for (size_t i = 0; i < rows.size(); ++i) {
			if (i == target || !rows[i].helper_safe) continue;
			if (proof.add(rows[i].mother, false))
				throw std::logic_error("RUP helper formula is already inconsistent");
		}
		return proof.add(rows[target].target, true);
	};

	std::vector<Row> rows = collect();
	for (const Row& row : rows) {
		counter.simp_stats.rup_rows++;
		if (row.group != NO_EQUALITY_GROUP)
			counter.simp_stats.rup_equality_rows++;
	}
	std::uint64_t work = 0;
	bool budget = rows.size() > max_targets;
	RowVersionID proposal = NO_ROW_VERSION;
	const size_t targets = std::min<std::uint64_t>(rows.size(), max_targets);
	for (size_t i = 0; i < targets; ++i) {
		counter.simp_stats.rup_targets++;
		const std::uint64_t check_work = cost(rows, i);
		if (check_work > max_work || work > max_work - check_work) {
			budget = true;
			break;
		}
		work += check_work;
		counter.simp_stats.rup_checks++;
		if (!prove(rows, i)) continue;
		proposal = rows[i].version;
		counter.simp_stats.rup_proofs++;
		break;
	}
	counter.simp_stats.rup_work += work;
	if (proposal == NO_ROW_VERSION) {
		if (!budget) return {};
		counter.simp_stats.rup_budgets++;
		return {SimpStatus::BUDGET};
	}
	if (counter.cmpmgr.cache().legacy()) return {};

	rows = collect();
	size_t target = rows.size();
	for (size_t i = 0; i < rows.size(); ++i)
		if (rows[i].version == proposal) {
			target = i;
			break;
		}
	if (target == rows.size()) return {};
	const std::uint64_t verify_work = cost(rows, target);
	if (verify_work > max_work || work > max_work - verify_work) {
		counter.simp_stats.rup_budgets++;
		return {SimpStatus::BUDGET};
	}
	counter.simp_stats.rup_revalidations++;
	counter.simp_stats.rup_checks++;
	counter.simp_stats.rup_work += verify_work;
	if (!prove(rows, target)) return {};

	const RowInfo& target_info = findRow(counter, proposal);
	deactivate(counter, target_info);
	counter.simp_stats.rup_removed_rows++;
	counter.simp_stats.rup_commits++;
	return {SimpStatus::ROW_REMOVED};
}

// RIR-LP
template <typename T_data>
SimpResult Simplifier<T_data>::rirlp(PBcounter<T_data>& counter) {
	if (counter.config.disabled(SimpRule::RIRLP)) return {};
#ifndef PBMC_USE_GLPK
	return {};
#else
	const std::uint64_t max_targets = counter.simp_budget_.left(
			counter.simp_stats, &SimpStats::rirlp_targets, 8, counter.config.lp_full);
	const std::uint64_t max_mip_calls = counter.simp_budget_.left(
			counter.simp_stats, &SimpStats::rirlp_mip_calls, 8, counter.config.lp_full);
	const std::uint64_t max_input_work = counter.config.lp_full ? UINT64_MAX : 50000;
	std::uint64_t max_exact_work = counter.simp_budget_.left(
			counter.simp_stats, &SimpStats::rirlp_work, 200000, counter.config.lp_full);
	const size_t max_exact_variables = counter.config.lp_full ? INT_MAX - 1 : 64;
	constexpr double exact_seconds = 0.05;

	if (counter.qhead != static_cast<int>(counter.trail.size()))
		throw std::logic_error("RIR-LP requires a RoundingSat propagation fixpoint");
	counter.simp_stats.rirlp_calls++;
	if (max_targets == 0 || max_mip_calls == 0 || max_exact_work == 0) {
		counter.simp_stats.optional_skips++;
		counter.simp_stats.rirlp_budgets++;
		return {SimpStatus::BUDGET};
	}
	SimpClock clock(counter.simp_stats.rirlp_seconds);

	Component& component = counter.cmpmgr.topComponent();
	std::unordered_set<ClID> current_rows;
	current_rows.reserve(component.nlongCls());
	for (int i = component.nVars() + 1;
			i < component.nVars() + component.nlongCls() + 1; ++i)
		current_rows.insert(component[i]);

	std::vector<rs::Var> variables;
	std::unordered_map<rs::Var, int> columns;
	variables.reserve(component.nVars());
	for (int i = 0; i < component.nVars(); ++i) {
		const rs::Var variable = component[i] + 1;
		if (counter.Pos[variable] != rs::INF) continue;
		columns.emplace(variable, static_cast<int>(variables.size()) + 1);
		variables.push_back(variable);
	}
	if (variables.empty()) return {};
	if (variables.size() > max_exact_variables) {
		counter.simp_stats.rirlp_budgets++;
		return {SimpStatus::BUDGET};
	}

	struct Row {
		RowVersionID version = NO_ROW_VERSION;
		EqualityGroupID group = NO_EQUALITY_GROUP;
		PBconstraint residual;
		PBconstraint mother;
	};
	std::vector<Row> rows;
	std::uint64_t input_work = variables.size() + counter.trail.size();
	for (const RowInfo& info : counter.rows_) {
		if (info.state != RowState::ATTACHED) continue;
		const ComponentBind& bind = counter.cmpmgr.rowBind(info.version);
		if (!current_rows.count(bind.clid)) continue;
		const CurrentRow residual = current(counter, info);
		if (!residual.active || !residual.open || residual.content.coeffs.empty())
			continue;
		const CurrentRow mother = effective(counter, info, false);
		if (!mother.active)
			throw std::logic_error("RIR-LP lost an active attached mother row");
		rows.push_back({info.version, info.group,
				residual.content, mother.content});
		input_work += residual.content.lits.size() + mother.content.lits.size();
		if (info.group != NO_EQUALITY_GROUP)
			counter.simp_stats.rirlp_equality_rows++;
	}
	counter.simp_stats.rirlp_rows += rows.size();
	counter.simp_stats.rirlp_work += input_work;
	if (rows.size() < 2) return {};
	if (input_work > max_input_work || input_work > max_exact_work) {
		counter.simp_stats.rirlp_budgets++;
		return {SimpStatus::BUDGET};
	}
	max_exact_work -= input_work;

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

	struct GlpkOutput {
		int previous = glp_term_out(GLP_OFF);
		~GlpkOutput() { glp_term_out(previous); }
	} glpk_output;
	bool budget = rows.size() > max_targets;
	const size_t targets = std::min<std::uint64_t>(rows.size(), max_targets);
	std::uint64_t mip_calls = 0;
	std::uint64_t exact_work = 0;
	for (size_t target = 0; target < targets; ++target) {
		if (mip_calls >= max_mip_calls || exact_work >= max_exact_work) {
			budget = true;
			break;
		}
		counter.simp_stats.rirlp_targets++;
		const Row& target_row = rows[target];

		rs::BigVal total = 0;
		for (Int coefficient : target_row.residual.coeffs)
			total += coefficient;
		const rs::BigVal constant = rs::BigVal(target_row.residual.rhs) -
				model[target].degree;
		rs::BigVal objective_range = constant;
		if (objective_range < 0) objective_range = -objective_range;
		for (const auto& term : model[target].terms) {
			rs::BigVal magnitude = term.second;
			if (magnitude < 0) magnitude = -magnitude;
			objective_range += magnitude;
		}
		if (!exactDouble(total) || !exactDouble(constant) ||
				!exactDouble(objective_range)) {
			counter.simp_stats.rirlp_numeric_rejected++;
			continue;
		}

		MipPtr lp = mipModel(model, variables.size(), target);
		if (!lp) {
			counter.simp_stats.rirlp_numeric_rejected++;
			return {};
		}
		for (const auto& term : model[target].terms)
			glp_set_obj_coef(lp.get(), term.first,
					term.second.template convert_to<double>());
		glp_smcp simplex;
		glp_init_smcp(&simplex);
		simplex.msg_lev = GLP_MSG_OFF;
		simplex.tm_lim = 50;
		glp_iocp integer;
		glp_init_iocp(&integer);
		integer.msg_lev = GLP_MSG_OFF;
		integer.tm_lim = 50;

		mip_calls++;
		counter.simp_stats.rirlp_mip_calls++;
		const MipResult minimum = optimize(lp.get(), simplex, integer, GLP_MIN,
				counter.simp_stats.rirlp_glpk_seconds);
		if (minimum.state != MipState::OPTIMAL) {
			counter.simp_stats.rirlp_unknown++;
			if (minimum.state == MipState::INFEASIBLE) break;
			continue;
		}
		rs::BigVal lower = 0;
		if (!integerObjective(minimum.objective +
				constant.template convert_to<double>(), lower) || lower < 0) {
			counter.simp_stats.rirlp_numeric_rejected++;
			continue;
		}
		if (lower < rs::BigVal(target_row.residual.rhs)) continue;
		counter.simp_stats.rirlp_candidates++;

		std::vector<PBconstraint> proof_rows;
		proof_rows.reserve(rows.size());
		for (size_t i = 0; i < rows.size(); ++i)
			if (i != target) proof_rows.push_back(rows[i].mother);
		PBconstraint query = target_row.residual;
		for (Int& literal : query.lits) literal = -literal;
		const rs::BigVal query_degree = total - target_row.residual.rhs + 1;
		if (query_degree <= 0 || !exactDouble(query_degree)) {
			counter.simp_stats.rirlp_numeric_rejected++;
			continue;
		}
		query.rhs = query_degree.convert_to<Int>();
		query.equals = false;
		const rs::Var guard = counter.getNbVars() + 1;
		query.lits.push_back(-guard);
		query.coeffs.push_back(query.rhs);
		proof_rows.push_back(query);

		std::uint64_t check_cost = counter.trail.size();
		for (const PBconstraint& row : proof_rows)
			check_cost += row.lits.size();
		if (check_cost > max_exact_work ||
				exact_work > max_exact_work - check_cost) {
			budget = true;
			break;
		}
		counter.simp_stats.rirlp_exact_checks++;
		const ExactResult checked = exactCheck(proof_rows, counter.trail,
				guard, guard, exact_seconds, counter.simp_stats.rirlp_check_seconds,
				counter.simp_stats.rirlp_check_solve_seconds);
		exact_work += check_cost + checked.work;
		counter.simp_stats.rirlp_work += check_cost + checked.work;
		if (exact_work > max_exact_work) budget = true;
		if (checked.state != ExactState::PROVED) {
			if (checked.state == ExactState::REJECTED)
				counter.simp_stats.rirlp_exact_rejected++;
			else
				counter.simp_stats.rirlp_unknown++;
			if (checked.state == ExactState::UNKNOWN) budget = true;
			continue;
		}
		counter.simp_stats.rirlp_exact_passed++;

		counter.simp_stats.rirlp_revalidations++;
		const RowInfo& target_info = findRow(counter, target_row.version);
		const CurrentRow latest = current(counter, target_info);
		if (!latest.active || !latest.open ||
				latest.content.lits != target_row.residual.lits ||
				latest.content.coeffs != target_row.residual.coeffs ||
				latest.content.rhs != target_row.residual.rhs)
			return {};
		if (counter.cmpmgr.cache().legacy()) return {};

		deactivate(counter, target_info);
		counter.simp_stats.rirlp_removed_rows++;
		counter.simp_stats.rirlp_commits++;
		return {SimpStatus::ROW_REMOVED};
	}
	if (budget) {
		counter.simp_stats.rirlp_budgets++;
		return {SimpStatus::BUDGET};
	}
	return {};
#endif
}

// simplify framework
template <typename T_data>
SimpResult Simplifier<T_data>::run(PBcounter<T_data>& counter) {
	bool budget = false;
	auto changed = [&](SimpResult result) {
		if (result.status == SimpStatus::BUDGET) budget = true;
		return result.status != SimpStatus::UNCHANGED &&
				result.status != SimpStatus::BUDGET;
	};
	const SimpResult audited = brs(counter); // BRS (BasicCheck + satisfied-row removal)
	if (changed(audited)) return audited;
	const SimpResult probed = bicp(counter); // BICP (AP + FLP)
	if (changed(probed)) return probed;
	const SimpResult bounded = sblp(counter); // SB-LP
	if (changed(bounded)) return bounded;
	syncDirty(counter); // assignment/overlay events for CS, GCD and Cardinality
	const SimpResult saturated = cs(counter); // CS
	if (changed(saturated)) return saturated;
	const SimpResult divided = gcd(counter); // GCD
	if (changed(divided)) return divided;
	const SimpResult cardinality = card(counter); // Cardinality
	if (changed(cardinality)) return cardinality;
	const SimpResult strengthened = sc(counter); // SC
	if (changed(strengthened)) return strengthened;
	const SimpResult joint = sclp(counter); // SC-LP
	if (changed(joint)) return joint;
	const SimpResult parallel = rpr(counter); // RPR
	if (changed(parallel)) return parallel;
	const SimpResult subset = rsr(counter); // RSR
	if (changed(subset)) return subset;
	const SimpResult propagated = rup(counter); // RUP
	if (changed(propagated)) return propagated;
	const SimpResult lp_removed = rirlp(counter); // RIR-LP
	if (changed(lp_removed)) return lp_removed;
	return {budget ? SimpStatus::BUDGET : SimpStatus::UNCHANGED};
}

template class Simplifier<mpz_class>;
template class Simplifier<mpfr::mpreal>;
template void PBcounter<mpz_class>::backjumpTo(int);
template void PBcounter<mpfr::mpreal>::backjumpTo(int);

} // namespace GPMC
