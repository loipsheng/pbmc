#include "core/Counter.h"

#include <gmpxx.h>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#ifdef __linux__
#include <sys/resource.h>
#include <unistd.h>
#endif

class SblpCounter final : public GPMC::PBcounter {
public:
	explicit SblpCounter(GPMC::Configuration& config) : PBcounter(config) {}

	bool prepare(const std::string& formula) {
		std::istringstream input(formula);
		load(input);
		// Exercise the LP rule even on small fixtures. The CLI routing test checks K.
		root_k.k = 0;
		pbins.prepareRows();
		if (pbins.unsat) return false;
		pbins.computeVarCoeffScore(config.coef_tdscore, false);
		setNbVars(pbins.vars, true);
		copyPBInsPhase();
		if (!addRows()) return false;
		import();
		cmpmgr.init(nVars(), constraints, ca, rows_, &simp_rows_);
		validateRows(true);
		return !runPropagationWithoutLearnt(true);
	}

	bool fractionalBackbone() {
		// x1=0, x2=x3=1/2 witnesses the LP endpoint but no Boolean model.
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				trail.empty() && simp_stats.sblp_calls == 1 &&
				simp_stats.sblp_lp_calls == 0;
	}

	bool rootBackbone() {
		const GPMC::SimpResult result = simplifyNode();
		return result.status == GPMC::SimpStatus::ROW_REMOVED &&
				qhead == static_cast<int>(trail.size()) &&
				rs::isTrue(Level, 1) && simp_stats.sblp_candidates >= 1 &&
				simp_stats.sblp_implied == 1;
	}

	bool batchBackbones() {
		const auto result = simplifyNode();
		return result.status == GPMC::SimpStatus::ROW_REMOVED && result.solved &&
				qhead == static_cast<int>(trail.size()) &&
				rs::isTrue(Level, 1) && rs::isTrue(Level, -4) &&
				simp_stats.sblp_calls == 1 && simp_stats.sblp_targets == 6 &&
				simp_stats.sblp_implied == 2;
	}

	bool summedBounds(int n) {
		std::ostringstream input;
		input << "* #variable= " << n + 1 << " #constraint= 2\n";
		for (auto sign : {"", "~"}) {
			for (int i = 1; i <= n; ++i) input << "+1 " << (i % 2 ? "x" : "~x") << i << ' ';
			input << "+1 " << sign << 'x' << n + 1 << " >= " << n << " ;\n";
		}
		if (!prepare(input.str()) || !simplifyNode().solved) return false;
		for (int i = 1; i <= n; ++i)
			if (!rs::isTrue(Level, i % 2 ? i : -i)) return false;
		return Pos[n + 1] == rs::INF && !numeric_reasons_ && simp_stats.sblp_implied == n &&
				simp_stats.sblp_sum_fixed == n - 1 && simp_stats.sblp_lp_calls == 3;
	}

	bool guardedReasonRollback() {
		decide(1);
		if (runPropagationWithoutLearnt(true) || rs::isTrue(Level, 2)) return false;
		const GPMC::SimpResult result = simplifyNode();
		if (result.status != GPMC::SimpStatus::ROW_REMOVED ||
				qhead != static_cast<int>(trail.size()) ||
				!rs::isTrue(Level, 2) || Reason[2] == rs::CRef_Undef ||
				ca[Reason[2]].getOrigin() != rs::Origin::LEARNED)
			return false;
		const rs::CRef reason = Reason[2];
		backjumpTo(0);
		return Pos[1] == rs::INF && Pos[2] == rs::INF &&
				Reason[2] == reason && ca[reason].getOrigin() == rs::Origin::LEARNED;
	}

	bool equalityDirections() {
		if (groups_.size() != 1 || !validGroup(groups_[0], rows_)) return false;
		return simplifyNode().status == GPMC::SimpStatus::ROW_REMOVED &&
				qhead == static_cast<int>(trail.size()) &&
				rs::isTrue(Level, 1) && rs::isTrue(Level, -2) &&
				simp_stats.sblp_implied == 2 && validGroup(groups_[0], rows_);
	}

	bool equivalentOverlay() {
		PBconstraint changed = rows_.front().content;
		for (Int& coefficient : changed.coeffs) coefficient *= 2;
		changed.rhs *= 2;
		if (!simp_rows_.set(rows_.front(), changed, true, decisionLevel())) return false;
		const auto before = trail;
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				trail == before && simp_stats.sblp_candidates == 0 &&
				simp_stats.sblp_implied == 0 && simp_stats.sblp_lp_calls > 0;
	}

	bool infeasibleModel(bool feasible) {
		const auto result = simplifyNode();
		if (feasible) return result.status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.sblp_conflicts == 0 && simp_stats.sblp_implied == 0;
		return result.status == GPMC::SimpStatus::CONFLICT &&
				result.conflict == GPMC::ConflictKind::SbModel &&
				result.conflict_rows.size() == 2 && simp_stats.sblp_conflicts == 1 &&
				simp_stats.sblp_implied == 0 && simp_rows_.size() == 0;
	}

	bool rejectsInexactDouble() {
		const std::vector<rs::Lit> trail_before = trail;
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				trail == trail_before && simp_stats.sblp_numeric_rejected == 1 &&
				simp_stats.sblp_lp_calls == 0 && simp_stats.sblp_glpk_seconds == 0;
	}

	bool scanAll() {
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.sblp_targets == 17 && simp_stats.sblp_lp_calls > 0 &&
				simp_stats.sblp_lp_calls <= 34 &&
				simp_stats.sblp_implied == 0;
	}

	bool repeatScan() {
		if (!scanAll()) return false;
		const auto calls = simp_stats.sblp_lp_calls;
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.sblp_targets == 34 && simp_stats.sblp_lp_calls == 2 * calls;
	}

	bool wideProof() { return rootBackbone(); }

	bool repeatModels(unsigned iterations) {
		const auto before = simp_stats.sblp_lp_calls;
		const auto saved_trail = trail;
		const auto saved_reasons = Reason;
		for (unsigned i = 0; i < iterations; ++i)
			if (simplifyNode().status != GPMC::SimpStatus::UNCHANGED) return false;
		return simp_stats.sblp_lp_calls >= before + 2 * iterations &&
				trail == saved_trail && Reason == saved_reasons && simp_stats.sblp_implied == 0;
	}

	bool ablationSkipsSblp() {
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.sblp_calls == 0;
	}
};

GPMC::Configuration config(bool disabled = false) {
	GPMC::Configuration result;
	result.cm.cacheMaxCells = 20;
	result.cntr.ablation.insert(GPMC::SimpRule::BICP);
	result.cntr.ablation.insert(GPMC::SimpRule::CSGCD);
	result.cntr.ablation.insert(GPMC::SimpRule::SC);
	result.cntr.ablation.insert(GPMC::SimpRule::CARD);
	result.cntr.ablation.insert(GPMC::SimpRule::RPR);
	result.cntr.ablation.insert(GPMC::SimpRule::RSR);
	result.cntr.ablation.insert(GPMC::SimpRule::RUP);
	if (disabled) result.cntr.ablation.insert(GPMC::SimpRule::SBLP);
	result.cntr.ablation.insert(GPMC::SimpRule::SCLP);
	result.cntr.ablation.insert(GPMC::SimpRule::RIRLP);
	return result;
}

constexpr const char* kFractional =
		"* #variable= 3 #constraint= 4\n"
		"+1 x1 +1 x2 +1 x3 >= 1 ;\n"
		"+1 x1 +1 x2 +1 ~x3 >= 1 ;\n"
		"+1 x1 +1 ~x2 +1 x3 >= 1 ;\n"
		"+1 x1 +1 ~x2 +1 ~x3 >= 1 ;\n";

// Each complementary pair implies a lower bound of 1/2 on the shared literal.
constexpr const char* kBackbone =
		"* #variable= 3 #constraint= 4\n"
		"+1 x1 +1 x2 >= 1 ;\n"
		"+1 x1 +1 ~x2 >= 1 ;\n"
		"+1 x1 +1 x3 >= 1 ;\n"
		"+1 x1 +1 ~x3 >= 1 ;\n";

constexpr const char* kGuarded =
		"* #variable= 4 #constraint= 4\n"
		"+1 ~x1 +1 x2 +1 x3 >= 1 ;\n"
		"+1 ~x1 +1 x2 +1 ~x3 >= 1 ;\n"
		"+1 ~x1 +1 x2 +1 x4 >= 1 ;\n"
		"+1 ~x1 +1 x2 +1 ~x4 >= 1 ;\n";

constexpr const char* kEquality =
		"* #variable= 4 #constraint= 5\n"
		"+1 x1 +1 x2 = 1 ;\n"
		"+1 ~x2 +1 x3 >= 1 ;\n"
		"+1 ~x2 +1 ~x3 >= 1 ;\n"
		"+1 ~x2 +1 x4 >= 1 ;\n"
		"+1 ~x2 +1 ~x4 >= 1 ;\n";

constexpr const char* kLargeExact =
		"* #variable= 6 #constraint= 6\n"
		"+1 x1 +1 x2 >= 1 ;\n"
		"+1 x1 +1 ~x2 >= 1 ;\n"
		"+1 x1 +1 x3 >= 1 ;\n"
		"+1 x1 +1 ~x3 >= 1 ;\n"
		"+3000000000 x4 +2999999999 x5 +1 x6 >= 3000000000 ;\n"
		"+1 x5 >= 1 ;\n";

constexpr const char* kInexact =
		"* #variable= 3 #constraint= 2\n"
		"+9007199254740993 x1 +9007199254740992 x2 +1 x3 "
		">= 9007199254740993 ;\n"
		"+1 x1 +1 x2 >= 1 ;\n";

constexpr const char* kNoProof =
		"* #variable= 2 #constraint= 2\n"
		"+1 x1 +1 x2 >= 1 ;\n"
		"+1 ~x1 +1 ~x2 >= 1 ;\n";
constexpr const char* kNoProofLarge =
		"* #variable= 5 #constraint= 2\n+1 x1 +1 x2 >= 1 ;\n"
		"+1000000000001 x3 +1000000000000 x4 +3 x5 >= 1000000000001 ;\n";

std::string scanFormula() {
	std::ostringstream row;
	for (int variable = 1; variable <= 17; ++variable)
		row << "+1 x" << variable << ' ';
	row << ">= 9 ;\n";
	return "* #variable= 17 #constraint= 2\n" + row.str() + row.str();
}

static int memoryRegression() {
#ifdef __linux__
	constexpr bool address_sanitized =
#if defined(__SANITIZE_ADDRESS__)
		true;
#elif defined(__has_feature)
		__has_feature(address_sanitizer);
#else
		false;
#endif
	if (address_sanitized) {
		std::cout << "SKIP: RLIMIT_AS is incompatible with ASan shadow memory\n";
		return 77;
	}
	rlimit limit;
	if (getrlimit(RLIMIT_AS, &limit) != 0) return 20;
	const rlim_t target = 256ULL * 1024 * 1024;
	if (limit.rlim_cur == RLIM_INFINITY || limit.rlim_cur > target) limit.rlim_cur = target;
	if (setrlimit(RLIMIT_AS, &limit) != 0) return 21;
	auto bytes = []() {
		std::ifstream input("/proc/self/statm");
		unsigned long long pages = 0;
		if (!(input >> pages)) throw std::runtime_error("cannot read process memory");
		return pages * static_cast<unsigned long long>(sysconf(_SC_PAGESIZE));
	};
	unsigned long long growth = 0;
	for (const char* formula : {kNoProof, kNoProofLarge}) {
		auto options = config();
		SblpCounter counter(options);
		counter.init();
		if (!counter.prepare(formula) || !counter.repeatModels(4)) return 22;
		const auto before = bytes();
		for (int round = 0; round < 32; ++round) {
			if (!counter.repeatModels(8)) return 23;
			const auto after = bytes();
			growth = std::max(growth, after > before ? after - before : 0);
			if (growth > 16ULL * 1024 * 1024) {
				std::cerr << "LP model memory grew by " << growth << " bytes\n";
				return 24;
			}
		}
	}
	std::cout << "LP memory regression: 520 LP model scans; post-warmup growth "
			<< growth << " bytes\n";
#endif
	return 0;
}

int main(int argc, char** argv) {
	if (argc == 2 && std::string(argv[1]) == "--memory") return memoryRegression();
	{
		auto options = config();
		SblpCounter counter(options);
		counter.init();
		if (!counter.prepare(kFractional) || !counter.fractionalBackbone()) return 32;
	}
	for (bool learning : {true, false}) for (int n : {2, 32}) {
		auto options = config();
		options.cntr.simplify_learning = learning;
		SblpCounter counter(options);
		counter.init();
		if (!counter.summedBounds(n)) return 31;
	}
	{
		auto options = config();
		SblpCounter counter(options);
		counter.init();
		const std::string formula =
				"* #variable= 6 #constraint= 8\n"
				"+1 x1 +1 x2 >= 1 ;\n"
				"+1 x1 +1 ~x2 >= 1 ;\n"
				"+1 x1 +1 x3 >= 1 ;\n"
				"+1 x1 +1 ~x3 >= 1 ;\n"
				"+1 ~x4 +1 x5 >= 1 ;\n"
				"+1 ~x4 +1 ~x5 >= 1 ;\n"
				"+1 ~x4 +1 x6 >= 1 ;\n"
				"+1 ~x4 +1 ~x6 >= 1 ;\n";
		if (!counter.prepare(formula) || !counter.batchBackbones()) return 15;
	}

	for (bool feasible : {false, true}) {
		auto options = config();
		SblpCounter counter(options);
		counter.init();
		const std::string rhs = feasible ? "1 ;\n" : "2 ;\n";
		if (!counter.prepare("* #variable= 3 #constraint= 2\n"
				"+1 x1 +1 x2 +1 x3 >= " + rhs + "+1 ~x1 +1 ~x2 +1 ~x3 >= " + rhs) ||
				!counter.infeasibleModel(feasible)) return 13;
	}
	{
		GPMC::Configuration options = config();
		SblpCounter counter(options);
		counter.init();
		if (!counter.prepare(kBackbone) || !counter.rootBackbone()) return 1;
	}
	{
		GPMC::Configuration options = config();
		SblpCounter counter(options);
		counter.init();
		if (!counter.prepare(kGuarded) || !counter.guardedReasonRollback()) return 2;
	}
	{
		GPMC::Configuration options = config();
		SblpCounter counter(options);
		counter.init();
		if (!counter.prepare(kEquality) || !counter.equalityDirections()) return 3;
	}
	{
		GPMC::Configuration options = config();
		SblpCounter counter(options);
		counter.init();
		if (!counter.prepare(kNoProof) || !counter.equivalentOverlay())
			return 4;
	}
	{
		GPMC::Configuration options = config();
		SblpCounter counter(options);
		counter.init();
		if (!counter.prepare(kLargeExact) || !counter.rootBackbone() ||
				counter.simp_stats.sblp_numeric_rejected != 0)
			return 5;
	}
	{
		GPMC::Configuration options = config();
		SblpCounter counter(options);
		counter.init();
		if (!counter.prepare(kInexact) || !counter.rejectsInexactDouble()) return 6;
	}
	{
		GPMC::Configuration options = config();
		SblpCounter counter(options);
		counter.init();
		if (!counter.prepare(scanFormula()) || !counter.scanAll()) return 7;
	}
	{
		GPMC::Configuration options = config(true);
		SblpCounter counter(options);
		counter.init();
		if (!counter.prepare(kBackbone) || !counter.ablationSkipsSblp()) return 8;
	}
	{
		auto options = config();
		SblpCounter counter(options);
		counter.init();
		if (!counter.prepare(scanFormula()) || !counter.repeatScan()) return 9;
	}
	for (bool numeric : {false, true}) {
		auto options = config();
		SblpCounter counter(options);
		counter.init();
		if (!counter.prepare(numeric ? kInexact : kNoProof) ||
				!(numeric ? counter.rejectsInexactDouble() : counter.equivalentOverlay()))
			return 10;
	}
	{
		std::ostringstream formula;
		const std::string backbone(kBackbone);
		formula << "* #variable= 66 #constraint= 5\n"
				<< backbone.substr(backbone.find('\n') + 1) << "+1 x2 ";
		for (int variable = 4; variable <= 66; ++variable)
			formula << "+1 x" << variable << ' ';
		formula << ">= 1 ;\n";
		auto options = config();
		SblpCounter counter(options);
		counter.init();
		if (!counter.prepare(formula.str()) || !counter.wideProof()) return 11;
	}
	for (const char* formula : {kNoProof, kNoProofLarge}) {
		auto options = config();
		SblpCounter counter(options);
		counter.init();
		if (!counter.prepare(formula) || !counter.repeatModels(16)) return 12;
	}
	return 0;
}
