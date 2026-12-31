#ifndef CONFIG_H_
#define CONFIG_H_

#include <cstdint>
#include <string>
#include <unordered_set>
#include <float.h>
#include "utils/Options.h"
#include "core/heuristic.h"

namespace GPMC {

using namespace Glucose;


// Stable ablation IDs. BRS is a fixed prerequisite.
enum class SimpRule : std::uint8_t {
	BICP = 1,
	SBLP = 2,
	CSGCD = 3,
	CARD = 4,
	SC = 5,
	SCLP = 6,
	RPR = 7,
	RSR = 8,
	RUP = 9,
	RIRLP = 10
};

struct ConfigCounter {
	double coef_tdscore = heuristicScoreScale;
	bool backjump;
	bool simplify_learning = true;
	bool adaptive_k = true;
	// Both root preprocessing and recursive components use the same fast paths.
	bool indexed_redundancy = true;
	double bj_threshold;
	std::unordered_set<SimpRule> ablation;
	bool disabled(SimpRule rule) const { return ablation.count(rule) != 0; }
	bool needsRootK() const {
		if (!adaptive_k) return false;
		return !disabled(SimpRule::SBLP) ||
				(!disabled(SimpRule::SC) && !disabled(SimpRule::SCLP));
	}
	std::string td_outfile;
	bool doTD;
	// VCIS is an addition to the original TD heuristic, never a standalone mode.
	bool useVCIS = true;
	DynamicVCISMode dynamicVCIS = DynamicVCISMode::Off;
	bool useCoeffPhase = true;
	bool alwTD;
};

inline constexpr int defaultCacheMaxCells = 512;
inline constexpr int defaultCacheMaxAgeInserts = 102400;

struct ConfigComponentManager {
	DynamicVCISMode dynamicVCIS = DynamicVCISMode::Off;
	BranchHeuristic heuristic = BranchHeuristic::VCIS;
	std::uint32_t heuristicSeed = 1;
	int varSelectionHueristics;
	// Like EDPLLSim: zero disables caching; positive limits admit N*M <= limit.
	uint64_t cacheMaxCells = defaultCacheMaxCells;
	uint64_t cacheMaxAgeInserts = defaultCacheMaxAgeInserts;
};

std::string simplificationNames(const ConfigCounter& config, bool enabled);

struct ConfigTreeDecomposition {
	double varlim;		// Limit on #Vars
	double denselim;		// Limit on density of graph
	double ratiolim;		// Limit on ratio (edges/vars) of graph
	double twvarlim;		// Limit on tw/vars
	double timelim;		// Time Limit
};

class Configuration {
public:
	ConfigCounter cntr;
	ConfigComponentManager cm;
	ConfigTreeDecomposition td;

	Configuration();
	~Configuration() { }
};
}
#endif /* CONFIG_H_ */
