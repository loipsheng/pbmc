#include "core/Instance.h"

#include <cmath>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>

void require(bool condition, const char* message) {
	if (!condition) throw std::logic_error(message);
}

int main() {
	try {
		{
			GPMC::PBInstance input;
			std::istringstream formula("* #variable= 7 #constraint= 99\n"
					"+2 x1 +3 ~x1 +1 x2 = 2 ;\n"
					"+1 x2 +1 ~x2 >= 1 ;\n"
					"0 x7 +2 x3 -2 x3 <= 0 ;\n");
			input.load(formula);
			const auto original = input.root;
			require(original.declared_vars == 7 && original.declared_rows == 99 &&
					original.vars == 4 && original.active_vars == 2 && original.rows == 3 &&
					original.equalities == 1 && original.terms == 8 && original.nnz == 2 &&
					original.empty_rows == 2 && original.max_support == 2 &&
					original.max_degree == 1 && original.peak_entries == 6,
					"original source statistics are not exact");
			require(std::abs(original.density() - 1.0 / 6) < 1e-12 &&
					original.meanDegree() == 0.5, "wrong feature denominator");
			require(input.clauses.size() == 3 && input.clauses[0].coeffs[1] == 3 &&
					input.clauses[0].lits[1] == -1 && input.clauses[2].coeffs[0] == -2,
					"feature collection changed original parser output");
			input.prepareRows();
			input.preprocessRows();
			require(input.root.rows == 3 && input.root.nnz == 2 &&
					input.root.equalities == 1 && input.root.seconds == original.seconds,
					"preprocessing rewrote the root snapshot");
		}
		{
			GPMC::PBInstance input;
			std::istringstream formula("* #variable= 2 #constraint= 1\n"
					"+9223372036854775807 x1 +9223372036854775807 x1 "
					"-9223372036854775807 x1 -9223372036854775807 x1 +1 x2 >= 1 ;\n");
			input.load(formula);
			require(input.root.vars == 2 && input.root.active_vars == 1 &&
					input.root.terms == 5 && input.root.nnz == 1,
					"affine cancellation overflowed machine integers");
		}
		{
			GPMC::PBInstance input;
			std::istringstream formula("* #variable= 0 #constraint= 3\n"
					">= 0 ;\n<= -1 ;\n= 0 ;\n");
			input.load(formula);
			require(input.unsat && input.root.rows == 3 && input.root.empty_rows == 3 &&
					input.root.equalities == 1 && input.root.vars == 0 &&
					input.root.nnz == 0 && input.root.density() == 0 &&
					input.root.meanDegree() == 0, "constant/empty rows were lost");
		}
		{
			GPMC::PBInstance input;
			std::istringstream formula("* #variable= 2 #constraint= 1\n"
					"+1 x1 +1 ~x3 >= 1 ;\n");
			bool rejected = false;
			try {
				input.load(formula);
			} catch (const std::invalid_argument&) {
				rejected = true;
			}
			require(rejected, "OPB literal outside the declared range was accepted");
		}
		{
			GPMC::PBInstance input;
			std::ostringstream text;
			text << "* #variable= 5 #constraint= 45000\n";
			for (int row = 0; row < 45000; ++row)
				text << "+1 x1 +1 x2 +1 x3 +1 x4 +1 x5 >= 2 ;\n";
			std::istringstream formula(text.str());
			input.load(formula);
			require(input.root.rows == 45000 && input.root.nnz == 225000 &&
					input.root.max_degree == 45000 && input.root.max_support == 5 &&
					input.root.peak_entries == 10 && input.root.density() == 1,
					"large-m statistics or temporary memory grew incorrectly");
			std::cout << "root metadata bytes=" << sizeof(GPMC::RootStats)
					<< ", temporary entries=" << input.root.peak_entries
					<< ", collection seconds=" << input.root.seconds << '\n';
		}
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
	return 0;
}
