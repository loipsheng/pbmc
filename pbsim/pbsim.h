#pragma once

#include <iosfwd>
#include "core/pbconstraint.h"

namespace PBSim {

enum class Status { Simplified, Unchanged, Unsat, DirectCount };

struct Result {
	Status status;
	mpz_class count = 0;
	int variables = 0;
	std::vector<PBconstraint> rows{};
};

// Unchanged means the caller should copy the original file verbatim.
Result preprocess(std::istream& input);

} // namespace PBSim
