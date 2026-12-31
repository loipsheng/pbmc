/*
Copyright (c) 2025 Grabtaxi Holdings Pte Ltd (GRAB), All rights reserved.

Use of this source code is governed by an MIT-style license that can be found in the LICENSE file
*/

#include "core/Instance.h"

#include "utils/Output.h"

#include <iostream>
#include <unordered_map>
#include <sstream>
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

std::optional<mpz_class> GPMC::readKnownCount(std::istream& in) {
	in >> std::ws;
	if (in.peek() != '#') return std::nullopt;
	std::string line, marker, name, value, extra;
	std::getline(in, line);
	std::istringstream comment(line);
	if (!(comment >> marker >> name >> value) || marker != "#" || name != "known_count" ||
			value.find_first_not_of("0123456789") != std::string::npos || (comment >> extra) ||
			(in >> extra) || !in.eof())
		throw std::invalid_argument("expected a standalone # known_count <nonnegative integer>");
	return mpz_class(value, 10);
}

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
	if (collect_features) {
		root.kc = root.rows ? root.nnz / root.rows : 0;
		mpz_import(root.incidence_wedges.get_mpz_t(), 1, 1,
				sizeof(collector.wedges), 0, 0, &collector.wedges);
	}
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
