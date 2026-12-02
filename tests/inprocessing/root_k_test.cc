#include "core/Instance.h"
#include "core/simplify.h"

#include <iostream>
#include <fstream>
#include <sstream>
#include <stdexcept>

void require(bool value, const char* message) {
	if (!value) throw std::logic_error(message);
}

GPMC::PBInstance<mpz_class> load(const std::string& text) {
	GPMC::PBInstance<mpz_class> input;
	std::istringstream stream(text);
	input.load(stream, false, false, false);
	return input;
}

GPMC::RootK check(const std::string& text, std::uint64_t n, std::uint64_t rows,
		const mpq_class& score, std::uint64_t k) {
	auto input = load(text);
	GPMC::RootK result;
	result.compute(input.root, input.clauses);
	require(result.state == GPMC::RootK::State::COMPLETE && result.n == n &&
			result.rows == rows && result.jreg == score && result.k == k,
			"root score or exact half-up threshold differs");
	require(result.pairs == mpz_class(rows) * (mpz_class(rows) - 1) / 2,
			"wrong all-row pair denominator");
	return result;
}

int main(int argc, char** argv) {
	try {
		if (argc > 1) {
			for (int i = 1; i < argc; ++i) {
				std::ifstream source(argv[i]);
				if (!source) throw std::invalid_argument("cannot open root K input");
				GPMC::PBInstance<mpz_class> input;
				input.load(source, false, false, false);
				GPMC::RootK result;
				result.compute(input.root, input.clauses);
				std::cout << "c o Root K input = " << argv[i] << '\n';
				input.root.print();
				result.print();
			}
			return 0;
		}
		const std::string hand = "* #variable= 4 #constraint= 3\n"
				"+1 x1 +1 x2 >= 1 ;\n+1 x2 +1 x3 >= 1 ;\n+1 x2 +1 x4 >= 1 ;\n";
		const auto complete = check(hand, 4, 3, mpq_class(1, 4), 3);
		require(complete.overlaps == 3, "one row pair was double counted");
		check("* #variable= 3 #constraint= 2\n"
				"+1 x1 +1 x2 +1 x3 >= 1 ;\n+1 ~x1 +1 x2 +1 ~x3 <= 2 ;\n",
				3, 2, mpq_class(1, 2), 2);
		check("* #variable= 4 #constraint= 2\n"
				"+1 x1 +1 x2 >= 1 ;\n+1 x3 +1 x4 >= 1 ;\n", 4, 2, 0, 4);
		check("* #variable= 9 #constraint= 99\n0 x9 >= 0 ;\n"
				"+1 x1 +1 x2 = 1 ;\n+2 x1 +2 x2 <= 3 ;\n"
				"+1 x3 +1 ~x3 >= 1 ;\n>= 0 ;\n= 0 ;\n", 4, 6, mpq_class(1, 16), 4);
		check("* #variable= 8 #constraint= 0\n", 0, 0, 0, 0);
		check("* #variable= 7 #constraint= 1\n0 x7 >= 0 ;\n", 1, 1, 0, 1);
		check("* #variable= 1 #constraint= 4\n+1 x1 >= 0 ;\n+1 x1 >= 0 ;\n"
				"+1 x1 >= 0 ;\n+1 x1 >= 0 ;\n", 1, 4, mpq_class(6, 7), 1);
		check("* #variable= 2 #constraint= 2\n"
				"+9223372036854775807 x1 +9223372036854775807 x1 "
				"-9223372036854775807 x1 -9223372036854775807 x1 +1 x2 >= 1 ;\n"
				"+1 x2 >= 1 ;\n", 2, 2, mpq_class(1, 2), 1);
		// Intersection=2, union=4: the individual rational must be canonicalized.
		check("* #variable= 4 #constraint= 2\n+1 x1 +1 x2 +1 x3 >= 1 ;\n"
				"+1 x2 +1 x3 +1 x4 >= 1 ;\n", 4, 2, mpq_class(1, 4), 3);
		{
			auto input = load(hand);
			GPMC::RootK work, entries, bits;
			work.compute(input.root, input.clauses, complete.work - 1);
			entries.compute(input.root, input.clauses, 200000, complete.peak_entries - 1);
			bits.compute(input.root, input.clauses, 200000, 200000, 1);
			for (const auto* result : {&work, &entries, &bits})
				require(result->state == GPMC::RootK::State::BUDGET &&
						result->jreg == 0 && result->k == 0,
						"partial sum was published as a complete K");
			require(work.work == complete.work - 1 && work.overlaps > 0 &&
					entries.peak_entries <= complete.peak_entries - 1 && bits.overlaps == 1,
					"mid-computation resource limits did not stop safely");
			bool refused = false;
			try { work.compute(input.root, input.clauses); }
			catch (const std::logic_error&) { refused = true; }
			require(refused, "budget failure silently recomputed K");
		}
		{
			std::ostringstream formula;
			formula << "* #variable= 2 #constraint= 1000\n";
			for (int i = 0; i < 1000; ++i) formula << "+1 x1 +1 x2 >= 1 ;\n";
			auto input = load(formula.str());
			GPMC::RootK result;
			result.compute(input.root, input.clauses);
			require(result.state == GPMC::RootK::State::BUDGET && result.pairs == 499500 &&
					result.work == 0 && result.peak_entries == 0,
					"high-degree quadratic work was not rejected before allocation");
		}
		{
			std::ostringstream formula;
			formula << "* #variable= 0 #constraint= 70000\n";
			for (int i = 0; i < 70000; ++i) formula << ">= 0 ;\n";
			const auto result = check(formula.str(), 0, 70000, 0, 0);
			require(result.pairs == mpz_class("2449965000") && result.work == 0,
					"empty rows caused overflow or unnecessary pair enumeration");
		}
		{
			GPMC::RootStats stats;
			stats.rows = UINT64_MAX;
			GPMC::RootK result;
			result.compute(stats, {});
			require(result.pairs == mpz_class("170141183460469231704017187605319778305"),
					"pair-count arithmetic overflowed uint64");
		}
		std::cout << "Exact root Jaccard/K, sparse pairs and resource limits passed\n";
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
	return 0;
}
