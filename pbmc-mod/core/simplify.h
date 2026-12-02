#ifndef PBMC_SIMPLIFY_H
#define PBMC_SIMPLIFY_H

#include <cstdint>
#include <limits>
#include <unordered_map>
#include <vector>

#include "core/pbconstraint.h"

namespace GPMC {

struct RootStats;

struct RootK {
	enum class State : std::uint8_t { OFF, COMPLETE, BUDGET };
	State state = State::OFF;
	std::uint64_t n = 0, rows = 0, k = 0;
	std::uint64_t work = 0, overlaps = 0, peak_entries = 0;
	mpz_class pairs = 0;
	mpq_class jreg = 0;
	double seconds = 0.0;

	void compute(const RootStats& root, const std::vector<PBconstraint>& input,
			std::uint64_t max_work = 200000, std::uint64_t max_entries = 200000,
			std::size_t max_bits = 32768);
	void print() const;
};

enum class SimpStatus : std::uint8_t {
	UNCHANGED,
	IMPLIED,
	ROW_CHANGED,
	ROW_REMOVED,
	CONFLICT, // exact component-local UNSAT proof under the real trail, not a probe
	BUDGET
};

struct SimpResult {
	SimpStatus status = SimpStatus::UNCHANGED;
	std::vector<RowVersionID> conflict_rows; // real-node conflict premises only
};

struct SimpRow {
	RowVersionID row = NO_ROW_VERSION;
	EqualityGroupID group = NO_EQUALITY_GROUP;
	RowSide side = RowSide::SINGLE;
	PBconstraint content;
	bool active = true;
	std::uint64_t revision = 0;
	std::uint64_t transaction = 0;
	int level = 0;
};

struct SimpUndo {
	RowVersionID row = NO_ROW_VERSION;
	bool existed = false;
	SimpRow previous;
	std::uint64_t transaction = 0;
	int level = 0;
};

class SimpRows {
	std::unordered_map<RowVersionID, SimpRow> rows_;
	std::vector<SimpUndo> undo_;
	std::uint64_t next_revision_ = 1;
	std::uint64_t next_transaction_ = 1;
	std::uint64_t changes_ = 0;
	std::uint64_t undos_ = 0;

	static bool same(const SimpRow& row, const PBconstraint& content, bool active);
	static void checkContent(const PBconstraint& content);
	void setOne(RowVersionID row, EqualityGroupID group, RowSide side,
			const PBconstraint& content, bool active, int level,
			std::uint64_t transaction);

public:
	void clear();
	bool set(const RowInfo& row, const PBconstraint& content, bool active, int level);
	bool setGroup(const EqGroup& group,
			const PBconstraint& lower, bool lower_active,
			const PBconstraint& upper, bool upper_active, int level);
	void undo(int level);
	const SimpRow* find(RowVersionID row) const;
	void validate(int level) const;

	std::size_t size() const { return rows_.size(); }
	std::size_t undoSize() const { return undo_.size(); }
	std::uint64_t nextRevision() const { return next_revision_; }
	std::uint64_t nextTransaction() const { return next_transaction_; }
	std::uint64_t changes() const { return changes_; }
	std::uint64_t undos() const { return undos_; }
};

struct SimpStats {
	std::uint64_t calls = 0;
	std::uint64_t changed = 0;
	std::uint64_t conflicts = 0;
	std::uint64_t budgets = 0;
	std::uint64_t nodes = 0;
	std::uint64_t optional_skips = 0;
	std::uint64_t norm_wakes = 0;
	std::uint64_t norm_occurrences = 0;
	std::uint64_t brs_calls = 0;
	std::uint64_t brs_rows = 0;
	std::uint64_t brs_open = 0;
	std::uint64_t brs_satisfied = 0;
	std::uint64_t brs_active = 0;
	std::uint64_t brs_scans = 0;
	std::uint64_t brs_reused = 0;
	std::uint64_t brs_equality_rows = 0;
	std::uint64_t brs_proposals = 0;
	std::uint64_t brs_removed_rows = 0;
	std::uint64_t brs_commits = 0;
	std::uint64_t bicp_calls = 0;
	std::uint64_t bicp_candidates = 0;
	std::uint64_t bicp_probes = 0;
	std::uint64_t bicp_complete = 0;
	std::uint64_t bicp_conflicts = 0;
	std::uint64_t bicp_unknown = 0;
	std::uint64_t bicp_failed = 0;
	std::uint64_t bicp_common = 0;
	std::uint64_t bicp_unsat = 0;
	std::uint64_t bicp_implied = 0;
	std::uint64_t bicp_work = 0;
	std::uint64_t sblp_calls = 0;
	std::uint64_t sblp_rows = 0;
	std::uint64_t sblp_variables = 0;
	std::uint64_t sblp_targets = 0;
	std::uint64_t sblp_mip_calls = 0;
	std::uint64_t sblp_candidates = 0;
	std::uint64_t sblp_exact_checks = 0;
	std::uint64_t sblp_exact_passed = 0;
	std::uint64_t sblp_exact_rejected = 0;
	std::uint64_t sblp_numeric_rejected = 0;
	std::uint64_t sblp_unknown = 0;
	std::uint64_t sblp_implied = 0;
	std::uint64_t sblp_work = 0;
	std::uint64_t sblp_budgets = 0;
	double sblp_seconds = 0.0;
	double sblp_glpk_seconds = 0.0;
	double sblp_check_seconds = 0.0;
	double sblp_check_solve_seconds = 0.0;
	std::uint64_t sclp_calls = 0;
	std::uint64_t sclp_rows = 0;
	std::uint64_t sclp_terms = 0;
	std::uint64_t sclp_targets = 0;
	std::uint64_t sclp_mip_calls = 0;
	std::uint64_t sclp_candidates = 0;
	std::uint64_t sclp_exact_checks = 0;
	std::uint64_t sclp_exact_passed = 0;
	std::uint64_t sclp_exact_rejected = 0;
	std::uint64_t sclp_numeric_rejected = 0;
	std::uint64_t sclp_unknown = 0;
	std::uint64_t sclp_coefficients = 0;
	std::uint64_t sclp_redundant = 0;
	std::uint64_t sclp_removed_rows = 0;
	std::uint64_t sclp_commits = 0;
	std::uint64_t sclp_work = 0;
	std::uint64_t sclp_budgets = 0;
	double sclp_seconds = 0.0;
	double sclp_glpk_seconds = 0.0;
	double sclp_check_seconds = 0.0;
	double sclp_check_solve_seconds = 0.0;
	std::uint64_t rirlp_calls = 0;
	std::uint64_t rirlp_rows = 0;
	std::uint64_t rirlp_equality_rows = 0;
	std::uint64_t rirlp_targets = 0;
	std::uint64_t rirlp_mip_calls = 0;
	std::uint64_t rirlp_candidates = 0;
	std::uint64_t rirlp_exact_checks = 0;
	std::uint64_t rirlp_exact_passed = 0;
	std::uint64_t rirlp_exact_rejected = 0;
	std::uint64_t rirlp_numeric_rejected = 0;
	std::uint64_t rirlp_unknown = 0;
	std::uint64_t rirlp_revalidations = 0;
	std::uint64_t rirlp_removed_rows = 0;
	std::uint64_t rirlp_commits = 0;
	std::uint64_t rirlp_work = 0;
	std::uint64_t rirlp_budgets = 0;
	double rirlp_seconds = 0.0;
	double rirlp_glpk_seconds = 0.0;
	double rirlp_check_seconds = 0.0;
	double rirlp_check_solve_seconds = 0.0;
	std::uint64_t cs_calls = 0;
	std::uint64_t cs_rows = 0;
	std::uint64_t cs_skipped = 0;
	std::uint64_t cs_equality_rows = 0;
	std::uint64_t cs_changed_rows = 0;
	std::uint64_t cs_coefficients = 0;
	std::uint64_t cs_commits = 0;
	std::uint64_t gcd_calls = 0;
	std::uint64_t gcd_rows = 0;
	std::uint64_t gcd_skipped = 0;
	std::uint64_t gcd_equality_rows = 0;
	std::uint64_t gcd_changed_rows = 0;
	std::uint64_t gcd_commits = 0;
	std::uint64_t card_calls = 0;
	std::uint64_t card_rows = 0;
	std::uint64_t card_skipped = 0;
	std::uint64_t card_equality_rows = 0;
	std::uint64_t card_changed_rows = 0;
	std::uint64_t card_commits = 0;
	std::uint64_t sc_calls = 0;
	std::uint64_t sc_rows = 0;
	std::uint64_t sc_pairs = 0;
	std::uint64_t sc_occurrences = 0;
	std::uint64_t sc_candidates = 0;
	std::uint64_t sc_lambdas = 0;
	std::uint64_t sc_proposals = 0;
	std::uint64_t sc_coefficients = 0;
	std::uint64_t sc_revalidations = 0;
	std::uint64_t sc_changed_rows = 0;
	std::uint64_t sc_commits = 0;
	std::uint64_t sc_work = 0;
	std::uint64_t sc_budgets = 0;
	std::uint64_t rpr_calls = 0;
	std::uint64_t rpr_rows = 0;
	std::uint64_t rpr_equality_rows = 0;
	std::uint64_t rpr_pairs = 0;
	std::uint64_t rpr_opposite_pairs = 0;
	std::uint64_t rpr_conflicts = 0;
	std::uint64_t rpr_proposals = 0;
	std::uint64_t rpr_revalidations = 0;
	std::uint64_t rpr_removed_rows = 0;
	std::uint64_t rpr_commits = 0;
	std::uint64_t rsr_calls = 0;
	std::uint64_t rsr_rows = 0;
	std::uint64_t rsr_equality_rows = 0;
	std::uint64_t rsr_pairs = 0;
	std::uint64_t rsr_checks = 0;
	std::uint64_t rsr_proposals = 0;
	std::uint64_t rsr_revalidations = 0;
	std::uint64_t rsr_removed_rows = 0;
	std::uint64_t rsr_commits = 0;
	std::uint64_t rsr_work = 0;
	std::uint64_t rsr_budgets = 0;
	std::uint64_t rup_calls = 0;
	std::uint64_t rup_rows = 0;
	std::uint64_t rup_equality_rows = 0;
	std::uint64_t rup_targets = 0;
	std::uint64_t rup_checks = 0;
	std::uint64_t rup_proofs = 0;
	std::uint64_t rup_revalidations = 0;
	std::uint64_t rup_removed_rows = 0;
	std::uint64_t rup_commits = 0;
	std::uint64_t rup_work = 0;
	std::uint64_t rup_budgets = 0;
	double seconds = 0.0;
};

// A search-node visit spans propagation/simplification repeats. Formula
// revisions and implied literals do not grant a fresh optional-work allowance.
class Component;

struct SimpBudget {
	const Component* component = nullptr;
	std::vector<int> decisions;
	SimpStats start;

	void clear() { component = nullptr; decisions.clear(); }
	bool begin(const Component* current, const std::vector<int>& prefix,
			const SimpStats& stats) {
		if (component == current && decisions == prefix) return false;
		component = current;
		decisions = prefix;
		start = stats;
		return true;
	}
	std::uint64_t left(const SimpStats& stats,
			std::uint64_t SimpStats::*metric, std::uint64_t limit, bool full = false) const {
		if (full) return std::numeric_limits<std::uint64_t>::max();
		const std::uint64_t used = stats.*metric - start.*metric;
		return used >= limit ? 0 : limit - used;
	}
};

struct SimpDirty {
	enum : unsigned { CS = 1, GCD = 2, CARD = 4, ALL = 7 };
	struct Row {
		std::uint64_t revision = 0;
		unsigned pending = 0; // attached input already passed postProcess()
	};
	std::vector<Row> rows; // frozen ComponentManager ClID, not solver CRef
	std::vector<int> trail;
	std::uint64_t undos = 0;
	void clear() { rows.clear(); trail.clear(); undos = 0; }
};

template <typename T_data>
class PBcounter;

template <typename T_data>
class Simplifier {
	struct CurrentRow {
		PBconstraint content;
		bool active = false;
		bool open = false;
	};

public:
	static SimpResult run(PBcounter<T_data>& counter);

private:
	static void syncDirty(PBcounter<T_data>& counter);
	static bool needs(PBcounter<T_data>& counter, const RowInfo& row, unsigned stage);
	static void done(PBcounter<T_data>& counter, const RowInfo& row, unsigned stage);
	static CurrentRow effective(
			PBcounter<T_data>& counter, const RowInfo& row, bool overlay = true);
	static CurrentRow current(
			PBcounter<T_data>& counter, const RowInfo& row, bool overlay = true);
	static const RowInfo& findRow(
			PBcounter<T_data>& counter, RowVersionID version);
	static const EqGroup& findGroup(
			PBcounter<T_data>& counter, EqualityGroupID group);
	static void deactivate(PBcounter<T_data>& counter, const RowInfo& row);
	static SimpResult imply(PBcounter<T_data>& counter, int literal);
	static SimpResult brs(PBcounter<T_data>& counter);
	static SimpResult bicp(PBcounter<T_data>& counter);
	static SimpResult sblp(PBcounter<T_data>& counter);
	static SimpResult cs(PBcounter<T_data>& counter);
	static SimpResult gcd(PBcounter<T_data>& counter);
	static SimpResult card(PBcounter<T_data>& counter);
	static SimpResult sc(PBcounter<T_data>& counter);
	static SimpResult sclp(PBcounter<T_data>& counter);
	static SimpResult rpr(PBcounter<T_data>& counter);
	static SimpResult rsr(PBcounter<T_data>& counter);
	static SimpResult rup(PBcounter<T_data>& counter);
	static SimpResult rirlp(PBcounter<T_data>& counter);
};

} // namespace GPMC

#endif
