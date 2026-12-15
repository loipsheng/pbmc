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
static const char* omain = "PBMC -- MAIN";
static IntOption		opt_mode		(omain, "mode", "Compatibility option (0 = exact MC).", 0, IntRange(0, 3));
static IntOption		opt_vs			(omain, "vs", "Variable Selection Heuristics", 1, IntRange(0,1));
static StringOption opt_vcis(omain, "vcis", "TD coefficient score: auto, on, off, gap, gap-tight, gap-p, gap-tight-p", "auto");
static IntOption opt_vcis_pool(omain, "vcis-pool-size", "Dynamic VCIS P pool size, including immediate choice", 16, IntRange(1, INT32_MAX));
static StringOption opt_heuristic(omain, "heuristic", "Branch heuristic: legacy, dom, random, bc, dhp, wdeg, domwdeg, bc-p, dhp-p, domwdeg-p, shp", "legacy");
static IntOption opt_heuristic_seed(omain, "heuristic-seed", "Branch heuristic random seed", 1, IntRange(0, INT32_MAX));
static BoolOption opt_heuristic_pool(omain, "heuristic-pool", "Reuse candidates in P heuristics; off uses the corresponding non-P strategy", true);
static StringOption opt_heuristic_fallback(omain, "heuristic-fallback", "Branch heuristic fallback: legacy or dom", "legacy");
static IntOption		opt_cachesize	(omain, "cs", "Maximum component cache size (MB) (not strict)", 4000, IntRange(1, INT32_MAX));
static BoolOption		opt_bj			(omain, "bj", "Backjumping", true);
static DoubleOption	opt_bj_thd		(omain, "bjthd", "Backjumping threshold", 0.5, DoubleRange(0, false, 1, false));
static StringOption	opt_ablation	(omain, "ablation", "Disabled simplification IDs separated by ':' (1=BRS, 2=BICP, 3=CS, 4=SC, 5=GCD, 6=Cardinality, 7=RPR, 8=RSR, 9=RUP, 10=SB-LP, 11=SC-LP, 12=RIR-LP)", "");
static StringOption	opt_simpcache	(omain, "simp-cache", "Component cache (auto: residual with simplification, legacy otherwise; or legacy/bypass/residual)", "auto");
static BoolOption opt_cache_key_single_sort(omain, "cache-key-single-sort", "Skip the redundant residual record sort before template encoding", true);
static BoolOption opt_cache_key_profile(omain, "cache-key-profile", "Measure residual cache key construction time", false);
static IntOption opt_cache_max_cells(omain, "cache-max-cells", "Cache admission: maximum component N*M (0=unlimited)", 0, IntRange(0, INT32_MAX));
static IntOption opt_cache_max_age(omain, "cache-max-age-inserts", "Lazy entry eviction after this many subsequent cache insertions (0=off)", 51200, IntRange(0, INT32_MAX));
static DoubleOption	opt_coef		(omain, "coef", "TDscore coefficient", 100, DoubleRange(0, true, 10000000, true));
static StringOption	opt_varscore	(omain, "varscore", "Input file for giving scores of variables", "NULL");

// static const char* otd = "GPMC -- Tree Decomposition";
static const char* otd = "PBMC -- Tree Decomposition";
static BoolOption		opt_td			(otd, "td", "Tree Decomposition", true);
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
		if (id < static_cast<int>(SimpRule::BRS) ||
				id > static_cast<int>(SimpRule::RIRLP))
			throw std::invalid_argument("unknown -ablation rule ID: " + token);
		result.insert(static_cast<SimpRule>(id));

		if (end == std::string::npos) break;
		begin = end + 1;
	}
	return result;
}

static CacheMode parseCacheMode(const char* value, bool simplify) {
	const std::string mode = value == nullptr ? "" : value;
	if (mode == "auto") return simplify ? CacheMode::RESIDUAL : CacheMode::LEGACY;
	if (mode == "legacy") return CacheMode::LEGACY;
	if (mode == "bypass") return CacheMode::BYPASS;
	if (mode == "residual") return CacheMode::RESIDUAL;
	throw std::invalid_argument("unknown -simp-cache mode: " + mode);
}

Configuration::Configuration() {
	if (opt_mode != 0)
		throw std::invalid_argument("PBMC only supports exact MC (-mode=0)");
	cntr.coef_tdscore = opt_coef;
	cntr.backjump = opt_bj;
	cntr.bj_threshold = opt_bj_thd;
	cntr.ablation = parseAblation(opt_ablation);
	cntr.td_outfile = opt_tdout;
	cntr.doTD = opt_td || opt_alwtd;
	cntr.alwTD = opt_alwtd;
	const std::string vcis = static_cast<const char*>(opt_vcis);
	for (auto mode : {DynamicVCISMode::Gap, DynamicVCISMode::GapTight, DynamicVCISMode::GapP, DynamicVCISMode::GapTightP})
		if (vcis == dynamicVCISName(mode)) cntr.dynamicVCIS = mode;
	if (vcis != "auto" && vcis != "on" && vcis != "off" && cntr.dynamicVCIS == DynamicVCISMode::Off)
		throw std::invalid_argument("-vcis must be auto, on, off, gap, gap-tight, gap-p, or gap-tight-p");
	if (vcis == "on" && !cntr.doTD)
		throw std::invalid_argument("-vcis=on requires -td; standalone VCIS is not supported");
	cntr.useVCIS = cntr.doTD && vcis != "off" && cntr.dynamicVCIS == DynamicVCISMode::Off;
	cntr.useCoeffPhase = vcis != "off";
	cntr.vs_infile = opt_varscore;


	cm.varSelectionHueristics = opt_vs;
	cm.heuristic = parseBranchHeuristic(static_cast<const char*>(opt_heuristic));
	cm.heuristicPool = opt_heuristic_pool;
	cm.dynamicVCIS = cntr.dynamicVCIS;
	cm.vcisPoolSize = opt_vcis_pool;
	cm.vcisScale = cntr.coef_tdscore;
	if (cm.dynamicVCIS != DynamicVCISMode::Off &&
			(cm.heuristic != BranchHeuristic::Legacy || !cntr.doTD || opt_vs != 1 ||
			 cntr.vs_infile != "NULL"))
		throw std::invalid_argument("dynamic -vcis requires -heuristic=legacy, -td, -vs=1, and no external varscore");
	cm.heuristicSeed = opt_heuristic_seed;
	const std::string heuristic_fallback = static_cast<const char*>(opt_heuristic_fallback);
	if (heuristic_fallback != "legacy" && heuristic_fallback != "dom")
		throw std::invalid_argument("-heuristic-fallback must be legacy or dom");
	cm.heuristicFallbackDom = heuristic_fallback == "dom";
	if (requiresPatoh(cm.heuristic) && !patohAvailable())
		throw std::invalid_argument(std::string("-heuristic=") + branchHeuristicName(cm.heuristic) +
				" requires PBMC_USE_PATOH=ON");
	cm.cachesize = opt_cachesize;
	cm.cacheMode = parseCacheMode(opt_simpcache, cntr.simplify());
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

std::string GPMC::disabledSimplificationNames(const ConfigCounter& config) {
    const std::pair<SimpRule, const char*> rules[] = {
        {SimpRule::BRS, "BRS"}, {SimpRule::BICP, "BICP"}, {SimpRule::CS, "CS"},
        {SimpRule::GCD, "GCD"}, {SimpRule::CARD, "Cardinality"}, {SimpRule::SC, "SC"},
        {SimpRule::RPR, "RPR"}, {SimpRule::RSR, "RSR"}, {SimpRule::RUP, "RUP"},
        {SimpRule::SBLP, "SB-LP"}, {SimpRule::SCLP, "SC-LP"}, {SimpRule::RIRLP, "RIR-LP"}
    };
    std::string result;
    for(const auto& rule : rules) {
        if(!config.disabled(rule.first)) continue;
        if(!result.empty()) result += ", ";
        result += rule.second;
    }
    return result.empty() ? "none (all enabled)" : result;
}
