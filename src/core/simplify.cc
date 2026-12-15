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

static std::unordered_set<ClID> rowScope(Component& component) {
	std::unordered_set<ClID> rows;
	rows.reserve(component.nlongCls());
	for (int i = component.nVars() + 1;
			i < component.nVars() + component.nlongCls() + 1; ++i)
		rows.insert(component[i]);
	return rows;
}

// Root Jaccard/K statistics only; no stage selection.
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
	printf("c o Root K policy          = unchanged\n");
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
	bool input(const PBconstraint& row) {
		rs::CeArb constraint = cePools.takeArb();
		for (size_t i = 0; i < row.lits.size(); ++i)
			constraint->addLhs(rs::BigCoef(row.coeffs[i]),
					static_cast<rs::Lit>(row.lits[i]));
		constraint->addRhs(rs::BigCoef(row.rhs));
		constraint->orig = rs::Origin::FORMULA;
		return addInputConstraint(constraint).second != rs::ID_Unsat;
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
		checkStop();
		if (i == excluded) continue;
		nonzeros += rows[i].terms.size();
		if (nonzeros > 500000000) return lp;
	}
	lp.reset(glp_create_prob());
	glp_add_rows(lp.get(), row_count);
	int target_row = 0;
	for (size_t i = 0; i < rows.size(); ++i) {
		checkStop();
		if (i == excluded) continue;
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

static void stopMip(glp_tree* tree, void*) {
	if (stopped()) glp_ios_terminate(tree);
}

static MipResult optimize(
		glp_prob* lp, glp_smcp& simplex, glp_iocp& integer, int direction,
		double& seconds) {
	SimpClock clock(seconds);
	checkStop();
	integer.cb_func = stopMip;
	MipResult result;
	glp_set_obj_dir(lp, direction);
	const int simplex_result = glp_simplex(lp, &simplex);
	if (simplex_result == GLP_EBOUND)
		throw std::logic_error("GLPK glp_simplex: GLP_EBOUND (invalid model bounds)");
	checkStop();
	if (simplex_result == GLP_ENOPFS || simplex_result == GLP_ENOFEAS ||
			glp_get_status(lp) == GLP_NOFEAS) {
		result.state = MipState::INFEASIBLE;
		return result;
	}
	if (simplex_result != 0 || glp_get_status(lp) != GLP_OPT) return result;

	const int integer_result = glp_intopt(lp, &integer);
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

static ExactResult exactCheck(const std::vector<PBconstraint>& rows,
		const std::vector<rs::Lit>& trail, int variables,
		rs::Lit assumption, double& check_seconds, double& solve_seconds) {
	SimpClock clock(check_seconds);
	ExactResult result;
	if (variables <= 0 || assumption == 0 || rs::toVar(assumption) > variables)
		return result;

	struct RestoreGlobals {
		rs::Stats stats = rs::stats;
		~RestoreGlobals() {
			rs::stats = stats;
		}
	} restore;
	rs::Stats proof_stats{};
	proof_stats.STARTTIME = restore.stats.STARTTIME;
	proof_stats.RUNSTARTTIME = Glucose::cpuTime();
	rs::stats = proof_stats;

	{
		ProofSolver proof;
		proof.setNbVars(variables, true);
		for (const PBconstraint& row : rows)
			if (!proof.input(row)) {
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
	}
	result.work = rs::stats.getDetTime();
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
			SimpUndo change = std::move(undo_.back());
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
		throw std::invalid_argument("invalid PBMC backjump level");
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

typename Simplifier::CurrentRow Simplifier::effective(
		PBcounter& counter, const RowInfo& row, bool overlay) {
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
	const auto current_rows = rowScope(counter.cmpmgr.topComponent());
	for (const RowInfo& row : counter.rows_) {
		checkStop();
		if (row.state != RowState::ATTACHED ||
				!current_rows.count(counter.cmpmgr.rowBind(row.version).clid)) continue;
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

// BRS: remove satisfied effective rows; propagation belongs to the native solver.
SimpResult Simplifier::brs(PBcounter& counter) {
	if (counter.qhead != static_cast<int>(counter.trail.size()))
		throw std::logic_error("BRS requires a RoundingSat propagation fixpoint");
#ifndef NDEBUG
	auditPropagation(counter);
#endif
	counter.simp_stats.brs_calls++;
	const auto current_rows = rowScope(counter.cmpmgr.topComponent());

	std::vector<const RowInfo*> satisfied;
	bool open = false;
	for (const RowInfo& row : counter.rows_) {
		checkStop();
		if (row.state != RowState::ATTACHED ||
				!current_rows.count(counter.cmpmgr.rowBind(row.version).clid)) continue;
		const SimpRow* overlay = counter.simp_rows_.find(row.version);
		if (overlay != nullptr && !overlay->active) continue;
		auto& dirty = counter.simp_dirty_.rows.at(counter.cmpmgr.rowBind(row.version).clid);
		if (!dirty.brs_pending) {
			// Legacy mode retains satisfied rows without publishing an overlay.
			if (dirty.brs_satisfied) satisfied.push_back(&row);
			else open = true;
			continue;
		}
		// Read only the effective representation and stop once satisfied.
		// No residual allocation, available sum or maximum coefficient audit.
		rs::BigVal gap;
		if (overlay != nullptr) {
			gap = overlay->content.rhs;
			for (size_t i = 0; gap > 0 && i < overlay->content.lits.size(); ++i)
				if (rs::isTrue(counter.Level, overlay->content.lits[i]))
					gap -= overlay->content.coeffs[i];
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
		}
	}
	if (satisfied.empty()) return {SimpStatus::UNCHANGED, {}, !open};
	counter.simp_stats.brs_proposals++;
	if (counter.cmpmgr.cache().legacy()) return {SimpStatus::UNCHANGED, {}, !open};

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

// BICP (AP + FLP)
SimpResult Simplifier::bicp(PBcounter& counter) {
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
	const int base_qhead = counter.qhead;
	const auto trail_before = counter.trail;
	const auto limits_before = counter.trail_lim;
	const auto levels_before = counter._Level;
	const auto pos_before = counter.Pos;
	const auto reasons_before = counter.Reason;
	const auto phase_before = counter.phase;
	const auto activity_before = counter.activity;
	const size_t constraints_before = counter.constraints.size();
	const size_t external_before = counter.external.size();
	const size_t learned_before = counter.learnedStack.size();
	const uint32_t allocator_at = counter.ca.at;
	const uint32_t allocator_wasted = counter.ca.wasted;
	const rs::ActValC activity_inc = counter.c_vsids_inc;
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
	auto restore = [&]() {
		counter.backjumpTo(base_level);
		counter.Reason = reasons_before;
		counter.phase = phase_before;
		counter.activity = activity_before;
		counter.c_vsids_inc = activity_inc;
		for (const ConstraintState& saved : constraint_state) {
			counter.ca[saved.cref].act = saved.activity;
			counter.ca[saved.cref].setLBD(saved.lbd);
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
			conflict = static_cast<bool>(counter.runPropagationWithoutLearnt(true));
			if (!conflict)
				for (size_t i = trail_before.size() + 1; i < counter.trail.size(); ++i)
					result.implied.push_back(counter.trail[i]);
		}
		const long long elapsed = rs::stats.getDetTime() - work_before;
		result.work = static_cast<std::uint64_t>(std::max(1LL, elapsed));
		// Keep NTRAILPOPS monotone: watched constraints use it to invalidate scans.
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
		result.state = conflict ? ProbeState::CONFLICT : ProbeState::COMPLETE;
		return result;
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

	}
	return {};
}

// SB-LP
SimpResult Simplifier::sblp(PBcounter& counter) {
	if (counter.config.disabled(SimpRule::SBLP)) return {};

	if (counter.qhead != static_cast<int>(counter.trail.size()))
		throw std::logic_error("SB-LP requires a RoundingSat propagation fixpoint");
	counter.simp_stats.sblp_calls++;
	SimpClock clock(counter.simp_stats.sblp_seconds);

	Component& component = counter.cmpmgr.topComponent();
	const auto current_rows = rowScope(component);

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
		if (local == local_variable.end())
			return result;
		const rs::Lit opposite = implied > 0 ? -local->second : local->second;
		return exactCheck(local_rows, local_trail,
				static_cast<int>(local_variable.size()), opposite,
				counter.simp_stats.sblp_check_seconds, counter.simp_stats.sblp_check_solve_seconds);
	};

	MipPtr lp = mipModel(model, variables.size(), model.size());
	if (!lp) {
		counter.simp_stats.sblp_numeric_rejected++;
		return {};
	}
	GlpkOutput glpk_output;

	glp_smcp simplex;
	glp_init_smcp(&simplex);
	simplex.msg_lev = GLP_MSG_OFF;
	glp_iocp integer;
	glp_init_iocp(&integer);
	integer.msg_lev = GLP_MSG_OFF;

	for (rs::Var variable : variables) {
		checkStop();
		counter.simp_stats.sblp_targets++;
		const int column = columns.at(variable);
		glp_set_obj_coef(lp.get(), column, 1.0);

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
		counter.simp_stats.sblp_work += checked.work;
		if (checked.state == ExactState::PROVED) {
			counter.simp_stats.sblp_exact_passed++;
			counter.simp_stats.sblp_implied++;
			return imply(counter, implied);
		}
		if (checked.state == ExactState::REJECTED)
			counter.simp_stats.sblp_exact_rejected++;
		else {
			counter.simp_stats.sblp_unknown++;
		}
	}
	return {};
}

void Simplifier::syncDirty(PBcounter& counter) {
	const bool normalizing = !counter.config.disabled(SimpRule::CSGCD) ||
			!counter.config.disabled(SimpRule::CARD);
	auto& dirty = counter.simp_dirty_;
	auto wake = [&](SimpDirty::Row& row) {
		row.brs_pending = true;
		if (row.pending == SimpDirty::ALL) return;
		row.pending = SimpDirty::ALL;
		if (normalizing) counter.simp_stats.norm_wakes++;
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
				if (normalizing) counter.simp_stats.norm_occurrences++;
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
	const auto current_rows = rowScope(counter.cmpmgr.topComponent());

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

	std::unordered_set<EqualityGroupID> groups;
	for (const RowInfo& row : counter.rows_) {
		if (row.state != RowState::ATTACHED ||
				!current_rows.count(counter.cmpmgr.rowBind(row.version).clid)) continue;
		unsigned changed = 0;
		if (row.group == NO_EQUALITY_GROUP) {
			if (!needs(counter, row, stage)) { skip(1); continue; }
			Candidate candidate = build(row);
			done(counter, row, stage);
			changed = candidate.changed;
			if (changed == 0) continue;
			record(candidate);
			if (counter.cmpmgr.cache().legacy()) continue;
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
			if (counter.cmpmgr.cache().legacy()) continue;
			if (!counter.simp_rows_.setGroup(group,
					low.row.content, low.row.active, high.row.content, high.row.active,
					counter.decisionLevel()))
				throw std::logic_error("normalization failed to publish an equality transaction");
		}
		for (size_t i = first; i < end; ++i)
			if (changed & metrics[i].flag) ++metrics[i].commits;
		return {SimpStatus::ROW_CHANGED};
	}
	return {};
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
		rs::BigVal gap = 0;
	};
	struct RowViews {
		RowVersionID version = NO_ROW_VERSION;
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

	Component& component = counter.cmpmgr.topComponent();
	const auto current_rows = rowScope(component);

	std::uint64_t work = 0;
	auto build = [&](const RowInfo& info, bool overlay, bool target) {
		ResidualRow result;
		CurrentRow view = current(counter, info);
		if (!view.active || !view.open) return result;
		if (!overlay) view = current(counter, info, false);
		if (!view.active || !view.open) return result;

		result.version = info.version;
		result.content = view.content;
		result.gap = view.content.rhs;
		for (size_t i = 0; i < view.content.lits.size(); ++i) {
			++work;
			rs::BigCoef coefficient(view.content.coeffs[i]);
			// A helper may be saturated privately for the bound. Keep target
			// coefficients intact: SC must also work when CS is ablated.
			if (!target && coefficient > result.gap) coefficient = result.gap;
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
	for (const RowInfo& row : counter.rows_) {
		if (row.state != RowState::ATTACHED) continue;
		const ComponentBind& bind = counter.cmpmgr.rowBind(row.version);
		if (!current_rows.count(bind.clid)) continue;
		checkStop();
		RowViews views;
		views.version = row.version;
		views.target = build(row, true, true);
		views.helper = build(row, false, false);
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
		rs::BigVal constant = 0;
		size_t i = 0, j = 0;
		// Merge the two variable orders once. Each variable's negative net
		// coefficient contributes its minimum over the Boolean domain.
		while (i < target.order.size() || j < helper.order.size()) {
			if (i < target.order.size() && target.order[i] == excluded) { ++i; continue; }
			const Term* left = i < target.order.size() ? &target.terms[target.order[i]] : nullptr;
			const Term* right = j < helper.order.size() ? &helper.terms[helper.order[j]] : nullptr;
			const bool take_left = left && (!right || rs::toVar(left->literal) <= rs::toVar(right->literal));
			const bool take_right = right && (!left || rs::toVar(right->literal) <= rs::toVar(left->literal));
			rs::BigVal net = 0;
			auto add = [&](const Term& term, const rs::BigVal& multiplier) {
				const rs::BigVal value = multiplier * term.coefficient;
				if (term.literal > 0) net += value;
				else { constant += value; net -= value; }
				++work;
			};
			if (take_left) { add(*left, ratio.denominator); ++i; }
			if (take_right) { add(*right, -ratio.numerator); ++j; }
			if (net < 0) constant += net;
		}
		const rs::BigVal numerator =
				ratio.numerator * helper.gap + constant;
		rs::BigVal bound = rs::aux::ceildiv_safe(
				numerator, ratio.denominator);
		if (bound < 0) bound = 0;
		return bound;
	};

	Proposal proposal;
	for (const RowViews& target_views : rows) {
		checkStop();
		const ResidualRow& target = target_views.target;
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

			for (size_t excluded = 0; excluded < target.terms.size(); ++excluded) {
				std::vector<Ratio> ratios;
				add_ratio(ratios, 1, 1);
				for (size_t i = 0; i < target.terms.size(); ++i) {
					if (i == excluded) continue;
					++work;
					if (matching[i]) add_ratio(ratios, target.terms[i].coefficient,
							matching[i]->coefficient);
				}
				std::sort(ratios.begin(), ratios.end(),
						[](const Ratio& left, const Ratio& right) {
							return left.numerator * right.denominator <
									right.numerator * left.denominator;
						});

				rs::BigVal best = 0;
				Ratio best_ratio;
				bool have_bound = false;
				for (const Ratio& ratio : ratios) {
					counter.simp_stats.sc_lambdas++;
					const rs::BigVal bound = lower_bound(
							target, excluded, helper, ratio);
					if (!have_bound || bound > best) {
						best = bound;
						best_ratio = ratio;
						have_bound = true;
					}
				}
				// A zero bound would only saturate an unsaturated target (CS).
				if (best <= 0 || best >= target.gap) continue;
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
			if (proposal.found) break;
		}
		if (proposal.found) break; // leave this target and later targets pending
		task.checked = tasks.epoch;
	}
	if (!proposal.found) {
		counter.simp_stats.sc_work += work;
		return {};
	}
	if (counter.cmpmgr.cache().legacy()) {
		counter.simp_stats.sc_work += work;
		return {};
	}

	counter.simp_stats.sc_revalidations++;
	const RowInfo& target_info = counter.rowInfo(proposal.target);
	const RowInfo& helper_info = counter.rowInfo(proposal.helper);
	ResidualRow target = build(target_info, true, true);
	ResidualRow helper = build(helper_info, false, false);
	if (target.version == NO_ROW_VERSION ||
			helper.version == NO_ROW_VERSION || target.version == helper.version) {
		counter.simp_stats.sc_work += work;
		return {};
	}

	size_t excluded = target.terms.size();
	for (size_t i = 0; i < target.terms.size(); ++i)
		if (target.terms[i].literal == proposal.literal) excluded = i;
	if (excluded == target.terms.size()) {
		counter.simp_stats.sc_work += work;
		return {};
	}

	const rs::BigVal bound = lower_bound(
			target, excluded, helper, proposal.ratio);
	if (bound <= 0 || bound >= target.gap) {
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
		const RowInfo& lower_info = counter.rowInfo(group.lower);
		const RowInfo& upper_info = counter.rowInfo(group.upper);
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
SimpResult Simplifier::sclp(PBcounter& counter) {
	if (counter.config.disabled(SimpRule::SCLP)) return {};

	if (counter.qhead != static_cast<int>(counter.trail.size()))
		throw std::logic_error("SC-LP requires a RoundingSat propagation fixpoint");
	counter.simp_stats.sclp_calls++;
	SimpClock clock(counter.simp_stats.sclp_seconds);

	Component& component = counter.cmpmgr.topComponent();
	const auto current_rows = rowScope(component);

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

	struct Row {
		RowVersionID version = NO_ROW_VERSION;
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
		row.residual = residual.content;
		row.mother = mother.content;
		input_work += row.residual.lits.size() + row.mother.lits.size();
		rows.emplace_back(std::move(row));
	}
	counter.simp_stats.sclp_rows += rows.size();
	counter.simp_stats.sclp_work += input_work;
	if (rows.size() < 2) return {};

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

	GlpkOutput glpk_output;
	for (size_t target = 0; target < rows.size(); ++target) {
		checkStop();
		counter.simp_stats.sclp_targets++;
		const Row& target_row = rows[target];

		MipPtr lp = mipModel(model, variables.size(), target);
		if (!lp) {
			counter.simp_stats.sclp_numeric_rejected++;
			return {};
		}

		glp_smcp simplex;
		glp_init_smcp(&simplex);
		simplex.msg_lev = GLP_MSG_OFF;
		glp_iocp integer;
		glp_init_iocp(&integer);
		integer.msg_lev = GLP_MSG_OFF;

		for (size_t excluded = 0;
				excluded < target_row.residual.lits.size(); ++excluded) {
			counter.simp_stats.sclp_terms++;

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
			counter.simp_stats.sclp_exact_checks++;
			const ExactResult checked = exactCheck(proof_rows, counter.trail,
					guard, guard, counter.simp_stats.sclp_check_seconds,
					counter.simp_stats.sclp_check_solve_seconds);
			counter.simp_stats.sclp_work += check_cost + checked.work;
			if (checked.state != ExactState::PROVED) {
				if (checked.state == ExactState::REJECTED)
					counter.simp_stats.sclp_exact_rejected++;
				else
					counter.simp_stats.sclp_unknown++;
				continue;
			}
			counter.simp_stats.sclp_exact_passed++;

			const RowInfo& target_info = counter.rowInfo(target_row.version);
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
				const RowInfo& lower_info = counter.rowInfo(group.lower);
				const RowInfo& upper_info = counter.rowInfo(group.upper);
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
	}
	return {};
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
	const auto current_rows = rowScope(component);

	std::vector<NormalizedRow> rows;
	for (const RowInfo& info : counter.rows_) {
		checkStop();
		if (info.state != RowState::ATTACHED ||
				!current_rows.count(counter.cmpmgr.rowBind(info.version).clid)) continue;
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
	Proposal proposal;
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
				proposal = {strongest[0]->version, strongest[1]->version, true};
			}
		}
		if (proposal.target != NO_ROW_VERSION) break;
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
			if (!helper) continue;
			counter.simp_stats.rpr_pairs++;
			if (!stronger(*helper, target) && helper->degree != target.degree) continue;
			if (helper->degree == target.degree && target.helper_safe &&
					helper->version > target.version) continue;
			proposal = {target.version, helper->version, false};
			break;
		}
		if (proposal.target != NO_ROW_VERSION) break;
	}
	if (proposal.target != NO_ROW_VERSION) counter.simp_stats.rpr_proposals++;
	if (proposal.target == NO_ROW_VERSION ||
			(counter.cmpmgr.cache().legacy() && !proposal.conflict))
		return {};

	counter.simp_stats.rpr_revalidations++;
	const RowInfo& target_info = counter.rowInfo(proposal.target);
	const RowInfo& helper_info = counter.rowInfo(proposal.helper);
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
		result.terms.clear();
		result.degree = current_row.content.rhs;
		result.slack = -result.degree;
		for (size_t i = 0; i < current_row.content.lits.size(); ++i) {
			result.terms.emplace_back(current_row.content.lits[i], current_row.content.coeffs[i]);
			result.slack += current_row.content.coeffs[i];
		}
		std::sort(result.terms.begin(), result.terms.end());
		result.helper_safe = counter.simp_rows_.find(info.version) == nullptr;
		return true;
	};
	// For canonical positive literal rows H and T:
	// min(T.lhs - H.lhs) = overlap(T,H) - sum(H.coeffs), where
	// overlap sums min(a,b) only for identical signed literals.
	// Thus H entails T iff overlap >= T.degree + H.slack.
	// The same overlap checks both directions without rebuilding a map.
	auto overlap = [&](const Row& left, const Row& right, std::uint64_t& work) {
		rs::BigVal result = 0;
		size_t i = 0, j = 0;
		while (i < left.terms.size() && j < right.terms.size()) {
			++work;
			if (left.terms[i].first < right.terms[j].first) ++i;
			else if (right.terms[j].first < left.terms[i].first) ++j;
			else {
				result += std::min(left.terms[i].second, right.terms[j].second);
				++i;
				++j;
			}
		}
		return result;
	};

	Component& component = counter.cmpmgr.topComponent();
	const auto current_rows = rowScope(component);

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

	// Open rows have positive degrees and non-negative slack: without a
	// shared signed literal neither implication can pass the overlap test.
	std::unordered_map<Int, std::vector<size_t>> occurrences;
	for (size_t i = 0; i < rows.size(); ++i)
		for (const auto& term : rows[i].terms) occurrences[term.first].push_back(i);
	std::vector<size_t> seen(rows.size(), rows.size());
	std::vector<size_t> candidates;
	std::uint64_t work = 0;
	Proposal proposal;
	for (size_t i = 0; i < rows.size(); ++i) {
		checkStop();
		candidates.clear();
		for (const auto& term : rows[i].terms) {
			const auto& list = occurrences.at(term.first);
			for (auto other = std::upper_bound(list.begin(), list.end(), i);
					other != list.end(); ++other) {
				++work;
				if (seen[*other] == i) continue;
				seen[*other] = i;
				candidates.push_back(*other);
			}
		}
		std::sort(candidates.begin(), candidates.end());
		for (size_t j : candidates) {
			checkStop();
			if (rows[i].group != NO_EQUALITY_GROUP &&
					rows[i].group == rows[j].group)
				continue;
			counter.simp_stats.rsr_pairs++;
			if (!rows[i].helper_safe && !rows[j].helper_safe) continue;
			const rs::BigVal common = overlap(rows[i], rows[j], work);
			counter.simp_stats.rsr_checks += rows[i].helper_safe + rows[j].helper_safe;
			const bool first = rows[i].helper_safe && common >= rows[j].degree + rows[i].slack;
			const bool second = rows[j].helper_safe && common >= rows[i].degree + rows[j].slack;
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
	if (proposal.target == NO_ROW_VERSION) return {};
	if (counter.cmpmgr.cache().legacy()) return {};

	counter.simp_stats.rsr_revalidations++;
	const RowInfo& target_info = counter.rowInfo(proposal.target);
	const RowInfo& helper_info = counter.rowInfo(proposal.helper);
	Row target;
	Row helper;
	if (!build(target_info, target) || !build(helper_info, helper) ||
			target.version == helper.version || !helper.helper_safe ||
			(target.group != NO_EQUALITY_GROUP && target.group == helper.group))
		return {};
	std::uint64_t verify_work = work;
	counter.simp_stats.rsr_checks++;
	if (overlap(helper, target, verify_work) < target.degree + helper.slack) {
		counter.simp_stats.rsr_work += verify_work - work;
		return {};
	}
	counter.simp_stats.rsr_work += verify_work - work;

	deactivate(counter, target_info);
	counter.simp_stats.rsr_removed_rows++;
	counter.simp_stats.rsr_commits++;
	return {SimpStatus::ROW_REMOVED};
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
		PBconstraint mother;
		bool helper_safe = false;
	};

	Component& component = counter.cmpmgr.topComponent();
	const auto current_rows = rowScope(component);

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
			checkStop();
			if (i == target || !rows[i].helper_safe) continue;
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
			checkStop();
			if (i == target || !rows[i].helper_safe) continue;
			if (proof.conflict(rows[i].mother, false))
				throw std::logic_error("RUP helper formula is already inconsistent");
		}
		return proof.conflict(rows[target].target, true);
	};

	std::vector<Row> rows = collect();
	for (const Row& row : rows) {
		counter.simp_stats.rup_rows++;
		if (row.group != NO_EQUALITY_GROUP)
			counter.simp_stats.rup_equality_rows++;
	}
	std::uint64_t work = 0;
	RowVersionID proposal = NO_ROW_VERSION;
	for (size_t i = 0; i < rows.size(); ++i) {
		checkStop();
		counter.simp_stats.rup_targets++;
		const std::uint64_t check_work = cost(rows, i);
		work += check_work;
		counter.simp_stats.rup_checks++;
		if (!prove(rows, i)) continue;
		proposal = rows[i].version;
		counter.simp_stats.rup_proofs++;
		break;
	}
	counter.simp_stats.rup_work += work;
	if (proposal == NO_ROW_VERSION) return {};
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
	counter.simp_stats.rup_revalidations++;
	counter.simp_stats.rup_checks++;
	counter.simp_stats.rup_work += verify_work;
	if (!prove(rows, target)) return {};

	const RowInfo& target_info = counter.rowInfo(proposal);
	deactivate(counter, target_info);
	counter.simp_stats.rup_removed_rows++;
	counter.simp_stats.rup_commits++;
	return {SimpStatus::ROW_REMOVED};
}

// RIR-LP
SimpResult Simplifier::rirlp(PBcounter& counter) {
	if (counter.config.disabled(SimpRule::RIRLP)) return {};

	if (counter.qhead != static_cast<int>(counter.trail.size()))
		throw std::logic_error("RIR-LP requires a RoundingSat propagation fixpoint");
	counter.simp_stats.rirlp_calls++;
	SimpClock clock(counter.simp_stats.rirlp_seconds);

	Component& component = counter.cmpmgr.topComponent();
	const auto current_rows = rowScope(component);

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

	struct Row {
		RowVersionID version = NO_ROW_VERSION;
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
		rows.push_back({info.version,
				residual.content, mother.content});
		input_work += residual.content.lits.size() + mother.content.lits.size();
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
	for (size_t target = 0; target < rows.size(); ++target) {
		checkStop();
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
		glp_iocp integer;
		glp_init_iocp(&integer);
		integer.msg_lev = GLP_MSG_OFF;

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
		counter.simp_stats.rirlp_exact_checks++;
		const ExactResult checked = exactCheck(proof_rows, counter.trail,
				guard, guard, counter.simp_stats.rirlp_check_seconds,
				counter.simp_stats.rirlp_check_solve_seconds);
		counter.simp_stats.rirlp_work += check_cost + checked.work;
		if (checked.state != ExactState::PROVED) {
			if (checked.state == ExactState::REJECTED)
				counter.simp_stats.rirlp_exact_rejected++;
			else
				counter.simp_stats.rirlp_unknown++;
			continue;
		}
		counter.simp_stats.rirlp_exact_passed++;

		counter.simp_stats.rirlp_revalidations++;
		const RowInfo& target_info = counter.rowInfo(target_row.version);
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
	return {};
}

// simplify framework
SimpResult Simplifier::run(PBcounter& counter) {
	auto changed = [](const SimpResult& result) {
		return result.status != SimpStatus::UNCHANGED;
	};
	syncDirty(counter); // shared row events for BRS, CS, GCD and Cardinality
	const SimpResult cleaned = brs(counter); // BRS (satisfied-row removal)
	if (cleaned.solved) return cleaned;
	const SimpResult probed = bicp(counter); // BICP (AP + FLP)
	if (changed(probed)) return probed;
	const SimpResult bound = sblp(counter); // SB-LP
	if (changed(bound)) return bound;
	const SimpResult normalized = normalize(counter, SimpDirty::CS | SimpDirty::GCD);
	if (changed(normalized)) return normalized;
	const SimpResult cardinality = normalize(counter, SimpDirty::CARD); // Cardinality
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
	const SimpResult redundant = rirlp(counter); // RIR-LP
	return changed(redundant) ? redundant : cleaned;
}


} // namespace GPMC
