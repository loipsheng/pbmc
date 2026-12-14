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
static IntOption		opt_mode		(omain, "mode", "Counting mode (0=mc, 1=wmc, 2=pmc, 3=wpmc).", 0, IntRange(0, 3));
static IntOption		opt_precision	(omain, "prec", "Precision of output of weighted model counting", 15, IntRange(15,INT32_MAX));
static IntOption		opt_vs			(omain, "vs", "Variable Selection Heuristics", 1, IntRange(0,1));
static StringOption opt_vcis(omain, "vcis", "TD coefficient score: auto, on, off, gap, gap-tight, gap-p, gap-tight-p", "auto");
static IntOption opt_vcis_pool(omain, "vcis-pool-size", "Dynamic VCIS P pool size, including immediate choice", 16, IntRange(1, INT32_MAX));
static StringOption opt_heuristic(omain, "heuristic", "Branch heuristic: legacy, dom, random, bc, dhp, wdeg, domwdeg, bc-p, dhp-p, domwdeg-p, shp", "legacy");
static IntOption opt_heuristic_seed(omain, "heuristic-seed", "Branch heuristic random seed", 1, IntRange(0, INT32_MAX));
static StringOption opt_heuristic_fallback(omain, "heuristic-fallback", "Branch heuristic fallback: legacy or dom", "legacy");
static IntOption		opt_cachesize	(omain, "cs", "Maximum component cache size (MB) (not strict)", 4000, IntRange(1, INT32_MAX));
static BoolOption		opt_bj			(omain, "bj", "Backjumping", true);
static DoubleOption	opt_bj_thd		(omain, "bjthd", "Backjumping threshold", 0.5, DoubleRange(0, false, 1, false));
static StringOption	opt_ablation	(omain, "ablation", "Disabled simplification IDs separated by ':' (1=BRS, 2=BICP, 3=CS, 4=SC, 5=GCD, 6=Cardinality, 7=RPR, 8=RSR, 9=RUP, 10=SB-LP, 11=SC-LP, 12=RIR-LP)", "");
static StringOption	opt_simpcache	(omain, "simp-cache", "Component cache (auto: residual with simplification, legacy otherwise; or legacy/bypass/residual)", "auto");
static BoolOption opt_cache_key_single_sort(omain, "cache-key-single-sort", "Skip the redundant residual record sort before template encoding", true);
static BoolOption opt_cache_key_profile(omain, "cache-key-profile", "Measure residual cache key construction time", false);
static DoubleOption	opt_coef		(omain, "coef", "TDscore coefficient", 100, DoubleRange(0, true, 10000000, true));
static BoolOption		opt_natw		(omain, "natw", "Natural number weight. If off, real number weight ([0, 1])", false);
static BoolOption		opt_ddnnf		(omain, "ddnnf", "Constructing a d-DNNF", false);
static StringOption	opt_nnfout		(omain, "nnfout", "Outfile for d-DNNF", "NULL");
static StringOption	opt_varscore	(omain, "varscore", "Input file for giving scores of variables", "NULL");

// static const char* opp = "GPMC -- Preprocessor";
static const char* opp = "PBMC -- Preprocessor";
static StringOption	opt_ppout		(opp, "ppout", "Outfile for Simplified CNF", "NULL");
static IntOption		opt_varlimit	(opp, "varlim", "limit on #Vars in Preprocessing.", 200000, IntRange(0, INT32_MAX));
static DoubleOption	opt_pptimelim	(opp, "pptimelim", "Time threshold of preprocessing (not precise).", 120, DoubleRange(0, true, DBL_MAX, true));
static IntOption		opt_pprep		(opp, "ppreps",	"#reps of the main loop of preprocessing.", 20, IntRange(1, INT32_MAX));
static IntOption		opt_ppverb		(opp, "ppverb", "Preprocessing verbosity level (0=some, 1=more).", 0, IntRange(0, 1));
static BoolOption		opt_ee			(opp, "pp_ee", "Use equivalent literal elimination.", true);
static IntOption		opt_ee_varlim	(opp, "ee-varlim", "limit on #Vars in equivalent literal elimination.", 150000, IntRange(0, INT32_MAX));
static BoolOption		opt_ve			(opp, "pp_ve", "Use variable elimination.", true);
static IntOption		opt_vereps		(opp, "ve_reps", "VE: the number of repetitions", 400, IntRange(0, INT32_MAX));
static IntOption		opt_dvereps	(opp, "dve_reps", "DefVE: the number of repetitions", 10, IntRange(0, INT32_MAX));
static BoolOption		opt_vemore		(opp, "ve_more", "VE: target more variables", true);
static DoubleOption	opt_dvetimelim(opp, "dve_timelim", "DefVE: time limit", 60.0, DoubleRange(0, true, DBL_MAX, true));
static BoolOption		opt_cs			(opp, "pp_cs", "Clause Strengthening", true);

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
static Mode int2Mode(int mode) {
	switch(mode) {
	case 0: return MC;break;
	case 1: return WMC;break;
	case 2: return PMC;break;
	case 3: return WPMC;break;
	default:
		assert(false);
		return MC;
	}
}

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
	cntr.mode = int2Mode(opt_mode);
	cntr.ddnnf = opt_ddnnf;
	cntr.precision = opt_precision;
	cntr.coef_tdscore = opt_coef;
	cntr.backjump = opt_bj;
	cntr.bj_threshold = opt_bj_thd;
	cntr.ablation = parseAblation(opt_ablation);
	cntr.natw = opt_natw;
	cntr.pp_outfile = opt_ppout;
	cntr.td_outfile = opt_tdout;
	cntr.nnf_outfile = opt_nnfout;
	cntr.doPreprocss = true;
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
	cntr.watchCand = (opt_mode == WMC || opt_mode == WPMC || opt_ddnnf);
	cntr.vs_infile = opt_varscore;
	cntr.keepVarMap = opt_ddnnf || (cntr.vs_infile != "NULL");


	cm.weighted = (opt_mode == WMC || opt_mode == WPMC);
	cm.ddnnf = opt_ddnnf;
	cm.varSelectionHueristics = opt_vs;
	cm.heuristic = parseBranchHeuristic(static_cast<const char*>(opt_heuristic));
	cm.dynamicVCIS = cntr.dynamicVCIS;
	cm.vcisPoolSize = opt_vcis_pool;
	cm.vcisScale = cntr.coef_tdscore;
	if (cm.dynamicVCIS != DynamicVCISMode::Off &&
			(cm.heuristic != BranchHeuristic::Legacy || !cntr.doTD || opt_vs != 1 ||
			 cntr.vs_infile != "NULL" || cntr.mode != MC || cntr.ddnnf))
		throw std::invalid_argument("dynamic -vcis requires -heuristic=legacy, -td, -vs=1, exact MC, no external varscore and -no-ddnnf");
	if (cm.heuristic != BranchHeuristic::Legacy && (cntr.mode != MC || cntr.ddnnf))
		throw std::invalid_argument("migrated heuristics currently require exact MC and -no-ddnnf");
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
	if (cm.cacheMode != CacheMode::LEGACY &&
			(cntr.mode != MC || cntr.ddnnf))
		throw std::invalid_argument(
				"non-legacy -simp-cache requires exact MC and -no-ddnnf");

	pp.varlimit = opt_varlimit;
	pp.timelim = opt_pptimelim;
	pp.reps = opt_pprep;
	pp.verb = opt_ppverb;
	pp.ee = opt_ee;
	pp.ee_varlim = opt_ee_varlim;
	pp.ve = opt_ve;
	pp.ve_reps = opt_vereps;
	pp.dve_reps = opt_dvereps;
	pp.ve_more = opt_vemore;
	pp.dve_timelimit = opt_dvetimelim;
	pp.cs = opt_cs;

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
