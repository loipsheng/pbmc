/*
Copyright (c) 2025 Grabtaxi Holdings Pte Ltd (GRAB), All rights reserved.

Use of this source code is governed by an MIT-style license that can be found in the LICENSE file
*/

#ifndef Instance_h
#define Instance_h

#include <vector>
#include <unordered_map>
#include <unordered_set>
#include "core/SolverTypes.h"

#include <gmpxx.h>
// importing roundingsat namespace
#include "roundingsatInclude.h"
#include "pbconstraint.h" // for constraint representation in pbinstance

namespace GPMC {

struct RootStats {
	int declared_vars = 0;
	int declared_rows = 0;
	std::uint64_t vars = 0; // distinct input variable IDs, including canceled terms
	std::uint64_t active_vars = 0; // nonzero affine coefficient in at least one row
	std::uint64_t rows = 0;
	std::uint64_t equalities = 0;
	std::uint64_t terms = 0; // original terms, including explicit zeros/repetitions
	std::uint64_t nnz = 0; // sum of affine support sizes, equality counted once
	std::uint64_t empty_rows = 0;
	std::uint64_t max_support = 0;
	std::uint64_t max_degree = 0;
	std::uint64_t peak_entries = 0; // temporary variable + per-row map entries
	double seconds = 0.0;

	void add(const PBconstraint& row, std::unordered_map<Int, std::uint64_t>& degrees);
	void print() const;
	double meanDegree() const { return vars == 0 ? 0.0 : double(nnz) / vars; }
	double density() const { return vars == 0 || rows == 0 ? 0.0 : double(nnz) / vars / rows; }
};

class PBInstance {
public:
	RootStats root; // parsed before normalization, inference and equality expansion

	void load(std::istream& in);
	void importVarScore(std::istream& in);
	void prepareRows();
	void preprocessRows();
	void computeVarCoeffScore(double maxCoeffScore, bool alternating = false);

	int vars = 0;
	std::vector<PBconstraint> clauses;
	std::vector<PBconstraint> preparedRows;
	std::unordered_map<int, double> varCoeffScores; // zero-based variable ID to coefficient score
	std::vector<int> phase; // zero-based variable ID
	std::vector<double> score; // optional external scores
	std::unordered_map<rs::Var, bool> inferredAssignment;
	bool unsat = false;
	bool inferredUnsat = false;

private:
	void addClause(const PBconstraint& row);
	PBconstraint normalizeCoefficients(const PBconstraint& origConstraint);
	void inferAssignment(PBconstraint &constraint, std::unordered_map<rs::Var, bool> &inferredAssignmentMap);
	void addCheckInferredAssign(Int inferredLit, std::unordered_map<rs::Var, bool>&currentInferredAssignment);
	bool checkAlwaysTrue(PBconstraint& constraint);
	std::unordered_set<Int> probeInferAssign(std::unordered_map<rs::Var, bool> &inferredAssignmentMap, std::vector<PBconstraint> &constraintVector);
	PBconstraint applyProbe(const PBconstraint &constraint, Int decLit);
	std::pair<Int, bool> inferProbe(PBconstraint &constraint);
};


}

#endif
