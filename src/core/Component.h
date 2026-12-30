/*
Copyright (c) 2025 Grabtaxi Holdings Pte Ltd (GRAB), All rights reserved.

Use of this source code is governed by an MIT-style license that can be found in the LICENSE file
*/

#ifndef COMPONENT_H_
#define COMPONENT_H_

#include "mtl/Vec.h"
#include "core/SolverTypes.h"
#include "core/Config.h"
#include "core/pbconstraint.h"

#include <gmpxx.h>
#include <algorithm>
#include <vector>
#include <deque>
#include <memory>
#include <variant>
#include <unordered_map>
#include <utility>
#include <stdexcept>
#include <math.h>

#include "roundingsatInclude.h" // for rs namespace

using namespace Glucose;
using namespace std;

namespace GPMC {

class SimpRows;
class ComponentManager;
class ComponentCache;

typedef int ClID;
#define clid_Undef (-1)

// The counter freezes its row catalog before component initialization.
// These references survive solver GC. No solver allocator offsets are retained.
PBconstraint snapshotConstraint(const rs::Constr& constraint, SourceRowID source);

struct ComponentBind {
	const RowInfo* row;
	ClID clid;
	ClID equality_mate = clid_Undef;
};

struct ReferenceKey {
	vector<uint8_t> bytes;
	uint64_t hash = 0;

	bool operator==(const ReferenceKey& other) const {
		return hash == other.hash && bytes == other.bytes;
	}
	bool operator!=(const ReferenceKey& other) const { return !(*this == other); }
};

using RowTemplateID = uint64_t;

struct ResidualRowKey {
	bool active = false;
	ReferenceKey row_template;
	// Active clause: empty. Other active rows: length and magnitude of s - 1.
	vector<uint8_t> gap;
};

struct ResidualRecordKey {
	uint8_t kind = 0;
	ResidualRowKey lower;
	ResidualRowKey upper;
};

struct PendingComponentKey {
	vector<uint8_t> variables;
	vector<ResidualRecordKey> records;

	uint64_t sizeInBytes() const {
		uint64_t bytes = variables.capacity();
		for (const ResidualRecordKey& record : records) {
			bytes += record.lower.row_template.bytes.capacity();
			bytes += record.lower.gap.capacity();
			bytes += record.upper.row_template.bytes.capacity();
			bytes += record.upper.gap.capacity();
		}
		return bytes + records.capacity() * sizeof(ResidualRecordKey);
	}
};

struct CompactComponentKey {
	vector<uint8_t> bytes;
	uint64_t hash = 0;

	bool operator==(const CompactComponentKey& other) const {
		return hash == other.hash && bytes == other.bytes;
	}
};

class RowTemplatePool {
	struct Entry {
		ReferenceKey key;
		uint64_t references = 0;
		bool alive = false;
		bool queued = false;
		// Intrusive links: a queued live entry or a reclaimed free slot.
		RowTemplateID next = 0;
	};

	vector<Entry> entries_;
	unordered_map<uint64_t, vector<RowTemplateID>> index_;
	RowTemplateID unused_head_ = 0, unused_tail_ = 0, free_head_ = 0;
	size_t unused_count_ = 0;
	uint64_t key_bytes_ = 0, index_bytes_ = 0, references_ = 0;
	uint64_t requests_ = 0;
	uint64_t reuses_ = 0;
	uint64_t wakes_ = 0;
	uint64_t reclaimed_ = 0;

	RowTemplateID find(const ReferenceKey& key) const;

public:
	RowTemplatePool();
	RowTemplatePool(const RowTemplatePool&) = delete;
	RowTemplatePool& operator=(const RowTemplatePool&) = delete;
	RowTemplatePool(RowTemplatePool&&) = default;
	RowTemplatePool& operator=(RowTemplatePool&&) = default;
	RowTemplateID probe(const ReferenceKey& key);
	RowTemplateID acquire(const ReferenceKey& key);
	void release(RowTemplateID id);
	void reclaim(bool all = false);
	uint64_t sizeInBytes() const;
	uint64_t requests() const { return requests_; }
	uint64_t reuses() const { return reuses_; }
	uint64_t wakes() const { return wakes_; }
	uint64_t reclaimed() const { return reclaimed_; }
	uint64_t references() const { return references_; }
	bool checkMemoryAccounting() const;
};

typedef unsigned CacheEntryID;

class Decision {
	int trail_pos_;
	bool cur_branch_;

	unsigned basecomp_;
	unsigned splitcompFrom_;	// [From, End)
	unsigned splitcompEnd_;

	uint64_t cache_branch_start_ = 0;

	mpz_class models_[2];
	bool hasmodel_[2];


public:
	// Seed for both value branches, never consumed by descendants.
	HeuristicPathState heuristic_seed;
	Decision(int trail_pos, unsigned basecomp, uint64_t cache_branch_start = 0) :
		trail_pos_(trail_pos), cur_branch_(false), basecomp_(basecomp),
		splitcompFrom_(basecomp + 1), splitcompEnd_(basecomp + 1), cache_branch_start_(cache_branch_start), models_{ 0, 0 }, hasmodel_{false, false} {
	}

	int trailPos() {
		return trail_pos_;
	}
	unsigned baseComp() const {
		return basecomp_;
	}

	//
	bool isFirstBranch() {
		return !cur_branch_;
	}
	void changeBranch(uint64_t cache_branch_start) {
		cur_branch_ = true;
		cache_branch_start_ = cache_branch_start;
	}

	//
	unsigned SplitCompsEnd() {
		return splitcompEnd_;
	}
	bool hasUnprocessedSplitComp() {
		return splitcompFrom_ < splitcompEnd_;
		// If true, the top of comp_stack is an unprocessed split component in this DL.
	}

	void setSplitCompsEnd(int end) {
		splitcompEnd_ = end;
	}
	void nextSplitComp() {
		splitcompEnd_--;
	}
	int numUnprocessedSplitComp() {
		return splitcompEnd_ - splitcompFrom_;
	}
	uint64_t cacheBranchStart() const { return cache_branch_start_; }
	// Methods on models
	const mpz_class totalModels() const {
		return models_[0] + models_[1];
	}

	const bool hasModel() const {
		return hasmodel_[false] || hasmodel_[true];
	}

	const mpz_class currentBranchModels() const {
		return models_[cur_branch_];
	}

	bool isUnSAT() {
		// return models_[cur_branch_] == 0;
		return !hasmodel_[cur_branch_];
	}

	void increaseModels(const mpz_class &nmodels, bool found = true) {
		if(found) {
			if(hasmodel_[cur_branch_])
				models_[cur_branch_] *= nmodels;
			else
				models_[cur_branch_] = nmodels;
		} else {
			models_[cur_branch_] = 0;
		}
		hasmodel_[cur_branch_] = found;
	}


};

// All live scopes share a soft memory budget in literal-sized slots.
struct ProofBudget {
	size_t limit = 0, used = 0, peak = 0, skipped = 0;
};

// Keys are missing signed decisions. Zero requests a check at the next
// real node even if the changed decision is absent from this proof.
class DecisionNogoods {
	using Proof = std::vector<rs::Lit>;
	std::unordered_multimap<rs::Lit, Proof> watches_;
	ProofBudget& budget_;
	size_t held_ = 0;
	static size_t cost(const Proof& proof) {
		return proof.capacity() + sizeof(decltype(watches_)::value_type) / sizeof(rs::Lit);
	}

public:
	explicit DecisionNogoods(ProofBudget& budget) : budget_(budget) {}
	DecisionNogoods(const DecisionNogoods&) = delete;
	DecisionNogoods& operator=(const DecisionNogoods&) = delete;
	~DecisionNogoods() { budget_.used -= held_; }

	size_t size() const { return watches_.size(); }
	bool watching(rs::Lit lit) const { return watches_.find(lit) != watches_.end(); }
	void watch(rs::Lit lit, Proof proof) {
		const auto slots = cost(proof);
		if (slots > budget_.limit - budget_.used) {
			++budget_.skipped;
			return; // Optional pruning only. Active solver reasons never enter this table.
		}
		watches_.emplace(lit, std::move(proof));
		held_ += slots;
		budget_.used += slots;
		budget_.peak = std::max(budget_.peak, budget_.used);
	}
	// Moving a watch keeps its node and its original budget charge.
	using Entry = decltype(watches_)::node_type;
	Entry take(rs::Lit lit) { return watches_.extract(lit); }
	void rewatch(Entry entry, rs::Lit lit) {
		entry.key() = lit;
		watches_.insert(std::move(entry));
	}
	void release(Entry entry) {
		const auto slots = cost(entry.mapped());
		held_ -= slots;
		budget_.used -= slots;
	}
	void wakeOnUndo(rs::Lit decision) {
		auto [it, end] = watches_.equal_range(-decision);
		while (it != end) {
			auto current = it++;
			if (current->second.size() > 1) rewatch(watches_.extract(current), 0);
		}
	}
};

class Component {
	// Scope is inherited down a single residual chain. A genuine split starts
	// independent scopes, irrespective of cache admission or slot recycling.
	friend class ComponentManager;
	uint64_t scope_ = 0;
	unsigned scope_root_ = 0;
	std::unique_ptr<DecisionNogoods> nogoods_;
	CacheEntryID id_ = 0;
	int nvars_;		// The number of variables in this component
	int ncls_;		// The number of long clauses (of size > 2) in this component


	vec<int> data_;	// [vars ..] @ [var_Undef] @ [clids ..] @ [clid_Undef]

public:
	HeuristicPathState heuristic_inherited;
	HeuristicPathState heuristic_child;
	Component(int nvars, int ncls) {
		capacity(nvars, ncls);
	}

	void capacity(int nvars, int ncls) {
		nvars_ = nvars;
		ncls_ = ncls;
		data_.capacity(nvars + ncls + 2);
	}

	// Store
	void pushVar(Var v) {
		assert(data_.size() <= nvars_);
		data_.push_(v);
	}
	void closeVar() {
		assert(data_.size() == nvars_);
		data_.push_(var_Undef);
	}
	void pushClID(ClID cid) {
		assert(data_.size() > nvars_);
		data_.push_(cid);
	}
	void closeClID() {
		assert(data_.size() == nvars_ + ncls_ + 1);
		data_.push_(clid_Undef);
	}

	// Access
	int nVars() const {
		return nvars_;
	}
	int nlongCls() const {
		return ncls_;
	}
	uint64_t scope() const { return scope_; }
	bool containsVariable(rs::Var variable) const {
		return variable > 0 && std::binary_search(varsBegin(), varsEnd(), variable - 1);
	}
	const Var* varsBegin() const { return &data_[0]; }
	const Var* varsEnd() const { return varsBegin() + nvars_; }
	const ClID* rowsBegin() const { return &data_[nvars_ + 1]; }
	const ClID* rowsEnd() const { return rowsBegin() + ncls_; }
	int& operator [](int i) {
		assert(data_[nvars_] == var_Undef);
		return data_[i];
	}
	int operator [](int i) const {
		assert(data_[nvars_+ncls_+1] == clid_Undef);
		return data_[i];
	}

	void set_id(CacheEntryID id) {
		id_ = id;
	}
	CacheEntryID id() {
		return id_;
	}

};

class CachedComponent {
	friend class ComponentCache;
	mpz_class model_count_;

	// the position where this
	// component is stored in the component stack
	// if this is non-zero, we may not simply delete this
	// component
	unsigned component_stack_id_ = 0;

	// theFather and theDescendants:
	// each CCacheEntry is a Node in a tree which represents the relationship
	// of the components stored
	CacheEntryID father_ = 0;
	CacheEntryID first_descendant_ = 0;
	CacheEntryID next_sibling_ = 0;
	CacheEntryID previous_sibling_ = 0;
	CacheEntryID bucket_older_ = 0, bucket_newer_ = 0;
	// Only published entries participate in insertion order.
	CacheEntryID older_ = 0, newer_ = 0;
	// A pending snapshot is replaced in place by either an owned compact
	// key or a duplicate marker. Traversal-only nodes start with monostate.
	struct Duplicate {};
	variant<monostate, PendingComponentKey, CompactComponentKey, Duplicate> key_;
	// Zero means traversal-only/pending; age starts when a value is published.
	uint64_t stored_sequence_ = 0;
	uint64_t birth_sequence_ = 0;

public:
	CachedComponent() = default;
	CachedComponent(const CachedComponent&) = delete;
	CachedComponent& operator=(const CachedComponent&) = delete;
	const mpz_class& model_count() const { return model_count_; }
	void set_model_count(const mpz_class& count) { model_count_ = count; }
	bool cacheEligible() const { return hasPendingKey() || hasCompactKey(); }
	uint64_t storedSequence() const { return stored_sequence_; }
	void setStoredSequence(uint64_t sequence) { stored_sequence_ = sequence; }
	uint64_t birthSequence() const { return birth_sequence_; }
	void setBirthSequence(uint64_t sequence) { birth_sequence_ = sequence; }

	// a cache entry is deletable
	// only if it is not connected to an active
	// component in the component stack
	bool deletable() {
		return component_stack_id_ == 0;
	}
	void eraseComponentStackID() {
		component_stack_id_ = 0;
	}
	void setComponentStackID(unsigned id) {
		component_stack_id_ = id;
	}

	uint64_t SizeInBytes() const {
		uint64_t bytes = sizeof(CachedComponent) + valueBytes(model_count_);
		if (hasPendingKey()) bytes += pendingKey().sizeInBytes();
		if (hasCompactKey()) bytes += compactKey().bytes.capacity();
		return bytes;
	}

	void set_next_sibling(CacheEntryID sb) {
		next_sibling_ = sb;
	}
	void set_first_descendant(CacheEntryID ds) {
		first_descendant_ = ds;
	}

	const CacheEntryID father() const {
		return father_;
	}
	CacheEntryID next_sibling() {
		return next_sibling_;
	}
	CacheEntryID first_descendant() {
		return first_descendant_;
	}

	const PendingComponentKey& pendingKey() const { return get<PendingComponentKey>(key_); }
	bool hasPendingKey() const { return holds_alternative<PendingComponentKey>(key_); }
	const CompactComponentKey& compactKey() const { return get<CompactComponentKey>(key_); }
	bool hasCompactKey() const { return holds_alternative<CompactComponentKey>(key_); }
	// Diagnostic view of the ownership references encoded in the compact key.
	vector<RowTemplateID> templateRefs() const;

private:
	static uint64_t valueBytes(const mpz_class& value) {
		return static_cast<uint64_t>(value.get_mpz_t()->_mp_alloc) * sizeof(mp_limb_t);
	}
};


class ComponentCache {
	vector<unique_ptr<CachedComponent>> entry_base_;
	vector<CacheEntryID> free_entry_base_slots_;

	vector<CacheEntryID> table_; // newest entry in each intrusive bucket
	CacheEntryID oldest_ = 0, newest_ = 0;
	uint64_t stored_entries_ = 0;
	uint64_t entry_limit_evictions_ = 0, entry_limit_cleanups_ = 0;
	uint64_t bucket_grows_ = 0;
	uint64_t duplicate_inserts_ = 0;

	uint64_t my_time_ = 0;
	uint64_t max_cells_ = defaultCacheMaxCells;
	uint64_t admission_skips_ = 0;
	uint64_t max_age_inserts_ = defaultCacheMaxAgeInserts;
	uint64_t insertion_sequence_ = 0;
	uint64_t lazy_evictions_ = 0;
	RowTemplatePool templates_;

public:
	ComponentCache() = default;
	ComponentCache(const ComponentCache&) = delete;
	ComponentCache& operator=(const ComponentCache&) = delete;
	void init(uint64_t max_cells = defaultCacheMaxCells, uint64_t max_age_inserts = defaultCacheMaxAgeInserts);
	bool enabled() const { return max_cells_ != 0; }

	void add_descendant(CacheEntryID compid, CacheEntryID descendantid) {
		assert(descendantid != entry(compid).first_descendant());
		auto& child = entry(descendantid);
		child.father_ = compid;
		child.previous_sibling_ = 0;
		child.set_next_sibling(entry(compid).first_descendant());
		if (child.next_sibling()) entry(child.next_sibling()).previous_sibling_ = descendantid;
		entry(compid).set_first_descendant(descendantid);
	}

	CachedComponent &entry(CacheEntryID id) {
		assert(entry_base_.size() > id);
		assert(entry_base_[id] != nullptr);
		return *entry_base_[id];
	}

	bool hasEntry(CacheEntryID id) {
		assert(entry_base_.size() > id);
		return entry_base_[id] != nullptr;
	}

	// Every component gets a traversal node. Only admitted ones freeze a key.
	CacheEntryID createEntryFor(Component &comp, unsigned stack_id, ComponentManager & manager, const vec<lbool>& assigns);

	// The caller detaches the entry from its search tree before erasing it.
	void eraseEntry(CacheEntryID id, bool reclaim_templates = true);
	// A finished search frame without a resident value needs no cache node.
	void releaseCompletedEntry(CacheEntryID id);

	void storeValueOf(CacheEntryID id, const mpz_class &model_count);

	bool requestValueOf(Component &comp, mpz_class &out_model_count);

	void deleteallentries();

	void cleanDescendantsSince(CacheEntryID id, uint64_t branch_start);

	void printStats() const {
		printf("c o Cache enabled         = %s\n", enabled() ? "yes" : "no");
		printf("c o Cache max cells       = %" PRIu64 "\n", max_cells_);
		printf("c o Cache admission skip  = %" PRIu64 "\n", admission_skips_);
		printf("c o Cache age inserts     = %" PRIu64 "\n", max_age_inserts_);
		printf("c o Cache lazy evict      = %" PRIu64 "\n", lazy_evictions_);
		printf("c o Cache entry limit     = %" PRIu64 "\n", cleanLimitEntries());
		printf("c o Cache limit cleanups  = %" PRIu64 "\n", entry_limit_cleanups_);
		printf("c o Cache limit evict     = %" PRIu64 "\n", entry_limit_evictions_);
		printf("c o Cache bucket grows    = %" PRIu64 "\n", bucket_grows_);
		printf("c o Cache lookup          = %"PRIu64"\n", num_cache_look_ups_);
		printf("c o Cache hit             = %"PRIu64"\n", num_cache_hits_);
		printf("c o Cache insert          = %"PRIu64"\n", insertion_sequence_);
		printf("c o Cache insert dedup    = %"PRIu64"\n", duplicate_inserts_);
		printf("c o Template request      = %"PRIu64"\n", templates_.requests());
		printf("c o Template reuse        = %"PRIu64"\n", templates_.reuses());
		printf("c o Template wake         = %"PRIu64"\n", templates_.wakes());
		printf("c o Template reclaim      = %"PRIu64"\n", templates_.reclaimed());
	}
	void printSummaryStats() const {
		printf("Cache lookups: %" PRIu64 "\n", num_cache_look_ups_);
		printf("Cache hits: %" PRIu64 "\n", num_cache_hits_);
		printf("Cache misses: %" PRIu64 "\n", num_cache_look_ups_ - num_cache_hits_);
		if(num_cache_look_ups_ == 0) printf("Cache hit ratio: N/A\n");
		else printf("Cache hit ratio: %.2f%%\n", 100.0 * num_cache_hits_ / num_cache_look_ups_);
		printf("Peak number of cache entries: %" PRIu64 "\n", peak_live_entries_);
	}
	uint64_t templateReferences() const { return templates_.references(); }
	uint64_t memoryUsageBytes() const;
	uint64_t insertionSequence() const { return insertion_sequence_; }
	uint64_t traversalSequence() const { return my_time_; }
	uint64_t lazyEvictions() const { return lazy_evictions_; }
	uint64_t storedEntries() const { return stored_entries_; }
	uint64_t entryLimitEvictions() const { return entry_limit_evictions_; }
	uint64_t entryLimitCleanups() const { return entry_limit_cleanups_; }
	uint64_t bucketGrows() const { return bucket_grows_; }
	uint64_t duplicateInserts() const { return duplicate_inserts_; }
	static uint64_t cleanLimitForAge(uint64_t age) {
		return age > UINT64_MAX / 20 ? UINT64_MAX : age * 20;
	}
	uint64_t cleanLimitEntries() const { return cleanLimitForAge(max_age_inserts_); }
	size_t bucketCount() const { return table_.size(); }
	bool checkLinkConsistency() const;
	bool checkMemoryAccounting() const;

private:
	uint64_t num_cache_hits_ = 0;
	uint64_t num_cache_look_ups_ = 0;
	uint64_t peak_live_entries_ = 0;
	uint64_t entry_bytes_ = 0;

	bool compactKey(const PendingComponentKey& pending, bool acquire,
			CompactComponentKey& compact);
	void releaseTemplates(const CompactComponentKey& key);
	bool staleEntry(CacheEntryID id) const;
	void cleanStaleSuffix(CacheEntryID first);
	void unlinkOrder(CacheEntryID id);
	void appendOrder(CacheEntryID id);
	void linkBucket(CacheEntryID id);
	void maybeGrowBuckets();
	void maybeCleanByEntryLimit(CacheEntryID protected_id);
	uint64_t evictOldestToCount(uint64_t desired, CacheEntryID protected_id = 0);
	void detachFromFather(CacheEntryID id);

	// removes the entry id from the hash table
	// but not from the entry base
	inline void removeFromHashTable(CacheEntryID id);

	// we delete the Component with ID id
	// and all its descendants from the cache
	inline void cleanPollutionsInvolving(CacheEntryID id);

	// delete entries, keeping the descendants tree consistent
	inline void removeFromDescendantsTree(CacheEntryID id);

	unsigned int clip(uint64_t ofs) const {
		return ofs % table_.size();
	}

};

class ComponentManager {
	enum scStateT {
		SC_NOT_CANDIDATE, SC_CANDIDATE, SC_SEEN, SC_DONE
	};

	//
	vec<uint32_t> occlists_;
	vec<int> occ_pool_;

	vec<scStateT> varseen_;
	vec<scStateT> clseen_;

	vec<double> var_frequency_;

	uint64_t components;
	uint64_t num_try_split;
	uint64_t decompose_count_ = 0;
	uint64_t next_scope_ = 1;
	ProofBudget proof_budget_;

	vector<Decision> dl_;
	vector<Component*> comp_stack_;

	ComponentCache cache_;

	ConfigComponentManager config;
	HeuristicEngine heuristic_;
	DynamicVCISStats dynamic_stats_;
	unordered_map<uint64_t, RowVersionID> heuristic_solver_rows_;

	// One-based RowVersionID -> local ClID, shared with simplification.
	vector<ClID> row_binds_;
	vector<ComponentBind> clid_binds_;
	// Solver rows added outside addRows() have no catalog entry.
	deque<RowInfo> extra_rows_;
	const SimpRows* simp_rows_ = nullptr;

	struct ResidualRow {
		vector<pair<Int, Int>> terms;
		Int gap;
		rs::BigVal available;
	};
	bool residualRow(ClID id, const vec<lbool>& assigns, ResidualRow& row) const;
	static vector<Var> activeVariables(const Component& component, const vec<lbool>& assigns);
	bool usesHeuristicPath() const {
		return isPersistentHeuristic(heuristic_.kind()) || heuristic_.kind() == BranchHeuristic::SHP ||
				dynamicVCISPersistent(config.dynamicVCIS);
	}

public:
	ComponentManager() : components(0), num_try_split(0) {}

	~ComponentManager()
	{
		while(comp_stack_.size() > 0){
			delete comp_stack_.back();
			comp_stack_.pop_back();
		}
	}

	void setConfig(ConfigComponentManager cfg) {
		this->config = cfg;
		// Input loading may detect a conflict before ComponentManager::init(). Keep
		// cache settings and statistics correct in that case as well.
		cache_.init(cfg.cacheMaxCells, cfg.cacheMaxAgeInserts);
		heuristic_.configure(cfg.heuristic, cfg.heuristicSeed);
	}

	// rows and simp_rows must outlive the search. rows is immutable after addRows().
	void init(int nvars, const vector<rs::CRef>& sconstraints,
			const rs::ConstraintAllocator& sca, const vector<RowInfo>& rows,
			const SimpRows* simp_rows = nullptr);
	bool hasRowBind(RowVersionID version) const;
	const ComponentBind& rowBind(RowVersionID version) const;
	RowVersionID rowVersion(ClID clid) const {
		return clid_binds_.at(static_cast<size_t>(clid)).row->version;
	}
	size_t rowCount() const { return clid_binds_.size(); }
	// Zero-based variable; frozen PB row incidence, terminated by clid_Undef.
	// Callers must filter current scope, active rows and residual support.
	const int* rowOccurrences(Var variable) const {
		if (variable < 0 || variable >= occlists_.size())
			throw std::out_of_range("invalid occurrence variable");
		return &occ_pool_[occlists_[variable]];
	}
	bool validRowBind(RowVersionID version, uint64_t solver_id) const;
	// Diagnostic encoding used by the reference-key tests.
	ReferenceKey referenceKey(Component& component, const vec<lbool>& assigns,
			bool sort_records = true) const;
	// Production builds the structured snapshot directly.
	PendingComponentKey pendingKey(Component& component, const vec<lbool>& assigns) const;

	// -1: a zero cache hit proved the branch UNSAT; otherwise unresolved count.
	int splitComponent(const vec<lbool>& assigns);


	// overloading for pb
	Glucose::Var pickBranchVar(const vector<rs::ActValV>& activity, const vec<double>& exscore);
	Glucose::Var pickBranchVar(const vector<rs::ActValV>& activity,
			const vec<double>& exscore, const vec<lbool>& assigns);
	HeuristicView buildHeuristicView(const vec<lbool>& assigns, bool root = false,
			bool numeric = false);
	void bumpHeuristicConflict(uint64_t solver_id);
	void bumpHeuristicRows(const vector<RowVersionID>& rows) { heuristic_.bumpRows(rows); }
	const HeuristicEngine& heuristicEngine() const { return heuristic_; }
	const DynamicVCISStats& dynamicVCISStats() const { return dynamic_stats_; }

	// Decision Stack
	Decision& topDecision() {
		return dl_.back();
	}
	const Component& decisionComponent(int level) const {
		return *comp_stack_.at(dl_.at(level).baseComp());
	}
	DecisionNogoods* scopeNogoods() {
		return proof_budget_.used ? comp_stack_[topComponent().scope_root_]->nogoods_.get() : nullptr;
	}
	const ProofBudget& proofBudget() const { return proof_budget_; }
	DecisionNogoods& ensureScopeNogoods() {
		auto& db = comp_stack_[topComponent().scope_root_]->nogoods_;
		if (!db) db = std::make_unique<DecisionNogoods>(proof_budget_);
		return *db;
	}
	Decision& prevDecision() {
		return *(dl_.end() - 2);
	}
	void pushDecision(int trailp) {
		dl_.push_back(Decision(trailp, comp_stack_.size() - 1, cache_.traversalSequence()));
		if (usesHeuristicPath()) dl_.back().heuristic_seed = topComponent().heuristic_child;
	}
	void popDecision() {
		dl_.pop_back();
	}

	// Component Stack
	Component& topComponent() {
		return *(comp_stack_.back());
	}
	void popComponent() {
		//assert(dl_.back().hasUnprocessedSplitComp());
		cache_.releaseCompletedEntry(comp_stack_.back()->id());
		delete comp_stack_.back();
		comp_stack_.pop_back();
		dl_.back().nextSplitComp();
	}

	ComponentCache &cache() {
		return cache_;
	}

	void cacheModelCountOf(unsigned stack_comp_id, const mpz_class &value) {
		cache_.storeValueOf(stack_comp_id, value);
	}
	void removeCachePollutions();
	void eraseComponentStackID() {
		if (cache_.hasEntry(comp_stack_.back()->id()))
			cache_.entry(comp_stack_.back()->id()).eraseComponentStackID();
	}

	void backjumpTo(int level) {
		while (dl_.size() > (unsigned) level + 1) {
			popDecision();
		}
		while (comp_stack_.size() > dl_.back().baseComp() + 1)
			popComponent();
		dl_.back().setSplitCompsEnd(comp_stack_.size());
	}

	// Debug

	void printStats() const {
		if (config.dynamicVCIS != DynamicVCISMode::Off || config.heuristic != BranchHeuristic::Legacy) {
			const auto& hs = heuristic_.stats();
			printf("c o Heuristic row views   = %" PRIu64 ", numeric %" PRIu64 "\n", hs.row_views, hs.numeric_views);
		}
		if (config.dynamicVCIS != DynamicVCISMode::Off) {
			printf("c o Dynamic VCIS           = %s\n", dynamicVCISName(config.dynamicVCIS));
			printf("c o Dynamic VCIS view time = %.6f s\n", heuristic_.stats().view_seconds);
			printf("c o Dynamic VCIS choices   = %" PRIu64 ", recomputations %" PRIu64 ", hits %" PRIu64 ", skips %" PRIu64 ", time %.6f s\n",
				dynamic_stats_.selections, dynamic_stats_.recomputations, dynamic_stats_.hits, dynamic_stats_.skips, dynamic_stats_.seconds);
		}
		if (!isScoreHeuristic(config.heuristic)) {
			const auto& hs = heuristic_.stats();
			printf("c o Heuristic selections  = %" PRIu64 " (fallback %" PRIu64 ")\n", hs.selections, hs.fallbacks);
			printf("c o Heuristic failures    = empty-cut %" PRIu64 ", zero-degree %" PRIu64 ", budget %" PRIu64 ", backend %" PRIu64 "\n", hs.empty_cuts, hs.zero_degrees, hs.budgets, hs.backend_failures);
			printf("c o Heuristic PaToH calls = %" PRIu64 "\n", hs.patoh_calls);
			if (config.heuristic == BranchHeuristic::DHP_P)
				printf("c o DHP-P partition hits  = %" PRIu64 "\n", hs.partition_hits);
			printf("c o Heuristic weights     = updates %" PRIu64 ", unmapped %" PRIu64 "\n", hs.weight_updates, hs.unmapped_conflicts);
			printf("c o Heuristic P queue     = hits %" PRIu64 ", skips %" PRIu64 ", rebuilds %" PRIu64 "\n", hs.persistent_hits, hs.persistent_skips, hs.persistent_rebuilds);
			printf("c o Heuristic SHP         = builds %" PRIu64 ", fallback-leaves %" PRIu64 ", skips %" PRIu64 ", time %.6f s\n", hs.shp_builds, hs.shp_fallback_leaves, hs.shp_skips, hs.shp_build_seconds);
			printf("c o Heuristic time        = view %.6f, select %.6f s\n", hs.view_seconds, hs.select_seconds);
		}
		printf("c o Components            = %"PRIu64"\n", components);
		printf("c o Split                 = %"PRIu64"\n", num_try_split);
		printf("c o Decompose count       = %" PRIu64 "\n", decompose_count_);
		cache_.printStats();
	}
	uint64_t decomposeCount() const { return decompose_count_; }
	void printCacheSummaryStats() const {
		cache_.printSummaryStats();
	}

	int searchNewLimLevel() {
		int level = dl_.size() - 1;
		while (level > 0 && dl_[level].totalModels() == 0 && dl_[level].numUnprocessedSplitComp()==1)
			//while (level > 0 && dl_[level].totalModels() == 0)
			level--;
		return level + 1;
	}

	void printScore(Var v, double activity) {
		printf("c o activity:%lf, var_freq:%lf\n", activity, var_frequency_[v]);
	}

protected:
	double scoreOf(Var v, double activity) {
		return var_frequency_[v];
	}

	lbool value(Var x, const vec<lbool>& assigns) const {
		return assigns[x];
	}	// The current value of a variable.

	void initComponentStack(int nvars, int ncls);
	void initDecisionStack();

	void searchComponent(Var seed_var, const vec<lbool>& assigns,
			int& nvar_in_comp, int& ncls_in_comp);
};


}

#endif /* COMPONENT_H_ */
