#include "core/Instance.h"
#include "core/simplify.h"
#include "utils/Output.h"

#include <chrono>
#include <iostream>
#include <fstream>
#include <random>
#include <sstream>
#include <stdexcept>

void require(bool value, const char* message) {
	if (!value) throw std::logic_error(message);
}

GPMC::PBInstance load(const std::string& text) {
	GPMC::PBInstance input;
	std::istringstream stream(text);
	input.load(stream);
	return input;
}

GPMC::RootStats check(const std::string& text, std::uint64_t n, std::uint64_t rows,
		const mpq_class& score, std::uint64_t k) {
	auto input = load(text);
	GPMC::RootK result;
	result.compute(input.root);
	const auto& stats = input.root;
	require(result.state == GPMC::RootK::State::COMPLETE && stats.active_vars == n &&
			stats.rows == rows && result.k == k, "root threshold differs");
	const mpz_class pairs = mpz_class(rows) * (mpz_class(rows) - 1) / 2;
	const mpz_class unions = (mpz_class(rows) - 1) * stats.nnz - stats.incidence_wedges;
	mpq_class reference = 0;
	if (unions > 0) {
		reference = mpq_class(pairs * stats.incidence_wedges, (pairs + 1) * unions);
		reference.canonicalize();
	}
	require(reference == score, "wrong pooled score");
	return stats;
}

// Batch precomputed (n, m, s, W) tuples so clock resolution and OPB I/O
// do not dominate the cost of one production RootK object per input.
static void benchmark() {
	std::vector<GPMC::RootStats> inputs;
	GPMC::RootStats row;
	while (std::cin >> row.active_vars >> row.rows >> row.nnz >> row.incidence_wedges)
		inputs.push_back(row);
	require(std::cin.eof() && !inputs.empty(), "expected n m s W on stdin");
	using Clock = std::chrono::steady_clock;
	constexpr int repeats = 60;
	for (int sample = 0; sample < 9; ++sample) {
		std::uint64_t checksum = 0;
		const auto start = Clock::now();
		for (int i = 0; i < repeats; ++i)
			for (const auto& root : inputs) {
				GPMC::RootK result;
				result.compute(root);
				checksum += result.k;
			}
		const double ns = std::chrono::duration<double, std::nano>(Clock::now() - start).count();
		std::cout << ns / (repeats * inputs.size()) << " ns/input, checksum=" << checksum << '\n';
	}
}

int main(int argc, char** argv) {
	try {
		if (argc == 2 && std::string(argv[1]) == "--bench") {
			benchmark();
			return 0;
		}
		if (argc > 1) {
			GPMC::diagnosticOutput = true;
			for (int i = 1; i < argc; ++i) {
				std::ifstream source(argv[i]);
				if (!source) throw std::invalid_argument("cannot open root K input");
				GPMC::PBInstance input;
				input.load(source);
				GPMC::RootK result;
				result.compute(input.root);
				std::cout << "c o Root K input = " << argv[i] << '\n';
				input.root.print();
				result.print(input.root);
			}
			return 0;
		}
		const std::string hand = "* #variable= 4 #constraint= 3\n"
				"+1 x1 +1 x2 >= 1 ;\n+1 x2 +1 x3 >= 1 ;\n+1 x2 +1 x4 >= 1 ;\n";
		const auto complete = check(hand, 4, 3, mpq_class(1, 4), 3);
		require(complete.incidence_wedges == 3 && complete.nnz == 6, "wrong pooled overlap statistics");
		const auto weighted = check("* #variable= 4 #constraint= 3\n"
				"+1 x1 +1 x2 +1 x3 >= 1 ;\n+1 x2 +1 x3 >= 1 ;\n"
				"+1 x3 +1 x4 >= 1 ;\n", 4, 3, mpq_class(3, 10), 3);
		require(weighted.incidence_wedges == 4 && weighted.nnz == 7, "intersection and union totals differ");
		check("* #variable= 3 #constraint= 2\n"
				"+1 x1 +1 x2 +1 x3 >= 1 ;\n+1 ~x1 +1 x2 +1 ~x3 <= 2 ;\n",
				3, 2, mpq_class(1, 2), 2);
		check("* #variable= 4 #constraint= 2\n"
				"+1 x1 +1 x2 >= 1 ;\n+1 x3 +1 x4 >= 1 ;\n", 4, 2, 0, 4);
		check("* #variable= 9 #constraint= 99\n0 x9 >= 0 ;\n"
				"+1 x1 +1 x2 = 1 ;\n+2 x1 +2 x2 <= 3 ;\n"
				"+1 x3 +1 ~x3 >= 1 ;\n>= 0 ;\n= 0 ;\n", 2, 6, mpq_class(5, 48), 2);
		check("* #variable= 8 #constraint= 0\n", 0, 0, 0, 0);
		check("* #variable= 7 #constraint= 1\n0 x7 >= 0 ;\n", 0, 1, 0, 0);
		check("* #variable= 1 #constraint= 4\n+1 x1 >= 0 ;\n+1 x1 >= 0 ;\n"
				"+1 x1 >= 0 ;\n+1 x1 >= 0 ;\n", 1, 4, mpq_class(6, 7), 1);
		check("* #variable= 2 #constraint= 2\n"
				"+9223372036854775807 x1 +9223372036854775807 x1 "
				"-9223372036854775807 x1 -9223372036854775807 x1 +1 x2 >= 1 ;\n"
				"+1 x2 >= 1 ;\n", 1, 2, mpq_class(1, 2), 1);
		// Intersection=2, union=4: the pooled rational must be canonicalized.
		check("* #variable= 4 #constraint= 2\n+1 x1 +1 x2 +1 x3 >= 1 ;\n"
				"+1 x2 +1 x3 +1 x4 >= 1 ;\n", 4, 2, mpq_class(1, 4), 3);
		{
			auto input = load(hand);
			GPMC::RootK result;
			result.compute(input.root);
			bool refused = false;
			try { result.compute(input.root); }
			catch (const std::logic_error&) { refused = true; }
			require(refused, "root K silently recomputed");
			GPMC::RootK interrupted;
			bool stopped = false;
			rs::asynch_interrupt = true;
			try { interrupted.compute(input.root); }
			catch (const rs::AsynchronousInterrupt&) { stopped = true; }
			rs::asynch_interrupt = false;
			require(stopped && interrupted.state != GPMC::RootK::State::COMPLETE,
					"global interruption published an incomplete K");
		}
		{
			std::ostringstream formula;
			formula << "* #variable= 2 #constraint= 70000\n";
			for (int i = 0; i < 70000; ++i) formula << "+1 x1 +1 x2 >= 1 ;\n";
			const auto stats = check(formula.str(), 2, 70000, mpq_class("2449965000/2449965001"), 1);
			require(stats.incidence_wedges == mpz_class("4899930000"), "high-degree input overflowed");
		}
		{
			std::ostringstream formula;
			formula << "* #variable= 0 #constraint= 70000\n";
			for (int i = 0; i < 70000; ++i) formula << ">= 0 ;\n";
			const auto result = check(formula.str(), 0, 70000, 0, 0);
			require(result.incidence_wedges == 0 && result.nnz == 0,
					"empty rows caused overflow or nonzero support");
		}
		{
			GPMC::RootStats stats;
			stats.active_vars = 1;
			stats.rows = stats.nnz = UINT64_MAX;
			stats.incidence_wedges = mpz_class("170141183460469231704017187605319778305");
			GPMC::RootK result;
			result.compute(stats);
			require(result.k == 1, "wide pooled arithmetic overflowed");
		}
		{
			// Cross the native/GMP boundary with realizable degree sequences.
			std::mt19937_64 rng(3459);
			for (std::uint64_t m : {2u, 17u, 1048576u, 1048577u, UINT32_MAX}) {
				for (int trial = 0; trial < 100; ++trial) {
					GPMC::RootStats stats;
					stats.rows = m;
					stats.active_vars = 1 + rng() % 100;
					for (std::uint64_t i = 0; i < stats.active_vars; ++i) {
						const auto degree = 1 + rng() % m;
						stats.nnz += degree;
						stats.incidence_wedges += mpz_class(degree) * (degree - 1) / 2;
					}
					const mpz_class pairs = mpz_class(m) * (m - 1) / 2;
					const mpz_class unions = mpz_class(m - 1) * stats.nnz - stats.incidence_wedges;
					mpq_class score(stats.incidence_wedges, unions);
					score.canonicalize();
					score *= mpq_class(pairs, pairs + 1);
					const mpq_class value = stats.active_vars * (1 - score) + mpq_class(1, 2);
					const mpz_class expected = value.get_num() / value.get_den();
					GPMC::RootK result;
					result.compute(stats);
					require(result.k == std::max(1ul, expected.get_ui()), "wide K differs from GMP oracle");
				}
			}
		}
		for (int w : {-1, 0, 2}) {
			GPMC::RootStats stats;
			stats.active_vars = stats.rows = 2;
			stats.nnz = 3; // the degrees must be 1 and 2, so only W=1 is possible
			stats.incidence_wedges = w;
			GPMC::RootK result;
			bool rejected = false;
			try { result.compute(stats); }
			catch (const std::logic_error&) { rejected = true; }
			require(rejected && result.state == GPMC::RootK::State::OFF, "invalid W was accepted");
		}
		{
			GPMC::RootStats stats;
			stats.active_vars = 95;
			stats.rows = 2;
			stats.nnz = 140;
			stats.incidence_wedges = 45;
			GPMC::RootK result;
			result.compute(stats);
			require(result.k == 73,
					"Knapsack 993 exact half-up boundary must round 72.5 to 73");
		}
		std::cout << "Pooled root Jaccard/K, exact rounding, wide arithmetic and interruption passed\n";
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
	return 0;
}
