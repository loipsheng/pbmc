/*
Copyright (c) 2025 Grabtaxi Holdings Pte Ltd (GRAB), All rights reserved.

Use of this source code is governed by an MIT-style license that can be found in the LICENSE file
*/

#include <gmpxx.h>
#include "core/Counter.h"
#include "preprocessor/IFlowCutter.h"
#include "utils/Output.h"
#include <chrono>
#include "mtl/Sort.h"
#include "utils/System.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <algorithm>
#include <limits>
#include <numeric>
#include <stdexcept>

using namespace Glucose;
using namespace GPMC;

namespace {

Int checkedPBInt(const rs::BigCoef& value, const char* operation) {
	const rs::BigCoef min_value = std::numeric_limits<Int>::min();
	const rs::BigCoef max_value = std::numeric_limits<Int>::max();
	if (value < min_value || value > max_value)
		throw std::invalid_argument(std::string("integer overflow while ") + operation);
	return value.convert_to<Int>();
}

void printLpTime(const char* name, double total, double glpk) {
	printf("c o %s GLPK time = %.9f s\n", name, glpk);
	printf("c o %s other time = %.9f s\n", name, std::max(0.0, total - glpk));
}

} // namespace


/**************************************************************************************************/

/**
 * Implementation of PBcounter class below
*/

//=================================================================================================
// Constructor

PBcounter::PBcounter(Configuration& options)
	: config(options.cntr), tdconfig(options.td), on_bj(options.cntr.backjump) {
	cmpmgr.setConfig(options.cm);
}
//=================================================================================================
// Load instance
void PBcounter::load(std::istream& in)
{
	root_k = {};
	const bool needs_k = config.needsRootK();
	pbins.load(in, needs_k || !config.disabled(SimpRule::RIRLP) || detailedOutput());
	if (needs_k)
		root_k.compute(pbins.root);

	progress = LOADED;
}
//=================================================================================================
// Preprocessing
SimpResult PBcounter::simplifyNode(rs::CeSuper& native_conflict)
{
	if (simp_node_.begin(&cmpmgr.topComponent(), trail, trail_lim))
		simp_stats.nodes++;
	struct Running {
		bool& active;
		explicit Running(bool& value) : active(value) { active = true; }
		~Running() { active = false; }
	} running(simp_active_);

	simp_stats.calls++;
	const double start = cpuTime();
	const auto wall_start = std::chrono::steady_clock::now();
#ifndef NDEBUG
	validateRows(true);
	simp_rows_.validate(decisionLevel());
#endif
	const size_t assigned_before = trail.size();
	SimpResult result = Simplifier::run(*this, native_conflict);
#ifndef NDEBUG
	simp_rows_.validate(decisionLevel());
#endif
	simp_stats.seconds += cpuTime() - start;
	simp_stats.wall_seconds += std::chrono::duration<double>(
			std::chrono::steady_clock::now() - wall_start).count();

	switch(result.status) {
	case SimpStatus::UNCHANGED:
		if (trail.size() != assigned_before) ++simp_stats.changed;
		break;
	case SimpStatus::IMPLIED:
	case SimpStatus::ROW_CHANGED:
	case SimpStatus::ROW_REMOVED:
		simp_stats.changed++;
		break;
	case SimpStatus::CONFLICT:
		if (!native_conflict) {
			++simp_stats.conflicts;
			result.visit = simp_stats.calls;
			conflict_visit_ = {result.visit, cmpmgr.topComponent().scope(), simp_rows_.changes(),
					simp_rows_.undos(), trail.size(), rs::stats.NTRAILPOPS};
		}
		break;
	}
	return result;
}

std::vector<PBconstraint> PBcounter::residualRows() {
	std::vector<PBconstraint> rows;
	for (const auto& info : rows_) {
		auto row = Simplifier::current(*this, info);
		if (row.open) rows.push_back(std::move(row.content));
	}
	return rows;
}

rs::CeArb PBcounter::makeCe(const PBconstraint& row) {
	if (row.lits.size() != row.coeffs.size())
		throw std::invalid_argument("PB row has mismatched literal and coefficient counts");
	rs::CeArb ce = this->cePools.takeArb();
	for (size_t i = 0; i < row.lits.size(); ++i) {
		if (row.coeffs[i] <= 0)
			throw std::invalid_argument("canonical PB row contains a non-positive coefficient");
		ce->addLhs(rs::BigCoef(row.coeffs[i]), static_cast<rs::Lit>(row.lits[i]));
	}
	ce->addRhs(rs::BigCoef(row.rhs));
	return ce;
}

PBconstraint PBcounter::contentOf(
		const rs::CeArb& ce, SourceRowID source) const {
	PBconstraint result;
	result.constraintId = static_cast<Int>(source);
	result.rhs = checkedPBInt(ce->getDegree(), "recording canonical PB degree");
	for (rs::Var var : ce->vars) {
		const rs::Lit lit = ce->getLit(var);
		if (lit == 0) continue;
		result.lits.push_back(lit);
		result.coeffs.push_back(
				checkedPBInt(ce->getCoef(lit), "recording canonical PB coefficient"));
	}
	result.sortDescendingCoeff();
	return result;
}

PBconstraint GPMC::snapshotConstraint(const rs::Constr& constraint, SourceRowID source) {
	PBconstraint result;
	result.constraintId = static_cast<Int>(source);
	result.rhs = checkedPBInt(constraint.degree(), "recording attached PB degree");
	for (size_t i = 0; i < constraint.size(); ++i) {
		result.lits.push_back(constraint.lit(i));
		result.coeffs.push_back(checkedPBInt(
				constraint.coef(i), "recording attached PB coefficient"));
	}
	result.sortDescendingCoeff();
	return result;
}

bool PBcounter::addDir(const PBconstraint& row, EqualityGroupID group,
		RowSide side, RowVersionID version, const rs::CeSuper& ce,
		RowInfo& result) {
	const size_t before = this->constraints.size();
	const std::pair<rs::ID, rs::ID> added =
			this->addConstraint(ce, rs::Origin::FORMULA);
	if (added.second == rs::ID_Unsat) return false;

	result.source = static_cast<SourceRowID>(row.constraintId);
	result.group = group;
	result.side = side;
	result.version = version;
	result.content = row;
	result.content.equals = false;

	if (added.second == rs::ID_Undef) {
		if (this->constraints.size() != before)
			throw std::logic_error("ROOT_TRUE PB row unexpectedly attached a constraint");
		result.state = RowState::ROOT_TRUE;
		result.solver_id = NO_SOLVER_ID;
		return true;
	}

	if (this->constraints.size() != before + 1)
		throw std::logic_error("attached PB row did not append exactly one constraint");
	const rs::CRef cr = this->constraints.back();
	const rs::Constr& attached = this->ca[cr];
	if (attached.id != added.second)
		throw std::logic_error("RoundingSat returned the wrong processed constraint ID");
	result.state = RowState::ATTACHED;
	result.solver_id = added.second;
	result.content = contentOf(attached, result.source);
	return true;
}

bool PBcounter::addEq(const PBconstraint& row) {
	const SourceRowID source = static_cast<SourceRowID>(row.constraintId);
	const EqualityGroupID group_id = groups_.size() + 1;
	const RowVersionID lower_version = rows_.size() + 1;
	const RowVersionID upper_version = rows_.size() + 2;

	rs::CeArb lower_ce = makeCe(row);
	rs::CeArb upper_ce = this->cePools.takeArb();
	lower_ce->copyTo(upper_ce);
	upper_ce->invert();

	PBconstraint lower_content = contentOf(lower_ce, source);
	PBconstraint upper_content = contentOf(upper_ce, source);
	RowInfo lower;
	RowInfo upper;
	if (!addDir(lower_content, group_id, RowSide::LOWER,
			lower_version, lower_ce, lower))
		return false;
	if (!addDir(upper_content, group_id, RowSide::UPPER,
			upper_version, upper_ce, upper))
		return false;

	EqGroup group;
	group.id = group_id;
	group.source = source;
	group.lower = lower_version;
	group.upper = upper_version;
	group.revision = 0;
	rows_.push_back(std::move(lower));
	rows_.push_back(std::move(upper));
	groups_.push_back(group);
	return true;
}

bool PBcounter::addRows() {
	solver_slots_.clear();
	rows_.clear();
	groups_.clear();
	for (const PBconstraint& original : pbins.preparedRows) {
		if (original.constraintId <= 0)
			throw std::logic_error("canonical PB row is missing its source identity");
		if (original.equals) {
			if (!addEq(original)) return false;
		} else {
			const RowVersionID version = rows_.size() + 1;
			rs::CeArb ce = makeCe(original);
			PBconstraint content = contentOf(
					ce, static_cast<SourceRowID>(original.constraintId));
			RowInfo row;
			if (!addDir(content, NO_EQUALITY_GROUP, RowSide::SINGLE,
					version, ce, row))
				return false;
			rows_.push_back(std::move(row));
		}
	}

	validateRows(false);
	return true;
}

const RowInfo& PBcounter::rowInfo(RowVersionID version) const {
	// addRows()/addEq() assign immutable, consecutive one-based versions.
	if (version == NO_ROW_VERSION || version > rows_.size() ||
			rows_[version - 1].version != version)
		throw std::logic_error("unknown or misplaced PB row version");
	return rows_[version - 1];
}

rs::CRef PBcounter::solverRef(RowVersionID version) const {
	const RowInfo& row = rowInfo(version);
	if (row.state == RowState::ROOT_TRUE) return rs::CRef_Undef;

	auto found = solver_slots_.find(row.solver_id);
	if (found != solver_slots_.end() && found->second < this->constraints.size()) {
		const rs::CRef cr = this->constraints[found->second];
		if (this->ca[cr].id == row.solver_id) return cr;
	}
	// reduceDB() can remove/reorder entries. Check the logical ID on every
	// hit and rebuild lazily when a slot becomes stale. garbage_collect()
	// only relocates CRefs, which are always read from the live vector above.
	solver_slots_.clear();
	solver_slots_.reserve(this->constraints.size());
	for (size_t i = 0; i < this->constraints.size(); ++i)
		if (!solver_slots_.emplace(this->ca[this->constraints[i]].id, i).second)
			throw std::logic_error("duplicate RoundingSat logical constraint ID");
	found = solver_slots_.find(row.solver_id);
	if (found == solver_slots_.end())
		throw std::logic_error("attached PB row has no live RoundingSat constraint");
	return this->constraints[found->second];
}

void PBcounter::validateRows(bool component_bound) const {
	// Immutable, dense row and group IDs let us check membership once per
	// row instead of searching the whole formula for each equality.
	for (size_t i = 0; i < rows_.size(); ++i) {
		const auto& row = rows_[i];
		if (row.version != i + 1) throw std::logic_error("misplaced PB row version");
		if (row.group != NO_EQUALITY_GROUP) {
			const auto& group = groups_.at(row.group - 1);
			if (group.id != row.group || (group.lower != row.version && group.upper != row.version))
				throw std::logic_error("unexpected equality group member");
		}
		const rs::CRef cr = solverRef(row.version);
		if (row.state == RowState::ROOT_TRUE) {
			if (cr != rs::CRef_Undef || row.solver_id != NO_SOLVER_ID)
				throw std::logic_error("ROOT_TRUE row has an active solver binding");
			if (component_bound && cmpmgr.hasRowBind(row.version))
				throw std::logic_error("ROOT_TRUE row has a component binding");
		} else {
			if (cr == rs::CRef_Undef || this->ca[cr].id != row.solver_id)
				throw std::logic_error("attached row has an invalid solver binding");
			if (component_bound && !cmpmgr.validRowBind(row.version, row.solver_id))
				throw std::logic_error("attached row has an invalid component binding");
		}
	}
	for (const EqGroup& group : groups_) {
		const auto& lower = rowInfo(group.lower);
		const auto& upper = rowInfo(group.upper);
		if (!validGroupPair(group, lower, upper))
			throw std::logic_error("invalid published equality group");
		if (component_bound && lower.state == RowState::ATTACHED && upper.state == RowState::ATTACHED) {
			const auto& low = cmpmgr.rowBind(lower.version);
			const auto& high = cmpmgr.rowBind(upper.version);
			if (low.equality_mate != high.clid || high.equality_mate != low.clid)
				throw std::logic_error("inconsistent component equality pair");
		}
	}
}


//=================================================================================================
void PBcounter::syncAssign() {
	for (int v = 1; v < Pos.size(); ++v)
		assigns[v - 1] = Pos[v] == rs::INF ? l_Undef : (trail[Pos[v]] > 0 ? l_True : l_False);
}

void PBcounter::copyPBInsPhase() {
	if (!config.useCoeffPhase) return;
	for (int i = 0; i < pbins.phase.size(); ++i)
		phase[i + 1] = pbins.phase[i] > 0 ? i + 1 : -(i + 1);
}

template <typename V_data>
void PBcounter::checkpointVector(std::vector<V_data> &source, std::vector<V_data> &target) {
	for (int i=0; i < source.size(); i++) {
		if (i >= target.size()) {
			target.emplace_back(source[i]);
			continue;
		}
		if (!(source[i] == target[i])) {
			target[i] = source[i];
		}
	}
	while (target.size() > source.size()) {
		target.pop_back();
	}
}

//=================================================================================================
// RS solver modified methods:

// RoundingSat's processLearnedStack can jump without restoring the counting stack.
rs::CRef PBcounter::propagateWatched(bool probing) {
	while (qhead < (int)trail.size()) {
		rs::Lit p = trail[qhead++];
		std::vector<rs::Watch>& ws = adj[-p];
		for (int it_ws = 0; it_ws < (int)ws.size(); ++it_ws) {
			int idx = ws[it_ws].idx;
			if (idx < 0 && rs::isTrue(Level, idx + rs::INF)) {
				assert(dynamic_cast<rs::Clause*>(&(ca[ws[it_ws].cref])) != nullptr);
				continue;
			}  // blocked literal check
			rs::CRef cr = ws[it_ws].cref;
			rs::WatchStatus wstat = checkForPropagation(cr, ws[it_ws].idx, -p);
			if (wstat == rs::WatchStatus::DROPWATCH)
				rs::aux::swapErase(ws, it_ws--);
			else if (wstat == rs::WatchStatus::CONFLICTING) {  // clean up current level and stop propagation
				++rs::stats.NTRAILPOPS;
				for (int i = 0; i <= it_ws; ++i) {
					const rs::Watch& w = ws[i];
					if (w.idx >= rs::INF) ca[w.cref].undoFalsified(w.idx);
				}
				--qhead;
				rs::Constr& C = ca[cr];
				// A speculative probe restores assignments and leaves heuristic state alone.
				if (!probing && !C.isLocked()) {
					cBumpActivity(C);
					recomputeLBD(C);
				}

				rs::stats.NENCFORMULA += C.getOrigin() == rs::Origin::FORMULA;
				rs::stats.NENCLEARNED += C.getOrigin() == rs::Origin::LEARNED;
				rs::stats.NENCBOUND += (C.getOrigin() == rs::Origin::LOWERBOUND || C.getOrigin() == rs::Origin::UPPERBOUND ||
									C.getOrigin() == rs::Origin::HARDENEDBOUND);
				rs::stats.NENCCOREGUIDED += C.getOrigin() == rs::Origin::COREGUIDED;
				rs::stats.NLPENCGOMORY += C.getOrigin() == rs::Origin::GOMORY;
				rs::stats.NLPENCLEARNEDFARKAS += C.getOrigin() == rs::Origin::LEARNEDFARKAS;
				rs::stats.NLPENCFARKAS += C.getOrigin() == rs::Origin::FARKAS;

				// BICP calls this routine under temporary assumptions. Only real
				// search failures contribute to persistent heuristic history.
				if (!probing) cmpmgr.bumpHeuristicConflict(C.id);
				return cr;
			}
		}
	}
	return rs::CRef_Undef;
}

rs::CeSuper PBcounter::runPropagationWithoutLearnt(bool /*onlyUnitPropagation*/) {
	const auto conflict = propagateWatched(false);
	return conflict == rs::CRef_Undef ? rs::CeNull() : ca[conflict].toExpanded(cePools);
}

//=================================================================================================
// Major methods:
bool PBcounter::countModels()
{

	if (progress != READY_TO_COUNT) {
		printf("c o The instance is not ready for counting or was already counted.\n");
		return false;
	}

	import(); 
	count_main();
	// cancelUntil(0);
	backjumpTo(0);

	progress = rs::asynch_interrupt ? FAILED : COMPLETED;
	return !rs::asynch_interrupt;
}

void PBcounter::count_main()
{
	int          backtrack_level;
	vector<rs::CeSuper> out_constraint_vec;

	btStateT bstate = RESOLVED;
	limlevel = 0;
	pending_learned_.clear();
	numeric_overlay_level_ = rs::INF;
	numeric_reasons_ = false;
	simp_rows_.clear();
	simp_node_.clear();
	simp_dirty_.clear();
	simp_sc_.clear();
	validateRows(false);
	cmpmgr.init(nVars(), this->constraints, this->ca, rows_, &simp_rows_);
	validateRows(true);

	for(;;) {
		assert(!cmpmgr.topDecision().hasUnprocessedSplitComp());
		if(rs::asynch_interrupt) return;

		rs::CeSuper confl = runPropagationWithoutLearnt(true);

		const bool excluded = !confl && excludedByLearned(confl);
		SimpResult simplified;
		if (!confl && !excluded) simplified = simplifyNode(confl);

		if (excluded) {
			// The saved proof already excludes this sibling. Do not analyze it again.
			bstate = closeBranch();
		} else if (confl) {
			++conflicts;
			++rs::stats.NCONFL; // drives RoundingSat's learned database cleanup

			if(decisionLevel() == 0) break;

			out_constraint_vec.clear();

			bool suc = analyzePBMC2(confl, out_constraint_vec, backtrack_level);
			if(!suc) {
				nanalysis_fallbacks++;
				// Native conflict proves this branch impossible, but analysis did
				// not produce an attachable constraint. Do not restart it unchanged.
				bstate = finishZero();
			} else {
				assert(out_constraint_vec.size() == 1);
				rs::CeSuper learned = out_constraint_vec.back();
				out_constraint_vec.pop_back();
				bstate = ResolveWithoutLit(backtrack_level, learned);

				vDecayActivity();
				cDecayActivity();
			}
		} else if(simplified.status == SimpStatus::CONFLICT) {
			bstate = resolveSimplification(simplified);
		} else {
			// NO CONFLICT
			assert(!cmpmgr.topDecision().hasUnprocessedSplitComp());

			// SPLIT THE CURRENT COMPONENT
			syncAssign(); // syncing assign with current Pos and trail for splitComponent below
			int nsplitcomps = cmpmgr.splitComponent(assigns);
			simp_node_.clear(); // decomposition starts a new component visit
			if(nsplitcomps < 0) {
				bstate = closeBranch(); // Exact zero returned by component cache.
			} else if(nsplitcomps == 0) {
				// NO NEW COMPONENT (#MODELS of the current component is found)
				cmpmgr.topDecision().increaseModels((mpz_class)1, true);
				bstate = backtrack();
			}
			else {
				bstate = GO_TO_NEXT_COMP;
			}
		}

		if(bstate == EXIT) break;
		else if(bstate == RESOLVED) continue;


		// cleanup from rs solver
		if (rs::stats.NCONFL >= (rs::stats.NCLEANUP + 1) * nconfl_to_reduce) {
			++rs::stats.NCLEANUP;
			reduceDB(true); // fixed BRS/row identities keep original formula reasons alive
			while (rs::stats.NCONFL >= rs::stats.NCLEANUP * nconfl_to_reduce) nconfl_to_reduce += rs::options.dbCleanInc.get();
		}

		// Both routes to this decision already synchronized assigns: splitComponent
		// uses the current trail, and cancelCurDL restores it before visiting a sibling.
		Var dec_var = cmpmgr.pickBranchVar(activity, exscore, assigns);
		decisions++;

		decide(phase.at(dec_var + 1));
		cmpmgr.pushDecision(trail.size());
	}
	sat = cmpmgr.topDecision().hasModel();
	npmodels = cmpmgr.topDecision().totalModels();
}

bool PBcounter::analyzePBMC2(rs::CeSuper conflict, vector<rs::CeSuper>& out_learnt, int& out_btlevel) {
	assert(conflict->hasNegativeSlack(Level));

	if (logger) logger->logComment("Analyze", rs::stats);
	rs::stats.NADDEDLITERALS += conflict->vars.size();

	rs::CeSuper confl = prepareConflictConstraint(conflict);
	confl->sortInDecreasingCoefOrder(); // so that asserts in getAssertionLevel() are correct
	assignActiveSet(confl);

	int sim_decision_level = decisionLevel();
	checkpointVector(_Level, _Sim_Level); // cloning _Level to _Sim_Level
	checkpointVector(Pos, sim_Pos); // cloning Pos to sim_Pos
	int dl_trail_sim_idx_pointer_start = trail_lim[sim_decision_level-1];
	int trail_end_sim_idx_pointer = trail.size() -1;
	while (sim_decision_level > 0) {
		dl_trail_sim_idx_pointer_start = trail_lim[sim_decision_level-1];
		rs::Lit l = trail[trail_end_sim_idx_pointer];
		if (confl->hasLit(-l)) {
			assert(confl->hasNegativeSlack(Sim_Level));
			rs::AssertionStatus status = confl->isAssertingBefore(Sim_Level, sim_decision_level);
			// Conflict constraint could now be asserting after removing some assignments.
			if (status == rs::AssertionStatus::ASSERTING) break;
			// Constraint is already falsified by before last decision on trail.
			else if (status == rs::AssertionStatus::FALSIFIED) {
				assert(sim_decision_level >= 0);
				for (int i = dl_trail_sim_idx_pointer_start; i < trail.size(); i++) {
					rs::Lit c_lit = trail[i];
					rs::Var c_var = rs::toVar(c_lit);
					if (Sim_Level[c_lit] == rs::INF && sim_Pos[c_var] == rs::INF) {
						break; // break for loop, reached previous round simulated remove
					}
					Sim_Level[c_lit] = rs::INF;
					sim_Pos[c_var] = rs::INF;
				}
				trail_end_sim_idx_pointer = dl_trail_sim_idx_pointer_start - 1;
				sim_decision_level--;
				continue;
			}

			rs::Constr& reasonC = getReasonConstraint(l);
			reasonC.resolveWith(confl, l, &actSet, *this, sim_Pos, Sim_Level); // resolve with simulated state
		}
		assert(!(sim_decision_level < 0));
		rs::Var v = rs::toVar(l);
		Sim_Level[l] = rs::INF;
		sim_Pos[v] = rs::INF;
		trail_end_sim_idx_pointer--;
		if (dl_trail_sim_idx_pointer_start > trail_end_sim_idx_pointer) {
			sim_decision_level--;
		}
	}
	bumpLiteralActivity();

	if(sim_decision_level <= 0) {
		// cannot be resolved, failure
		out_btlevel = 0; // restart
		return false;
	}

	assert(confl->hasNegativeSlack(Sim_Level));

	rs::CeSuper learned = confl->clone(cePools);
	learned->orig = rs::Origin::LEARNED;
	
	learned->removeUnitsAndZeroes(Sim_Level, sim_Pos);
	learned->sortInDecreasingCoefOrder();
	int assertionLevel = learned->getAssertionLevel(Sim_Level, sim_Pos); 
	if (assertionLevel < 0) {
		out_btlevel = 0;
		return false; // failed
	}
	out_btlevel = assertionLevel;
	out_learnt.push_back(learned);
	return true;
}


void PBcounter::bjResolve(int level) {
	if (auto* db = cmpmgr.scopeNogoods())
		for (int i = decisionLevel(); i > level; --i)
			db->wakeOnUndo(trail[trail_lim[i - 1]]);
	backjumpTo(level); // this is roundingsat backtrack function
	cmpmgr.backjumpTo(level); // backjumpto is the component manager's backtrack function
	cmpmgr.removeCachePollutions();
	cmpmgr.topDecision().increaseModels((mpz_class)0, false);	// reset
}

bool PBcounter::attachLearned(rs::CeSuper constraint, int assertion_level) {
	if (constraint->hasNegativeSlack(Level))
		throw std::logic_error("learned PB constraint conflicts at the actual attachment level");
	constraint->heuristicWeakening(Level, Pos, rs::stats);
	constraint->postProcess(Level, Pos, false, rs::stats);
	if (constraint->isTautology()) return false;
	rs::Constr& row = ca[attachConstraint(constraint, false)];
	if (assertion_level < rs::INF) recomputeLBD(row);
	else row.setLBD(row.size());
	cBumpActivity(row);
	return true;
}

// Only the counting loop may consume deferred learning, never a BICP probe.
bool PBcounter::excludedByLearned(rs::CeSuper& conflict) {
	const int depth = decisionLevel();
	while (!pending_learned_.empty() && pending_learned_.begin()->first >= depth) {
		auto saved = pending_learned_.extract(pending_learned_.begin());
		if (saved.mapped().scope != cmpmgr.topComponent().scope()) continue;
		auto row = saved.mapped().row->toExpanded(cePools);
		row->removeUnitsAndZeroes(Level, Pos);
		if (row->isTautology()) continue;
		if (std::any_of(row->vars.begin(), row->vars.end(), [&](rs::Var v) {
			return Pos[v] == rs::INF && !cmpmgr.topComponent().containsVariable(v);
		})) continue;
		if (row->hasNegativeSlack(Level)) {
			// A protected ancestor can still falsify the proof after a flip.
			if (depth > 0) {
				saved.key() = depth - 1;
				pending_learned_.insert(std::move(saved));
			}
			++nchrono_pruned;
			return true;
		}
		row->sortInDecreasingCoefOrder();
		const int level = row->getAssertionLevel(Level, Pos);
		if (level < depth) {
			// Attaching above the assertion level could lose an implication on undo.
			saved.key() = level;
			pending_learned_.insert(std::move(saved));
			continue;
		}
		if (!attachLearned(row, level)) continue;
		++nchrono_attached;
		conflict = runPropagationWithoutLearnt(true);
		if (conflict) return false;
	}
	// Decision watches see assignments made by the depth-triggered PB rows.
	return excludedBySimplification(conflict);
}

const PBconstraint* PBcounter::conflictPremise(RowVersionID id, int& prefix) const {
	const auto& binding = cmpmgr.rowBind(id);
	if (!simp_dirty_.rows.at(binding.clid).in_scope)
		throw std::logic_error("conflict premise outside current component");
	const auto* overlay = simp_rows_.find(id);
	if (!overlay) return &rowInfo(id).content;
	if (!overlay->active || overlay->level > decisionLevel())
		throw std::logic_error("inactive simplification premise");
	if (numeric_reasons_ || numeric_overlay_level_ != rs::INF) return nullptr;
	prefix = std::max(prefix, overlay->level);
	return &overlay->content;
}

// Sum the premises once for a conflict or an entire batch of SB-LP bounds.
// Each residual row can be divided by its GCD and rounded up before summing.
// Flatten negative literals into constants so each Boolean has one weight.
bool PBcounter::collectRowSumFacts(const std::vector<RowVersionID>& rows, int& prefix,
		std::vector<rs::Lit>& facts, bool opposite, std::unordered_map<rs::Var, rs::Lit>* forced) const {
	if (opposite && rows.size() != 2) return false;
	std::unordered_map<rs::Var, rs::BigVal> weights;
	rs::BigVal demand = 0;
	for (const auto id : rows) {
		const auto* row = conflictPremise(id, prefix);
		if (!row) return false;
		rs::BigVal gap = row->rhs;
		Int divisor = 0;
		for (size_t i = 0; i < row->lits.size(); ++i) {
			const rs::Lit l = row->lits[i];
			if (rs::isTrue(Level, l)) gap -= row->coeffs[i];
			else if (divisor != 1 && Pos[rs::toVar(l)] == rs::INF) divisor = std::gcd(divisor, row->coeffs[i]);
		}
		if (gap <= 0 || !divisor) return false;
		demand += (gap - 1) / divisor + 1;
		for (size_t i = 0; i < row->lits.size(); ++i) {
			const rs::Lit l = row->lits[i];
			const auto v = rs::toVar(l);
			// Integral substitutions commute with rounding, so opposite
			// terms may cancel even when the variable has been assigned.
			if (row->coeffs[i] % divisor) {
				if (rs::isFalse(Level, l)) facts.push_back(-l);
				continue;
			}
			const Int weight = row->coeffs[i] / divisor;
			if (rs::isTrue(Level, l)) demand += weight;
			if (l < 0) demand -= weight;
			// RPR already compared the complete primitive directions. Opposite
			// open terms cancel, leaving just the constant accounted for above.
			if (!opposite || Pos[v] != rs::INF) weights[v] += l > 0 ? weight : -weight;
		}
	}
	const auto fixed = facts.size();
	for (const auto& [v, weight] : weights) {
		if (weight == 0) continue;
		if (weight > 0) demand -= weight;
		const rs::Lit maximizing = weight > 0 ? v : -v;
		if (rs::isFalse(Level, maximizing)) {
			facts.push_back(-maximizing);
			demand += weight > 0 ? weight : -weight;
		}
	}
	if (!forced) {
		// An assignment can be released if restoring its whole contribution
		// still leaves a strict deficit. Keep non-divisible terms above intact.
		if (demand > 1) {
			auto keep = facts.begin() + fixed;
			for (auto it = keep; it != facts.end(); ++it) {
				const auto& weight = weights.at(rs::toVar(*it));
				const rs::BigVal gain = weight > 0 ? weight : -weight;
				if (gain < demand) demand -= gain;
				else *keep++ = *it;
			}
			facts.erase(keep, facts.end());
		}
		return demand > 0;
	}
	if (demand > 0) return false;
	// demand = D - U. Losing more than U - D forces the maximizing sign.
	for (const auto& [v, weight] : weights)
		if (Pos[v] == rs::INF && (weight > -demand || weight < demand))
			forced->emplace(v, weight > 0 ? v : -v);
	return !forced->empty();
}

bool PBcounter::decisionSupport(std::vector<rs::Lit> facts, int prefix,
		std::vector<rs::Lit>& decisions) {
	decisions.reserve(prefix);
	for (int i = 0; i < prefix; ++i) decisions.push_back(trail[trail_lim[i]]);
	return facts.empty() || appendDecisionFacts(std::move(facts), decisions, prefix);
}

// Build a clause as its forbidden conjunction of true, signed global decisions.
// The simplifier still owns the live row versions here. Only literal values
// survive rollback. No ClID, local LP column or solver offset is retained.
std::vector<rs::Lit> PBcounter::explainSimplification(const SimpResult& result) {
	const auto kind = result.conflict;
	if (!config.simplify_learning || !decisionLevel()) return {};
	if (kind == ConflictKind::None) return {};

	std::vector<rs::Lit> facts;
	int prefix = 0;
	if (kind == ConflictKind::BicpOpposite) {
		// A traced proof has already discharged both assumptions and checked
		// each reason. Only the untraced fallback needs a clean whole prefix.
		for (auto literal : {result.pivot, result.first_probe, result.second_probe}) {
			if (!literal || !cmpmgr.topComponent().containsVariable(rs::toVar(literal)) ||
					Pos[rs::toVar(literal)] != rs::INF) return {};
		}
		if (!result.probe_decisions.empty()) {
			for (const auto literal : result.probe_decisions) {
				const int level = Level[literal];
				if (level <= 0 || level > decisionLevel() || trail[trail_lim[level - 1]] != literal)
					throw std::logic_error("temporary BICP assumption in learned decisions");
			}
			return result.probe_decisions;
		}
		if (numeric_reasons_ || numeric_overlay_level_ != rs::INF) return {};
		prefix = decisionLevel();
	} else if (kind == ConflictKind::RprBounds || result.lpConflict()) {
		if (!collectRowSumFacts(result.conflict_rows, prefix, facts, kind == ConflictKind::RprBounds))
			return {};
	} else {
		const bool pair = kind == ConflictKind::BrsOpposite;
		if (result.conflict_rows.size() != (pair ? 2u : 1u) || pair != (result.pivot != 0)) return {};
		if (pair && Pos[rs::toVar(result.pivot)] != rs::INF) return {};
		rs::Lit pivot = result.pivot;
		for (auto id : result.conflict_rows) {
			const auto* row = conflictPremise(id, prefix);
			if (!row) return {};
			rs::BigVal slack = -rs::BigVal(row->rhs);
			for (size_t j = 0; j < row->lits.size(); ++j)
				if (row->lits[j] != pivot) slack += row->coeffs[j];
			for (size_t j = 0; slack >= 0 && j < row->lits.size(); ++j)
				if (rs::isFalse(Level, row->lits[j])) {
					facts.push_back(-row->lits[j]);
					slack -= row->coeffs[j];
				}
			if (slack >= 0) return {};
			pivot = -pivot;
		}
	}

	std::vector<rs::Lit> decisions;
	if (!decisionSupport(std::move(facts), prefix, decisions)) return {};
	std::sort(decisions.begin() + prefix, decisions.end(),
			[&](rs::Lit a, rs::Lit b) { return Level[a] < Level[b]; });
	return decisions;
}

bool PBcounter::appendReasonFacts(const rs::Constr& row, rs::Lit pivot, int before,
		std::vector<rs::Lit>& facts) const {
	return reasonForces(row, pivot, [&](rs::Lit l) {
		if (!rs::isFalse(Level, l) || Pos[rs::toVar(l)] >= before) return false;
		facts.push_back(-l);
		return true;
	});
}

// Reuse RoundingSat's scratch set between propagation calls. Trail positions
// are unique within a traversal, even for a component with sparse global IDs.
bool PBcounter::appendDecisionFacts(std::vector<rs::Lit> facts, std::vector<rs::Lit>& decisions,
		int prefix, rs::Lit assumption) {
	assert(tmpSet.isEmpty());
	struct ClearSeen {
		rs::IntSet& set;
		~ClearSeen() { set.clear(); }
	} clear{tmpSet};
	bool discharged = !assumption;
	while (!facts.empty()) {
		const auto p = facts.back();
		facts.pop_back();
		const int level = Level[p];
		if (level == rs::INF || (level == 0 && numeric_reasons_)) return false;
		if (level <= prefix) continue;
		const auto v = rs::toVar(p);
		const int pos = Pos[v];
		if (tmpSet.has(pos)) continue;
		tmpSet.add(pos);
		if (pos == trail_lim[level - 1]) {
			if (p == assumption) discharged = true;
			else decisions.push_back(p);
			continue;
		}
		// ProbeScope swaps out the real reasons while the temporary level is live.
		const auto ref = assumption && pos < trail_lim.back() ? bicp_reasons_[v] : Reason[v];
		if (ref == rs::CRef_Undef || !appendReasonFacts(ca[ref], p, pos, facts)) return false;
	}
	return discharged;
}

// Both chronological promotion and a protected jump use the same proven
// clause. Its decisions are distinct, with unit coefficients and no root facts.
void PBcounter::attachDecisionProof(const std::vector<rs::Lit>& proof, bool asserting) {
	auto clause = cePools.take32();
	for (auto d : proof) clause->addLhs(1, -d);
	clause->addRhs(1);
	clause->orig = rs::Origin::LEARNED;
	if (!attachLearned(clause, asserting ? decisionLevel() : rs::INF))
		throw std::logic_error("tautological decision proof");
	++rs::stats.NCONFL;
}

// A saved proof forbids the conjunction of its signed decisions. Attach its
// negation only with two open watches, or at the exact unit assertion level.
bool PBcounter::excludedBySimplification(rs::CeSuper& conflict) {
	auto* db = cmpmgr.scopeNogoods();
	const int depth = decisionLevel();
	if (!db || !depth) return false;
	const auto& component = cmpmgr.topComponent();
	for (rs::Lit trigger : {0, trail[trail_lim.back()]}) {
		while (auto entry = db->take(trigger)) {
			const auto& proof = entry.mapped();
			rs::Lit missing = 0;
			int open = 0;
			bool at_depth = false;
			for (auto i = proof.rbegin(); i != proof.rend(); ++i) {
				const int level = Level[*i];
				if (level > 0 && level != rs::INF && trail[trail_lim[level - 1]] == *i) {
					at_depth |= level == depth;
					continue;
				}
				missing = *i;
				const auto v = rs::toVar(missing);
				if (Pos[v] != rs::INF || !component.containsVariable(v)) {
					open = 0;
					break;
				}
				++open;
			}
			if (!missing) {
				db->rewatch(std::move(entry), 0);
				++simp_stats.learned_pruned;
				return true;
			}
			if (!open || (open == 1 && !at_depth)) {
				db->rewatch(std::move(entry), missing);
				continue;
			}

			attachDecisionProof(proof, open == 1);
			db->release(std::move(entry));
			++simp_stats.learned_attached;
			if (open == 1) {
				conflict = runPropagationWithoutLearnt(true);
				if (conflict) return false;
			}
		}
	}
	return false;
}

btStateT PBcounter::resolveSimplification(const SimpResult& result) {
	const auto& visit = conflict_visit_;
	if (simp_active_ || qhead != static_cast<int>(trail.size()) ||
			cmpmgr.topDecision().hasUnprocessedSplitComp() || result.status != SimpStatus::CONFLICT ||
			!result.visit || result.visit != visit.serial || result.visit != simp_stats.calls ||
			visit.scope != cmpmgr.topComponent().scope() || visit.trail_size != trail.size() ||
			visit.trail_pops != rs::stats.NTRAILPOPS || visit.changes != simp_rows_.changes() ||
			visit.undos != simp_rows_.undos())
		throw std::logic_error("simplification conflict outside a real search node");
	conflict_visit_.serial = 0;
	cmpmgr.bumpHeuristicRows(result.conflict_rows);
	auto proof = explainSimplification(result);
	if (result.lpConflict()) {
		if (proof.empty()) ++simp_stats.lp_local;
		else ++simp_stats.lp_learned;
	}
	if (proof.empty()) {
		++simp_stats.local_conflicts;
		return closeBranch();
	}
	++conflicts;
	++simp_stats.learned;
	simp_stats.learned_literals += proof.size();
	const auto scope = cmpmgr.topComponent().scope();
	// A decision clause has one literal per level. Its second-highest
	// level is the exact assertion level (zero for a unit).
	const int level = proof.size() == 1 ? 0 : Level[proof[proof.size() - 2]];
	const rs::Lit forced = -proof.back();
	if (canJump(level) && cmpmgr.decisionComponent(level).scope() == scope &&
			cmpmgr.decisionComponent(level).containsVariable(rs::toVar(forced))) {
		jumpAndRestore(level);
		attachDecisionProof(proof, true);
		assert(rs::isTrue(Level, forced));
		++simp_stats.learned_jumps;
		return RESOLVED;
	}
	const auto state = finishZero();
	if (state == RESOLVED && cmpmgr.topComponent().scope() == scope) {
		auto& db = cmpmgr.ensureScopeNogoods();
		db.watch(0, std::move(proof));
		simp_stats.peak_scope_proofs = std::max<uint64_t>(simp_stats.peak_scope_proofs, db.size());
	}
	return state;
}

bool PBcounter::canJump(int level) const {
	return on_bj && level >= limlevel && level < decisionLevel() - 1 &&
			static_cast<double>(level) / decisionLevel() < config.bj_threshold;
}

void PBcounter::jumpAndRestore(int level) {
	++nbackjumps;
	bjResolve(level);
	if (nbackjumps > nVars()) on_bj = false;
}

btStateT PBcounter::finishZero() {
	cmpmgr.topDecision().increaseModels((mpz_class)0, false);
	cmpmgr.removeCachePollutions();
	return backtrack();
}

btStateT PBcounter::ResolveWithoutLit(int bk_level, rs::CeSuper& constraint) {
	if (canJump(bk_level)) {
		jumpAndRestore(bk_level);
		attachLearned(constraint, bk_level);
		return RESOLVED;
	}

	const auto scope = cmpmgr.topComponent().scope();
	const auto state = finishZero();
	if (state == RESOLVED && cmpmgr.topComponent().scope() == scope)
		pending_learned_.emplace(decisionLevel(), PendingLearned{scope, constraint->toSimple()});
	return state;
}

btStateT PBcounter::closeBranch() {
	if(simp_active_ ||
			qhead != static_cast<int>(trail.size()) ||
			cmpmgr.topDecision().hasUnprocessedSplitComp())
		throw std::logic_error("branch closure requires a real MC node at fixpoint");

	// Proof premises must belong to this component under the real trail.
	// A probe or a conflict depending on another component is not sufficient.
	++conflicts;
	return finishZero();
}

btStateT PBcounter::backtrack() {
	if (decisionLevel() == 0)
		return EXIT;
	nchronological_backtracks++;
	for (;;) {
		assert(decisionLevel() > 0);
		assert(!cmpmgr.topDecision().hasUnprocessedSplitComp());

		if (cmpmgr.topDecision().isFirstBranch()) {
			// FirstBranch
			rs::Lit dlit = trail[trail_lim.back()];
			cancelCurDL();
			decide(-dlit);

			limlevel = decisionLevel();
			cmpmgr.topDecision().changeBranch(cmpmgr.cache().traversalSequence());
			return RESOLVED;
		} else {
			// SecondBranch
			cmpmgr.prevDecision().increaseModels(
					cmpmgr.topDecision().totalModels(), cmpmgr.topDecision().hasModel());
			cmpmgr.cacheModelCountOf(cmpmgr.topComponent().id(), cmpmgr.topDecision().totalModels());
			cmpmgr.eraseComponentStackID();

			if (auto* db = cmpmgr.scopeNogoods()) db->wakeOnUndo(trail[trail_lim.back()]);
			cancelCurDL();
			cmpmgr.popDecision();
			cmpmgr.popComponent();

			if (cmpmgr.topDecision().isUnSAT()) {
				while (cmpmgr.topDecision().hasUnprocessedSplitComp())
					cmpmgr.popComponent();
				cmpmgr.removeCachePollutions();
			} else if (cmpmgr.topDecision().hasUnprocessedSplitComp()) {
				limlevel = decisionLevel() + 1;
				return GO_TO_NEXT_COMP;
			}

			if (decisionLevel() == 0)
				return EXIT;
		}
	}

	assert(false);
	return EXIT;
}

void PBcounter::cancelCurDL() {
	backjumpTo(decisionLevel()-1);
	syncAssign();
}

void PBcounter::printStats() const
{
	if(detailedOutput()) {
		if(progress != INIT) {
			pbins.root.print();
			root_k.print(pbins.root);
			if (!config.disabled(SimpRule::RIRLP))
				printf("c o RIR-LP Kc               = %" PRIu64 "\n", pbins.root.kc);
		}
		if(progress == COMPLETED || progress == FAILED) {
			printf("c o [Statistics]\n");
			size_t equality_attached = 0;
			size_t equality_root_true = 0;
			for (const RowInfo& row : rows_) {
				if (row.group == NO_EQUALITY_GROUP) continue;
				if (row.state == RowState::ATTACHED) equality_attached++;
				else equality_root_true++;
			}
			printf("c o equality groups        = %zu (attached dirs %zu, root-true dirs %zu)\n",
					groups_.size(), equality_attached, equality_root_true);
			{
				printf("c o simplification baseline = BRS (native propagation + RIR)\n");
				printf("c o simplification ablation = %s\n", simplificationNames(config, false).c_str());
				printf("c o simplification calls    = %-11"PRIu64"\n", simp_stats.calls);
				printf("c o simplification changed  = %-11"PRIu64"\n", simp_stats.changed);
				printf("c o simplification conflict = %-11"PRIu64"\n", simp_stats.conflicts);
				printf("c o simplification learned  = %" PRIu64 "\n", simp_stats.learned);
				printf("c o learned decision terms  = %" PRIu64 "\n", simp_stats.learned_literals);
				printf("c o simplification jumps    = %" PRIu64 "\n", simp_stats.learned_jumps);
				printf("c o simplification attached = %" PRIu64 "\n", simp_stats.learned_attached);
				printf("c o simplification pruned   = %" PRIu64 "\n", simp_stats.learned_pruned);
				printf("c o simplification local    = %" PRIu64 "\n", simp_stats.local_conflicts);
				printf("c o LP conflict  learned    = %" PRIu64 "\n", simp_stats.lp_learned);
				printf("c o LP conflict  local      = %" PRIu64 "\n", simp_stats.lp_local);
				printf("c o peak scope proofs       = %" PRIu64 "\n", simp_stats.peak_scope_proofs);
				printf("c o proof budget slots      = %zu\n", cmpmgr.proofBudget().limit);
				printf("c o proof peak slots        = %zu\n", cmpmgr.proofBudget().peak);
				printf("c o proof budget skips      = %zu\n", cmpmgr.proofBudget().skipped);
				printf("c o simplification nodes    = %-11"PRIu64"\n", simp_stats.nodes);
				printf("c o Normalize row wakes     = %-11"PRIu64"\n", simp_stats.norm_wakes);
				printf("c o Normalize occurrences   = %-11"PRIu64"\n", simp_stats.norm_occurrences);
				printf("c o simplification time     = %.6f s\n", simp_stats.seconds);
				printf("c o LP backend              = GLPK\n");
				printf("c o fixed reason terms      = %" PRIu64 "\n", simp_stats.reason_terms);
				printf("c o fixed reasons shortened = %" PRIu64 "\n", simp_stats.reason_shortened);
				printf("c o fixed terms removed     = %" PRIu64 "\n", simp_stats.reason_removed);
				printf("c o BRS calls             = %-11"PRIu64"\n", simp_stats.brs_calls);
				printf("c o BRS implied           = %-11"PRIu64"\n", simp_stats.brs_implied);
				printf("c o BRS conflicts         = %-11"PRIu64"\n", simp_stats.brs_conflicts);
				printf("c o BRS rows              = %-11"PRIu64"\n", simp_stats.brs_rows);
				printf("c o BRS open              = %-11"PRIu64"\n", simp_stats.brs_open);
				printf("c o BRS satisfied         = %-11"PRIu64"\n", simp_stats.brs_satisfied);
				printf("c o BRS active rows         = %-11"PRIu64"\n", simp_stats.brs_active);
				printf("c o BRS row scans           = %-11"PRIu64"\n", simp_stats.brs_scans);
				printf("c o BRS reused checks       = %-11"PRIu64"\n", simp_stats.brs_reused);
				printf("c o BRS equality rows       = %-11"PRIu64"\n", simp_stats.brs_equality_rows);
				printf("c o BRS proposals           = %-11"PRIu64"\n", simp_stats.brs_proposals);
				printf("c o BRS removed rows        = %-11"PRIu64"\n", simp_stats.brs_removed_rows);
				printf("c o BRS commits             = %-11"PRIu64"\n", simp_stats.brs_commits);
				printf("c o BICP calls              = %-11"PRIu64"\n", simp_stats.bicp_calls);
				printf("c o BICP candidates         = %-11"PRIu64"\n", simp_stats.bicp_candidates);
				printf("c o BICP probes             = %-11"PRIu64"\n", simp_stats.bicp_probes);
				printf("c o BICP complete           = %-11"PRIu64"\n", simp_stats.bicp_complete);
				printf("c o BICP conflicts          = %-11"PRIu64"\n", simp_stats.bicp_conflicts);
				printf("c o BICP unknown            = %-11"PRIu64"\n", simp_stats.bicp_unknown);
				printf("c o BICP failed             = %-11"PRIu64"\n", simp_stats.bicp_failed);
				printf("c o BICP common             = %-11"PRIu64"\n", simp_stats.bicp_common);
				printf("c o BICP unsat              = %-11"PRIu64"\n", simp_stats.bicp_unsat);
				printf("c o BICP implied            = %-11"PRIu64"\n", simp_stats.bicp_implied);
				printf("c o BICP work               = %-11"PRIu64"\n", simp_stats.bicp_work);
				printf("c o BICP reused proofs      = %" PRIu64 "\n", simp_stats.bicp_reused);
				printf("c o BICP shortened proofs   = %" PRIu64 "\n", simp_stats.bicp_shortened);
				printf("c o BICP decisions removed  = %" PRIu64 "\n", simp_stats.bicp_removed);
				printf("c o SB-LP calls             = %-11"PRIu64"\n", simp_stats.sblp_calls);
				printf("c o SB-LP rows              = %-11"PRIu64"\n", simp_stats.sblp_rows);
				printf("c o SB-LP variables         = %-11"PRIu64"\n", simp_stats.sblp_variables);
				printf("c o SB-LP targets           = %-11"PRIu64"\n", simp_stats.sblp_targets);
				printf("c o SB-LP LP calls          = %-11"PRIu64"\n", simp_stats.sblp_lp_calls);
				printf("c o SB-LP sum fixed         = %" PRIu64 "\n", simp_stats.sblp_sum_fixed);
				printf("c o SB-LP candidates        = %-11"PRIu64"\n", simp_stats.sblp_candidates);
				printf("c o SB-LP numeric rejected  = %-11"PRIu64"\n", simp_stats.sblp_numeric_rejected);
				printf("c o SB-LP unknown           = %-11"PRIu64"\n", simp_stats.sblp_unknown);
				printf("c o SB-LP implied           = %-11"PRIu64"\n", simp_stats.sblp_implied);
				printf("c o SB-LP conflicts         = %-11"PRIu64"\n", simp_stats.sblp_conflicts);
				printf("c o SB-LP work              = %-11"PRIu64"\n", simp_stats.sblp_work);
				printf("c o SB-LP time              = %.6f s\n", simp_stats.sblp_seconds);
				printLpTime("SB-LP", simp_stats.sblp_seconds, simp_stats.sblp_glpk_seconds);
				printf("c o SC-LP calls             = %-11"PRIu64"\n", simp_stats.sclp_calls);
				printf("c o SC-LP conflicts        = %-11"PRIu64"\n", simp_stats.sclp_conflicts);
				printf("c o SC-LP rows              = %-11"PRIu64"\n", simp_stats.sclp_rows);
				printf("c o SC-LP target terms      = %-11"PRIu64"\n", simp_stats.sclp_terms);
				printf("c o SC-LP targets           = %-11"PRIu64"\n", simp_stats.sclp_targets);
				printf("c o SC-LP LP calls          = %-11"PRIu64"\n", simp_stats.sclp_lp_calls);
				printf("c o SC-LP candidates        = %-11"PRIu64"\n", simp_stats.sclp_candidates);
				printf("c o SC-LP numeric rejected  = %-11"PRIu64"\n", simp_stats.sclp_numeric_rejected);
				printf("c o SC-LP unknown           = %-11"PRIu64"\n", simp_stats.sclp_unknown);
				printf("c o SC-LP coefficients      = %-11"PRIu64"\n", simp_stats.sclp_coefficients);
				printf("c o SC-LP commits           = %-11"PRIu64"\n", simp_stats.sclp_commits);
				printf("c o SC-LP work              = %-11"PRIu64"\n", simp_stats.sclp_work);
				printf("c o SC-LP time              = %.6f s\n", simp_stats.sclp_seconds);
				printLpTime("SC-LP", simp_stats.sclp_seconds, simp_stats.sclp_glpk_seconds);
				printf("c o RIR-LP calls            = %-11"PRIu64"\n", simp_stats.rirlp_calls);
				printf("c o RIR-LP rows             = %-11"PRIu64"\n", simp_stats.rirlp_rows);
				printf("c o RIR-LP equality rows    = %-11"PRIu64"\n", simp_stats.rirlp_equality_rows);
				printf("c o RIR-LP targets          = %-11"PRIu64"\n", simp_stats.rirlp_targets);
				printf("c o RIR-LP LP calls         = %-11"PRIu64"\n", simp_stats.rirlp_lp_calls);
				printf("c o RIR-LP candidates       = %-11"PRIu64"\n", simp_stats.rirlp_candidates);
				printf("c o RIR-LP numeric rejected = %-11"PRIu64"\n", simp_stats.rirlp_numeric_rejected);
				printf("c o RIR-LP unknown          = %-11"PRIu64"\n", simp_stats.rirlp_unknown);
				printf("c o RIR-LP revalidations    = %-11"PRIu64"\n", simp_stats.rirlp_revalidations);
				printf("c o RIR-LP removed rows     = %-11"PRIu64"\n", simp_stats.rirlp_removed_rows);
				printf("c o RIR-LP commits          = %-11"PRIu64"\n", simp_stats.rirlp_commits);
				printf("c o RIR-LP conflicts        = %-11"PRIu64"\n", simp_stats.rirlp_conflicts);
				printf("c o RIR-LP work             = %-11"PRIu64"\n", simp_stats.rirlp_work);
				printf("c o RIR-LP time             = %.6f s\n", simp_stats.rirlp_seconds);
				printLpTime("RIR-LP", simp_stats.rirlp_seconds, simp_stats.rirlp_glpk_seconds);
				printf("c o CS calls                = %-11"PRIu64"\n", simp_stats.cs_calls);
				printf("c o CS rows                 = %-11"PRIu64"\n", simp_stats.cs_rows);
				printf("c o CS clean skips          = %-11"PRIu64"\n", simp_stats.cs_skipped);
				printf("c o CS equality rows        = %-11"PRIu64"\n", simp_stats.cs_equality_rows);
				printf("c o CS changed rows         = %-11"PRIu64"\n", simp_stats.cs_changed_rows);
				printf("c o CS coefficients         = %-11"PRIu64"\n", simp_stats.cs_coefficients);
				printf("c o CS commits              = %-11"PRIu64"\n", simp_stats.cs_commits);
				printf("c o GCD calls               = %-11"PRIu64"\n", simp_stats.gcd_calls);
				printf("c o GCD rows                = %-11"PRIu64"\n", simp_stats.gcd_rows);
				printf("c o GCD clean skips         = %-11"PRIu64"\n", simp_stats.gcd_skipped);
				printf("c o GCD equality rows       = %-11"PRIu64"\n", simp_stats.gcd_equality_rows);
				printf("c o GCD changed rows        = %-11"PRIu64"\n", simp_stats.gcd_changed_rows);
				printf("c o GCD commits             = %-11"PRIu64"\n", simp_stats.gcd_commits);
				printf("c o Cardinality calls       = %-11"PRIu64"\n", simp_stats.card_calls);
				printf("c o Cardinality rows        = %-11"PRIu64"\n", simp_stats.card_rows);
				printf("c o Cardinality clean skips = %-11"PRIu64"\n", simp_stats.card_skipped);
				printf("c o Cardinality equality rows = %-11"PRIu64"\n", simp_stats.card_equality_rows);
				printf("c o Cardinality changed rows = %-11"PRIu64"\n", simp_stats.card_changed_rows);
				printf("c o Cardinality commits     = %-11"PRIu64"\n", simp_stats.card_commits);
				printf("c o SC calls                = %-11"PRIu64"\n", simp_stats.sc_calls);
				printf("c o SC rows                 = %-11"PRIu64"\n", simp_stats.sc_rows);
				printf("c o SC pairs                = %-11"PRIu64"\n", simp_stats.sc_pairs);
				printf("c o SC occurrence visits    = %-11"PRIu64"\n", simp_stats.sc_occurrences);
				printf("c o SC candidate helpers    = %-11"PRIu64"\n", simp_stats.sc_candidates);
				printf("c o SC lambdas              = %-11"PRIu64"\n", simp_stats.sc_lambdas);
				printf("c o SC proposals            = %-11"PRIu64"\n", simp_stats.sc_proposals);
				printf("c o SC coefficients         = %-11"PRIu64"\n", simp_stats.sc_coefficients);
				printf("c o SC revalidations        = %-11"PRIu64"\n", simp_stats.sc_revalidations);
				printf("c o SC changed rows         = %-11"PRIu64"\n", simp_stats.sc_changed_rows);
				printf("c o SC commits              = %-11"PRIu64"\n", simp_stats.sc_commits);
				printf("c o SC work                 = %-11"PRIu64"\n", simp_stats.sc_work);
				printf("c o RPR calls               = %-11"PRIu64"\n", simp_stats.rpr_calls);
				printf("c o RPR rows                = %-11"PRIu64"\n", simp_stats.rpr_rows);
				printf("c o RPR equality rows       = %-11"PRIu64"\n", simp_stats.rpr_equality_rows);
				printf("c o RPR pairs               = %-11"PRIu64"\n", simp_stats.rpr_pairs);
				printf("c o RPR opposite pairs      = %-11"PRIu64"\n", simp_stats.rpr_opposite_pairs);
				printf("c o RPR conflicts           = %-11"PRIu64"\n", simp_stats.rpr_conflicts);
				printf("c o RPR proposals           = %-11"PRIu64"\n", simp_stats.rpr_proposals);
				printf("c o RPR revalidations       = %-11"PRIu64"\n", simp_stats.rpr_revalidations);
				printf("c o RPR removed rows        = %-11"PRIu64"\n", simp_stats.rpr_removed_rows);
				printf("c o RPR commits             = %-11"PRIu64"\n", simp_stats.rpr_commits);
				printf("c o RSR calls               = %-11"PRIu64"\n", simp_stats.rsr_calls);
				printf("c o RSR rows                = %-11"PRIu64"\n", simp_stats.rsr_rows);
				printf("c o RSR equality rows       = %-11"PRIu64"\n", simp_stats.rsr_equality_rows);
				printf("c o RSR pairs               = %-11"PRIu64"\n", simp_stats.rsr_pairs);
				printf("c o RSR checks              = %-11"PRIu64"\n", simp_stats.rsr_checks);
				printf("c o RSR proposals           = %-11"PRIu64"\n", simp_stats.rsr_proposals);
				printf("c o RSR revalidations       = %-11"PRIu64"\n", simp_stats.rsr_revalidations);
				printf("c o RSR removed rows        = %-11"PRIu64"\n", simp_stats.rsr_removed_rows);
				printf("c o RSR commits             = %-11"PRIu64"\n", simp_stats.rsr_commits);
				printf("c o RSR work                = %-11"PRIu64"\n", simp_stats.rsr_work);
				printf("c o RUP calls               = %-11"PRIu64"\n", simp_stats.rup_calls);
				printf("c o RUP peak variables     = %-11"PRIu64"\n", simp_stats.rup_variables);
				printf("c o RUP rows                = %-11"PRIu64"\n", simp_stats.rup_rows);
				printf("c o RUP equality rows       = %-11"PRIu64"\n", simp_stats.rup_equality_rows);
				printf("c o RUP targets             = %-11"PRIu64"\n", simp_stats.rup_targets);
				printf("c o RUP checks              = %-11"PRIu64"\n", simp_stats.rup_checks);
				printf("c o RUP proofs              = %-11"PRIu64"\n", simp_stats.rup_proofs);
				printf("c o RUP revalidations       = %-11"PRIu64"\n", simp_stats.rup_revalidations);
				printf("c o RUP removed rows        = %-11"PRIu64"\n", simp_stats.rup_removed_rows);
				printf("c o RUP commits             = %-11"PRIu64"\n", simp_stats.rup_commits);
				printf("c o RUP work                = %-11"PRIu64"\n", simp_stats.rup_work);
				printf("c o Overlay rows            = %zu\n", simp_rows_.size());
				printf("c o Overlay undo depth      = %zu\n", simp_rows_.undoSize());
				printf("c o Overlay changes         = %-11"PRIu64"\n", simp_rows_.changes());
				printf("c o Overlay undos           = %-11"PRIu64"\n", simp_rows_.undos());
				printf("c o Overlay next revision   = %-11"PRIu64"\n", simp_rows_.nextRevision());
				printf("c o Overlay next transaction = %-11"PRIu64"\n", simp_rows_.nextTransaction());
			}
			printf("c o conflicts             = %" PRIu64 "\n", conflicts);
			printf("c o Select_variable count = %" PRIu64 "\n", decisions);
			printStatsOfCM();
			printf("c o backjumps             = %" PRIu64 "\n", nbackjumps);
			printf("c o chronological backs   = %"PRIu64"\n",
					nchronological_backtracks);
			printf("c o chronological attached = %" PRIu64 "\n", nchrono_attached);
			printf("c o chronological pruned   = %" PRIu64 "\n", nchrono_pruned);
			printf("c o analysis fallbacks     = %-11"PRIu64"\n", nanalysis_fallbacks);
			printf("c o\n");
		}

		fflush(stdout);
	}
}

void PBcounter::printSummaryStats(double wall_seconds, bool solved_by_pbsim) const {
    if (!solved_by_pbsim) {
        const uint64_t decompositions = cmpmgr.decomposeCount();
        printf("Decompose count: %" PRIu64 "\n", decompositions);
        printf("Select_variable count: %" PRIu64 "\n", decisions);
        printf("Total actions: %" PRIu64 "\n", decompositions + decisions);
        printf("Conflicts: %" PRIu64 "\n", conflicts);
    }
    cmpmgr.printCacheSummaryStats();
    printf("Simplification time (s): %.6f\n", simp_stats.wall_seconds);
    if(wall_seconds > 0)
        printf("Simplification time ratio: %.2f%%\n", 100.0 * simp_stats.wall_seconds / wall_seconds);
    else printf("Simplification time ratio: N/A\n");
}

//=================================================================================================
// Methods for Importing instance and additional information
void PBcounter::import()
{
	int nvars = pbins.vars;
	assigns  .growTo(nvars, l_Undef);
	sat = !pbins.unsat;
}

void PBcounter::setExtraVarScore()
{
	td_status = config.doTD ? "not run" : "off";
	exscore.clear();
	exscore.growTo(getNbVars(), 0); // for pb

	if(config.doTD) {
		computeTDScore();
		// Dynamic VCIS reads the root TD scores directly from exscore.
		if (config.useVCIS && config.dynamicVCIS == DynamicVCISMode::Off) addCoeffVarScore();
	}
}

void PBcounter::addCoeffVarScore()
{
	/* method to add score to exscore for each variable based on their abs coefficient impact to satisfiability */
	for (int i = 0; i < getNbVars(); i++) {
		exscore[i] = (exscore[i] + (double) pbins.varCoeffScores.at(i)) / 2;
	}
}

void PBcounter::computeTDScore()
{
	int num_var = getNbVars();
	const int num_pvar = num_var;

	bool conditionOnCNF = num_var > 20 && num_var <= tdconfig.varlim;
	if(!(conditionOnCNF || config.alwTD)) {
		td_status = "skipped (variable count)";
		if(detailedOutput()) printf("c o skip td\n");
		return;
	}


	Graph Primal(num_var, this->constraints, this->ca); // primal for PB

	if(detailedOutput()) printf("c o Primal graph: nodes %d, edges %d\n", num_var, Primal.numEdges());

	bool conditionOnPrimalGraph = (double)Primal.numEdges()/((long) num_var * num_var) <= tdconfig.denselim && (double)Primal.numEdges()/num_var <= tdconfig.ratiolim;
	if(!(conditionOnPrimalGraph || config.alwTD)) {
		td_status = "skipped (graph density)";
		if(detailedOutput()) printf("c o skip td\n");
		return;
	}

	// run FlowCutter
	if(detailedOutput()) { printf("c o FlowCutter is running...\n");fflush(stdout); }
	// IFlowCutter FC(ins.vars, Primal.numEdges(), tdconfig.timelim);
	IFlowCutter FC(num_var, Primal.numEdges(), tdconfig.timelim);
	FC.importGraph(Primal);
	Primal.clear();
	TreeDecomposition td = FC.constructTD();

	bool uselessTD = true;
	if(td.numNodes() > 0) {	// if TD construction is successful
		// find a centroid of the constructed TD
		int centroid = td.centroid(num_pvar);

		// write the the constructed TD (if needed)
		if(config.td_outfile != "NULL") {
			ofstream out(config.td_outfile);
			if(out) {
				td.toDimacs(out, centroid+1, num_pvar);
				out.close();
			} else {
				std::cerr << "Cannot open file:" << config.td_outfile << std::endl;
			}
		}

		bool conditionOnTreeWidth = (double)td.width()/num_pvar < tdconfig.twvarlim;
		if(conditionOnTreeWidth || config.alwTD) {
			std::vector<int> dists = td.distanceFromCentroid(num_pvar);
			if(!dists.empty()) {
				int max_dst = 0;
				for(int i=0; i<num_var; i++)
					max_dst = max(max_dst, dists[i]);
				if(max_dst > 0) {
					for(int i=0; i<num_pvar; i++)
						exscore[i] = config.coef_tdscore * ((double)(max_dst - dists[i])) / (double)max_dst;
					uselessTD = false;
				}
			}
		}
	}

	td_status = uselessTD ? "ignored (no usable TD score)" : "used";
	if(uselessTD && detailedOutput()) printf("c o ignore td\n");
}
