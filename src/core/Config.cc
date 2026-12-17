/*
Copyright (c) 2025 Grabtaxi Holdings Pte Ltd (GRAB), All rights reserved.

Use of this source code is governed by an MIT-style license that can be found in the LICENSE file
*/

#include "core/Config.h"

#include <stdexcept>

using namespace GPMC;

//=================================================================================================
// Options:

// static const char* omain = "GPMC -- MAIN";
static const char* omain = "PBCSim -- MAIN";
static IntOption		opt_mode		(omain, "mode", "Compatibility option (0 = exact MC).", 0, IntRange(0, 3));
static IntOption opt_vs(omain, "vs", "Compatibility: score ranking policy (0 or 1)", 1, IntRange(0,1));
static StringOption opt_heuristic(omain, "heuristic", "Branch heuristic: legacy, td, vcis, dyvcis, dyvcis-tight, dyvcis-p, dyvcis-tight-p, random, bc, dhp, wdeg, domwdeg, bc-p, dhp-p, domwdeg-p, shp", patohAvailable() ? "dhp-p" : "vcis");
static IntOption opt_heuristic_seed(omain, "heuristic-seed", "Branch heuristic random seed", 1, IntRange(0, INT32_MAX));
static BoolOption		opt_bj			(omain, "bj", "Backjumping", true);
static DoubleOption	opt_bj_thd		(omain, "bjthd", "Backjumping threshold", 0.5, DoubleRange(0, false, 1, false));
static StringOption opt_ablation (omain, "ablation", "Disabled IDs separated by ':' (1=BICP, 2=SB-LP, 3=CS+GCD, 4=Cardinality, 5=SC, 6=SC-LP, 7=RPR, 8=RSR, 9=RUP, 10=RIR-LP)", "");
static BoolOption opt_cache_key_single_sort(omain, "cache-key-single-sort", "Skip the redundant residual record sort before template encoding", true);
static BoolOption opt_cache_key_profile(omain, "cache-key-profile", "Measure residual cache key construction time", false);
static IntOption opt_cache_max_cells(omain, "cache-max-cells", "Cache admission: maximum component N*M (0=cache off)", defaultCacheMaxCells, IntRange(0, INT32_MAX));
static IntOption opt_cache_max_age(omain, "cache-max-age-inserts", "Lazy insertion age; at 20*age entries retain about one quarter (0=both off)", 51200, IntRange(0, INT32_MAX));

// static const char* otd = "GPMC -- Tree Decomposition";
static const char* otd = "PBCSim -- Tree Decomposition";
static BoolOption		opt_alwtd		(otd, "alwtd", "Tree Decomposition (definitely, without any conditions)", false);
static IntOption		opt_td_varlim	(otd, "tdvarlim", "Limit on #Vars in Tree Decomposition", 150000, IntRange(0, INT32_MAX));
static DoubleOption	opt_td_dlim	(otd, "tddenlim", "Limit on density of graph in Tree Decomposition", 0.10, DoubleRange(0, true, 1, true));
static DoubleOption	opt_td_rlim	(otd, "tdratiolim", "Limit on ratio (edges/vars) of graph in Tree Decomposition", 30.0, DoubleRange(0, true, 1000, true));
static DoubleOption	opt_td_twvar	(otd, "twvarlim", "Limit on tw/vars", 0.25, DoubleRange(0, true, 1, true));
static DoubleOption	opt_td_to		(otd, "tdtime", "Time Limit on Tree Decomposition", 0, DoubleRange(0, true, INT32_MAX, true));

static StringOption	opt_tdout		(otd, "tdout", "Outfile for Tree Decomposition", "NULL");

//=================================================================================================
static std::unordered_set<SimpRule> parseAblation(const char* value) {
	std::unordered_set<SimpRule> result;
	const std::string text = value == nullptr ? "" : value;
	if (text.empty()) return result;

	size_t begin = 0;
	while (begin <= text.size()) {
		const size_t end = text.find(':', begin);
		const std::string token = text.substr(
				begin, end == std::string::npos ? std::string::npos : end - begin);
		if (token.empty())
			throw std::invalid_argument("-ablation contains an empty rule ID");

		size_t parsed = 0;
		int id = 0;
		try {
			id = std::stoi(token, &parsed);
		} catch (...) {
			throw std::invalid_argument("invalid -ablation rule ID: " + token);
		}
		if (parsed != token.size())
			throw std::invalid_argument("invalid -ablation rule ID: " + token);
		// Rule IDs are consecutive; keep this range in sync with SimpRule.
		if (id < static_cast<int>(SimpRule::BICP) ||
				id > static_cast<int>(SimpRule::RIRLP))
			throw std::invalid_argument("unknown -ablation rule ID: " + token);
		result.insert(static_cast<SimpRule>(id));

		if (end == std::string::npos) break;
		begin = end + 1;
	}
	return result;
}

Configuration::Configuration() {
	if (opt_mode != 0)
		throw std::invalid_argument("PBCSim only supports exact MC (-mode=0)");
	cntr.backjump = opt_bj;
	cntr.bj_threshold = opt_bj_thd;
	cntr.ablation = parseAblation(opt_ablation);
	cntr.td_outfile = opt_tdout;
	cntr.alwTD = opt_alwtd;
	cm.heuristic = parseBranchHeuristic(static_cast<const char*>(opt_heuristic));
	cm.dynamicVCIS = cntr.dynamicVCIS = dynamicVCISMode(cm.heuristic);
	cntr.useVCIS = cm.heuristic == BranchHeuristic::VCIS;
	cntr.doTD = cm.heuristic == BranchHeuristic::TD || cntr.useVCIS ||
			cntr.dynamicVCIS != DynamicVCISMode::Off;
	cntr.useCoeffPhase = cm.heuristic != BranchHeuristic::TD;
	if (cntr.alwTD && !cntr.doTD)
		throw std::invalid_argument("-alwtd requires a TD-based -heuristic");
	cm.varSelectionHueristics = opt_vs;
	if (cm.dynamicVCIS != DynamicVCISMode::Off && opt_vs != 1)
		throw std::invalid_argument("dynamic VCIS requires -vs=1");
	cm.heuristicSeed = opt_heuristic_seed;
	if (requiresPatoh(cm.heuristic) && !patohAvailable())
		throw std::invalid_argument(std::string("-heuristic=") + branchHeuristicName(cm.heuristic) +
				" requires PBMC_USE_PATOH=ON");
	cm.cacheKeySingleSort = opt_cache_key_single_sort;
	cm.cacheKeyProfile = opt_cache_key_profile;
	cm.cacheMaxCells = opt_cache_max_cells;
	cm.cacheMaxAgeInserts = opt_cache_max_age;
	td.varlim = opt_td_varlim;
	td.denselim = opt_td_dlim;
	td.ratiolim = opt_td_rlim;
	td.twvarlim = opt_td_twvar;
	td.timelim = opt_td_to;
}

std::string GPMC::simplificationNames(const ConfigCounter& config, bool enabled) {
    const std::pair<SimpRule, const char*> rules[] = {
        {SimpRule::BICP, "BICP"}, {SimpRule::SBLP, "SB-LP"},
        {SimpRule::CSGCD, "CS+GCD"}, {SimpRule::CARD, "Cardinality"},
        {SimpRule::SC, "SC"}, {SimpRule::SCLP, "SC-LP"},
        {SimpRule::RPR, "RPR"}, {SimpRule::RSR, "RSR"},
        {SimpRule::RUP, "RUP"}, {SimpRule::RIRLP, "RIR-LP"}
    };
    std::string result = enabled ? "fixed BRS" : "";
    for(const auto& rule : rules) {
        if(config.disabled(rule.first) == enabled) continue;
        if(!result.empty()) result += ", ";
        result += rule.second;
    }
    return result.empty() ? "none (all enabled)" : result;
}
