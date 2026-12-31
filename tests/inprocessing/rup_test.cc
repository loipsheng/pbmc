#include "core/Counter.h"

#include <gmpxx.h>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>
#ifdef __linux__
#include <sys/resource.h>
#include <unistd.h>
#endif

class RupCounter final : public GPMC::PBcounter {
public:
	explicit RupCounter(GPMC::Configuration& config) : PBcounter(config) {}

	bool prepare(const std::string& formula) {
		std::istringstream input(formula);
		load(input);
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

	bool batchRemovals() {
		const auto reasons = Reason;
		if (simplifyNode().status != GPMC::SimpStatus::ROW_REMOVED ||
				simp_stats.rup_commits != 2 || simp_stats.rup_calls != 1 ||
				simp_stats.rup_checks != 2 || Reason != reasons) return false;
		size_t remaining = 0;
		for (const auto& info : rows_) {
			const auto* row = simp_rows_.find(info.version);
			remaining += row == nullptr || row->active;
		}
		return remaining == 1 && simplifyNode().status == GPMC::SimpStatus::UNCHANGED;
	}

	bool removesFirst() {
		if (rows_.size() < 3) return false;
		const std::vector<rs::Lit> trail_before = trail;
		const std::vector<rs::CRef> reasons_before = Reason;
		const size_t constraints_before = constraints.size();
		const uint32_t allocator_before = ca.at;
		if (simplifyNode().status != GPMC::SimpStatus::ROW_REMOVED)
			return false;
		const GPMC::SimpRow* removed = simp_rows_.find(rows_[0].version);
		return removed != nullptr && !removed->active &&
				trail == trail_before && Reason == reasons_before &&
				constraints.size() == constraints_before && ca.at == allocator_before &&
				simp_stats.rup_proofs == 1 && simp_stats.rup_revalidations == 1 &&
				simp_stats.rup_checks == 3 &&
				simp_stats.rup_removed_rows == 1 && simp_stats.rup_commits == 1;
	}

	bool scopedLocalProof() {
		syncAssign();
		if (cmpmgr.splitComponent(assigns) != 65 || cmpmgr.topComponent().nVars() != 3)
			return false;
		return removesFirst() && simp_stats.rup_variables == 3 && getNbVars() >= 259;
	}

	bool noFalseDelete() {
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.rup_checks > 0 && simp_stats.rup_proofs == 0 &&
				simp_stats.rup_commits == 0 && simp_rows_.size() == 0;
	}

	bool repeatProofs(unsigned iterations) {
		const auto original_trail = trail;
		const auto original_reasons = Reason;
		const auto original_constraints = constraints;
		const auto original_at = ca.at;
		for (unsigned i = 0; i < iterations; ++i) {
			if (!noFalseDelete()) return false;
		}
		return simp_stats.rup_checks >= 2 * iterations &&
				trail == original_trail && Reason == original_reasons &&
				constraints == original_constraints && ca.at == original_at;
	}

	bool equalityDirection() {
		if (groups_.size() != 1 || rows_.size() != 4 ||
				simplifyNode().status != GPMC::SimpStatus::ROW_REMOVED)
			return false;
		const EqGroup& group = groups_[0];
		const GPMC::SimpRow* lower = simp_rows_.find(group.lower);
		const GPMC::SimpRow* upper = simp_rows_.find(group.upper);
		return lower != nullptr && upper != nullptr && !lower->active &&
				upper->active && lower->transaction != 0 &&
				lower->transaction == upper->transaction &&
				simp_stats.rup_equality_rows >= 2;
	}

	bool branchRollback() {
		if (rows_.size() != 3) return false;
		decide(5);
		if (runPropagationWithoutLearnt(true)) return false;
		decide(-4);
		if (runPropagationWithoutLearnt(true) || decisionLevel() != 2)
			return false;
		if (simplifyNode().status != GPMC::SimpStatus::ROW_REMOVED)
			return false;
		const GPMC::SimpRow* removed = simp_rows_.find(rows_[0].version);
		if (removed == nullptr || removed->active || removed->level != 2)
			return false;
		backjumpTo(0);
		return simp_rows_.find(rows_[0].version) == nullptr &&
				decisionLevel() == 0;
	}

	bool liveReasonRollback() {
		if (rows_.size() != 3) return false;
		const rs::CRef attached = solverRef(rows_[0].version);
		const rs::ID id = ca[attached].id;
		decide(-7);
		if (runPropagationWithoutLearnt(true) || !rs::isTrue(Level, 1) ||
				Reason[1] != attached)
			return false;
		const std::vector<rs::CRef> reasons = Reason;
		const uint32_t allocator = ca.at;
		if (simplifyNode().status != GPMC::SimpStatus::ROW_REMOVED)
			return false;
		const GPMC::SimpRow* removed = simp_rows_.find(rows_[0].version);
		if (removed == nullptr || removed->active || Reason != reasons ||
				Reason[1] != attached || ca.at != allocator || ca[attached].id != id)
			return false;
		backjumpTo(0);
		return simp_rows_.find(rows_[0].version) == nullptr &&
				solverRef(rows_[0].version) == attached && ca[attached].id == id;
	}

	bool overlayHelperBlocked() {
		if (rows_.size() != 3) return false;
		const RowInfo& helper = rows_[1];
		const PBconstraint content = contentOf(
				ca[solverRef(helper.version)], helper.source);
		if (!simp_rows_.set(helper, content, true, decisionLevel())) return false;
		const GPMC::SimpResult result = simplifyNode();
		const GPMC::SimpRow* target = simp_rows_.find(rows_[0].version);
		return result.status == GPMC::SimpStatus::UNCHANGED &&
				(target == nullptr || target->active) &&
				simp_stats.rup_proofs == 0 && simp_stats.rup_commits == 0;
	}

	bool learnedIgnored() {
		PBconstraint learned;
		learned.lits = {1, -2};
		learned.coeffs = {1, 1};
		learned.rhs = 1;
		rs::CeArb constraint = makeCe(learned);
		constraint->orig = rs::Origin::LEARNED;
		constraint->postProcess(Level, Pos, true, rs::stats);
		attachConstraint(constraint, false);
		if (runPropagationWithoutLearnt(true)) return false;
		return noFalseDelete();
	}

	bool scanAll() {
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.rup_targets == 33 && simp_stats.rup_proofs == 0 &&
				simp_stats.rup_commits == 0 && simp_rows_.size() == 0;
	}



	bool ablationSkipsRup() {
		return simplifyNode().status == GPMC::SimpStatus::UNCHANGED &&
				simp_stats.rup_calls == 0 && simp_rows_.size() == 0;
	}
};

constexpr const char* kPositive =
		"* #variable= 4 #constraint= 3\n"
		"+1 x1 +1 x3 >= 1 ;\n"
		"+1 x1 +1 x2 >= 1 ;\n"
		"+1 x1 +1 ~x2 >= 1 ;\n";
constexpr const char* kNegative =
		"* #variable= 4 #constraint= 3\n"
		"+1 ~x1 +1 x3 >= 1 ;\n"
		"+1 ~x1 +1 x2 >= 1 ;\n"
		"+1 ~x1 +1 ~x2 >= 1 ;\n";
constexpr const char* kCoefficients =
		"* #variable= 4 #constraint= 3\n"
		"+2 x1 +1 x3 +1 x4 >= 2 ;\n"
		"+1 x1 +1 x2 >= 1 ;\n"
		"+1 x1 +1 ~x2 >= 1 ;\n";
// Neither helper propagates until both x1 and x2 have been falsified.
constexpr const char* kMultipleTriggers =
		"* #variable= 4 #constraint= 3\n"
		"+1 x1 +1 x2 +1 x3 >= 1 ;\n"
		"+1 x1 +1 x2 +1 x4 >= 1 ;\n"
		"+1 x1 +1 x2 +1 ~x4 >= 1 ;\n";
// Use a signed clause to exercise the full RUP proof and its memory use.
constexpr const char* kNoProof =
		"* #variable= 3 #constraint= 2\n"
		"+1 x1 +1 ~x3 >= 1 ;\n"
		"+1 x1 +1 x2 >= 1 ;\n";
constexpr const char* kEquality =
		"* #variable= 3 #constraint= 3\n"
		"+1 x1 +1 x3 = 1 ;\n"
		"+1 x1 +1 x2 >= 1 ;\n"
		"+1 x1 +1 ~x2 >= 1 ;\n";
constexpr const char* kBranch =
		"* #variable= 5 #constraint= 3\n"
		"+1 x1 +1 x3 >= 1 ;\n"
		"+1 x1 +1 x2 >= 1 ;\n"
		"+1 x1 +1 ~x2 +1 x4 >= 1 ;\n";
constexpr const char* kReason =
		"* #variable= 8 #constraint= 3\n"
		"+5 x1 +1 x2 +1 x3 +1 x4 +1 x5 +1 x6 +5 x7 >= 6 ;\n"
		"+1 x2 +1 x8 >= 1 ;\n"
		"+1 x2 +1 ~x8 >= 1 ;\n";

std::string scanFormula() {
	std::ostringstream formula;
	formula << "* #variable= 35 #constraint= 33\n";
	for (int variable = 2; variable <= 34; ++variable)
		formula << "+1 x1 +1 x" << variable << " >= 1 ;\n";
	return formula.str();
}

GPMC::Configuration config(uint64_t cache, bool disable_rup = false) {
	GPMC::Configuration result;
	result.cm.cacheMaxCells = cache;
	result.cntr.ablation.insert(GPMC::SimpRule::BICP);
	result.cntr.ablation.insert(GPMC::SimpRule::CSGCD);
	result.cntr.ablation.insert(GPMC::SimpRule::SC);
	result.cntr.ablation.insert(GPMC::SimpRule::CARD);
	result.cntr.ablation.insert(GPMC::SimpRule::RPR);
	result.cntr.ablation.insert(GPMC::SimpRule::RSR);
	if (disable_rup) result.cntr.ablation.insert(GPMC::SimpRule::RUP);
	result.cntr.ablation.insert(GPMC::SimpRule::SBLP);
	result.cntr.ablation.insert(GPMC::SimpRule::SCLP);
	result.cntr.ablation.insert(GPMC::SimpRule::RIRLP);
	return result;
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
		std::cout << "SKIP: 256 MiB RLIMIT_AS is incompatible with ASan shadow memory; "
				<< "run this address-space regression in an unsanitized build\n";
		return 77;
	}
	// A leaking 4+ MiB arena per proof hits this limit within a few dozen
	// checks. The fixed path completes thousands of real proof attempts.
	rlimit limit;
	if (getrlimit(RLIMIT_AS, &limit) != 0) return 20;
	const rlim_t target = 256ULL * 1024 * 1024;
	if (limit.rlim_cur == RLIM_INFINITY || limit.rlim_cur > target)
		limit.rlim_cur = target;
	if (setrlimit(RLIMIT_AS, &limit) != 0) return 21;
	auto virtualBytes = []() {
		std::ifstream input("/proc/self/statm");
		unsigned long long pages = 0;
		if (!(input >> pages)) throw std::runtime_error("cannot read process memory");
		return pages * static_cast<unsigned long long>(sysconf(_SC_PAGESIZE));
	};
	unsigned long long checks = 0;
	unsigned long long peak_growth = 0;
	for (const char* formula : {kNoProof,
			"* #variable= 5 #constraint= 2\n"
			"+1000000000001 x1 +1000000000000 x2 +3 x3 >= 1000000000001 ;\n"
			"+1000000000001 x1 +1000000000000 x4 +3 x5 >= 1000000000001 ;\n"}) {
		GPMC::Configuration options = config(0);
		RupCounter counter(options);
		counter.init();
		if (!counter.prepare(formula) || !counter.repeatProofs(10)) return 22;
		const auto before = virtualBytes();
		if (!counter.repeatProofs(2000)) return 23;
		const auto after = virtualBytes();
		const auto growth = after > before ? after - before : 0;
		if (growth > 16ULL * 1024 * 1024) return 24;
		peak_growth = std::max(peak_growth, growth);
		checks += counter.simp_stats.rup_checks;
	}
	std::cout << "RUP memory regression: " << checks
			<< " proof attempts, maximum post-warmup growth " << peak_growth
			<< " bytes, address-space limit " << limit.rlim_cur << " bytes\n";
#endif
	return 0;
}

int main(int argc, char** argv) {
	if (argc == 2 && std::string(argv[1]) == "--memory") return memoryRegression();
	{
		auto options = config(20);
		RupCounter counter(options); counter.init();
		if (!counter.prepare("* #variable= 3 #constraint= 3\n"
				"+1 x1 +1 x2 +1 x3 >= 1 ;\n"
				"+1 x1 +1 x2 +1 x3 >= 1 ;\n"
				"+1 x1 +1 x2 +1 x3 >= 1 ;\n") ||
				!counter.batchRemovals()) return 31;
	}
	for (const char* formula : {kPositive, kNegative, kCoefficients, kMultipleTriggers}) {
		GPMC::Configuration options = config(0);
		RupCounter counter(options);
		counter.init();
		if (!counter.prepare(formula) || !counter.removesFirst()) return 1;
	}
	{
		auto options = config(0);
		RupCounter counter(options);
		counter.init();
		if (!counter.prepare("* #variable= 4 #constraint= 2\n"
				"+1 x1 +1 x2 +1 x3 >= 2 ;\n"
				"+1 x2 +1 x3 +1 x4 >= 2 ;\n") ||
				!counter.noFalseDelete() || counter.simp_stats.rup_work != 0) return 32;
	}
	{
		GPMC::Configuration options = config(20);
		RupCounter counter(options);
		counter.init();
		if (!counter.prepare(kNoProof) || !counter.noFalseDelete()) return 2;
	}
	{
		GPMC::Configuration options = config(0);
		RupCounter counter(options);
		counter.init();
		if (!counter.prepare(kEquality) || !counter.equalityDirection()) return 3;
	}
	{
		GPMC::Configuration options = config(20);
		RupCounter counter(options);
		counter.init();
		if (!counter.prepare(kBranch) || !counter.branchRollback()) return 4;
	}
	{
		GPMC::Configuration options = config(20);
		RupCounter counter(options);
		counter.init();
		if (!counter.prepare(kReason) || !counter.liveReasonRollback()) return 5;
	}
	{
		GPMC::Configuration options = config(0);
		RupCounter counter(options);
		counter.init();
		if (!counter.prepare(kPositive) || !counter.overlayHelperBlocked()) return 6;
	}
	{
		GPMC::Configuration options = config(0);
		RupCounter counter(options);
		counter.init();
		if (!counter.prepare(kNoProof) || !counter.learnedIgnored()) return 7;
	}
	{
		GPMC::Configuration options = config(20);
		RupCounter counter(options);
		counter.init();
		if (!counter.prepare(scanFormula()) || !counter.scanAll()) return 8;
	}

	{
		GPMC::Configuration options = config(0, true);
		RupCounter counter(options);
		counter.init();
		if (!counter.prepare(kPositive) || !counter.ablationSkipsRup()) return 10;
	}
	{
		std::ostringstream formula;
		formula << "* #variable= 259 #constraint= 67\n"
				"+1 x1 +1 x3 >= 1 ;\n+1 x1 +1 x2 >= 1 ;\n+1 ~x2 +1 x3 >= 1 ;\n";
		for (int first = 4; first <= 256; first += 4)
			formula << "+1 x" << first << " +1 x" << first+1 << " +1 x" << first+2
					<< " +1 x" << first+3 << " >= 1 ;\n";
		auto options = config(0); RupCounter counter(options); counter.init();
		if (!counter.prepare(formula.str()) || !counter.scopedLocalProof()) return 20;
	}

	return 0;
}
