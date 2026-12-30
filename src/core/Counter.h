/*
Copyright (c) 2025 Grabtaxi Holdings Pte Ltd (GRAB), All rights reserved.

Use of this source code is governed by an MIT-style license that can be found in the LICENSE file
*/

#ifndef Counter_h
#define Counter_h

#include <map>
#include <unordered_map>

#include "core/Component.h"
#include "core/Config.h"
#include "core/Instance.h"
#include "core/simplify.h"

// importing roundingsat and all its namespace (same imports as roundingsat.cpp)
#include "roundingsatInclude.h"

using namespace Glucose;

namespace GPMC {


enum progressT {
	INIT, LOADED, READY_TO_COUNT, COMPLETED, FAILED
};

enum btStateT {
	EXIT, RESOLVED, GO_TO_NEXT_COMP
};


// modifying gpmc counter class handle PB
// NOTE: not directly using namespace rs since there are delarations of same names as Glucose, which makes it ambiguous.
// Explicitly use rs::Class when modifying below

class PBcounter: public rs::Solver {

	friend class Simplifier;
public:
	// Constructor/Destructor
	//
	// PBcounter();
	PBcounter(Configuration& config);
	~PBcounter() { };

	// Methods
	//
	void load(std::istream& in); 					// load an input instance
	//
	void setExtraVarScore();							// set exscore
	bool countModels();		    					// main count method
	void printStats() const;							// print statistics
	void printSummaryStats(double wall_seconds, bool solved_by_pbsim) const;
	std::string td_status = "not run (solved at root)";
	const mpz_class& getMC() { return npmodels; }	// get the computed count


	int nVars() const; 				// The number of variables declared by #variables in opb input file

	void copyPBInsPhase();			// copying optimal phase for each pb variable from pbins (phase defaults to assignment that subtracts coefficient from slack)
	bool addRows();					// Direct exact import of canonical PB rows into RoundingSat
	void backjumpTo(int level);		// RoundingSat rollback plus simplification undo

	// Data members
	//
	bool sat = false;
	mpz_class npmodels = 0;
	ConfigCounter config;
	ConfigTreeDecomposition tdconfig;

	uint64_t decisions = 0, conflicts = 0;
	uint64_t nbackjumps = 0, nchronological_backtracks = 0;
	uint64_t nanalysis_fallbacks = 0;
	uint64_t nchrono_attached = 0, nchrono_pruned = 0;
	SimpStats simp_stats;
	RootK root_k;

	// moving some members into public so that accessible from main.cc
	PBInstance pbins;
	progressT progress = INIT;		// counter progress

	// bool alternativeCoeffScore = true;
	bool alternativeCoeffScore = false; // true gives bad performance

protected:
	// Methods
	//
	SimpResult simplifyNode() {
		rs::CeSuper native_conflict;
		return simplifyNode(native_conflict);
	}
	SimpResult simplifyNode(rs::CeSuper& native_conflict);
	// Live formula directions in source order, with the real trail substituted.
	std::vector<PBconstraint> residualRows();
	rs::CeArb makeCe(const PBconstraint& row);
	PBconstraint contentOf(const rs::CeArb& ce, SourceRowID source) const;
	PBconstraint contentOf(const rs::Constr& constraint, SourceRowID source) const {
		return snapshotConstraint(constraint, source);
	}
	bool addDir(const PBconstraint& row, EqualityGroupID group, RowSide side,
			RowVersionID version, const rs::CeSuper& ce, RowInfo& result);
	bool addEq(const PBconstraint& row);
	const RowInfo& rowInfo(RowVersionID version) const;
	rs::CRef solverRef(RowVersionID version) const;
	void validateRows(bool component_bound) const;

	// Initialize search after importing the PB rows.
	void import();

	// set extra var scores
	void computeTDScore();		// compute var score from tree decomposition

	void addCoeffVarScore(); // to add coefficient var score to exscore

	/// count main method
	void count_main();

	/// backtrack
	btStateT backtrack();
	btStateT finishZero();
	bool canJump(int level) const;
	void jumpAndRestore(int level);
	const PBconstraint* conflictPremise(RowVersionID id, int& prefix) const;
	bool collectRowSumFacts(const std::vector<RowVersionID>& rows, int& prefix,
			std::vector<rs::Lit>& facts, bool opposite,
			std::unordered_map<rs::Var, rs::Lit>* forced = nullptr) const;
	bool decisionSupport(std::vector<rs::Lit> facts, int prefix, std::vector<rs::Lit>& decisions);
	// With pivot false (or absent for a conflict), give every term without
	// an earlier false witness its maximum contribution.
	template<class FalseWitness>
	bool reasonForces(const rs::Constr& row, rs::Lit pivot, FalseWitness isFalse) const {
		if (row.getOrigin() != rs::Origin::FORMULA &&
				(numeric_reasons_ || numeric_overlay_level_ != rs::INF)) return false;
		bool found = pivot == 0;
		rs::BigVal margin = row.degree();
		for (unsigned i = 0; i < row.size(); ++i) {
			const auto l = row.lit(i);
			if (l == pivot) found = true;
			else if (!isFalse(l) && (margin -= row.coef(i)) <= 0) return false;
		}
		return found;
	}
	bool appendReasonFacts(const rs::Constr& row, rs::Lit pivot, int before,
			std::vector<rs::Lit>& facts) const;
	bool appendDecisionFacts(std::vector<rs::Lit> facts, std::vector<rs::Lit>& decisions,
			int prefix, rs::Lit assumption = 0);
	std::vector<rs::Lit> explainSimplification(const SimpResult& result);
	btStateT resolveSimplification(const SimpResult& result);
	bool excludedBySimplification(rs::CeSuper& conflict);
	btStateT closeBranch(); // proven zero without further native analysis
	void cancelCurDL();
	void bjResolve(int level);
	bool attachLearned(rs::CeSuper constraint, int assertion_level);
	void attachDecisionProof(const std::vector<rs::Lit>& proof, bool asserting);
	bool excludedByLearned(rs::CeSuper& conflict);
	btStateT ResolveWithoutLit(int bk_level, rs::CeSuper& constraint);

	bool analyzePBMC2(rs::CeSuper conflict, vector<rs::CeSuper>& out_learnt, int& out_btlevel);
	
	// Probe conflicts are consumed before undo. Only the real search needs
	// an expanded, owned expression for conflict analysis.
	rs::CRef propagateWatched(bool probing);
	rs::CeSuper runPropagationWithoutLearnt(bool onlyUnitPropagation);

	// for simulating backjump and then resuming previous rs solver checkpoint state
	
	template <typename V_data>
	void checkpointVector(std::vector<V_data> &source, std::vector<V_data> &target);
	//
	void syncAssign();  // used to synchronise Pos (rs) and Assign (Glucose indexing)

	/// Print stats of the component manager.
	void printStatsOfCM() const;

	// Data members
	//
	ComponentManager cmpmgr;	// The manger for processing components
	vector<RowInfo> rows_;
	// Cache vector positions, never allocator references: GC relocates CRefs.
	mutable unordered_map<uint64_t, size_t> solver_slots_;
	vector<EqGroup> groups_;
	SimpRows simp_rows_;
	SimpNode simp_node_;
	SimpDirty simp_dirty_;
	SimpSC simp_sc_;
	std::vector<unsigned> bicp_index_; // global variable -> candidate component slot
	std::vector<rs::CRef> bicp_reasons_; // swapped with Reason only during speculative propagation
	bool simp_active_ = false;
	// A row ID identifies a logical row, not its current rewritten contents.
	struct ConflictVisit {
		uint64_t serial = 0, scope = 0, changes = 0, undos = 0;
		size_t trail_size = 0;
		long long trail_pops = 0;
	} conflict_visit_;
	int numeric_overlay_level_ = rs::INF;
	bool numeric_reasons_ = false;

	// Wake only at a real search node that can use the saved PB constraint.
	struct PendingLearned {
		uint64_t scope;
		std::unique_ptr<rs::ConstrSimpleSuper> row;
	};
	std::multimap<int, PendingLearned, std::greater<int>> pending_learned_;
	int limlevel = 0;				// for limited backjump
	vec<double> exscore;		// extra score for variable selection
	
	bool on_bj;				// limited bachjump on/off
	// progressT progress = INIT;		// counter progress

	vec<lbool> assigns;			// The current assignments. used to replicate glucose solver datastructure

};

inline int PBcounter::nVars() const {
	return pbins.vars;
}
inline void PBcounter::printStatsOfCM() const {
	cmpmgr.printStats();
}



}

#endif
