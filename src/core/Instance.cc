/*
Copyright (c) 2025 Grabtaxi Holdings Pte Ltd (GRAB), All rights reserved.

Use of this source code is governed by an MIT-style license that can be found in the LICENSE file
*/

#include "core/Instance.h"

#include "utils/Output.h"

#include <iostream>
#include <fstream>
#include <vector>
#include <algorithm>
#include <limits>
#include <chrono>
#include <cinttypes>
#include <charconv>
#include <string_view>

using namespace Glucose;
using namespace GPMC;
using namespace std;

static Int checkedLong(const mpz_class& value, const char* operation) {
	static const mpz_class min_value(std::numeric_limits<Int>::min());
	static const mpz_class max_value(std::numeric_limits<Int>::max());
	if (value < min_value || value > max_value)
		throw std::invalid_argument(std::string("integer overflow while ") + operation);
	return value.get_si();
}

static Int checkedNeg(Int value, const char* operation) {
	return checkedLong(-mpz_class(value), operation);
}

static Int checkedAdd(Int left, Int right, const char* operation) {
	return checkedLong(mpz_class(left) + mpz_class(right), operation);
}

static Int checkedSub(Int left, Int right, const char* operation) {
	return checkedLong(mpz_class(left) - mpz_class(right), operation);
}

void RootStats::print() const {
	printf("c o [Root input]\n");
	printf("c o Root declared vars     = %d\n", declared_vars);
	printf("c o Root declared rows     = %d\n", declared_rows);
	printf("c o Root parsed vars       = %"PRIu64"\n", vars);
	printf("c o Root active vars       = %"PRIu64"\n", active_vars);
	printf("c o Root parsed rows       = %"PRIu64"\n", rows);
	printf("c o Root equalities        = %"PRIu64"\n", equalities);
	printf("c o Root input terms       = %"PRIu64"\n", terms);
	printf("c o Root nonzeros          = %"PRIu64"\n", nnz);
	printf("c o Root incidence wedges = %s\n", incidence_wedges.get_str().c_str());
	printf("c o Root empty supports    = %"PRIu64"\n", empty_rows);
	printf("c o Root max support       = %"PRIu64"\n", max_support);
	printf("c o Root max degree        = %"PRIu64"\n", max_degree);
	printf("c o Root mean degree       = %.6f\n", meanDegree());
	printf("c o Root density           = %.6f\n", density());
	printf("c o Root feature seconds   = %.6f\n", seconds);
	printf("c o Root feature bytes     = %zu\n", sizeof(RootStats));
	printf("c o Root feature entries   = %"PRIu64"\n", peak_entries);
}

namespace {

std::string_view nextToken(std::string_view& line) {
	const auto space = [](char c) { return c == ' ' || (c >= '\t' && c <= '\r'); };
	while (!line.empty() && space(line.front())) line.remove_prefix(1);
	size_t size = 0;
	while (size < line.size() && !space(line[size])) ++size;
	const auto token = line.substr(0, size);
	line.remove_prefix(size);
	return token;
}

template<class Integer>
Integer parseNumber(std::string_view token) {
	if (!token.empty() && token.front() == '+') {
		token.remove_prefix(1);
		if (!token.empty() && token.front() == '-') throw std::invalid_argument("invalid OPB sign");
	}
	Integer value;
	const auto end = token.data() + token.size();
	const auto result = std::from_chars(token.data(), end, value);
	if (result.ec != std::errc{} || result.ptr != end)
		throw std::invalid_argument("invalid OPB integer: " + std::string(token));
	return value;
}

// Scratch is local to a single load. Keep sparse IDs from allocating a
// header-sized table. References to unordered_map elements survive rehash.
struct RootCollector {
	struct Entry {
		__int128 net = 0;
		std::uint64_t last_row = 0, degree = 0;
	};
	std::vector<Entry> dense;
	std::unordered_map<Int, Entry> sparse;
	std::vector<Entry*> touched;
	__uint128_t wedges = 0;

	void add(RootStats& stats, const PBconstraint& row) {
		using Clock = std::chrono::steady_clock;
		const auto start = detailedOutput() ? Clock::now() : Clock::time_point{};
		constexpr int dense_limit = 65536; // bound direct indexing to 2 MiB of entries
		if (dense.empty()) dense.resize(1 + std::min(stats.declared_vars, dense_limit));
		touched.clear();
		for (size_t i = 0; i < row.lits.size(); ++i) {
			const Int lit = row.lits[i];
			const auto id = static_cast<size_t>(std::abs(lit));
			auto& entry = id < dense.size() ? dense[id] : sparse[id];
			if (entry.last_row != stats.rows) {
				stats.vars += entry.last_row == 0;
				entry.last_row = stats.rows;
				entry.net = 0;
				touched.push_back(&entry);
			}
			// Even SIZE_MAX signed 64-bit terms fit. Widen before negating LONG_MIN.
			const __int128 coefficient = row.coeffs[i];
			entry.net += lit > 0 ? coefficient : -coefficient;
		}
		std::uint64_t support = 0;
		for (Entry* entry : touched) {
			if (!entry->net) continue;
			++support;
			stats.active_vars += entry->degree == 0;
			// C(d+1,2) - C(d,2) = d. W <= C(total terms,2).
			wedges += entry->degree++;
			stats.max_degree = std::max(stats.max_degree, entry->degree);
		}
		if (row.lits.size() > UINT64_MAX - stats.terms)
			throw std::overflow_error("root term count overflow");
		stats.equalities += row.equals;
		stats.terms += row.lits.size();
		stats.nnz += support;
		stats.empty_rows += support == 0;
		stats.max_support = std::max(stats.max_support, support);
		stats.peak_entries = std::max(stats.peak_entries, stats.vars + touched.size());
		if (detailedOutput()) stats.seconds += std::chrono::duration<double>(Clock::now() - start).count();
	}
};

} // namespace

void PBInstance::load(istream& in, bool collect_features) {
	*this = PBInstance{};
	RootCollector collector;
	std::string buf;
	Int max_variable = 0;
	while (getline(in, buf)) {
		std::string_view line(buf);
		auto token = nextToken(line);
		if (token.empty()) continue;
		if (token.front() == '*') {
			if (token != "*" || nextToken(line) != "#variable=") continue;
			vars = root.declared_vars = parseNumber<int>(nextToken(line));
			if (nextToken(line) != "#constraint=") throw std::invalid_argument("malformed OPB header");
			root.declared_rows = parseNumber<int>(nextToken(line));
			if (vars < 0 || root.declared_rows < 0)
				throw std::invalid_argument("negative OPB variable or constraint count");
			continue;
		}

		PBconstraint row;
		bool has_zero = false;
		while (token != ">=" && token != "<=" && token != "=") {
			Int coefficient = 1;
			if (token.substr(0, 1) != "x" && token.substr(0, 2) != "~x") {
				coefficient = parseNumber<Int>(token);
				token = nextToken(line);
			}
			const bool negated = token.substr(0, 2) == "~x";
			if (!negated && token.substr(0, 1) != "x")
				throw std::invalid_argument("malformed PB row: expected literal");
			token.remove_prefix(negated ? 2 : 1);
			if (token.empty() || token.front() == '+') throw std::invalid_argument("invalid OPB literal");
			const int variable = parseNumber<int>(token);
			if (variable < 1) throw std::invalid_argument("invalid OPB literal");
			max_variable = std::max<Int>(max_variable, variable);
			row.coeffs.push_back(coefficient);
			row.lits.push_back(negated ? -variable : variable);
			has_zero |= coefficient == 0;
			token = nextToken(line);
		}
		row.equals = token == "=";
		const bool upper = token == "<=";
		auto rhs = nextToken(line);
		if (!rhs.empty() && rhs.back() == ';') rhs.remove_suffix(1);
		else if (nextToken(line) != ";") throw std::invalid_argument("missing OPB row terminator");
		row.rhs = parseNumber<Int>(rhs);
		if (!nextToken(line).empty()) throw std::invalid_argument("trailing tokens after OPB row");

		if (root.rows == static_cast<std::uint64_t>(std::numeric_limits<Int>::max()))
			throw std::overflow_error("source row ID overflow");
		row.constraintId = ++root.rows;
		if (collect_features) collector.add(root, row);

		// Preserve zero terms in the statistics only. Compact in place when needed.
		if (has_zero) {
			size_t kept = 0;
			for (size_t i = 0; i < row.coeffs.size(); ++i) {
				if (!row.coeffs[i]) continue;
				row.coeffs[kept] = row.coeffs[i];
				row.lits[kept++] = row.lits[i];
			}
			row.coeffs.resize(kept);
			row.lits.resize(kept);
		}
		if (upper) {
			for (Int& coeff : row.coeffs)
				coeff = checkedNeg(coeff, "canonicalizing <= coefficient");
			row.rhs = checkedNeg(row.rhs, "canonicalizing <= right-hand side");
		}
		if (row.lits.empty()) unsat |= row.equals ? row.rhs != 0 : row.rhs > 0;
		else clauses.push_back(std::move(row));
	}
	if (max_variable > vars)
		throw std::invalid_argument("OPB literal ID exceeds the declared variable count");
	if (collect_features)
		mpz_import(root.incidence_wedges.get_mpz_t(), 1, 1,
				sizeof(collector.wedges), 0, 0, &collector.wedges);
}

void PBInstance::prepareRows() {
	preparedRows.clear();
	preparedRows.reserve(clauses.size());
	for (const PBconstraint& row : clauses)
		preparedRows.push_back(normalizeCoefficients(row));
}

void PBInstance::computeVarCoeffScore(double maxCoeffScore, bool alternating) {
	phase.assign(vars, -1);
	std::vector<double> peak(vars, 0);
	std::vector<double> varScoreVec(vars, 0);
	std::vector<double> alternatingScoreVec;

	for (const PBconstraint& row : preparedRows) {
		assert(row.lits.size() == row.coeffs.size());
		const double denominator = std::abs(static_cast<double>(row.rhs));
		for (size_t i = 0; i < row.lits.size(); ++i) {
			const auto v = std::abs(row.lits[i]) - 1;
			const double numerator = std::abs(static_cast<double>(row.coeffs[i]));
			const double score = std::min(1.0, denominator == 0.0 ? 1.0 : numerator / denominator);
			varScoreVec.at(v) += score;
			if (score > peak[v]) {
				peak[v] = score;
				phase[v] = row.lits[i] > 0 ? 1 : -1;
			}
		}
	}

	// Preserve the original floating-point normalization, including division by the global variable count.
	double max_varscore = 0;
	for (double& score : varScoreVec) {
		score /= static_cast<double>(vars);
		max_varscore = std::max(max_varscore, score);
	}
	if (max_varscore > 0)
		for (double& score : varScoreVec) score /= max_varscore;
	// if alternating, then we alternate the variables Highest, Lowest, Highest -1 etc.
	if (alternating) {
		std::vector<std::pair<double, rs::Var>> temp_score_variable_vector;
		for (int v=0; v < varScoreVec.size() ; v++) { // 1 indexed variables
			temp_score_variable_vector.push_back(std::make_pair(varScoreVec[v], v)); // exscore is 0 indexed
		}
		// sorting in ascending order of score, so to pop back first
		std::sort(
			temp_score_variable_vector.begin(),
			temp_score_variable_vector.end(),
			[&](const auto& a, const auto& b){
				return a.first < b.first;
			}
		);
		int start_idx = 0;
		int end_idx = temp_score_variable_vector.size() - 1;
		bool insertStart = false;
		alternatingScoreVec.clear();
		while (alternatingScoreVec.size() < temp_score_variable_vector.size()) {
			if (insertStart) {
				alternatingScoreVec.push_back(temp_score_variable_vector[start_idx].first);
				start_idx++;
			} else {
				alternatingScoreVec.push_back(temp_score_variable_vector[end_idx].first);
				end_idx--;
			}
			insertStart = !insertStart;
		}
		assert(alternatingScoreVec.size() == temp_score_variable_vector.size());
		for (int i = 0; i < alternatingScoreVec.size(); i++){
			varScoreVec[temp_score_variable_vector[i].second] = alternatingScoreVec[i];
		}
	}
	for (double& score : varScoreVec) score *= maxCoeffScore;
	varCoeffScores = std::move(varScoreVec);
}

PBconstraint PBInstance::normalizeCoefficients(const PBconstraint& origConstraint) {
	PBconstraint allPositiveConstraint;
	allPositiveConstraint.constraintId = origConstraint.constraintId;
	allPositiveConstraint.rhs = origConstraint.rhs;
	allPositiveConstraint.equals = origConstraint.equals;
	for (int i = 0; i < origConstraint.coeffs.size(); i++) {
		assert(origConstraint.coeffs[i] != 0);
		if (origConstraint.coeffs[i] < 0) {
			// if coeff -ve, then flip coeff, adjust literal and rhs
			const Int positiveCoeff = checkedNeg(
					origConstraint.coeffs[i], "normalizing negative coefficient");
			allPositiveConstraint.rhs = checkedAdd(
					allPositiveConstraint.rhs, positiveCoeff,
					"normalizing PB right-hand side");
			allPositiveConstraint.lits.push_back(-origConstraint.lits[i]);
			allPositiveConstraint.coeffs.push_back(positiveCoeff);
		} else {
			allPositiveConstraint.lits.push_back(origConstraint.lits[i]);
			allPositiveConstraint.coeffs.push_back(origConstraint.coeffs[i]);
		}
	}
	assert(allPositiveConstraint.lits.size() == origConstraint.lits.size());
	assert(allPositiveConstraint.coeffs.size() == origConstraint.coeffs.size());
	allPositiveConstraint.sortDescendingCoeff(); // sorting according to descending coeff in place
	return allPositiveConstraint;
}

void PBInstance::preprocessRows() {
	std::unordered_map<rs::Var, bool> currentInferredAssignment = this->inferredAssignment;
	std::vector<PBconstraint> updatedConstraintVector;
	std::unordered_set<Int> removalSet; // indexes of constraints that needs to be modified (i.e. variable removed)
	bool hasNextIter = true;
	bool hasInfer = true;
	bool hasAssign = true;
	bool hasProbe = true;
	// bool failedLitPerformed = false;

	while(hasNextIter) {
		hasInfer = false;
		hasAssign = false;
		hasProbe = false;
		updatedConstraintVector.clear();
		removalSet.clear();
		
		// loop through each variable
		// set it to positive
		// set it to negative
		// compare inferred literal set
		// if overlap then apply and remain change unchanged to false
		for (Int i = 0; i < this->preparedRows.size(); i++) {
			if (this->preparedRows.at(i).lits.size() == 1) {
				inferAssignment(this->preparedRows.at(i), currentInferredAssignment);
				removalSet.insert(i);
			} else if (this->preparedRows.at(i).lits.size() == 0) {
				// fully inferred
				if (this->preparedRows.at(i).equals && this->preparedRows.at(i).rhs != 0) {
					this->inferredUnsat = true;
				}
				if (!this->preparedRows.at(i).equals && this->preparedRows.at(i).rhs > 0) {
					this->inferredUnsat = true;
				}
				removalSet.insert(i);
			} else {
				// more than 1 lits
				// check if always sat (only for >= case)
				if (!this->preparedRows.at(i).equals) {
					bool clauseAlwaysTrue = checkAlwaysTrue(this->preparedRows.at(i));
					if (clauseAlwaysTrue) { removalSet.insert(i); }
				}
			}
		}
		if (!removalSet.empty()) {hasInfer = true;}
		// done inferring for current iteration, now apply to each clause
		for (Int i=0; i < this->preparedRows.size(); i++) {
			if (removalSet.find(i) != removalSet.end()) {
				continue; // going to remove, so ignore for now
			} else {
				PBconstraint updatedConstraint;
				updatedConstraint.constraintId = this->preparedRows.at(i).constraintId;
				updatedConstraint.equals = this->preparedRows.at(i).equals;
				Int updatedRhs = this->preparedRows.at(i).rhs;
				for (Int j=0; j < this->preparedRows.at(i).lits.size(); j++) {
					if ( currentInferredAssignment.find(std::abs(this->preparedRows.at(i).lits.at(j))) == currentInferredAssignment.end() ) {
						Int updatedCoeff = this->preparedRows.at(i).coeffs.at(j);
						Int updatedLit = this->preparedRows.at(i).lits.at(j);
						updatedConstraint.coeffs.push_back(updatedCoeff);
						updatedConstraint.lits.push_back(updatedLit);
					} else {
						Int currentVar = std::abs(this->preparedRows.at(i).lits.at(j));
						Int appliedValue = this->preparedRows.at(i).coeffs.at(j);
						if (currentInferredAssignment.at(currentVar) && (this->preparedRows.at(i).lits.at(j) < 0)) {
							appliedValue = 0;
						}
						if (!currentInferredAssignment.at(currentVar) && (this->preparedRows.at(i).lits.at(j) > 0)) {
							appliedValue = 0;
						}
						updatedRhs = checkedSub(
								updatedRhs, appliedValue,
								"applying inferred PB assignment");
						hasAssign = true;
					}
					updatedConstraint.rhs = updatedRhs;
				}
				updatedConstraintVector.push_back(updatedConstraint);
			}
		}
		this->preparedRows = updatedConstraintVector;

		// adding probing infer here since that does not involve immediately modifying clauses, we just add to inferred assignments and propagate next iteration
		std::unordered_set<Int> probeInferredAssignments = probeInferAssign(currentInferredAssignment, this->preparedRows);
		if (!probeInferredAssignments.empty()) {
			hasProbe = true;
			for (Int inferredLit : probeInferredAssignments) {
				addCheckInferredAssign(inferredLit, currentInferredAssignment);
			}
		}
		//
		// could potentially do failed literal test, but requires call to solver, at this stage solver is not initialized
		//
		if (!hasAssign && !hasInfer && !hasProbe) {
			hasNextIter = false;
		}
	}
	this->inferredAssignment = currentInferredAssignment;
	return;
}

void PBInstance::inferAssignment(PBconstraint &constraint, std::unordered_map<rs::Var, bool> &inferredAssignmentMap) {
	// This is called after positive-coefficient normalization.
	const Int coeff = constraint.coeffs.at(0);
	const Int rhs = constraint.rhs;
	const Int lit = constraint.lits.at(0);
	assert(coeff > 0);
	if (constraint.equals) {
		if (rhs == coeff) {
			addCheckInferredAssign(lit, inferredAssignmentMap);
		} else if (rhs == 0) {
			addCheckInferredAssign(-lit, inferredAssignmentMap);
		} else {
			this->inferredUnsat = true;
		}
	} else {
		if (rhs > coeff) {
			this->inferredUnsat = true;
		} else if (rhs > 0) {
			addCheckInferredAssign(lit, inferredAssignmentMap);
		}
	}
	return;
}

void PBInstance::addCheckInferredAssign(Int inferredLit, std::unordered_map<rs::Var, bool>&currentInferredAssignment) {
	if (currentInferredAssignment.find(std::abs(inferredLit)) != currentInferredAssignment.end()) {
		if (currentInferredAssignment[std::abs(inferredLit)] != (inferredLit > 0)) {
			this->inferredUnsat = true;
		}
	} else {
		currentInferredAssignment[std::abs(inferredLit)] = inferredLit > 0;
	}
	return;
}

bool PBInstance::checkAlwaysTrue(PBconstraint &constraint) {
	// use only on >= clauses
	assert(!constraint.equals);
	bool alwaysTrue = false;
	Int slack = constraint.rhs;
	for (int i=0; i < constraint.coeffs.size(); i++) {
		// loop through coefficients, change all to positive
		if (constraint.coeffs.at(i) < 0) {
			slack -= constraint.coeffs.at(i);
		}
	}
	if (slack <= 0) {
		alwaysTrue = true;
	}
	return alwaysTrue;
}

PBconstraint PBInstance::applyProbe(const PBconstraint &constraint, Int decLit) {
	PBconstraint probeConstraint;
	probeConstraint.equals = constraint.equals;
	std::vector<Int> probeLits;
	std::vector<Int> probeCoeffs;
	Int probeRhs = constraint.rhs;
	for (int i=0; i < constraint.lits.size(); i++) {
		if (std::abs(constraint.lits.at(i)) != std::abs(decLit)) {
			probeLits.push_back(constraint.lits.at(i));
			probeCoeffs.push_back(constraint.coeffs.at(i));
		} else {
			if (constraint.lits.at(i) == decLit) {
				probeRhs = checkedSub(
						probeRhs, constraint.coeffs.at(i),
						"applying PB probe assignment");
			}
		}
	}
	probeConstraint.rhs = probeRhs;
	probeConstraint.lits = probeLits;
	probeConstraint.coeffs = probeCoeffs;
	return probeConstraint;
}

std::pair<Int, bool> PBInstance::inferProbe(PBconstraint &constraint) {
	// should be unit clause here
	bool isSat = true;
	Int inferredLit = 0;
	if (constraint.lits.empty()) {
		isSat = constraint.equals ? constraint.rhs == 0 : constraint.rhs <= 0;
		return std::make_pair(inferredLit, isSat);
	}

	const Int coeff = constraint.coeffs.at(0);
	const Int rhs = constraint.rhs;
	const Int lit = constraint.lits.at(0);
	assert(coeff > 0);
	if (constraint.equals) {
		if (rhs == coeff) {
			inferredLit = lit;
		} else if (rhs == 0) {
			inferredLit = -lit;
		} else {
			isSat = false;
		}
	} else {
		if (rhs > coeff) {
			isSat = false;
		} else if (rhs > 0) {
			inferredLit = lit;
		}
	}
	return std::make_pair(inferredLit, isSat);
}

std::unordered_set<Int> PBInstance::probeInferAssign(std::unordered_map<rs::Var, bool> &inferredAssignmentMap, std::vector<PBconstraint> &constraintVector) {
	std::unordered_set<Int> probeInferredAssignment;
	for (Int var = 1; var <= this->vars; var++) {
		if (inferredAssignmentMap.find(var) == inferredAssignmentMap.end()) {
			for (const PBconstraint &constraint : constraintVector) {
				// only need to look at clauses with exactly 2 literals (set 1 and infer the other)
				if (constraint.lits.size() == 2) {
					// check if worth probing
					if (std::abs(constraint.lits.at(0)) == var || std::abs(constraint.lits.at(1)) == var) {
						// probe pos literal
						PBconstraint posProbeConstraint = applyProbe(constraint, var);
						std::pair<Int, bool> posProbeResult = inferProbe(posProbeConstraint);
						Int posProbeLit = posProbeResult.first;
						bool posSat = posProbeResult.second;
						// probe neg literal
						PBconstraint negProbeConstraint = applyProbe(constraint, -var);
						std::pair<Int, bool> negProbeResult = inferProbe(negProbeConstraint);
						Int negProbeLit = negProbeResult.first;
						bool negSat = negProbeResult.second;
						// infer from probe results
						if (!posSat && !negSat) {
							this->inferredUnsat = true;
						} else if (!posSat) {
							if (this->inferredAssignment.find(var) == this->inferredAssignment.end()) {
								this->inferredAssignment[var] = false;
							} else {
								if (this->inferredAssignment[var] == true) {
									this->inferredUnsat = true;
								}
							}
						} else if (!negSat) {
							if (this->inferredAssignment.find(var) == this->inferredAssignment.end()) {
								this->inferredAssignment[var] = true;
							} else {
								if (this->inferredAssignment[var] == false) {
									this->inferredUnsat = true;
								}
							}
						} else {
							// both probes sat so can infer
							if (posProbeLit != 0 && negProbeLit != 0) {
								// using 0 to mean undecidable
								if (posProbeLit == negProbeLit) {
									probeInferredAssignment.insert(posProbeLit);
								}
							}
						}
					}
				}
			}
		}
	}
	return probeInferredAssignment;
}
