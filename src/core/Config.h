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

enum Mode { MC, WMC, PMC, WPMC };

enum class CacheMode : std::uint8_t {
	LEGACY,
	BYPASS,
	RESIDUAL
};

enum class SimpRule : std::uint8_t {
	BRS = 1,
	BICP = 2,
	CS = 3,
	SC = 4,
	GCD = 5,
	CARD = 6,
	RPR = 7,
	RSR = 8,
	RUP = 9,
	SBLP = 10,
	SCLP = 11,
	RIRLP = 12
};

struct ConfigCounter {
	int verbosity = 1; // 0=result only, 1=human summary, 2=legacy detailed log
	Mode mode;
	bool ddnnf;
	int precision;
	double coef_tdscore;
	bool backjump;
	double bj_threshold;
	std::unordered_set<SimpRule> ablation;
	bool disabled(SimpRule rule) const { return ablation.count(rule) != 0; }
	bool simplify() const {
		return mode == MC && !ddnnf && ablation.size() < static_cast<std::size_t>(SimpRule::RIRLP);
	}
	bool natw;
	std::string pp_outfile;
	std::string td_outfile;
	std::string nnf_outfile;
	bool doPreprocss;
	bool doTD;
	// VCIS is an addition to the original TD heuristic, never a standalone mode.
	bool useVCIS = true;
	DynamicVCISMode dynamicVCIS = DynamicVCISMode::Off;
	bool useCoeffPhase = true;
	bool alwTD;
	bool watchCand;
	std::string vs_infile;
	bool keepVarMap;
};

struct ConfigComponentManager {
	DynamicVCISMode dynamicVCIS = DynamicVCISMode::Off;
	std::size_t vcisPoolSize = 16;
	double vcisScale = 100;
	BranchHeuristic heuristic = BranchHeuristic::Legacy;
	std::uint32_t heuristicSeed = 1;
	bool heuristicFallbackDom = false;
	bool weighted;
	bool ddnnf;
	int varSelectionHueristics;
	int cachesize;
	CacheMode cacheMode;
	bool cacheKeySingleSort = true;
	bool cacheKeyProfile = false;
};

std::string disabledSimplificationNames(const ConfigCounter& config);

struct ConfigPreprocessor {
	int varlimit;
	double timelim;
	double reps;
	int verb;

	// EE
	bool ee;
	int ee_varlim;

	// VE/DefVE
	bool ve;
	int ve_reps;
	int dve_reps;
	bool ve_more;
	double dve_timelimit;

	// CS
	bool cs;
};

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
	ConfigPreprocessor pp;
	ConfigTreeDecomposition td;

	Configuration();
	~Configuration() { }
};
}
#endif /* CONFIG_H_ */
