/*
Copyright (c) 2025 Grabtaxi Holdings Pte Ltd (GRAB), All rights reserved.

Use of this source code is governed by an MIT-style license that can be found in the LICENSE file
*/

#ifndef Counter_h
#define Counter_h

#include "core/Component.h"
#include "core/Config.h"
#include "core/Instance.h"
#include "core/simplify.h"

// importing roundingsat and all its namespace (same imports as roundingsat.cpp)
#include "roundingsatInclude.h"

using namespace Glucose;

namespace GPMC {

// #define GPMC_VERSION "gpmc-1.1.1"
// #define GPMC_VERSION "gpmc-pb-0.0"
#define GPMC_VERSION "PBMC-0.0"

enum progressT {
	INIT, LOADED, PREPROCESSED, COMPLETED, FAILED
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
	// maybe we do not need this, because parsing and preprocessing is done at one go
	void load(std::istream& in); 					// load an input instance
	//
	void setExtraVarScore();							// set exscore
	bool countModels();		    					// main count method
	void printStats() const;							// print statistics
	void printSummaryStats(double wall_seconds) const;
	static const char* lpBackendName();
	std::string td_status = "not run (solved by preprocessing)";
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
	SimpResult simplifyNode();
	rs::CeArb makeCe(const PBconstraint& row);
	PBconstraint contentOf(const rs::CeArb& ce, SourceRowID source) const;
	PBconstraint contentOf(const rs::Constr& constraint, SourceRowID source) const;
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
	void setGivenVarScore();

	void addCoeffVarScore(); // to add coefficient var score to exscore

	/// count main method
	void count_main();

	/// backtrack
	btStateT backtrack();
	btStateT closeBranch(); // proven simplification conflict, without a native Reason
	void cancelCurDL();
	void bjResolve(int level);
	btStateT ResolveWithoutLit(int bk_level, rs::CeSuper& constraint);

	bool analyzePBMC2(rs::CeSuper conflict, vector<rs::CeSuper>& out_learnt, int& out_btlevel);
	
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
	bool simp_active_ = false;


	int limlevel = 0;				// for limited backjump
	vec<double> exscore;		// extra score for variable selection
	
	bool on_bj;				// limited bachjump on/off
	// progressT progress = INIT;		// counter progress

	int verbosity_c = 1;			// verbosity level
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
