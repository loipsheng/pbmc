/*
Copyright (c) 2025 Grabtaxi Holdings Pte Ltd (GRAB), All rights reserved.

Use of this source code is governed by an MIT-style license that can be found in the LICENSE file
*/

#include "core/Component.h"
#include "core/CacheKeyEncoding.h"
#include "core/simplify.h"
#include <algorithm>
#include <limits>
#include <utility>
#include <stdexcept>
#include <unordered_map>
#include <chrono>

using namespace GPMC;

void ComponentManager::init(int nvars,
		const vector<rs::CRef>& sconstraints, const rs::ConstraintAllocator& sca,
		const vector<RowInfo>& rows, const SimpRows* simp_rows) {
	simp_rows_ = simp_rows;
	heuristic_.reset(heuristic_.kind() != BranchHeuristic::Legacy ||
			config.dynamicVCIS != DynamicVCISMode::Off ? nvars : 0);
	dynamic_stats_ = {};
	// addRows assigns dense, one-based versions. Build the solver-ID index
	// once and keep it only for heuristics that track conflicts.
	unordered_map<uint64_t, RowVersionID> versions;
	versions.reserve(rows.size());
	row_binds_.assign(rows.size() + 1, clid_Undef);
	for (size_t i = 0; i < rows.size(); ++i) {
		const auto& row = rows[i];
		if (row.version != i + 1) throw logic_error("misplaced PB row version");
		if (row.state == RowState::ATTACHED && !versions.emplace(row.solver_id, row.version).second)
			throw logic_error("duplicate attached row identity");
	}

	occlists_.growTo(nvars);
	var_frequency_.growTo(nvars, 0.0);
	vec<vec<ClID>> occ(nvars);
	clid_binds_.clear();
	clid_binds_.reserve(sconstraints.size());
	extra_rows_.clear();
	for (rs::CRef cr : sconstraints) {
		const auto& constraint = sca[cr];
		const ClID id = static_cast<ClID>(clid_binds_.size());
		const RowInfo* row;
		auto found = versions.find(constraint.id);
		if (found != versions.end()) {
			const auto version = found->second;
			row = &rows[version - 1];
			if (row_binds_[version] != clid_Undef) throw logic_error("duplicate component row");
			row_binds_[version] = id;
		} else {
			// Extra solver rows have no simplifier version.
			auto& extra = extra_rows_.emplace_back();
			extra.state = RowState::ATTACHED;
			extra.solver_id = constraint.id;
			extra.content = snapshotConstraint(constraint, 0);
			row = &extra;
		}
		clid_binds_.push_back({row, id});
		for (Int literal : row->content.lits) {
			const Var variable = rs::toVar(literal) - 1;
			++var_frequency_[variable];
			occ[variable].push(id);
		}
	}
	if (heuristic_.needsWeights()) heuristic_solver_rows_ = std::move(versions);
	for (const auto& row : rows) {
		if (row.state == RowState::ATTACHED && !hasRowBind(row.version))
			throw logic_error("missing component row binding");
		// addEq appends the lower and upper versions consecutively, even
		// if root processing removes one direction from the solver.
		if (row.side != RowSide::LOWER) continue;
		const auto& upper = rows.at(row.version);
		if (upper.side != RowSide::UPPER || upper.group != row.group)
			throw logic_error("invalid equality row pair");
		const auto lower_id = row_binds_[row.version], upper_id = row_binds_[upper.version];
		if (lower_id == clid_Undef || upper_id == clid_Undef) continue;
		clid_binds_[lower_id].equality_mate = upper_id;
		clid_binds_[upper_id].equality_mate = lower_id;
	}

	occ_pool_.clear();
	for(Var v = 0; v < nvars; v++) {
		occlists_[v] = occ_pool_.size();
		vec<ClID>& ocl = occ[v];
		for(int i = 0; i < ocl.size(); i++)
			occ_pool_.push(ocl[i]);
		occ_pool_.push(clid_Undef);
	}

	varseen_.growTo(nvars, SC_CANDIDATE);
	clseen_.growTo(rowCount(), SC_CANDIDATE);

	cache_.init(config.cacheMaxCells, config.cacheMaxAgeInserts);
	initComponentStack(nvars, rowCount());
	initDecisionStack();

	components = 1;
	num_try_split = 0;
	decompose_count_ = 0;
}

bool ComponentManager::hasRowBind(RowVersionID version) const {
	return version < row_binds_.size() && row_binds_[version] != clid_Undef;
}

const ComponentBind& ComponentManager::rowBind(RowVersionID version) const {
	if (!hasRowBind(version)) throw logic_error("unknown component row version");
	return clid_binds_[row_binds_[version]];
}

bool ComponentManager::validRowBind(RowVersionID version, uint64_t solver_id) const {
	if (!hasRowBind(version)) return false;
	const auto& binding = clid_binds_[row_binds_[version]];
	return binding.row->version == version && binding.row->solver_id == solver_id;
}

// Read the current overlay on every visit. Only the caller's term buffer is
// reused, never residual values across assignments, rewrites or backtracking.
bool ComponentManager::residualRow(ClID id, const vec<lbool>& assigns, ResidualRow& row) const {
	const auto view = effectiveRow(*clid_binds_.at(id).row, simp_rows_);
	if (!view.active) return false;
	const auto& content = view.content;
	row.gap = content.rhs;
	if (row.gap <= 0) return false;
	row.terms.clear();
	row.available = 0;
	for (size_t i = 0; i < content.lits.size(); ++i) {
		const Int literal = content.lits[i], coefficient = content.coeffs[i];
		if (!literal || literal < -Int(assigns.size()) || literal > assigns.size())
			throw logic_error("invalid residual literal");
		const auto assigned = assigns[rs::toVar(literal) - 1];
		if (assigned == l_Undef) {
			row.terms.emplace_back(literal, coefficient);
			row.available += coefficient;
		} else if (assigned == (literal > 0 ? l_True : l_False)) {
			// Both operands are positive, so the first nonpositive gap is safe
			// even if the sum of all true coefficients would overflow Int.
			row.gap -= coefficient;
			if (row.gap <= 0) return false;
		}
	}
	if (row.available < row.gap) throw logic_error("unpropagated residual conflict");
	return true;
}

// Splits preserve the parent's variable order. Diagnostics can supply an
// unsorted component, so canonicalize it here for both cache and heuristic views.
vector<Var> ComponentManager::activeVariables(const Component& component, const vec<lbool>& assigns) {
	vector<Var> variables;
	variables.reserve(component.nVars());
	for (int i = 0; i < component.nVars(); ++i) {
		const Var variable = component[i];
		if (variable < 0 || variable >= assigns.size())
			throw logic_error("invalid component variable");
		if (assigns[variable] != l_Undef) continue;
		variables.push_back(variable);
	}
	if (!is_sorted(variables.begin(), variables.end())) sort(variables.begin(), variables.end());
	if (adjacent_find(variables.begin(), variables.end()) != variables.end())
		throw logic_error("duplicate component variable");
	return variables;
}

PendingComponentKey ComponentManager::pendingKey(
		Component& component, const vec<lbool>& assigns) const {
	const auto variables = activeVariables(component, assigns);
	const auto first = component.rowsBegin(), last = component.rowsEnd();
	// Production components preserve parent order. Diagnostic components
	// can supply reversed rows, so don't impose a new ordering precondition.
	const bool ordered = is_sorted(first, last);
	auto contains = [&](ClID id) {
		return ordered ? binary_search(first, last, id) : find(first, last, id) != last;
	};

	ResidualRow residual;
	auto row = [&](ClID clid) {
		ResidualRowKey result;
		if (clid == clid_Undef || !residualRow(clid, assigns, residual)) return result;
		auto& terms = residual.terms;
		Int gap = normalizePrimitiveRow(terms, residual.gap);
		Int minimum = terms.front().second;
		bool unit_coefficients = true;
		result.active = true;
		auto& bytes = result.row_template.bytes;
		bytes.reserve(2 + 4 * terms.size());
		CacheKeyEncoding::appendUnsigned(CacheKeyEncoding::rowVersion, bytes);
		CacheKeyEncoding::appendUnsigned(terms.size(), bytes);
		uint64_t previous = 0;
		auto position = variables.begin();
		for (const auto& [literal, coefficient] : terms) {
			const Var variable = rs::toVar(literal) - 1;
			position = lower_bound(position, variables.end(), variable);
			if (position == variables.end() || *position != variable)
				throw logic_error("residual row escaped its component variables");
			const uint64_t local = position - variables.begin();
			++position;
			CacheKeyEncoding::appendDelta(2 * local + (literal < 0), previous, bytes);
			bytes.push_back(1); // positive sign
			CacheKeyEncoding::appendMagnitude(coefficient, bytes);
			minimum = min(minimum, coefficient);
			unit_coefficients &= coefficient == 1;
		}
		gap = max(gap, minimum);
		result.row_template.hash = CacheKeyEncoding::hashBytes(bytes);
		if (!unit_coefficients || gap != 1)
			CacheKeyEncoding::appendMagnitude(gap - 1, result.gap);
		return result;
	};

	PendingComponentKey result;
	auto& records = result.records;
	records.reserve(component.nlongCls());
	for (auto it = first; it != last; ++it) {
		const ClID clid = *it;
		const ComponentBind& binding = clid_binds_.at(clid);
		if (binding.row->group == NO_EQUALITY_GROUP) {
			ResidualRowKey single = row(clid);
			if (!single.active) continue;
			ResidualRecordKey record;
			record.kind = 1;
			record.lower = std::move(single);
			records.emplace_back(std::move(record));
			continue;
		}
		const bool is_lower = binding.row->side == RowSide::LOWER;
		const ClID lower = is_lower ? clid : binding.equality_mate;
		const ClID upper = is_lower ? binding.equality_mate : clid;
		const bool paired = binding.equality_mate != clid_Undef && contains(binding.equality_mate);
		if (!is_lower && paired) continue;
		ResidualRowKey low = row(lower);
		ResidualRowKey high = row(upper);
		if (!paired && (is_lower ? high.active : low.active))
			throw logic_error("active equality mate escaped its component");
		if (!low.active && !high.active) continue;

		ResidualRecordKey record;
		record.kind = 2;
		record.lower = std::move(low);
		record.upper = std::move(high);
		records.emplace_back(std::move(record));
	}

	result.variables.reserve(2 + variables.size());
	CacheKeyEncoding::appendUnsigned(CacheKeyEncoding::snapshotVersion, result.variables);
	CacheKeyEncoding::appendUnsigned(variables.size(), result.variables);
	uint64_t previous = 0;
	for (Var variable : variables)
		CacheKeyEncoding::appendDelta(static_cast<uint64_t>(variable), previous, result.variables);
	return result;
}

ReferenceKey ComponentManager::referenceKey(
		Component& component, const vec<lbool>& assigns, bool sort_records) const {
	const PendingComponentKey pending = pendingKey(component, assigns);
	vector<vector<uint8_t>> records;
	records.reserve(pending.records.size());
	for (const auto& source : pending.records) {
		vector<uint8_t> record(1, source.kind);
		auto appendRow = [&](const ResidualRowKey& row, bool tagged) {
			if (tagged) {
				record.push_back(row.active ? 1 : 0);
				if (!row.active) return;
				CacheKeyEncoding::appendUnsigned(row.row_template.bytes.size() + row.gap.size(), record);
			}
			record.insert(record.end(), row.row_template.bytes.begin(), row.row_template.bytes.end());
			record.insert(record.end(), row.gap.begin(), row.gap.end());
		};
		appendRow(source.lower, source.kind == 2);
		if (source.kind == 2) appendRow(source.upper, true);
		records.emplace_back(std::move(record));
	}
	if (sort_records) sort(records.begin(), records.end());
	ReferenceKey result;
	result.bytes = pending.variables;
	CacheKeyEncoding::appendUnsigned(records.size(), result.bytes);
	for (const auto& record : records) {
		CacheKeyEncoding::appendUnsigned(record.size(), result.bytes);
		result.bytes.insert(result.bytes.end(), record.begin(), record.end());
	}
	result.hash = CacheKeyEncoding::hashBytes(result.bytes);
	return result;
}

void ComponentManager::initComponentStack(int nvars, int nlongcls) {
	for (auto* component : comp_stack_) delete component;
	comp_stack_.clear();
	proof_budget_ = {std::max<size_t>(1024, 8 * static_cast<size_t>(nvars))};
	comp_stack_.reserve(nvars + 1);
	comp_stack_.push_back(new Component(nvars, nlongcls));

	Component & orig = *(comp_stack_[0]);
	orig.scope_ = next_scope_++;
	for(Var  v = 0; v < nvars; v++)    orig.pushVar(v);
	orig.closeVar();
	for(ClID c = 0; c < nlongcls; c++) orig.pushClID(c);
	orig.closeClID();

	vec<lbool> assigns(nvars, l_Undef);
	CacheEntryID id = cache_.createEntryFor(*comp_stack_.back(), comp_stack_.size() - 1, *this, assigns);
	comp_stack_.back()->set_id(id);
}

void ComponentManager::initDecisionStack()
{
	dl_.clear();
	dl_.push_back(Decision(0,0));
	dl_.back().changeBranch(cache_.traversalSequence());
}

int ComponentManager::splitComponent(const vec<lbool>& assigns){
	// Root propagation/simplification has reached a fixpoint. Build before
	// decomposition so the static order covers every root component.
	if (heuristic_.kind() == BranchHeuristic::SHP && !heuristic_.rootOrderInitialized()) {
		if (dl_.size() != 1) throw logic_error("SHP must initialize before the first root split");
		heuristic_.initializeRootOrder(buildHeuristicView(assigns, true));
	}
	int p; Var v; ClID c;
	mpz_class tmp_model_count;

	unsigned oldtop = comp_stack_.size();
	const uint64_t split_start = cache_.traversalSequence();
	Component & targetcomp =  *(comp_stack_.back());

	for(p = 0; (v = targetcomp[p]) != var_Undef; p++) {
		if(value(v, assigns) == l_Undef){
			varseen_[v] = SC_CANDIDATE;
			var_frequency_[v] = 0;
		}
		else varseen_[v] = SC_NOT_CANDIDATE;
	}

	for(++p; (c = targetcomp[p]) != clid_Undef; p++) {
		clseen_[c] = SC_CANDIDATE;
	}


	// Start splitting
	int nvars_in_comp, ncls_in_comp;
	int nontrivial_components = 0;
	for (p = 0; (v = targetcomp[p]) != var_Undef; p++) {
		if (varseen_[v] == SC_CANDIDATE) {
			searchComponent(v, assigns, nvars_in_comp, ncls_in_comp);
			if (ncls_in_comp == 0) {
				assert(nvars_in_comp == 1);
				dl_.back().increaseModels(mpz_class(2), true);
				varseen_[v] = SC_DONE;
			}else{
				// Count the split when we find its second nontrivial component.
				// A cache hit still corresponds to a component found by the split.
				if (++nontrivial_components == 2) ++decompose_count_;
				comp_stack_.push_back(new Component(nvars_in_comp, ncls_in_comp));

				Component & newcomp = *(comp_stack_.back());
				// Each component gets its own cursor. The parent's seed stays
				// unchanged for siblings and for the opposite value branch.
				if (usesHeuristicPath()) newcomp.heuristic_inherited = topDecision().heuristic_seed;

				int pp; Var vv; ClID cc;
				for (pp = 0; (vv = targetcomp[pp]) != var_Undef; pp++)
					if (varseen_[vv] == SC_SEEN) {
						newcomp.pushVar(vv);
						varseen_[vv] = SC_DONE;
					}
				newcomp.closeVar();
				for (++pp; (cc = targetcomp[pp]) != clid_Undef; pp++)
					if (clseen_[cc] == SC_SEEN) {
						newcomp.pushClID(cc);
						clseen_[cc] = SC_DONE;
					}
				newcomp.closeClID();
				const auto id = cache_.createEntryFor(newcomp, comp_stack_.size() - 1, *this, assigns);
				newcomp.set_id(id);
				if (!cache_.requestValueOf(newcomp, tmp_model_count)) {
					cache_.add_descendant(targetcomp.id(), id);
					continue;
				}
				cache_.eraseEntry(id);
				delete comp_stack_.back();
				comp_stack_.pop_back();
				if (tmp_model_count == 0) {
					// A zero hit closes the branch, including earlier misses in this split.
					while (comp_stack_.size() > oldtop) {
						delete comp_stack_.back();
						comp_stack_.pop_back();
					}
					cache_.cleanDescendantsSince(targetcomp.id(), split_start);
					dl_.back().setSplitCompsEnd(oldtop);
					dl_.back().increaseModels(mpz_class(0), false);
					return -1;
				}
				dl_.back().increaseModels(tmp_model_count, true);
			}
		}
	}

	Decision& curdl = dl_.back();
	curdl.setSplitCompsEnd(comp_stack_.size());

	for (auto i = oldtop; i < comp_stack_.size(); i++)
		for (auto j = i + 1; j < comp_stack_.size(); j++)
			if (comp_stack_[i]->nVars()< comp_stack_[j]->nVars())
				std::swap(comp_stack_[i], comp_stack_[j]);

	// Assign stack ownership after ordering. Cache IDs and addresses may be reused.
	for (size_t i = oldtop; i < comp_stack_.size(); ++i) {
		auto& child = *comp_stack_[i];
		child.scope_ = nontrivial_components > 1 ? next_scope_++ : targetcomp.scope();
		child.scope_root_ = nontrivial_components > 1 ? i : targetcomp.scope_root_;
	}
	components += comp_stack_.size() - oldtop;
	if(comp_stack_.size() != oldtop) num_try_split++;
	return comp_stack_.size() - oldtop;
}

void ComponentManager::searchComponent(Var seed_var, const vec<lbool>& assigns, int& nvars_in_comp, int& ncls_in_comp){
	vec<Var> vars_in_comp;

	ncls_in_comp = 0;
	vars_in_comp.push(seed_var);
	varseen_[seed_var] = SC_SEEN;

	ResidualRow residual;
	int p; Var v1, v2; ClID c;
	for(p = 0; p < vars_in_comp.size(); p++){
		v1 = vars_in_comp[p];

		for (const int* row = rowOccurrences(v1); (c = *row) != clid_Undef; ++row) {
			if(clseen_[c] == SC_CANDIDATE) {
				if (!residualRow(c, assigns, residual)) {
					clseen_[c] = SC_NOT_CANDIDATE;
					continue;
				}
				// A rewritten row may no longer contain the frozen occurrence.
				if (none_of(residual.terms.begin(), residual.terms.end(),
						[&](const auto& term) { return rs::toVar(term.first) == v1 + 1; }))
					continue;
				for (const auto& term : residual.terms) {
					v2 = rs::toVar(term.first) - 1;
					if (varseen_[v2] == SC_NOT_CANDIDATE) continue;
					assert(value(v2, assigns) == l_Undef);
					var_frequency_[v2]++;
					if (varseen_[v2] == SC_CANDIDATE) {
						varseen_[v2] = SC_SEEN;
						vars_in_comp.push(v2);
					}
				}
				clseen_[c] = SC_SEEN;
				ncls_in_comp++;
			}
		}
	}

	nvars_in_comp = vars_in_comp.size();

}

// overloading to use activity of rs for pb
Var ComponentManager::pickBranchVar(const vector<rs::ActValV>& activity, const vec<double>& exscore) {

	Component& c = topComponent();
	assert(dl_.back().SplitCompsEnd() == comp_stack_.size());

	assert(c.nVars() > 0);
	Var maxv = var_Undef;
	rs::ActValV max_score_a = -1;
	double max_score_f = -1;

	if(config.varSelectionHueristics == 0) {
		int p;
		for(p=0; c[p] != var_Undef; p++) {
			double score_f = var_frequency_[c[p]] + exscore[c[p]];
			const rs::ActValV score_a = activity[c[p] + 1];
			if( score_f > max_score_f) {
				max_score_f = score_f;
				max_score_a = score_a;
				maxv = c[p];
			} else if ( score_f >= max_score_f * 0.90 && score_a > max_score_a * 1.5) {
				max_score_a = score_a;
				maxv = c[p];
			}
		}
	} else {
		double max_score_td = -1;
		int p;
		for(p=0; c[p] != var_Undef; p++) {
			double score_td = exscore[c[p]];
			double score_f = var_frequency_[c[p]];
			const rs::ActValV score_a = activity[c[p] + 1];

			if(score_td > max_score_td) {
				max_score_td = score_td;
				max_score_f = score_f;
				max_score_a = score_a;
				maxv = c[p];
			}
			else if( score_td == max_score_td) {
				if(score_f > max_score_f) {
					max_score_f = score_f;
					max_score_a = score_a;
					maxv = c[p];
				} else if (score_f == max_score_f && score_a > max_score_a) {
					max_score_a = score_a;
					maxv = c[p];
				}
			}
		}
	}
	assert(maxv != var_Undef);
	return maxv;
}

void ComponentManager::bumpHeuristicConflict(uint64_t solver_id) {
	if (!heuristic_.needsWeights()) return;
	auto found = heuristic_solver_rows_.find(solver_id);
	heuristic_.bumpRow(found == heuristic_solver_rows_.end() ? NO_ROW_VERSION : found->second);
}

HeuristicView ComponentManager::buildHeuristicView(const vec<lbool>& assigns, bool root,
		bool numeric) {
	const auto start = std::chrono::steady_clock::now();
	const auto& component = topComponent();
	HeuristicView view;
	view.variables = activeVariables(component, assigns);
	if (!root && view.variables.size() != static_cast<size_t>(component.nVars()))
		throw logic_error("heuristic component contains an assigned variable");
	view.eligible = view.variables;
	view.rows.reserve(component.nlongCls());
	heuristic_.noteRowView(numeric);
	const bool weighted = heuristic_.needsWeights();
	ResidualRow residual;
	for (auto it = component.rowsBegin(); it != component.rowsEnd(); ++it) {
		if (!residualRow(*it, assigns, residual)) continue;
		HeuristicRow row;
		row.version = rowVersion(*it);
		if (weighted) row.failure_weight = heuristic_.weight(row.version);
		row.support.reserve(residual.terms.size());
		if (numeric) {
			sort(residual.terms.begin(), residual.terms.end(), [](const auto& a, const auto& b) {
				return std::abs(a.first) < std::abs(b.first);
			});
			row.coefficients.reserve(residual.terms.size());
			row.gap = residual.gap;
			if (residual.available <= std::numeric_limits<unsigned long>::max())
				row.available = residual.available.convert_to<unsigned long>();
		}
		for (const auto& [literal, coefficient] : residual.terms) {
			const Var variable = rs::toVar(literal) - 1;
			if (numeric) {
				if (!row.support.empty() && variable == row.support.back())
					throw logic_error("non-canonical duplicate numeric PB variable");
				row.coefficients.emplace_back(coefficient);
			}
			row.support.push_back(variable);
		}
		if (!numeric) {
			sort(row.support.begin(), row.support.end());
			row.support.erase(unique(row.support.begin(), row.support.end()), row.support.end());
		}
		view.rows.push_back(std::move(row));
	}
	heuristic_.addViewSeconds(std::chrono::duration<double>(
			std::chrono::steady_clock::now() - start).count());
	return view;
}

Var ComponentManager::pickBranchVar(const vector<rs::ActValV>& activity,
		const vec<double>& exscore, const vec<lbool>& assigns) {
	const bool dynamic = config.dynamicVCIS != DynamicVCISMode::Off;
	if (!dynamic && isScoreHeuristic(config.heuristic))
		return pickBranchVar(activity, exscore);

	auto& component = topComponent();
	const bool fixed_order = heuristic_.kind() == BranchHeuristic::SHP;
	HeuristicChoice result;
	// The split has already filtered assignments and kept stable variable order.
	// Reuse that range directly before allocating a residual view.
	if (fixed_order || (usesHeuristicPath() && component.heuristic_inherited.pending))
		result = heuristic_.selectFromOrder(component.varsBegin(), component.varsEnd(),
				component.heuristic_inherited, dynamic ? &dynamic_stats_ : nullptr);
	if (!fixed_order && result.status != HeuristicStatus::Selected) {
		auto view = buildHeuristicView(assigns, false, dynamic);
		result = dynamic
				? heuristic_.rankDynamicVCIS(view, exscore, var_frequency_, activity, config.dynamicVCIS, dynamic_stats_)
				: heuristic_.select(view);
	}
	if (usesHeuristicPath()) component.heuristic_child = std::move(result.child_state);
	if (result.status != HeuristicStatus::Selected) {
		heuristic_.noteFallback();
		return pickBranchVar(activity, exscore);
	}
	assert(binary_search(component.varsBegin(), component.varsEnd(), result.variable));
	assert(assigns[result.variable] == l_Undef);
	return result.variable;
}

void ComponentManager::removeCachePollutions() {
	assert(topDecision().baseComp() == comp_stack_.size()-1);
	cache_.cleanDescendantsSince(comp_stack_.back()->id(), topDecision().cacheBranchStart());
}
