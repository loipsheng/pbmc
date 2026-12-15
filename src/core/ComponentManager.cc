/*
Copyright (c) 2025 Grabtaxi Holdings Pte Ltd (GRAB), All rights reserved.

Use of this source code is governed by an MIT-style license that can be found in the LICENSE file
*/

#include "core/Component.h"
#include "core/simplify.h"
#include "mtl/Sort.h"
#include <utility>
#include <limits.h>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <iterator>
#include <chrono>

using namespace GPMC;

void ComponentManager::init(int nvars,
		const vector<rs::CRef>& sconstraints, const rs::ConstraintAllocator& sca,
		const vector<RowInfo>& rows, const SimpRows* simp_rows) {
	simp_rows_ = simp_rows;
	heuristic_.reset();
	dynamic_stats_ = {};
	heuristic_solver_rows_.clear();
	for (const RowInfo& row : rows)
		if (heuristic_.needsWeights() && row.state == RowState::ATTACHED)
			heuristic_solver_rows_.emplace(row.solver_id, row.version);
	vec< vec<ClID> > occ(nvars); // using clid here because rs::ID is unsigned and we use negative values as seperator values
	unordered_map<uint64_t, RowVersionID> versions;
	unordered_map<RowVersionID, const RowInfo*> row_info;
	row_binds_.clear();
	clid_binds_.clear();
	for (const RowInfo& row : rows) {
		if (row.version == NO_ROW_VERSION || !row_info.emplace(row.version, &row).second)
			throw logic_error("invalid or duplicate row version");
		if (row.state == RowState::ROOT_TRUE) {
			if (row.solver_id != NO_SOLVER_ID)
				throw logic_error("ROOT_TRUE row unexpectedly has a solver ID");
			continue;
		}
		if (row.version == NO_ROW_VERSION || row.solver_id == NO_SOLVER_ID ||
				!versions.emplace(row.solver_id, row.version).second)
			throw logic_error("invalid or duplicate attached row identity");
	}

	occlists_.growTo(nvars); 
	var_frequency_.growTo(nvars);

	// pool expressions should have n+1, 0 is unused for lit
	cepools_.resize(nvars + 1);

	bits_of_weights_.growTo(sconstraints.size());
	for (int i = 0; i < sconstraints.size(); i++) {
		const rs::Constr& C = sca[sconstraints[i]];
		rs::ID comp_cr_id = C.id; // use the same constraint ID as in counter
		const rs::CeSuper& ce = C.toExpanded(cepools_); // expand using component manager pool
		// now to attach the expanded constraint to the component manager constraint allocator
		rs::CRef comp_cr = ce->toConstr(pbca_, true, comp_cr_id); // write the constraint into component manager constraint allocator
		constraints_.push_back(comp_cr);
		auto version = versions.find(C.id);
		ComponentBind binding;
		binding.clid = static_cast<ClID>(constraints_.size() - 1);
		binding.cref = comp_cr;
		if (version != versions.end()) {
			auto metadata = row_info.find(version->second);
			if (metadata == row_info.end() || metadata->second->state != RowState::ATTACHED)
				throw logic_error("attached constraint has invalid row metadata");
			binding.version = version->second;
			binding.group = metadata->second->group;
			binding.side = metadata->second->side;
			if (!row_binds_.emplace(binding.version, binding).second)
				throw logic_error("duplicate ComponentManager row binding");
		}
		clid_binds_.push_back(binding);
		// still need to fill up the var_frequency_ and occ
		for (size_t j = 0; j < C.size(); j++) {
			var_frequency_[rs::toVar(C.lit(j))-1]++;
			occ[rs::toVar(C.lit(j))-1].push(constraints_.size()-1); 
		}
		bits_of_weights_[i] = (unsigned int) ceil(log((double) C.degree()) / log(2.0));
	}
	for (const RowInfo& row : rows) {
		if (row.state == RowState::ATTACHED && !hasRowBind(row.version))
			throw logic_error("attached row is missing its ComponentManager binding");
		if (row.state == RowState::ROOT_TRUE && hasRowBind(row.version))
			throw logic_error("ROOT_TRUE row unexpectedly has a ComponentManager binding");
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
	clseen_.growTo(constraints_.size(), SC_CANDIDATE);
	gaps_.resize(constraints_.size());

	cache_.init(config.cachesize, config.cacheMode,
			config.cacheKeySingleSort, config.cacheKeyProfile, config.cacheMaxCells,
			config.cacheMaxAgeInserts);
	CachedComponent::adjustPackSize(nvars, constraints_.size());


	initComponentStack(nvars, constraints_.size());
	initDecisionStack();

	components = 1;
	num_try_split = 0;
}
// end of init for roundingsat pb data structures

bool ComponentManager::hasRowBind(RowVersionID version) const {
	return row_binds_.find(version) != row_binds_.end();
}

const ComponentBind& ComponentManager::rowBind(RowVersionID version) const {
	auto found = row_binds_.find(version);
	if (found == row_binds_.end())
		throw logic_error("unknown row version in ComponentManager");
	return found->second;
}

bool ComponentManager::validRowBind(
		RowVersionID version, uint64_t solver_id) const {
	auto found = row_binds_.find(version);
	if (found == row_binds_.end()) return false;
	const ComponentBind& binding = found->second;
	if (binding.clid < 0 || static_cast<size_t>(binding.clid) >= constraints_.size() ||
			constraints_[binding.clid].ofs != binding.cref.ofs)
		return false;
	return pbca_[binding.cref].id == solver_id;
}

bool ComponentManager::effectiveRow(ClID clid,
		vector<pair<rs::Lit, rs::BigCoef>>& terms, rs::BigVal& degree) const {
	if (clid < 0 || static_cast<size_t>(clid) >= constraints_.size() ||
			static_cast<size_t>(clid) >= clid_binds_.size())
		throw logic_error("invalid component row");
	terms.clear();

	const ComponentBind& binding = clid_binds_[clid];
	const SimpRow* changed = binding.version == NO_ROW_VERSION || simp_rows_ == nullptr
			? nullptr : simp_rows_->find(binding.version);
	if (changed != nullptr) {
		if (config.cacheMode == CacheMode::LEGACY)
			throw logic_error("legacy cache cannot consume a residual overlay");
		if (changed->group != binding.group || changed->side != binding.side)
			throw logic_error("overlay row identity disagrees with ComponentManager");
		if (!changed->active) return false;
		degree = rs::BigVal(changed->content.rhs);
		terms.reserve(changed->content.lits.size());
		for (size_t i = 0; i < changed->content.lits.size(); ++i) {
			const rs::Lit literal = static_cast<rs::Lit>(changed->content.lits[i]);
			const rs::BigCoef coefficient(changed->content.coeffs[i]);
			if (literal == 0 || coefficient <= 0)
				throw logic_error("overlay contains a non-canonical PB term");
			terms.emplace_back(literal, coefficient);
		}
		return true;
	}

	const rs::Constr& constraint = pbca_[constraints_[clid]];
	degree = constraint.degree();
	terms.reserve(constraint.size());
	for (size_t i = 0; i < constraint.size(); ++i)
		terms.emplace_back(constraint.lit(i), constraint.coef(i));
	return true;
}

ReferenceKey ComponentManager::referenceKey(
		Component& component, const vec<lbool>& assigns, bool sort_records) const {
	struct ResidualRow {
		bool active = false;
		vector<uint8_t> bytes;
	};

	auto appendNumber = [](uint64_t value, vector<uint8_t>& output) {
		do {
			uint8_t byte = static_cast<uint8_t>(value & 0x7fU);
			value >>= 7;
			if (value != 0) byte |= 0x80U;
			output.push_back(byte);
		} while (value != 0);
	};
	auto appendBig = [&](const rs::BigVal& value, vector<uint8_t>& output) {
		if (value == 0) {
			output.push_back(0);
			return;
		}
		output.push_back(value > 0 ? 1 : 2);
		rs::BigVal magnitude = value > 0 ? value : -value;
		vector<uint8_t> bytes;
		boost::multiprecision::export_bits(
				magnitude, back_inserter(bytes), 8, true);
		appendNumber(bytes.size(), output);
		output.insert(output.end(), bytes.begin(), bytes.end());
	};

	unordered_map<Var, uint64_t> local;
	vector<Var> variables;
	variables.reserve(component.nVars());
	for (int i = 0; i < component.nVars(); ++i) {
		const Var variable = component[i];
		if (value(variable, assigns) != l_Undef) continue;
		local.emplace(variable, variables.size());
		variables.push_back(variable);
	}

	unordered_set<ClID> component_rows;
	component_rows.reserve(component.nlongCls());
	for (int i = component.nVars() + 1;
			i < component.nVars() + component.nlongCls() + 1; ++i)
		component_rows.insert(component[i]);

	auto row = [&](ClID clid) {
		ResidualRow result;
		if (clid == clid_Undef) return result;
		if (clid < 0 || static_cast<size_t>(clid) >= constraints_.size())
			throw logic_error("residual key found an invalid component row");

		vector<pair<rs::Lit, rs::BigCoef>> effective;
		rs::BigVal gap = 0;
		if (!effectiveRow(clid, effective, gap)) return result;
		vector<pair<int64_t, rs::BigCoef>> terms;
		terms.reserve(effective.size());
		for (const auto& term : effective) {
			const rs::Lit literal = term.first;
			const Var variable = rs::toVar(literal) - 1;
			if (variable < 0 || variable >= assigns.size())
				throw logic_error("residual row contains an invalid variable");
			const lbool assigned = value(variable, assigns);
			const bool literal_true =
					assigned != l_Undef &&
					((literal > 0 && assigned == l_True) ||
					 (literal < 0 && assigned == l_False));
			if (literal_true) {
				gap -= term.second;
			} else if (assigned == l_Undef) {
				auto position = local.find(variable);
				if (position == local.end())
					throw logic_error("residual row escaped its component variables");
				const int64_t signed_local = literal > 0
						? static_cast<int64_t>(position->second + 1)
						: -static_cast<int64_t>(position->second + 1);
				terms.emplace_back(signed_local, term.second);
			}
		}
		if (gap <= 0) return result;

		rs::BigVal available = 0;
		rs::BigCoef minimum = 0;
		for (const auto& term : terms) {
			available += term.second;
			if (minimum == 0 || term.second < minimum) minimum = term.second;
		}
		if (terms.empty() || available < gap)
			throw logic_error("residual key reached an unpropagated conflict");
		// Boolean gap saturation: every nonzero attainable LHS is at least
		// minimum, so all thresholds in (0, minimum] have identical models.
		if (gap < minimum) gap = minimum;

		sort(terms.begin(), terms.end(),
				[](const auto& left, const auto& right) {
					return left.first < right.first;
				});
		result.active = true;
		appendNumber(terms.size(), result.bytes);
		for (const auto& term : terms) {
			appendBig(rs::BigVal(term.first), result.bytes);
			appendBig(term.second, result.bytes);
		}
		appendBig(gap, result.bytes);
		return result;
	};

	vector<vector<uint8_t>> records;
	unordered_set<EqualityGroupID> groups;
	for (ClID clid : component_rows) {
		if (static_cast<size_t>(clid) >= clid_binds_.size())
			throw logic_error("residual key row has no version binding");
		const ComponentBind& binding = clid_binds_[clid];
		if (binding.group == NO_EQUALITY_GROUP) {
			ResidualRow single = row(clid);
			if (!single.active) continue;
			vector<uint8_t> record;
			record.reserve(single.bytes.size() + 1);
			record.push_back(1);
			for (uint8_t byte : single.bytes) record.push_back(byte);
			records.emplace_back(std::move(record));
			continue;
		}
		groups.insert(binding.group);
	}

	for (EqualityGroupID group : groups) {
		ClID lower = clid_Undef;
		ClID upper = clid_Undef;
		for (const auto& entry : row_binds_) {
			const ComponentBind& binding = entry.second;
			if (binding.group != group) continue;
			if (binding.side == RowSide::LOWER) lower = binding.clid;
			else if (binding.side == RowSide::UPPER) upper = binding.clid;
			else throw logic_error("equality row has no direction");
		}
		ResidualRow low = row(lower);
		ResidualRow high = row(upper);
		if (low.active && !component_rows.count(lower))
			throw logic_error("active equality lower row escaped its component");
		if (high.active && !component_rows.count(upper))
			throw logic_error("active equality upper row escaped its component");
		if (!low.active && !high.active) continue;

		vector<uint8_t> record(1, 2);
		record.push_back(low.active ? 1 : 0);
		if (low.active) {
			appendNumber(low.bytes.size(), record);
			record.insert(record.end(), low.bytes.begin(), low.bytes.end());
		}
		record.push_back(high.active ? 1 : 0);
		if (high.active) {
			appendNumber(high.bytes.size(), record);
			record.insert(record.end(), high.bytes.begin(), high.bytes.end());
		}
		records.emplace_back(std::move(record));
	}

	if (sort_records) sort(records.begin(), records.end());
	ReferenceKey result;
	appendNumber(2, result.bytes);
	appendNumber(variables.size(), result.bytes);
	for (Var variable : variables)
		appendNumber(static_cast<uint64_t>(variable), result.bytes);
	appendNumber(records.size(), result.bytes);
	for (const vector<uint8_t>& record : records) {
		appendNumber(record.size(), result.bytes);
		result.bytes.insert(result.bytes.end(), record.begin(), record.end());
	}
	result.hash = 14695981039346656037ULL;
	for (uint8_t byte : result.bytes) {
		result.hash ^= byte;
		result.hash *= 1099511628211ULL;
	}
	return result;
}

void ComponentManager::initComponentStack(int nvars, int nlongcls) {
	comp_stack_.clear();
	comp_stack_.reserve(nvars + 1);
	comp_stack_.push_back(new Component(nvars, nlongcls));

	Component & orig = *(comp_stack_[0]);
	for(Var  v = 0; v < nvars; v++)    orig.pushVar(v);
	orig.closeVar();
	for(ClID c = 0; c < nlongcls; c++) orig.pushClID(c);
	orig.closeClID();

	vec<lbool> assigns(nvars + 1, l_Undef);
	CacheEntryID id = cache_.createEntryFor(*comp_stack_.back(), comp_stack_.size() - 1, *this, assigns);
	comp_stack_.back()->set_id(id);
}

void ComponentManager::initDecisionStack()
{
	dl_.clear();
	dl_.push_back(Decision(0,0));
	dl_.back().changeBranch();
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
	unsigned boundary = oldtop;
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
	for (p = 0; (v = targetcomp[p]) != var_Undef; p++) {
		if (varseen_[v] == SC_CANDIDATE) {
			searchComponent(v, assigns, nvars_in_comp, ncls_in_comp);
			if (nvars_in_comp == 1) {
				dl_.back().increaseModels(mpz_class(2), true);
				varseen_[v] = SC_DONE;
			}else{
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
				CacheEntryID id = this->cache_.createEntryFor(
						*comp_stack_.back(), comp_stack_.size() - 1, *this, assigns);
				if (id != 0) {
					comp_stack_.back()->set_id(id);
					assert(cache_.hasEntry(id));
					assert(cache_.hasEntry(targetcomp.id()));
					if (cache_.requestValueOf(*comp_stack_.back(), tmp_model_count)) {
						dl_.back().increaseModels(tmp_model_count, true);
						cache_.eraseEntry(id);
						delete comp_stack_.back();
						comp_stack_.pop_back();
					} else {
						cache_.entry(id).set_father(targetcomp.id());
						cache_.add_descendant(targetcomp.id(), id);
						boundary++;
					}
				}
			}
		}
	}

	Decision& curdl = dl_.back();
	curdl.setSplitCompsEnd(comp_stack_.size());

	for (auto i = oldtop; i < boundary; i++)
		for (auto j = i + 1; j < boundary; j++)
			if (comp_stack_[i]->nVars()< comp_stack_[j]->nVars())
				std::swap(comp_stack_[i], comp_stack_[j]);

	components += comp_stack_.size() - oldtop;
	if(comp_stack_.size() != oldtop) num_try_split++;
	return comp_stack_.size() - oldtop;
}

void ComponentManager::searchComponent(Var seed_var, const vec<lbool>& assigns, int& nvars_in_comp, int& ncls_in_comp){
	vec<Var> vars_in_comp;

	ncls_in_comp = 0;
	vars_in_comp.push(seed_var);
	varseen_[seed_var] = SC_SEEN;

	int p; Var v1, v2; ClID c;
	for(p = 0; p < vars_in_comp.size(); p++){
		v1 = vars_in_comp[p];

		for (const int* row = rowOccurrences(v1); (c = *row) != clid_Undef; ++row) {
			if(clseen_[c] == SC_CANDIDATE) {
				vector<pair<rs::Lit, rs::BigCoef>> effective;
				rs::BigVal gap = 0;
				if (!effectiveRow(c, effective, gap)) {
					clseen_[c] = SC_NOT_CANDIDATE;
					continue;
				}

				vector<pair<Var, rs::BigCoef>> unassigned;
				unassigned.reserve(effective.size());
				rs::BigVal available = 0;
				rs::BigCoef min_coefficient = 0;
				bool contains_seed = false;
				for (const auto& term : effective) {
					const rs::Lit literal = term.first;
					v2 = rs::toVar(literal) - 1;
					if (v2 < 0 || v2 >= assigns.size())
						throw logic_error("component row contains an invalid variable");
					const lbool assigned = value(v2, assigns);
					const bool literal_true = assigned != l_Undef &&
							((literal > 0 && assigned == l_True) ||
							 (literal < 0 && assigned == l_False));
					if (literal_true) {
						gap -= term.second;
					} else if (assigned == l_Undef) {
						unassigned.emplace_back(v2, term.second);
						available += term.second;
						if (min_coefficient == 0 || term.second < min_coefficient)
							min_coefficient = term.second;
						if (v2 == v1) contains_seed = true;
					}
				}
				if (gap <= 0) {
					clseen_[c] = SC_NOT_CANDIDATE;
					continue;
				}
				if (available < gap)
					throw logic_error("component traversal reached a residual conflict");
				if (!contains_seed) continue;

				for (const auto& term : unassigned) {
					v2 = term.first;
					if (varseen_[v2] == SC_NOT_CANDIDATE) continue;
					assert(value(v2, assigns) == l_Undef);
					var_frequency_[v2]++;
					if (varseen_[v2] == SC_CANDIDATE) {
						varseen_[v2] = SC_SEEN;
						vars_in_comp.push(v2);
					}
				}
				if (gap < min_coefficient) gap = min_coefficient;
				if (gap < INT_MAX) {
					gaps_[c] = gap.convert_to<int>();
				} else {
					throw logic_error("component manager gap exceeds int size");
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
	double max_score_a = -1;
	double max_score_f = -1;

	if(config.varSelectionHueristics == 0) {
		int p;
		for(p=0; c[p] != var_Undef; p++) {
			double score_f = var_frequency_[c[p]] + exscore[c[p]];
			double score_a = (double) activity[c[p] + 1];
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
			double score_a = (double) activity[c[p] + 1];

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
	heuristic_.bumpRows(found == heuristic_solver_rows_.end()
			? vector<RowVersionID>{} : vector<RowVersionID>{found->second});
}

HeuristicView ComponentManager::buildHeuristicView(const vec<lbool>& assigns, bool root,
		bool numeric) {
	const auto start = std::chrono::steady_clock::now();
	auto view = buildHeuristicScope(assigns, root);
	fillHeuristicRows(view, assigns, numeric);
	heuristic_.addViewSeconds(std::chrono::duration<double>(
			std::chrono::steady_clock::now() - start).count());
	return view;
}

HeuristicView ComponentManager::buildHeuristicScope(
		const vec<lbool>& assigns, bool root) {
	Component& component = topComponent();
	HeuristicView view;
	for (int i = 0; i < component.nVars(); ++i) {
		const Var v = component[i];
		if (v < 0 || v >= assigns.size())
			throw logic_error("heuristic component contains an invalid variable");
		if (root && assigns[v] != l_Undef) continue;
		if (assigns[v] != l_Undef)
			throw logic_error("heuristic component contains an assigned or invalid variable");
		view.variables.push_back(v);
		view.eligible.push_back(v);
	}
	std::sort(view.variables.begin(), view.variables.end());
	std::sort(view.eligible.begin(), view.eligible.end());
	return view;
}

void ComponentManager::fillHeuristicRows(
		HeuristicView& view, const vec<lbool>& assigns, bool numeric) {
	heuristic_.noteRowView(numeric);
	Component& component = topComponent();
	for (int i = component.nVars() + 1;
			i < component.nVars() + component.nlongCls() + 1; ++i) {
		const ClID clid = component[i];
		vector<pair<rs::Lit, rs::BigCoef>> terms;
		rs::BigVal gap = 0, available = 0;
		if (!effectiveRow(clid, terms, gap)) continue;
		HeuristicRow row;
		row.version = clid_binds_.at(clid).version;
		if (heuristic_.needsWeights()) row.failure_weight = heuristic_.weight(row.version);
		for (const auto& term : terms) {
			const Var v = rs::toVar(term.first) - 1;
			if (v < 0 || v >= assigns.size() || term.second <= 0)
				throw logic_error("invalid heuristic effective PB term");
			if (assigns[v] == l_Undef) {
				if (!numeric) row.support.push_back(v);
				available += term.second;
			} else if ((term.first > 0 && assigns[v] == l_True) ||
					(term.first < 0 && assigns[v] == l_False)) gap -= term.second;
		}
		if (gap <= 0) continue;
		if (available < gap) throw logic_error("heuristic reached an unhandled residual conflict");
		if (numeric) {
			vector<pair<Var, mpz_class>> ordered;
			for (const auto& term : terms) {
				const Var v = rs::toVar(term.first) - 1;
				if (assigns[v] == l_Undef)
					ordered.emplace_back(v, mpz_class(term.second.template convert_to<std::string>()));
			}
			std::sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) {
				return a.first < b.first;
			});
			Var previous = var_Undef;
			for (const auto& term : ordered) {
				if (term.first == previous) throw logic_error("non-canonical duplicate numeric PB variable");
				previous = term.first;
				row.support.push_back(term.first);
				row.coefficients.push_back(term.second);
			}
			row.gap = mpz_class(gap.template convert_to<std::string>());
		}
		if (!numeric) {
			std::sort(row.support.begin(), row.support.end());
			row.support.erase(std::unique(row.support.begin(), row.support.end()), row.support.end());
		}
		for (Var v : row.support)
			if (!std::binary_search(view.variables.begin(), view.variables.end(), v))
				throw logic_error("heuristic residual support escapes component");
		view.rows.push_back(std::move(row));
	}
}

Var ComponentManager::pickBranchVar(const vector<rs::ActValV>& activity,
		const vec<double>& exscore, const vec<lbool>& assigns) {
	if (config.dynamicVCIS == DynamicVCISMode::Off && config.heuristic == BranchHeuristic::Legacy)
		return pickBranchVar(activity, exscore);
	const auto start = std::chrono::steady_clock::now();
	auto view = buildHeuristicScope(assigns, false);
	const bool dynamic = config.dynamicVCIS != DynamicVCISMode::Off;
	const bool needs_rows = dynamic
			? (!usesHeuristicPath() || !hasPoolCandidate(view, topComponent().heuristic_inherited))
			: heuristic_.needsResidualRows(view, topComponent().heuristic_inherited);
	if (needs_rows) fillHeuristicRows(view, assigns, dynamic);
	heuristic_.addViewSeconds(std::chrono::duration<double>(
			std::chrono::steady_clock::now() - start).count());
	if (config.dynamicVCIS != DynamicVCISMode::Off) {
		Component& component = topComponent();
		vector<double> td, frequency, acts;
		if (needs_rows) for (Var v : view.variables) {
			if (static_cast<size_t>(v) >= dynamic_td_.size())
				throw logic_error("dynamic VCIS TD snapshot was not initialized");
			td.push_back(dynamic_td_[v]); frequency.push_back(var_frequency_[v]);
			// PBMC IDs are zero-based; RoundingSat reserves activity[0].
			acts.push_back(static_cast<double>(activity[v + 1]));
		}
		auto result = selectDynamicVCIS(view, td, frequency, acts, config.dynamicVCIS,
			config.vcisScale, config.vcisPoolSize, component.heuristic_inherited, dynamic_stats_, config.heuristicPool);
		if (result.status != HeuristicStatus::Selected ||
				!std::binary_search(view.eligible.begin(), view.eligible.end(), result.variable))
			throw logic_error("dynamic VCIS did not return an eligible variable");
		if (usesHeuristicPath()) component.heuristic_child = result.child_state;
		return result.variable;
	}
	if (view.eligible.empty()) throw logic_error("counting component has no heuristic candidates");
	auto result = heuristic_.select(view, topComponent().heuristic_inherited);
	if (usesHeuristicPath()) topComponent().heuristic_child = result.child_state;
	Var variable = result.variable;
	if (result.status != HeuristicStatus::Selected) {
		heuristic_.noteFallback();
		variable = config.heuristicFallbackDom ? view.eligible.front() : pickBranchVar(activity, exscore);
	}
	if (!std::binary_search(view.eligible.begin(), view.eligible.end(), variable) ||
			assigns[variable] != l_Undef)
		throw logic_error("heuristic returned an ineligible variable");
	return variable;
}

void ComponentManager::removeCachePollutions() {
	assert(topDecision().baseComp() == comp_stack_.size()-1);
	cache_.cleanAllDescendantsOf(comp_stack_.back()->id(), topDecision().numComps());
}

#ifndef LOW_PREC

int ComponentManager::gap(const vec<lbool>& assigns, int clID)
{
	rs::CRef cref = constraints_[clID];
	const rs::Constr& C = pbca_[cref];

	rs::BigVal gap = C.degree();
	// rs::BigCoef mincoef = C.degree();
	for (size_t j = 0; j < C.size(); j++) {
		if (C.lit(j) > 0) {
			if (assigns[rs::toVar(C.lit(j)) - 1] == l_True) gap -= C.coef(j);
			// else if (mincoef > C.coef(j)) mincoef = C.coef(j);
		} else {
			if (assigns[rs::toVar(C.lit(j)) - 1] == l_False) gap -= C.coef(j);
			// else if (mincoef > C.coef(j)) mincoef = C.coef(j);
		}
	}
	assert(gap > 0);
	// if ( slack < mincoef ) slack = mincoef;
	int intgap;
	if (mpz_fits_sint_p(gap.backend().data())) {
		intgap = gap.convert_to<int>();
	} else {
		cout << "component manager gap exceeds int size" << endl;
		exit(1);
	}
	return intgap;
}
#else

int ComponentManager::gap(const vec<lbool>& assigns, int clID)
{
	rs::CRef cref = constraints_[clID];
	const rs::Constr& C = pbca_[cref];

	rs::BigVal gap = C.degree();
	// rs::BigCoef mincoef = C.degree();
	for (size_t j = 0; j < C.size(); j++) {
		if (C.lit(j) > 0) {
			if (assigns[rs::toVar(C.lit(j)) - 1] == l_True) gap -= C.coef(j);
			// else if (mincoef > C.coef(j)) mincoef = C.coef(j);
		} else {
			if (assigns[rs::toVar(C.lit(j)) - 1] == l_False) gap -= C.coef(j);
			// else if (mincoef > C.coef(j)) mincoef = C.coef(j);
		}
	}
	assert(gap > 0);
	// if ( slack < mincoef ) slack = mincoef;
	int intgap;
	if (gap < INT_MAX) {
		intgap = gap.convert_to<int>();
	} else {
		cout << "component manager gap exceeds int size" << endl;
		exit(1);
	}
	return intgap;
}
#endif
