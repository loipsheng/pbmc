#ifndef PBMC_SIMPLIFY_H
#define PBMC_SIMPLIFY_H

#include <cstdint>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/pbconstraint.h"
#include "roundingsat/typedefs.hpp"

namespace GPMC {

struct RootStats;

struct RootK {
	enum class State : std::uint8_t { OFF, COMPLETE };
	State state = State::OFF;
	std::uint64_t k = 0;
	double seconds = 0.0;

	void compute(const RootStats& root);
	void print(const RootStats& root) const;
};

enum class SimpStatus : std::uint8_t {
	UNCHANGED,
	IMPLIED,
	ROW_CHANGED,
	ROW_REMOVED,
	CONFLICT, // component-local infeasibility under the real trail, not a probe
};

enum class ConflictKind : std::uint8_t {
	None, BrsRow, BrsOpposite, BicpOpposite, RprBounds,
	SbModel, ScHelpers, RirHelpers, RirUpper
};

struct SimpResult {
	SimpStatus status = SimpStatus::UNCHANGED;
	std::vector<RowVersionID> conflict_rows; // real-node conflict premises only
	bool solved = false; // no open row; the counter still accounts for free variables
	ConflictKind conflict = ConflictKind::None;
	std::uint64_t visit = 0; // set only at the real simplifyNode boundary
	rs::Lit pivot = 0; // first conclusion, contradicted by the second
	// A failed assumption, or the positive variable probed in both polarities.
	rs::Lit first_probe = 0, second_probe = 0;
	std::vector<rs::Lit> probe_decisions{}; // empty selects the real decision prefix
	bool lpConflict() const {
		return conflict == ConflictKind::SbModel || conflict == ConflictKind::ScHelpers ||
				conflict == ConflictKind::RirHelpers || conflict == ConflictKind::RirUpper;
	}
	static SimpResult failure(ConflictKind kind, std::vector<RowVersionID> rows = {}) {
		return {SimpStatus::CONFLICT, std::move(rows), false, kind};
	}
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
	std::vector<RowVersionID> touched_;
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
	const std::vector<RowVersionID>& touched() const { return touched_; }
	void acknowledgeTouches() { touched_.clear(); }
};

// Borrowed until the next overlay update or undo. Persistent cache keys
// own encoded bytes, never references into the simplification overlay.
struct RowView {
	const PBconstraint& content;
	bool active;
};
RowView effectiveRow(const RowInfo& row, const SimpRows* overlays);

struct SimpStats {
	std::uint64_t calls = 0;
	std::uint64_t changed = 0;
	std::uint64_t conflicts = 0;
	std::uint64_t nodes = 0;
	std::uint64_t learned = 0, learned_literals = 0, learned_jumps = 0;
	std::uint64_t learned_pruned = 0, learned_attached = 0, local_conflicts = 0, peak_scope_proofs = 0;
	std::uint64_t lp_learned = 0, lp_local = 0;
	std::uint64_t norm_wakes = 0;
	std::uint64_t norm_occurrences = 0;
	std::uint64_t reason_terms = 0, reason_shortened = 0, reason_removed = 0;
	std::uint64_t brs_calls = 0;
	std::uint64_t brs_implied = 0, brs_conflicts = 0;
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
	std::uint64_t bicp_reused = 0, bicp_shortened = 0, bicp_removed = 0;
	std::uint64_t sblp_calls = 0;
	std::uint64_t sblp_rows = 0;
	std::uint64_t sblp_variables = 0;
	std::uint64_t sblp_targets = 0;
	std::uint64_t sblp_lp_calls = 0, sblp_sum_fixed = 0;
	std::uint64_t sblp_candidates = 0;
	std::uint64_t sblp_numeric_rejected = 0;
	std::uint64_t sblp_unknown = 0;
	std::uint64_t sblp_implied = 0;
	std::uint64_t sblp_conflicts = 0;
	std::uint64_t sblp_work = 0;
	double sblp_seconds = 0.0;
	double sblp_glpk_seconds = 0.0;
	std::uint64_t sclp_calls = 0;
	std::uint64_t sclp_conflicts = 0;
	std::uint64_t sclp_rows = 0;
	std::uint64_t sclp_terms = 0;
	std::uint64_t sclp_targets = 0;
	std::uint64_t sclp_lp_calls = 0;
	std::uint64_t sclp_candidates = 0;
	std::uint64_t sclp_numeric_rejected = 0;
	std::uint64_t sclp_unknown = 0;
	std::uint64_t sclp_coefficients = 0;
	std::uint64_t sclp_commits = 0;
	std::uint64_t sclp_work = 0;
	double sclp_seconds = 0.0;
	double sclp_glpk_seconds = 0.0;
	std::uint64_t rirlp_calls = 0;
	std::uint64_t rirlp_rows = 0;
	std::uint64_t rirlp_equality_rows = 0;
	std::uint64_t rirlp_targets = 0;
	std::uint64_t rirlp_lp_calls = 0;
	std::uint64_t rirlp_candidates = 0;
	std::uint64_t rirlp_numeric_rejected = 0;
	std::uint64_t rirlp_unknown = 0;
	std::uint64_t rirlp_revalidations = 0;
	std::uint64_t rirlp_removed_rows = 0;
	std::uint64_t rirlp_commits = 0;
	std::uint64_t rirlp_conflicts = 0;
	std::uint64_t rirlp_work = 0;
	double rirlp_seconds = 0.0;
	double rirlp_glpk_seconds = 0.0;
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
	std::uint64_t rup_calls = 0;
	std::uint64_t rup_variables = 0;
	std::uint64_t rup_rows = 0;
	std::uint64_t rup_equality_rows = 0;
	std::uint64_t rup_targets = 0;
	std::uint64_t rup_checks = 0;
	std::uint64_t rup_proofs = 0;
	std::uint64_t rup_revalidations = 0;
	std::uint64_t rup_removed_rows = 0;
	std::uint64_t rup_commits = 0;
	std::uint64_t rup_work = 0;
	double seconds = 0.0;
	double wall_seconds = 0.0;
};

class Component;

struct SimpNode {
	const Component* component = nullptr;
	std::vector<rs::Lit> decisions;

	void clear() { component = nullptr; }
	bool begin(const Component* current, const std::vector<rs::Lit>& trail,
			const std::vector<int>& limits) {
		bool changed = component != current || decisions.size() != limits.size();
		component = current;
		decisions.resize(limits.size());
		for (size_t i = 0; i < limits.size(); ++i) {
			const auto literal = trail[limits[i]];
			if (decisions[i] != literal) {
				decisions[i] = literal;
				changed = true;
			}
		}
		return changed;
	}
};

struct SimpDirty {
	enum : unsigned { CS = 1, GCD = 2, CARD = 4, ALL = 7 };
	enum class Brs : std::uint8_t { PENDING, OPEN, SATISFIED, INACTIVE };
	struct Row {
		unsigned pending = 0; // input already passed postProcess()
		Brs brs = Brs::PENDING;
		bool in_scope = false;
		bool queued() const { return brs == Brs::PENDING || brs == Brs::SATISFIED; }
	};
	std::vector<Row> rows;
	std::vector<int> trail, scope_ids, brs_queue;
	std::vector<const RowInfo*> scope_rows;
	std::size_t open = 0;

	void clear() { *this = {}; }
};

// SC remembers completed target sweeps, not an O(rows^2) table of row pairs.
struct SimpSC {
	struct Row {
		PBconstraint target{}, helper{};
		bool target_open = false, helper_open = false;
		std::uint64_t checked = 0, helper_epoch = 0;
	};
	std::vector<RowVersionID> scope;
	std::unordered_map<RowVersionID, Row> rows;
	std::uint64_t epoch = 1;
	void clear() { scope.clear(); rows.clear(); epoch = 1; }
};

class PBcounter;

class Simplifier {
	friend class PBcounter;
	struct LpSystem;
	struct ProbeBatch;
	struct CurrentRow {
		PBconstraint content;
		bool active = false;
		bool open = false;
	};

public:
	static SimpResult run(PBcounter& counter, rs::CeSuper& native_conflict);
	// Read-only full audit, called automatically only in debug builds.
	static void auditPropagation(PBcounter& counter);

private:
	static void selectScope(PBcounter& counter);
	static void syncDirty(PBcounter& counter);
	static bool needs(PBcounter& counter, const RowInfo& row, unsigned stage);
	static void done(PBcounter& counter, const RowInfo& row, unsigned stage);
	static CurrentRow current(
			PBcounter& counter, const RowInfo& row, bool overlay = true);
	static const EqGroup& findGroup(
			PBcounter& counter, EqualityGroupID group);
	static void deactivate(PBcounter& counter, const RowInfo& row, bool both_sides = false);
	static void rewrite(PBcounter& counter, const RowInfo& row, PBconstraint changed);
	static bool canShorten(const PBcounter& counter);
	static bool prepareGuard(const PBcounter& counter, int depth, std::vector<rs::Lit>& decisions);
	static SimpResult imply(PBcounter& counter, rs::Lit literal,
			const std::vector<rs::Lit>& guard = {});
	static SimpResult brs(PBcounter& counter);
	static SimpResult finishAssignments(PBcounter& counter, rs::CeSuper& native_conflict,
			SimpResult result);
	static SimpResult bicp(PBcounter& counter, rs::CeSuper& native_conflict);
	static SimpResult sblp(PBcounter& counter, rs::CeSuper& native_conflict);
	static SimpResult probeVariables(PBcounter& counter);
	static SimpResult optimizeVariableBounds(PBcounter& counter);
	static SimpResult normalize(PBcounter& counter, unsigned stage);
	static bool aboveRootK(PBcounter& counter);
	static SimpResult strengthenCoefficients(PBcounter& counter);
	static SimpResult sc(PBcounter& counter);
	static SimpResult sclp(PBcounter& counter);
	static SimpResult rpr(PBcounter& counter);
	static SimpResult rsr(PBcounter& counter);
	struct RirInput;
	static SimpResult rup(PBcounter& counter, RirInput& input);
	static SimpResult rirlp(PBcounter& counter, RirInput& input);
};

} // namespace GPMC

#endif
