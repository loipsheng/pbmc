/*
Copyright (c) 2025 Grabtaxi Holdings Pte Ltd (GRAB), All rights reserved.

Use of this source code is governed by an MIT-style license that can be found in the LICENSE file
*/

#ifndef Instance_h
#define Instance_h

#include <vector>
#include <optional>
#include "core/SolverTypes.h"

#include <gmpxx.h>
// importing roundingsat namespace
#include "roundingsatInclude.h"
#include "pbconstraint.h" // for constraint representation in pbinstance

namespace GPMC {

// EDPLLSim's terminal file format. Ordinary OPB input remains unread.
std::optional<mpz_class> readKnownCount(std::istream& in);

struct RootStats {
	int declared_vars = 0;
	int declared_rows = 0;
	std::uint64_t vars = 0; // distinct input variable IDs, including canceled terms
	std::uint64_t active_vars = 0; // nonzero affine coefficient in at least one row
	std::uint64_t rows = 0;
	std::uint64_t equalities = 0;
	std::uint64_t terms = 0; // original terms, including explicit zeros/repetitions
	std::uint64_t nnz = 0; // sum of affine support sizes, equality counted once
	mpz_class incidence_wedges = 0; // sum over variables of choose(degree, 2)
	std::uint64_t empty_rows = 0;
	std::uint64_t max_support = 0;
	std::uint64_t kc = 0; // floor(nnz / rows), before equality expansion
	std::uint64_t max_degree = 0;
	std::uint64_t peak_entries = 0; // distinct IDs seen + distinct IDs in the current row
	double seconds = 0.0;

	void print() const;
	double meanDegree() const { return vars == 0 ? 0.0 : double(nnz) / vars; }
	double density() const { return vars == 0 || rows == 0 ? 0.0 : double(nnz) / vars / rows; }
};

class PBInstance {
public:
	RootStats root; // parsed before normalization and equality expansion

	void load(std::istream& in, bool collect_features = true);
	void prepareRows();
	void computeVarCoeffScore(double maxCoeffScore, bool alternating = false);

	int vars = 0;
	std::vector<PBconstraint> clauses;
	std::vector<PBconstraint> preparedRows;
	std::vector<double> varCoeffScores; // indexed by zero-based variable ID
	std::vector<int> phase; // zero-based variable ID
	bool unsat = false;

private:
	PBconstraint normalizeCoefficients(const PBconstraint& origConstraint);
};


}

#endif
