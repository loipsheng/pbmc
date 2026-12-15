/*
Copyright (c) 2025 Grabtaxi Holdings Pte Ltd (GRAB), All rights reserved.

Use of this source code is governed by an MIT-style license that can be found in the LICENSE file
*/

#include "core/Instance.h"

#include "mtl/Sort.h"

#include <iostream>
#include <fstream>
#include <vector>
#include <algorithm>
#include <limits>
#include <chrono>
#include <cinttypes>
#include <cctype>

using namespace Glucose;
using namespace GPMC;
using namespace std;

static void Tokens(string buf, vector<string>& ret) {
	ret.push_back("");
	for (char c : buf) {
		if (std::isspace(static_cast<unsigned char>(c))) {
			if (!ret.back().empty()) {
				ret.push_back("");
			}
		} else {
			ret.back() += c;
		}
	}
	if (ret.back().empty()) ret.pop_back();
}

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
	printf("c o Root empty supports    = %"PRIu64"\n", empty_rows);
	printf("c o Root max support       = %"PRIu64"\n", max_support);
	printf("c o Root max degree        = %"PRIu64"\n", max_degree);
	printf("c o Root mean degree       = %.6f\n", meanDegree());
	printf("c o Root density           = %.6f\n", density());
	printf("c o Root feature seconds   = %.6f\n", seconds);
	printf("c o Root feature bytes     = %zu\n", sizeof(RootStats));
	printf("c o Root feature entries   = %"PRIu64"\n", peak_entries);
}

void RootStats::add(const PBconstraint& row,
		std::unordered_map<Int, std::uint64_t>& degrees) {
	const auto start = std::chrono::steady_clock::now();
	std::unordered_map<Int, mpz_class> net;
	for (size_t i = 0; i < row.lits.size(); ++i) {
		const Int literal = row.lits[i];
		const Int variable = std::abs(literal);
		degrees.emplace(variable, 0);
		// a*~x = a-a*x: polarity changes the affine coefficient, not support.
		if (literal > 0) net[variable] += row.coeffs[i];
		else net[variable] -= row.coeffs[i];
	}
	std::uint64_t support = 0;
	for (const auto& term : net) {
		if (term.second == 0) continue;
		++support;
		auto& degree = degrees.at(term.first);
		if (degree++ == 0) ++active_vars;
		max_degree = std::max(max_degree, degree);
	}
	vars = degrees.size();
	++rows;
	equalities += row.equals;
	terms += row.lits.size();
	nnz += support;
	empty_rows += support == 0;
	max_support = std::max(max_support, support);
	peak_entries = std::max(peak_entries,
			static_cast<std::uint64_t>(degrees.size() + net.size()));
	seconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

void PBInstance::load(istream& in) {

	std::string buf;
	vector<std::string> tokens;
	Int max_variable = 0;
	SourceRowID source_row = 0;
	root = {};
	std::unordered_map<Int, std::uint64_t> root_degrees;

	while (getline(in, buf)) {
		if (buf.empty()) continue;
		tokens.clear();
		Tokens(buf, tokens);


		if(tokens.size() == 0) {
			continue;
		} else if (tokens[0] == "*") {
			if (tokens.size() <= 2) continue;
			if (tokens[1] == "#variable=") {
				if (tokens.size() < 5 || tokens[3] != "#constraint=")
					throw std::invalid_argument("malformed OPB header");
				vars = stoi(tokens[2]);
				root.declared_vars = vars;
				root.declared_rows = stoi(tokens[4]);
				if (vars < 0 || root.declared_rows < 0)
					throw std::invalid_argument("negative OPB variable or constraint count");
			}
		} else { // Read clause/constraint
			bool prevIsCoeff = false;
			bool upperBound = false;
			std::string currentToken;
			PBconstraint currentConstraint;

			bool isEndTokenSpaced = false;
			if (tokens.back() == ";") {
				isEndTokenSpaced = true;
				tokens.pop_back(); // removing ";" at end of token vector
			}
			int numTokens = tokens.size();
			int comparatorCount = 0;
			for (const std::string& token : tokens)
				if (token == ">=" || token == "<=" || token == "=") comparatorCount++;
			if (numTokens < 2 || comparatorCount != 1 ||
					(tokens[numTokens - 2] != ">=" && tokens[numTokens - 2] != "<=" &&
					 tokens[numTokens - 2] != "="))
				throw std::invalid_argument("malformed PB row: expected one comparator and a right-hand side");
			for (int i = 0; i < numTokens; i++) {
				currentToken = tokens.at(i);
				if (i == numTokens - 1 ) {
					// last token
					// removing line end ';' and parsing as Int (int64) only if ";" is not spaced
					if (isEndTokenSpaced) {
						currentConstraint.rhs = std::stol(currentToken);
					} else {
						currentConstraint.rhs = std::stol(currentToken.substr(0, currentToken.size() - 1));
					}
				} else if (i == numTokens - 2) {
					// Internally every non-equality row is represented as >=.
					if (tokens.at(i) == "=") {
						currentConstraint.equals = true;
					} else if (tokens.at(i) == ">=") {
						currentConstraint.equals = false;
					} else if (tokens.at(i) == "<=") {
						currentConstraint.equals = false;
						upperBound = true;
					} else {
						throw std::invalid_argument(
								"unsupported PB comparator: " + tokens.at(i));
					}
				} else {
					const bool negated = currentToken.rfind("~x", 0) == 0;
					if (currentToken.front() == 'x' || negated) {
						const std::string id = currentToken.substr(negated ? 2 : 1);
						std::size_t parsed = 0;
						const Int variable = std::stol(id, &parsed);
						if (parsed != id.size() || variable < 1 || variable > std::numeric_limits<int>::max())
							throw std::invalid_argument("invalid OPB literal: " + currentToken);
						max_variable = std::max(max_variable, variable);
						if (!prevIsCoeff) currentConstraint.coeffs.push_back(1);
						currentConstraint.lits.push_back(negated ? -variable : variable);
						prevIsCoeff = false;
					} else {
						// coefficient
						currentConstraint.coeffs.push_back(std::stol(currentToken));
						prevIsCoeff = true;
					}
				}
			}
			if (currentConstraint.lits.size() != currentConstraint.coeffs.size())
				throw std::invalid_argument("malformed PB row: coefficient without literal");
			root.add(currentConstraint, root_degrees);

			// Zero terms are semantically irrelevant and cannot enter the positive
			// coefficient normalizer (which deliberately requires nonzero terms).
			PBconstraint withoutZeros;
			withoutZeros.rhs = currentConstraint.rhs;
			withoutZeros.equals = currentConstraint.equals;
			for (size_t i = 0; i < currentConstraint.coeffs.size(); ++i) {
				if (currentConstraint.coeffs[i] == 0) continue;
				withoutZeros.coeffs.push_back(currentConstraint.coeffs[i]);
				withoutZeros.lits.push_back(currentConstraint.lits[i]);
			}
			currentConstraint = std::move(withoutZeros);

			if (upperBound) {
				for (Int& coeff : currentConstraint.coeffs)
					coeff = checkedNeg(coeff, "canonicalizing <= coefficient");
				currentConstraint.rhs = checkedNeg(
						currentConstraint.rhs, "canonicalizing <= right-hand side");
			}
			currentConstraint.constraintId = ++source_row;
			addClause(currentConstraint);
		}
	}
	if (max_variable > vars)
		throw std::invalid_argument("OPB literal ID exceeds the declared variable count");
}

void PBInstance::addClause(const PBconstraint& parsedConstraint) {
	// consider doing more checks here?
	if (parsedConstraint.lits.size() == 0) {
		const bool satisfied = parsedConstraint.equals
				? parsedConstraint.rhs == 0
				: parsedConstraint.rhs <= 0;
		if (!satisfied) unsat = true;
		return;
	}
	// do we want to do something with unit constraints?
	// do not really need to sort the parsedConstraint since this is temporary and will get sorted in constraint allocator later on
	clauses.push_back(parsedConstraint);
}

void PBInstance::importVarScore(std::istream& in) {
	score.assign(vars, 0);
	std::string line;
	std::vector<std::string> tokens;
	while (std::getline(in, line)) {
		tokens.clear();
		Tokens(line, tokens);
		if (tokens.empty()) continue;
		if (tokens.size() != 2)
			throw std::invalid_argument("invalid variable score line");
		const int id = std::stoi(tokens[0]);
		if (id < 1 || id > vars)
			throw std::invalid_argument("variable score ID outside the OPB variable range");
		score[id - 1] = std::stod(tokens[1]);
	}
}

void PBInstance::prepareRows() {
	preparedRows.clear();
	preparedRows.reserve(clauses.size());
	for (const PBconstraint& row : clauses)
		preparedRows.push_back(normalizeCoefficients(row));
}

void PBInstance::computeVarCoeffScore(double maxCoeffScore, bool alternating) {
	// Called after preparing and preprocessing the rows.

	varCoeffScores.clear();
	phase.clear(); // also going to set phase here
	phase.resize(vars, -1);
	std::vector<std::vector<Int>> varCoeffScorePhase(vars);
	
	std::vector<double> varScoreVec(vars, 0);
	// varCoeffScores.resize(vars, 0);
	// create vector of vector to store coeff score for each var per constraint
	std::vector<std::vector<double>> varCoeffScoreVec(vars);
	std::vector<double> alternatingScoreVec;

	for (PBconstraint& C : preparedRows) {
		assert(C.lits.size() == C.coeffs.size());
		for (int i = 0; i < C.lits.size(); i++) {
			const double numerator = std::abs(static_cast<double>(C.coeffs[i]));
			const double denominator = std::abs(static_cast<double>(C.rhs));
			double cvarScore = denominator == 0.0
					? 1.0 : numerator / denominator;
			cvarScore = std::min(1.0, cvarScore); // ceil at 1.0
			// varCoeffScoreVec[std::abs(C.lits[i])].push_back(cvarScore);
			varCoeffScoreVec.at(std::abs(C.lits[i]) -1).push_back(cvarScore); //offset by 1 for variable 0
			varCoeffScorePhase.at(std::abs(C.lits[i]) -1).push_back(C.lits[i]);
		}
	}

	// take avg of each internal vector and multiply by scaling factor and round
	double sum;
	double avg;
	double max; // deciding between avg and max to use
	double current_score;
	double max_varscore = 0;
	for (int i = 0; i < vars; i++ ) {
		sum = 0;
		avg = 0;
		max = 0;
		current_score = 0;
		for (int j=0; j < varCoeffScoreVec[i].size(); j++){
			double element = varCoeffScoreVec[i][j];
			sum += element;
			if (element > max) {
				max = element;
				if (varCoeffScorePhase[i][j] > 0) {
					phase[i] = 1;
				} else {
					phase[i] = -1;
				}
			}
		}
		// for (double element : varCoeffScoreVec[i]) {
		// 	sum += element;
		// 	if (element > max) {
		// 		max = element;
		// 	}
		// }
		if (!varCoeffScoreVec.empty()) {
			avg = sum / (double) varCoeffScoreVec.size();
		}
		// decide if score should be avg or max
		current_score = avg;
		// current_score = max;
		// varCoeffScores[i] = (int) std::round(avg * maxCoeffScore);
		varScoreVec[i] = current_score;
		if (current_score > max_varscore) {
			max_varscore = current_score;
		}
	}
	// normalize variable scores
	if (max_varscore > 0) {
		for (int i = 0; i < varScoreVec.size(); i++) {
			varScoreVec[i] = varScoreVec[i] / max_varscore;
		}
	}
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
	// store in map
	for (int i = 0; i < vars; i++) {
		// varCoeffScores[i] = (int) std::round(varScoreVec[i] * maxCoeffScore);
		varCoeffScores[i] = varScoreVec[i] * maxCoeffScore;
	}	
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
