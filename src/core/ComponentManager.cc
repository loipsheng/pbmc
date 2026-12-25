/*
Copyright (c) 2025 Grabtaxi Holdings Pte Ltd (GRAB), All rights reserved.

Use of this source code is governed by an MIT-style license that can be found in the LICENSE file
*/

#include "core/Component.h"
#include "core/CacheKeyEncoding.h"
#include "core/simplify.h"
#include "mtl/Sort.h"
#include <utility>
#include <limits>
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
			if (!row_binds_.emplace(binding.version, binding.clid).second)
				throw logic_error("duplicate ComponentManager row binding");
		}
		clid_binds_.push_back(binding);
		// still need to fill up the var_frequency_ and occ
		for (size_t j = 0; j < C.size(); j++) {
			var_frequency_[rs::toVar(C.lit(j))-1]++;
			occ[rs::toVar(C.lit(j))-1].push(constraints_.size()-1); 
		}
	}
	for (const RowInfo& row : rows) {
		if (row.state == RowState::ATTACHED && !hasRowBind(row.version))
			throw logic_error("attached row is missing its ComponentManager binding");
		if (row.state == RowState::ROOT_TRUE && hasRowBind(row.version))
			throw logic_error("ROOT_TRUE row unexpectedly has a ComponentManager binding");
	}
	// The two frozen row IDs survive overlays and undo. Index them once so a
	// small cached component never has to walk unrelated formula rows.
	unordered_map<EqualityGroupID, pair<ClID, ClID>> equality_rows;
	for (const auto& binding : clid_binds_) {
		if (binding.group == NO_EQUALITY_GROUP) continue;
		auto& sides = equality_rows.try_emplace(binding.group, clid_Undef, clid_Undef).first->second;
		if (binding.side == RowSide::SINGLE)
			throw logic_error("equality row has no direction");
		auto& side = binding.side == RowSide::LOWER ? sides.first : sides.second;
		if (side != clid_Undef) throw logic_error("duplicate equality row direction");
		side = binding.clid;
	}
	for (const auto& group : equality_rows) {
		const auto [lower, upper] = group.second;
		if (lower == clid_Undef || upper == clid_Undef) continue;
		clid_binds_[lower].equality_mate = upper;
		clid_binds_[upper].equality_mate = lower;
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

	cache_.init(config.cacheMaxCells, config.cacheMaxAgeInserts);


	initComponentStack(nvars, constraints_.size());
	initDecisionStack();

	components = 1;
	num_try_split = 0;
	decompose_count_ = 0;
}
// end of init for roundingsat pb data structures

bool ComponentManager::hasRowBind(RowVersionID version) const {
	return row_binds_.find(version) != row_binds_.end();
}

const ComponentBind& ComponentManager::rowBind(RowVersionID version) const {
	auto found = row_binds_.find(version);
	if (found == row_binds_.end())
		throw logic_error("unknown row version in ComponentManager");
	return clid_binds_.at(found->second);
}

bool ComponentManager::validRowBind(
		RowVersionID version, uint64_t solver_id) const {
	auto found = row_binds_.find(version);
	if (found == row_binds_.end()) return false;
	const ComponentBind& binding = clid_binds_.at(found->second);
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

PendingComponentKey ComponentManager::pendingKey(
		Component& component, const vec<lbool>& assigns) const {
	vector<Var> variables;
	variables.reserve(component.nVars());
	for (int i = 0; i < component.nVars(); ++i) {
		const Var variable = component[i];
		if (variable < 0 || variable >= assigns.size())
			throw logic_error("invalid component variable");
		if (value(variable, assigns) != l_Undef) continue;
		variables.push_back(variable);
	}
	if (!is_sorted(variables.begin(), variables.end())) sort(variables.begin(), variables.end());
	if (adjacent_find(variables.begin(), variables.end()) != variables.end())
		throw logic_error("duplicate component variable");

	unordered_set<ClID> component_rows;
	component_rows.reserve(component.nlongCls());
	for (int i = component.nVars() + 1;
			i < component.nVars() + component.nlongCls() + 1; ++i)
		component_rows.insert(component[i]);

	vector<pair<rs::Lit, rs::BigCoef>> effective;
	vector<pair<uint64_t, rs::BigCoef>> terms;
	auto row = [&](ClID clid) {
		ResidualRowKey result;
		if (clid == clid_Undef) return result;
		if (clid < 0 || static_cast<size_t>(clid) >= constraints_.size())
			throw logic_error("residual key found an invalid component row");

		rs::BigVal gap = 0;
		if (!effectiveRow(clid, effective, gap)) return result;
		terms.clear();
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
				const auto position = lower_bound(variables.begin(), variables.end(), variable);
				if (position == variables.end() || *position != variable)
					throw logic_error("residual row escaped its component variables");
				// Ordered local literal code: 2*position + negative flag.
				// Delta encoding retains both variable identity and polarity.
				const auto local = static_cast<uint64_t>(position - variables.begin());
				terms.emplace_back(2 * local + (literal < 0 ? 1 : 0), term.second);
			}
		}
		if (gap <= 0) return result;

		rs::BigVal available = 0;
		rs::BigCoef divisor = 0;
		for (const auto& term : terms) {
			if (term.second <= 0) throw logic_error("non-positive cache coefficient");
			available += term.second;
			if (divisor != 1) {
				rs::BigCoef a = divisor, b = term.second;
				while (b != 0) { rs::BigCoef remainder = a % b; a = b; b = remainder; }
				divisor = a;
			}
		}
		if (terms.empty() || available < gap)
			throw logic_error("residual key reached an unpropagated conflict");
		// For integer/Boolean >= rows, divide by the positive coefficient GCD
		// and round the residual degree UP. This is key-only normalization.
		if (divisor > 1) {
			for (auto& term : terms) term.second /= divisor;
			gap = (gap - 1) / divisor + 1;
		}
		rs::BigCoef minimum = terms.front().second;
		bool unit_coefficients = true;
		for (const auto& term : terms) {
			if (term.second < minimum) minimum = term.second;
			if (term.second != 1) unit_coefficients = false;
		}
		if (gap < minimum) gap = minimum;

		sort(terms.begin(), terms.end(),
				[](const auto& left, const auto& right) {
					return left.first < right.first;
				});
		result.active = true;
		auto& bytes = result.row_template.bytes;
		CacheKeyEncoding::appendUnsigned(CacheKeyEncoding::rowVersion, bytes);
		CacheKeyEncoding::appendUnsigned(terms.size(), bytes);
		uint64_t previous = 0;
		for (size_t i = 0; i < terms.size(); ++i) {
			if (i != 0 && terms[i].first <= previous)
				throw logic_error("duplicate residual literal");
			CacheKeyEncoding::appendDelta(terms[i].first, previous, bytes);
			// Coefficients are positive. Write the magnitude directly into the
			// row's buffer, including the common one-byte coefficient case.
			const auto& coef = terms[i].second;
			bytes.push_back(1);
			if (coef <= UINT8_MAX) {
				bytes.push_back(1);
				bytes.push_back(coef.convert_to<uint8_t>());
			} else {
				CacheKeyEncoding::appendUnsigned(boost::multiprecision::msb(coef) / 8 + 1, bytes);
				boost::multiprecision::export_bits(coef, back_inserter(bytes), 8, true);
			}
		}
		result.row_template.hash = CacheKeyEncoding::hashBytes(bytes);
		if (!unit_coefficients || gap != 1) {
			const rs::BigVal offset = gap - 1;
			const size_t length = offset == 0 ? 0 : boost::multiprecision::msb(offset) / 8 + 1;
			CacheKeyEncoding::appendUnsigned(length, result.gap);
			if (offset != 0)
				boost::multiprecision::export_bits(offset, back_inserter(result.gap), 8, true);
		}
		return result;
	};

	vector<ResidualRecordKey> records;
	for (ClID clid : component_rows) {
		if (static_cast<size_t>(clid) >= clid_binds_.size())
			throw logic_error("residual key row has no version binding");
		const ComponentBind& binding = clid_binds_[clid];
		if (binding.group == NO_EQUALITY_GROUP) {
			ResidualRowKey single = row(clid);
			if (!single.active) continue;
			ResidualRecordKey record;
			record.kind = 1;
			record.lower = std::move(single);
			records.emplace_back(std::move(record));
			continue;
		}
		const bool is_lower = binding.side == RowSide::LOWER;
		const ClID lower = is_lower ? clid : binding.equality_mate;
		const ClID upper = is_lower ? binding.equality_mate : clid;
		if (!is_lower && component_rows.count(lower)) continue;
		ResidualRowKey low = row(lower);
		ResidualRowKey high = row(upper);
		if (low.active && !component_rows.count(lower))
			throw logic_error("active equality lower row escaped its component");
		if (high.active && !component_rows.count(upper))
			throw logic_error("active equality upper row escaped its component");
		if (!low.active && !high.active) continue;

		ResidualRecordKey record;
		record.kind = 2;
		record.lower = std::move(low);
		record.upper = std::move(high);
		records.emplace_back(std::move(record));
	}

	PendingComponentKey result;
	CacheKeyEncoding::appendUnsigned(CacheKeyEncoding::snapshotVersion, result.variables);
	CacheKeyEncoding::appendUnsigned(variables.size(), result.variables);
	uint64_t previous = 0;
	for (Var variable : variables)
		CacheKeyEncoding::appendDelta(static_cast<uint64_t>(variable), previous, result.variables);
	result.records = std::move(records);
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
				CacheEntryID id = this->cache_.createEntryFor(
						*comp_stack_.back(), comp_stack_.size() - 1, *this, assigns);
				if (id != 0) {
					comp_stack_.back()->set_id(id);
					assert(cache_.hasEntry(id));
					assert(cache_.hasEntry(targetcomp.id()));
					if (cache_.requestValueOf(*comp_stack_.back(), tmp_model_count)) {
						cache_.eraseEntry(id);
						delete comp_stack_.back();
						comp_stack_.pop_back();
						if (tmp_model_count == 0) {
							// A zero cache value proves this branch UNSAT. Do not
							// turn it into hasModel=true or multiply later factors.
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
	view.variables.reserve(component.nVars());
	for (int i = 0; i < component.nVars(); ++i) {
		const Var v = component[i];
		if (v < 0 || v >= assigns.size())
			throw logic_error("heuristic component contains an invalid variable");
		if (root && assigns[v] != l_Undef) continue;
		if (assigns[v] != l_Undef)
			throw logic_error("heuristic component contains an assigned or invalid variable");
		view.variables.push_back(v);
	}
	std::sort(view.variables.begin(), view.variables.end());
	view.eligible = view.variables;
	return view;
}

static mpz_class residualScoreInteger(const rs::BigVal& value) {
#ifdef LOW_PREC
	// Numeric heuristic rows contain only positive coefficients and gaps.
	if (value <= std::numeric_limits<unsigned long>::max())
		return mpz_class(value.convert_to<unsigned long>());
	std::uint64_t words[4];
	const auto end = boost::multiprecision::export_bits(value, words, 64, false);
	mpz_class result;
	mpz_import(result.get_mpz_t(), end - words, -1, sizeof(words[0]), 0, 0, words);
	return result;
#else
	return mpz_class(value.backend().data());
#endif
}

void ComponentManager::fillHeuristicRows(
		HeuristicView& view, const vec<lbool>& assigns, bool numeric) {
	heuristic_.noteRowView(numeric);
	Component& component = topComponent();
	const bool weighted = heuristic_.needsWeights();
	vector<pair<rs::Lit, rs::BigCoef>> terms;
	vector<pair<Var, size_t>> ordered;
	for (int i = component.nVars() + 1;
			i < component.nVars() + component.nlongCls() + 1; ++i) {
		const ClID clid = component[i];
		rs::BigVal gap = 0, available = 0;
		if (!effectiveRow(clid, terms, gap)) continue;
		HeuristicRow row;
		row.version = clid_binds_.at(clid).version;
		ordered.clear();
		for (size_t j = 0; j < terms.size(); ++j) {
			const auto& term = terms[j];
			const Var v = rs::toVar(term.first) - 1;
			if (v < 0 || v >= assigns.size() || term.second <= 0)
				throw logic_error("invalid heuristic effective PB term");
			if (assigns[v] == l_Undef) {
				if (numeric) ordered.emplace_back(v, j);
				else row.support.push_back(v);
				available += term.second;
			} else if ((term.first > 0 && assigns[v] == l_True) ||
					(term.first < 0 && assigns[v] == l_False)) gap -= term.second;
		}
		if (gap <= 0) continue;
		if (available < gap) throw logic_error("heuristic reached an unhandled residual conflict");
		if (weighted) row.failure_weight = heuristic_.weight(row.version);
		if (numeric) {
			std::sort(ordered.begin(), ordered.end());
			row.support.reserve(ordered.size());
			row.coefficients.reserve(ordered.size());
			Var previous = var_Undef;
			for (const auto& [v, j] : ordered) {
				if (v == previous) throw logic_error("non-canonical duplicate numeric PB variable");
				previous = v;
				row.support.push_back(v);
				row.coefficients.push_back(residualScoreInteger(terms[j].second));
			}
			row.gap = residualScoreInteger(gap);
		} else {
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
	if (config.dynamicVCIS == DynamicVCISMode::Off && isScoreHeuristic(config.heuristic))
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
		vector<double> td, frequency;
		vector<rs::ActValV> acts;
		if (needs_rows) {
			td.reserve(view.variables.size());
			frequency.reserve(view.variables.size());
			acts.reserve(view.variables.size());
			for (Var v : view.variables) {
				if (static_cast<size_t>(v) >= dynamic_td_.size())
					throw logic_error("dynamic VCIS TD snapshot was not initialized");
				td.push_back(dynamic_td_[v]);
				frequency.push_back(var_frequency_[v]);
				// RoundingSat reserves activity[0] and stores scores beyond double's range.
				acts.push_back(activity[v + 1]);
			}
		}
		auto result = selectDynamicVCIS(view, td, frequency, acts, config.dynamicVCIS,
			component.heuristic_inherited, dynamic_stats_);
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
		variable = pickBranchVar(activity, exscore);
	}
	if (!std::binary_search(view.eligible.begin(), view.eligible.end(), variable) ||
			assigns[variable] != l_Undef)
		throw logic_error("heuristic returned an ineligible variable");
	return variable;
}

void ComponentManager::removeCachePollutions() {
	assert(topDecision().baseComp() == comp_stack_.size()-1);
	cache_.cleanDescendantsSince(comp_stack_.back()->id(), topDecision().cacheBranchStart());
}
