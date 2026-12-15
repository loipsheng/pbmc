/*
Copyright (c) 2025 Grabtaxi Holdings Pte Ltd (GRAB), All rights reserved.

Use of this source code is governed by an MIT-style license that can be found in the LICENSE file
*/

#include <iostream>
#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <memory>
#include <gmpxx.h>
#include "core/Component.h"
#include "utils/Output.h"

// #define USE_SYSINFO

#ifdef USE_SYSINFO
#include <sys/sysinfo.h>
#endif

using namespace GPMC;
using namespace std;

namespace {
// Opt-in so ordinary solves pay no clock-read overhead. Both the residual
// snapshot and each compact encoding attempt (including misses) are measured.
class CacheKeyTimer {
	using Clock = std::chrono::steady_clock;
	bool enabled_;
	double& seconds_;
	Clock::time_point start_;
public:
	CacheKeyTimer(bool enabled, double& seconds, uint64_t& calls)
			: enabled_(enabled), seconds_(seconds) {
		if (enabled_) { ++calls; start_ = Clock::now(); }
	}
	~CacheKeyTimer() {
		if (enabled_)
			seconds_ += std::chrono::duration<double>(Clock::now() - start_).count();
	}
};
}

static uint64_t cacheHash(const vector<uint8_t>& bytes) {
	uint64_t hash = 14695981039346656037ULL;
	for (uint8_t byte : bytes) {
		hash ^= byte;
		hash *= 1099511628211ULL;
	}
	return hash;
}

static void appendCacheNumber(uint64_t value, vector<uint8_t>& output) {
	do {
		uint8_t byte = static_cast<uint8_t>(value & 0x7fU);
		value >>= 7;
		if (value != 0) byte |= 0x80U;
		output.push_back(byte);
	} while (value != 0);
}

static uint64_t readCacheNumber(
		const vector<uint8_t>& input, size_t& position, size_t end) {
	uint64_t result = 0;
	unsigned shift = 0;
	while (position < end && shift < 64) {
		const uint8_t byte = input[position++];
		result |= static_cast<uint64_t>(byte & 0x7fU) << shift;
		if ((byte & 0x80U) == 0) return result;
		shift += 7;
	}
	throw logic_error("invalid residual cache integer");
}

static void skipCacheBig(
		const vector<uint8_t>& input, size_t& position, size_t end) {
	if (position >= end) throw logic_error("missing residual cache bigint");
	const uint8_t sign = input[position++];
	if (sign == 0) return;
	if (sign != 1 && sign != 2)
		throw logic_error("invalid residual cache bigint sign");
	const uint64_t length = readCacheNumber(input, position, end);
	if (length > end - position)
		throw logic_error("truncated residual cache bigint");
	position += static_cast<size_t>(length);
}

static ResidualRowKey splitResidualRow(
		const vector<uint8_t>& input, size_t begin, size_t end) {
	ResidualRowKey row;
	row.active = true;
	size_t position = begin;
	const uint64_t terms = readCacheNumber(input, position, end);
	for (uint64_t i = 0; i < terms; ++i) {
		skipCacheBig(input, position, end);
		skipCacheBig(input, position, end);
	}
	const size_t gap_begin = position;
	skipCacheBig(input, position, end);
	if (position != end) throw logic_error("trailing residual row data");
	row.row_template.bytes.assign(input.begin() + begin, input.begin() + gap_begin);
	row.row_template.hash = cacheHash(row.row_template.bytes);
	row.gap.assign(input.begin() + gap_begin, input.begin() + end);
	return row;
}

RowTemplatePool::RowTemplatePool() {
	entries_.emplace_back();
}

RowTemplateID RowTemplatePool::find(const ReferenceKey& key) const {
	auto bucket = index_.find(key.hash);
	if (bucket == index_.end()) return 0;
	for (RowTemplateID id : bucket->second) {
		if (id < entries_.size() && entries_[id].alive && entries_[id].key == key)
			return id;
	}
	return 0;
}

RowTemplateID RowTemplatePool::probe(const ReferenceKey& key) {
	requests_++;
	return find(key);
}

RowTemplateID RowTemplatePool::acquire(const ReferenceKey& key) {
	requests_++;
	RowTemplateID id = find(key);
	if (id != 0) {
		Entry& entry = entries_[id];
		reuses_++;
		if (entry.references == 0) {
			wakes_++;
		}
		entry.references++;
		++references_;
		return id;
	}

	if (free_head_ != 0) {
		id = free_head_;
		free_head_ = entries_[id].next;
		entries_[id].next = 0;
	} else {
		id = entries_.size();
		entries_.emplace_back();
	}
	Entry& entry = entries_[id];
	entry.key = key;
	entry.references = 1;
	entry.alive = true;
	key_bytes_ += entry.key.bytes.capacity();
	auto& ids = index_[key.hash];
	index_bytes_ -= ids.capacity() * sizeof(RowTemplateID);
	ids.push_back(id);
	index_bytes_ += ids.capacity() * sizeof(RowTemplateID);
	++references_;
	return id;
}

void RowTemplatePool::release(RowTemplateID id) {
	if (id == 0 || id >= entries_.size() || !entries_[id].alive ||
			entries_[id].references == 0)
		throw logic_error("invalid row-template release");
	Entry& entry = entries_[id];
	entry.references--;
	--references_;
	if (entry.references == 0 && !entry.queued) {
		entry.queued = true;
		if (unused_tail_) entries_[unused_tail_].next = id;
		else unused_head_ = id;
		unused_tail_ = id;
		++unused_count_;
	}
}

void RowTemplatePool::reclaim(bool all) {
	if (!all && unused_count_ < 256) return;
	const size_t count = all ? unused_count_ : unused_count_ / 2;
	for (size_t i = 0; i < count; ++i) {
		const RowTemplateID id = unused_head_;
		Entry& entry = entries_[id];
		unused_head_ = entry.next;
		if (!unused_head_) unused_tail_ = 0;
		--unused_count_;
		entry.next = 0;
		entry.queued = false;
		if (entry.references != 0) continue;
		auto bucket = index_.find(entry.key.hash);
		assert(bucket != index_.end());
		auto& ids = bucket->second;
		ids.erase(remove(ids.begin(), ids.end(), id), ids.end());
		if (ids.empty()) {
			index_bytes_ -= ids.capacity() * sizeof(RowTemplateID);
			index_.erase(bucket);
		}
		key_bytes_ -= entry.key.bytes.capacity();
		vector<uint8_t>().swap(entry.key.bytes);
		entry.key.hash = 0;
		entry.alive = false;
		entry.next = free_head_;
		free_head_ = id;
		reclaimed_++;
	}
}

uint64_t RowTemplatePool::sizeInBytes() const {
	// Include bucket arrays and estimated hash-node links; allocator metadata
	// is intentionally outside this estimate, as for the component cache.
	return sizeof(RowTemplatePool) + entries_.capacity() * sizeof(Entry)
			+ key_bytes_ + index_bytes_
			+ index_.bucket_count() * sizeof(void*)
			+ index_.size() * (sizeof(decltype(index_)::value_type) + sizeof(void*));
}

bool RowTemplatePool::checkMemoryAccounting() const {
	uint64_t keys = 0, index = 0, refs = 0;
	for (const auto& entry : entries_) {
		keys += entry.key.bytes.capacity();
		refs += entry.references;
	}
	for (const auto& bucket : index_)
		index += bucket.second.capacity() * sizeof(RowTemplateID);
	return keys == key_bytes_ && index == index_bytes_ && refs == references_;
}

unsigned PackedComponent::_bits_per_clause = 0;
unsigned PackedComponent::_bits_per_variable = 0;
unsigned PackedComponent::_variable_mask = 0;
unsigned PackedComponent::_clause_mask = 0;

#if 0
int availableRAMSize(){
#ifdef USE_SYSINFO
	struct sysinfo info;
	sysinfo(&info);

	uint64_t free_ram_bytes = info.freeram *(uint64_t) info.mem_unit;
	int free_ram = free_ram_bytes / 1048576;

	int maximum_cache_size = (int) opt_cachesize;

	if (opt_cachesize <= 0 || free_ram <= 0) {
		printf("c o Not enough memory to run.\n");
		exit(1);
	}

	if (opt_cachesize > free_ram) {
		maximum_cache_size = 7 * free_ram / 10;
#ifdef DEBUG
		printf("c o WARNING: Maximum cache size larger than free RAM available\n");
		printf("c o Free RAM %d MB\n", free_ram);
		printf("c o Maximum cache size : %d MB -> %d MB\n", (int) opt_cachesize, maximum_cache_size);
#endif
	}
	return maximum_cache_size;

#else
	return default_cachesize;
#endif
}
#endif

void ComponentCache::init(int cachesize, CacheMode mode,
		bool single_sort, bool profile_keys, uint64_t max_cells,
		uint64_t max_age_inserts) {
	if (cachesize <= 0) throw invalid_argument("cache size must be positive");
	clearStorage();
	mode_ = mode;
	single_sort_ = single_sort;
	profile_keys_ = profile_keys;
	max_cells_ = max_cells;
	admission_skips_ = 0;
	max_age_inserts_ = max_age_inserts;
	insertion_sequence_ = 0;
	lazy_evictions_ = 0;
	key_build_calls_ = 0;
	key_build_seconds_ = 0;
	templates_ = RowTemplatePool();
	vector<CachedComponent*>().swap(entry_base_);
	vector<CacheEntryID>().swap(free_entry_base_slots_);
	vector<CacheBucket*>().swap(table_);
	entry_base_.push_back(new CachedComponent()); // dummy element
	maximum_cache_size_bytes = static_cast<uint64_t>(cachesize) * 1048576;
	// Leave most of a small budget for actual entries, rather than reserving
	// two million entry pointers or a multi-megabyte empty bucket array.
	const uint64_t bucket_count = bypass() ? 1 : min<uint64_t>(
			residual() ? 65537 : 900001,
			max<uint64_t>(1, maximum_cache_size_bytes / 8 / sizeof(void*)));
	table_.resize(bucket_count, nullptr);

	my_time_ = 0;
	num_occupied_buckets_ = 0;
	num_cache_hits_ = 0;
	num_cache_look_ups_ = 0;
	num_cache_inserts_ = 0;
	num_cache_reduce_ = 0;
	sum_cache_hit_sizes_ = 0;
	num_cached_components_ = 0;
	sum_size_cached_components_ = 0;
	live_entries_ = peak_live_entries_ = 0;

	recompute_bytes_memory_usage();
}

ComponentCache::~ComponentCache() {
	clearStorage();
}

void ComponentCache::clearStorage() {
	for (CachedComponent* entry : entry_base_) {
		if (entry == nullptr) continue;
		releaseTemplates(*entry);
		delete entry;
	}
	templates_.reclaim(true);
	for (CacheBucket* bucket : table_) delete bucket;
	entry_base_.clear();
	table_.clear();
}

PendingComponentKey ComponentCache::pendingKey(
		const ReferenceKey& key) const {
	PendingComponentKey pending;
	const vector<uint8_t>& input = key.bytes;
	size_t position = 0;
	const uint64_t version = readCacheNumber(input, position, input.size());
	if (version != 2) throw logic_error("unsupported residual cache key version");
	const uint64_t variables = readCacheNumber(input, position, input.size());
	for (uint64_t i = 0; i < variables; ++i)
		readCacheNumber(input, position, input.size());
	pending.variables.assign(input.begin(), input.begin() + position);

	const uint64_t records = readCacheNumber(input, position, input.size());
	pending.records.reserve(records);
	for (uint64_t i = 0; i < records; ++i) {
		const uint64_t length = readCacheNumber(input, position, input.size());
		if (length > input.size() - position)
			throw logic_error("truncated residual cache record");
		const size_t end = position + static_cast<size_t>(length);
		if (position >= end) throw logic_error("empty residual cache record");
		ResidualRecordKey record;
		record.kind = input[position++];
		if (record.kind == 1) {
			record.lower = splitResidualRow(input, position, end);
			position = end;
		} else if (record.kind == 2) {
			if (position >= end) throw logic_error("missing equality lower state");
			if (input[position++]) {
				const uint64_t row_length = readCacheNumber(input, position, end);
				if (row_length > end - position)
					throw logic_error("truncated equality lower row");
				record.lower = splitResidualRow(
						input, position, position + static_cast<size_t>(row_length));
				position += static_cast<size_t>(row_length);
			}
			if (position >= end) throw logic_error("missing equality upper state");
			if (input[position++]) {
				const uint64_t row_length = readCacheNumber(input, position, end);
				if (row_length > end - position)
					throw logic_error("truncated equality upper row");
				record.upper = splitResidualRow(
						input, position, position + static_cast<size_t>(row_length));
				position += static_cast<size_t>(row_length);
			}
			if (position != end) throw logic_error("trailing equality cache data");
		} else {
			throw logic_error("invalid residual cache record kind");
		}
		pending.records.emplace_back(std::move(record));
	}
	if (position != input.size()) throw logic_error("trailing residual cache key data");
	return pending;
}

namespace {
// Gap is a positive arbitrary-precision integer in sign/magnitude encoding.
// Compare numeric magnitude, not the lexicographic order of its varint length.
int compareCacheGap(const vector<uint8_t>& left, const vector<uint8_t>& right) {
	if (left.empty() || right.empty() || left[0] != 1 || right[0] != 1)
		throw logic_error("residual cache gap must be positive");
	size_t lp = 1, rp = 1;
	const uint64_t ln = readCacheNumber(left, lp, left.size());
	const uint64_t rn = readCacheNumber(right, rp, right.size());
	if (ln != left.size() - lp || rn != right.size() - rp)
		throw logic_error("invalid residual cache gap length");
	if (ln != rn) return ln < rn ? -1 : 1;
	for (; lp < left.size(); ++lp, ++rp)
		if (left[lp] != right[rp]) return left[lp] < right[rp] ? -1 : 1;
	return 0;
}

struct CompactRowReference {
	RowTemplateID id = 0; // Zero denotes an inactive equality side.
	const vector<uint8_t>* gap = nullptr;
};

struct CompactRecordReference {
	uint8_t kind;
	CompactRowReference lower, upper;
};
}

bool ComponentCache::compactKey(
		const PendingComponentKey& pending, bool take_references,
		CompactComponentKey& compact, vector<RowTemplateID>& references) {
	CacheKeyTimer timer(profile_keys_, key_build_seconds_, key_build_calls_);
	if (!references.empty()) throw logic_error("cache references must start empty");
	struct AcquiredReferences {
		RowTemplatePool& pool;
		vector<RowTemplateID> ids;
		~AcquiredReferences() { for (auto id : ids) pool.release(id); }
	} acquired{templates_, {}};
	if (take_references) acquired.ids.reserve(pending.records.size() * 2);
	vector<CompactRecordReference> records;
	records.reserve(pending.records.size());
	for (const auto& source : pending.records) {
		CompactRecordReference record{source.kind, {}, {}};
		auto intern = [&](const ResidualRowKey& row, CompactRowReference& target) {
			if (!row.active) return true;
			target.id = take_references ? templates_.acquire(row.row_template)
					: templates_.probe(row.row_template);
			if (target.id == 0) return false;
			if (take_references) acquired.ids.push_back(target.id);
			target.gap = &row.gap;
			return true;
		};
		if (!intern(source.lower, record.lower)) return false;
		if (source.kind == 2 && !intern(source.upper, record.upper)) return false;
		if ((source.kind != 1 && source.kind != 2) ||
				(source.kind == 1 && record.lower.id == 0))
			throw logic_error("invalid residual record");
		records.push_back(record);
	}
	// Content-addressed TemplateID identifies the complete signed local LHS.
	// Sorting integer IDs groups identical LHS without comparing whole rows.
	sort(records.begin(), records.end(), [](const auto& a, const auto& b) {
		if (a.kind != b.kind) return a.kind < b.kind;
		if (a.lower.id != b.lower.id) return a.lower.id < b.lower.id;
		if (a.kind == 1) return false; // max-gap selection follows this sort
		if (a.upper.id != b.upper.id) return a.upper.id < b.upper.id;
		const int lower = a.lower.id ? compareCacheGap(*a.lower.gap, *b.lower.gap) : 0;
		if (lower) return lower < 0;
		return a.upper.id && compareCacheGap(*a.upper.gap, *b.upper.gap) < 0;
	});
	vector<RowTemplateID> discarded;
	if (take_references) discarded.reserve(records.size());
	size_t kept = 0;
	for (const auto& record : records) {
		if (record.kind == 1 && kept != 0 && records[kept - 1].kind == 1 &&
				records[kept - 1].lower.id == record.lower.id) {
			auto& previous = records[kept - 1].lower;
			if (compareCacheGap(*previous.gap, *record.lower.gap) < 0)
				previous.gap = record.lower.gap;
			if (take_references) discarded.push_back(record.lower.id);
		} else {
			records[kept++] = record;
		}
	}
	records.resize(kept);
	compact.bytes = pending.variables;
	appendCacheNumber(records.size(), compact.bytes);
	if (take_references) {
		size_t retained_references = 0;
		for (const auto& record : records)
			retained_references += (record.lower.id != 0) + (record.upper.id != 0);
		references.reserve(retained_references);
	}
	for (const auto& source : records) {
		vector<uint8_t> record(1, source.kind);
		auto appendRow = [&](const CompactRowReference& row) {
			record.push_back(row.id != 0 ? 1 : 0);
			if (row.id == 0) return;
			appendCacheNumber(row.id, record);
			appendCacheNumber(row.gap->size(), record);
			record.insert(record.end(), row.gap->begin(), row.gap->end());
			if (take_references) references.push_back(row.id);
		};
		appendRow(source.lower);
		if (source.kind == 2) appendRow(source.upper);
		appendCacheNumber(record.size(), compact.bytes);
		compact.bytes.insert(compact.bytes.end(), record.begin(), record.end());
	}
	compact.hash = cacheHash(compact.bytes);
	for (auto id : discarded) templates_.release(id);
	acquired.ids.clear(); // Remaining references are adopted by the caller.
	return true;
}

void ComponentCache::releaseTemplates(CachedComponent& component) {
	for (RowTemplateID id : component.templateRefs()) templates_.release(id);
	component.templateRefs().clear();
}

void ComponentCache::eraseEntry(CacheEntryID id, bool reclaim_templates) {
	CachedComponent* component = &entry(id);
	removeFromHashTable(id);
	cache_bytes_memory_usage_ -= component->SizeInBytes();
	if (legacy() && component->cacheEligible())
		sum_size_cached_components_ -= component->num_variables();
	const uint64_t pool_before = templates_.sizeInBytes();
	releaseTemplates(*component);
	if (reclaim_templates) templates_.reclaim(false);
	cache_bytes_memory_usage_ -= pool_before;
	cache_bytes_memory_usage_ += templates_.sizeInBytes();
	--num_cached_components_;
	if (!bypass()) {
		assert(live_entries_ > 0);
		--live_entries_;
	}
	delete component;
	entry_base_[id] = nullptr;
	cache_bytes_memory_usage_ -= free_entry_base_slots_.capacity() * sizeof(CacheEntryID);
	free_entry_base_slots_.push_back(id);
	cache_bytes_memory_usage_ += free_entry_base_slots_.capacity() * sizeof(CacheEntryID);
}

CacheEntryID ComponentCache::createEntryFor(Component& comp, unsigned stack_id,
		ComponentManager& manager) {
	if (residual()) throw logic_error("residual cache requires assignment snapshot");
	return createEntry(comp, stack_id, manager, nullptr);
}

#if 0
void ComponentCache::test_descendantstree_consistency() {
	for (unsigned id = 2; id < entry_base_.size(); id++)
		if (entry_base_[id] != nullptr) {
			CacheEntryID act_child = entry(id).first_descendant();
			while (act_child) {
				CacheEntryID next_child = entry(act_child).next_sibling();
				assert(entry(act_child).father() == id);

				act_child = next_child;
			}
			CacheEntryID father = entry(id).father();
			CacheEntryID act_sib = entry(father).first_descendant();
#ifndef NDEBUG
			bool found = false;
#endif
			while (act_sib) {
				CacheEntryID next_sib = entry(act_sib).next_sibling();
#ifndef NDEBUG
				if (act_sib == id)
					found = true;
#endif
				act_sib = next_sib;
			}
			assert(found);
		}
}
#endif

uint64_t ComponentCache::recompute_bytes_memory_usage() {
	cache_bytes_memory_usage_ = sizeof(ComponentCache) + sizeof(CacheBucket *) * table_.capacity();
	cache_bytes_memory_usage_ += templates_.sizeInBytes() - sizeof(RowTemplatePool);
	cache_bytes_memory_usage_ += entry_base_.capacity() * sizeof(CachedComponent*);
	cache_bytes_memory_usage_ += free_entry_base_slots_.capacity() * sizeof(CacheEntryID);
	for (auto pbucket : table_)
		if (pbucket != nullptr)
			cache_bytes_memory_usage_ += pbucket->getBytesMemoryUsage();
	for (auto pentry : entry_base_)
		if (pentry != nullptr)
			cache_bytes_memory_usage_ += pentry->SizeInBytes();

	return cache_bytes_memory_usage_;
}

CacheEntryID ComponentCache::createEntryFor(Component& comp, unsigned stack_id,
		ComponentManager& manager, const vec<lbool>& assigns) {
	return createEntry(comp, stack_id, manager, &assigns);
}

CacheEntryID ComponentCache::createEntry(Component& comp, unsigned stack_id,
		ComponentManager& manager, const vec<lbool>* assigns) {
	++my_time_;
	if (!bypass() && cache_bytes_memory_usage_ >= maximum_cache_size_bytes) {
		if (deleteEntries()) ++num_cache_reduce_;
	}
	// Build before taking a slot, so a rejected snapshot cannot leave a live,
	// unaccounted entry in the cache.
	const uint64_t cells = static_cast<uint64_t>(comp.nVars()) * comp.nlongCls();
	const bool eligible = bypass() || max_cells_ == 0 || cells <= max_cells_;
	unique_ptr<CachedComponent> component(legacy() && eligible
			? (assigns ? new CachedComponent(comp, manager, *assigns)
					: new CachedComponent(comp, manager))
			: new CachedComponent());
	component->setCacheEligible(eligible);
	if (!eligible) ++admission_skips_;
	if (residual() && eligible) {
		CacheKeyTimer timer(profile_keys_, key_build_seconds_, key_build_calls_);
		component->setPendingKey(pendingKey(manager.referenceKey(comp, *assigns, !single_sort_)));
	}
	CacheEntryID id;
	if (free_entry_base_slots_.empty()) {
		const auto before = entry_base_.capacity();
		entry_base_.push_back(component.get());
		cache_bytes_memory_usage_ += (entry_base_.capacity() - before) * sizeof(CachedComponent*);
		id = entry_base_.size() - 1;
	} else {
		id = free_entry_base_slots_.back();
		free_entry_base_slots_.pop_back();
		entry_base_[id] = component.get();
	}
	component->setComponentStackID(stack_id);
	component->set_creation_time(my_time_);
	cache_bytes_memory_usage_ += component->SizeInBytes();
	if (legacy() && eligible) sum_size_cached_components_ += component->num_variables();
	++num_cached_components_;
	if (!bypass()) {
		++live_entries_;
		peak_live_entries_ = max(peak_live_entries_, live_entries_);
	}
	component.release();
	return id;
}

void ComponentCache::reclaimTemplates(bool all) {
	const uint64_t before = templates_.sizeInBytes();
	templates_.reclaim(all);
	cache_bytes_memory_usage_ -= before;
	cache_bytes_memory_usage_ += templates_.sizeInBytes();
}

bool ComponentCache::staleEntry(CacheEntryID id) const {
	auto* candidate = entry_base_[id];
	return max_age_inserts_ != 0 && id > 1 && candidate->deletable() &&
			candidate->storedSequence() != 0 &&
			insertion_sequence_ - candidate->storedSequence() > max_age_inserts_;
}

void ComponentCache::cleanStalePrefix(unsigned bucket, size_t count) {
	// Buckets are oldest-to-newest. Remove the old prefix backwards so vector
	// erasure cannot invalidate the remaining indices. Root/active records
	// remain linked even when they are inside the otherwise expired prefix.
	uint64_t removed = 0;
	for (size_t position = count; position != 0; --position) {
		const CacheEntryID id = (*table_[bucket])[position - 1];
		if (!staleEntry(id)) continue;
		removeFromDescendantsTree(id);
		eraseEntry(id, false);
		++removed;
	}
	if (removed) {
		lazy_evictions_ += removed;
		reclaimTemplates(true);
	}
}

bool ComponentCache::requestValueOf(Component &comp, mpz_class &rn) {
	if (bypass()) return false;
	CachedComponent& packedcomp = entry(comp.id());
	if (!packedcomp.cacheEligible()) return false;
	++num_cache_look_ups_;
	CompactComponentKey key;
	unsigned bucket;
	if (residual()) {
		if (!packedcomp.hasPendingKey() || packedcomp.hasCompactKey() ||
				!packedcomp.templateRefs().empty())
			throw logic_error("residual cache lookup lost its entry snapshot");
		vector<RowTemplateID> references;
		if (!compactKey(packedcomp.pendingKey(), false, key, references)) return false;
		bucket = clip(key.hash);
	} else bucket = clip(packedcomp.hashkey());
	if (!isBucketAt(bucket)) return false;
	// Newest first, like EDPLLSim. Check exact equality before expiry: an old
	// matching entry can still hit, but a hit never changes its insertion age.
	for (size_t position = table_[bucket]->size(); position != 0; --position) {
		const CacheEntryID id = (*table_[bucket])[position - 1];
		auto& candidate = entry(id);
		const bool equal = residual() ? candidate.compactKey() == key :
				candidate.hashkey() == packedcomp.hashkey() && candidate.equals(packedcomp);
		if (equal) {
			++num_cache_hits_;
			sum_cache_hit_sizes_ += residual() ? comp.nVars() : candidate.num_variables();
			rn = candidate.model_count();
			return true;
		}
		if (staleEntry(id)) {
			cleanStalePrefix(bucket, position);
			return false;
		}
	}
	return false;
}

bool ComponentCache::deleteEntries() {
	// Preserve root and active snapshots. The configured size is a soft limit:
	// active search state cannot be evicted, even if it exceeds the budget.
	vector<uint64_t> ages;
	for (size_t id = 2; id < entry_base_.size(); ++id)
		if (entry_base_[id] && entry_base_[id]->deletable())
			ages.push_back(entry_base_[id]->creation_time());
	const uint64_t pool_before = templates_.sizeInBytes();
	templates_.reclaim(true);
	cache_bytes_memory_usage_ -= pool_before;
	cache_bytes_memory_usage_ += templates_.sizeInBytes();
	if (ages.empty()) return pool_before != templates_.sizeInBytes();
	const auto middle = ages.begin() + ages.size() / 2;
	nth_element(ages.begin(), middle, ages.end());
	const uint64_t cutoff = *middle;
	for (size_t id = 2; id < entry_base_.size(); ++id)
		if (entry_base_[id] && entry_base_[id]->deletable() &&
				entry_base_[id]->creation_time() <= cutoff) {
			removeFromDescendantsTree(id);
			eraseEntry(id, false);
		}
	reclaimTemplates(true);
	return true;
}

void ComponentCache::deleteallentries() {
	for (size_t id = 2; id < entry_base_.size(); ++id)
		if (entry_base_[id]) {
			removeFromDescendantsTree(id);
			eraseEntry(id, false);
		}
	reclaimTemplates(true);
}

void PackedComponent::adjustPackSize(unsigned int maxVarId, unsigned int maxClId) {
	_bits_per_variable = (unsigned int) ceil(log((double) maxVarId + 1) / log(2.0));
	_bits_per_clause = (unsigned int) ceil(log((double) maxClId + 1) / log(2.0));

	_variable_mask = _clause_mask = 0;
	for (unsigned int i = 0; i < _bits_per_variable; i++)
		_variable_mask = (_variable_mask << 1) + 1;
	for (unsigned int i = 0; i < _bits_per_clause; i++)
		_clause_mask = (_clause_mask << 1) + 1;
}


namespace GPMC {
bool PackedComponent::equals(const PackedComponent &comp) const {
	if (clauses_ofs_ != comp.clauses_ofs_)
		return false;

	unsigned* p = data_;
	unsigned* r = comp.data_;
	while ((*p || *(p + 1)) && *p == *r) {		// modified by k-hasimt. One more 0 is added in the end of a packed component.
		p++;
		r++;
	}
	return *p == *r && *(p + 1) == *(r + 1);
}

PackedComponent::PackedComponent(Component &rComp, ComponentManager & manager) {
	int max_diff = 0;
	Var v1, v2;
	ClID c1, c2;
	int i, j;
	int s;

	// Calculate the length of bits (*1) to represent difference of ids of adjacent vars
	v2 = rComp[0];
	for (i = 1; (v1 = rComp[i]) != var_Undef; i++) {
		int diff = v1 - v2;
		if (diff > max_diff)
			max_diff = diff;
		v2 = v1;
	}
	unsigned bits_per_var_diff = (unsigned int) ceil(log((double) max_diff + 1) / log(2.0));
	if (bits_per_var_diff == 0)
		bits_per_var_diff = 1;
	assert(bits_per_var_diff != 0);
	assert((bits_per_var_diff & 31) != 0);
	assert(bits_per_var_diff <= _bits_per_variable);

	// Calculate the length of bits (*2) to represent difference of ids of adjacent clauses
	max_diff = 1;
	unsigned bits_per_clause_diff = 0;
	if (rComp.nlongCls()) {
		i = rComp.nVars() + 1;
		c2 = rComp[i];
		for (i++; (c1 = rComp[i]) != clid_Undef; i++) {
			int diff = c1 - c2;
			if (diff > max_diff)
				max_diff = diff;
			c2 = c1;
		}
		bits_per_clause_diff = (unsigned int) ceil(log((double) max_diff + 1) / log(2.0));
	}
	assert(bits_per_clause_diff <= _bits_per_clause);

	// data_ : a bit sequence, packed in unsigned(32bit) containers,
	// [length (*1) (5bits)][First var id][diffseq...][0][length (*2)][1st clauseID][diffseq...][0][0] (rough sketch of content)
	unsigned data_size = _bits_per_variable + 5 + _bits_per_clause + 5
			+ (rComp.nVars() - 1) * bits_per_var_diff
			+ (rComp.nlongCls() - 1) * bits_per_clause_diff;
	if (rComp.nlongCls()) {
		i = rComp.nVars() + 1;
		ClID c = rComp[i];
		data_size += manager.nBitsOfWeight(c);
		for (i++; (c = rComp[i]) != clid_Undef; i++) {
			data_size += manager.nBitsOfWeight(c);
		}
	}
	data_size = data_size / _bitsPerBlock + 4;

	unsigned * p = data_ = (unsigned*) malloc(sizeof(unsigned) * data_size);
	allocated_words_ = data_size;
	if(p == NULL)
		throw OutOfMemoryException();

	unsigned int bitpos;

	*p = bits_per_var_diff;
	bitpos = 5;
	*p |= rComp[0] << bitpos;
	bitpos += _bits_per_variable;

	unsigned hashkey_vars = rComp[0];

	v2 = rComp[0];
	for (i = 1; (v1 = rComp[i]) != var_Undef; i++) {
		*p |= ((unsigned) (v1 - v2)) << bitpos;
		bitpos += bits_per_var_diff;
		hashkey_vars = hashkey_vars * 3 + (v1 - v2);
		if (bitpos >= _bitsPerBlock) {
			bitpos -= _bitsPerBlock;
			*(++p) = ((v1 - v2) >> (bits_per_var_diff - bitpos));
		}
		v2 = v1;
	}
	if (bitpos > 0)
		p++;

	clauses_ofs_ = p - data_; // starting the clause part

	unsigned hashkey_clauses = 0;
	if (rComp.nlongCls()) {
		*p = bits_per_clause_diff;
		bitpos = 5;

		hashkey_clauses = rComp[rComp.nVars() + 1];
		*p |= rComp[rComp.nVars() + 1] << bitpos;
		bitpos += _bits_per_clause;

		i = rComp.nVars() + 1;
		c2 = rComp[i];
		// s = manager.slack(c2) - 1;
		s = manager.gap(c2) - 1;
		int bits_of_weight = manager.nBitsOfWeight(c2);
		if ( bits_of_weight > 0 ) {
			*p |= ((unsigned) (s)) << bitpos;
			bitpos += bits_of_weight;
			hashkey_clauses = hashkey_clauses * 3 + s;
			if (bitpos >= _bitsPerBlock) {
				bitpos -= _bitsPerBlock;
				*(++p) = (s >> (bits_of_weight - bitpos));
			}
		}

		j = 0;
		for (i++, j++; (c1 = rComp[i]) != clid_Undef; i++, j++) {
			*p |= ((unsigned) (c1 - c2)) << (bitpos);
			bitpos += bits_per_clause_diff;
			hashkey_clauses = hashkey_clauses * 3 + (c1 - c2);
			if (bitpos >= _bitsPerBlock) {
				bitpos -= _bitsPerBlock;
				*(++p) = ((c1 - c2) >> (bits_per_clause_diff - bitpos));
			}
			c2 = c1;
			// s = manager.slack(c2) - 1;
			s = manager.gap(c2) - 1;
			bits_of_weight = manager.nBitsOfWeight(c1);
			if ( bits_of_weight > 0 ) {
				*p |= ((unsigned) (s)) << (bitpos);
				bitpos += bits_of_weight;
				hashkey_clauses = hashkey_clauses * 3 + s;
				if (bitpos >= _bitsPerBlock) {
					bitpos -= _bitsPerBlock;
					*(++p) = (s >> (bits_of_weight - bitpos));
				}
			}
		}
		if (bitpos > 0)
			p++;
	}
	*p = 0;
	*(p + 1) = 0;	// added by k-hasimt
	hashkey_ = hashkey_vars + (((unsigned long) hashkey_clauses) << 16);

}

PackedComponent::PackedComponent(Component &rComp, ComponentManager & manager, const vec<lbool>& assigns ) {
	int max_diff = 0;
	Var v1, v2;
	ClID c1, c2;
	int i, j;
	int s;

	// Calculate the length of bits (*1) to represent difference of ids of adjacent vars
	v2 = rComp[0];
	for (i = 1; (v1 = rComp[i]) != var_Undef; i++) {
		int diff = v1 - v2;
		if (diff > max_diff)
			max_diff = diff;
		v2 = v1;
	}
	unsigned bits_per_var_diff = (unsigned int) ceil(log((double) max_diff + 1) / log(2.0));
	if (bits_per_var_diff == 0)
		bits_per_var_diff = 1;
	assert(bits_per_var_diff != 0);
	assert((bits_per_var_diff & 31) != 0);
	assert(bits_per_var_diff <= _bits_per_variable);

	// Calculate the length of bits (*2) to represent difference of ids of adjacent clauses
	max_diff = 1;
	unsigned bits_per_clause_diff = 0;
	if (rComp.nlongCls()) {
		i = rComp.nVars() + 1;
		c2 = rComp[i];
		for (i++; (c1 = rComp[i]) != clid_Undef; i++) {
			int diff = c1 - c2;
			if (diff > max_diff)
				max_diff = diff;
			c2 = c1;
		}
		bits_per_clause_diff = (unsigned int) ceil(log((double) max_diff + 1) / log(2.0));
	}
	assert(bits_per_clause_diff <= _bits_per_clause);

	// data_ : a bit sequence, packed in unsigned(32bit) containers,
	// [length (*1) (5bits)][First var id][diffseq...][0][length (*2)][1st clauseID][diffseq...][0][0] (rough sketch of content)
	unsigned data_size = _bits_per_variable + 5 + _bits_per_clause + 5
			+ (rComp.nVars() - 1) * bits_per_var_diff
			+ (rComp.nlongCls() - 1) * bits_per_clause_diff;
	if (rComp.nlongCls()) {
		i = rComp.nVars() + 1;
		ClID c = rComp[i];
		data_size += manager.nBitsOfWeight(c);
		for (i++; (c = rComp[i]) != clid_Undef; i++) {
			data_size += manager.nBitsOfWeight(c);
		}
	}
	data_size = data_size / _bitsPerBlock + 4;

	unsigned * p = data_ = (unsigned*) malloc(sizeof(unsigned) * data_size);
	allocated_words_ = data_size;
	if(p == NULL)
		throw OutOfMemoryException();

	unsigned int bitpos;

	*p = bits_per_var_diff;
	bitpos = 5;
	*p |= rComp[0] << bitpos;
	bitpos += _bits_per_variable;

	unsigned hashkey_vars = rComp[0];

	v2 = rComp[0];
	for (i = 1; (v1 = rComp[i]) != var_Undef; i++) {
		*p |= ((unsigned) (v1 - v2)) << bitpos;
		bitpos += bits_per_var_diff;
		hashkey_vars = hashkey_vars * 3 + (v1 - v2);
		if (bitpos >= _bitsPerBlock) {
			bitpos -= _bitsPerBlock;
			*(++p) = ((v1 - v2) >> (bits_per_var_diff - bitpos));
		}
		v2 = v1;
	}
	if (bitpos > 0)
		p++;

	clauses_ofs_ = p - data_; // starting the clause part

	unsigned hashkey_clauses = 0;
	if (rComp.nlongCls()) {
		*p = bits_per_clause_diff;
		bitpos = 5;

		hashkey_clauses = rComp[rComp.nVars() + 1];
		*p |= rComp[rComp.nVars() + 1] << bitpos;
		bitpos += _bits_per_clause;

		i = rComp.nVars() + 1;
		c2 = rComp[i];
		// s = manager.slack(assigns, c2) - 1;
		s = manager.gap(assigns, c2) - 1;
		int bits_of_weight = manager.nBitsOfWeight(c2);
		if ( bits_of_weight > 0 ) {
			*p |= ((unsigned) (s)) << bitpos;
			bitpos += bits_of_weight;
			hashkey_clauses = hashkey_clauses * 3 + s;
			if (bitpos >= _bitsPerBlock) {
				bitpos -= _bitsPerBlock;
				*(++p) = (s >> (bits_of_weight - bitpos));
			}
		}

		j = 0;
		for (i++, j++; (c1 = rComp[i]) != clid_Undef; i++, j++) {
			*p |= ((unsigned) (c1 - c2)) << (bitpos);
			bitpos += bits_per_clause_diff;
			hashkey_clauses = hashkey_clauses * 3 + (c1 - c2);
			if (bitpos >= _bitsPerBlock) {
				bitpos -= _bitsPerBlock;
				*(++p) = ((c1 - c2) >> (bits_per_clause_diff - bitpos));
			}
			c2 = c1;
			// s = manager.slack( assigns, c2) - 1;
			s = manager.gap(assigns, c2) - 1;
			bits_of_weight = manager.nBitsOfWeight(c1);
			if ( bits_of_weight > 0 ) {
				*p |= ((unsigned) (s)) << (bitpos);
				bitpos += bits_of_weight;
				hashkey_clauses = hashkey_clauses * 3 + s;
				if (bitpos >= _bitsPerBlock) {
					bitpos -= _bitsPerBlock;
					*(++p) = (s >> (bits_of_weight - bitpos));
				}
			}
		}
		if (bitpos > 0)
			p++;
	}
	*p = 0;
	*(p + 1) = 0;	// added by k-hasimt
	hashkey_ = hashkey_vars + (((unsigned long) hashkey_clauses) << 16);

}

void ComponentCache::cleanPollutionsInvolving(CacheEntryID id) {
	CacheEntryID father = entry(id).father();
	if (entry(father).first_descendant() == id) {
		entry(father).set_first_descendant(entry(id).next_sibling());
	} else {
		CacheEntryID act_sibl = entry(father).first_descendant();
		while (act_sibl) {
			CacheEntryID next_sibl = entry(act_sibl).next_sibling();
			if (next_sibl == id) {
				entry(act_sibl).set_next_sibling(
						entry(next_sibl).next_sibling());
				break;
			}
			act_sibl = next_sibl;
		}
	}
	CacheEntryID next_child = entry(id).first_descendant();
	entry(id).set_first_descendant(0);
	while (next_child) {
		CacheEntryID act_child = next_child;
		next_child = entry(act_child).next_sibling();
		cleanPollutionsInvolving(act_child);
	}
	eraseEntry(id);
}

void ComponentCache::removeFromHashTable(CacheEntryID id) {
	if (!entry(id).cacheEligible()) return;
	if (residual() && !entry(id).hasCompactKey()) return;
	unsigned int v = clip(residual()
			? entry(id).compactKey().hash
			: entry(id).hashkey());
	if (isBucketAt(v))
		for (auto it = table_[v]->begin(); it != table_[v]->end(); it++) {
			if (*it == id) {
				// Preserve oldest-to-newest insertion order for lazy expiry.
				table_[v]->erase(it);
				if (table_[v]->empty()) {
					cache_bytes_memory_usage_ -= table_[v]->getBytesMemoryUsage();
					delete table_[v];
					table_[v] = nullptr;
					--num_occupied_buckets_;
				}
				break;
			}
		}
}

void ComponentCache::removeFromDescendantsTree(CacheEntryID id) {
	assert(hasEntry(id));
	// we need a father for this all to work
	assert(entry(id).father());
	assert(hasEntry(entry(id).father()));


	CacheEntryID father = entry(id).father();
	if (entry(father).first_descendant() == id) {
		entry(father).set_first_descendant(entry(id).next_sibling());
	} else {
		CacheEntryID act_sibl = entry(father).first_descendant();
		while (act_sibl) {
			CacheEntryID next_sibl = entry(act_sibl).next_sibling();
			if (next_sibl == id) {
				entry(act_sibl).set_next_sibling(
						entry(next_sibl).next_sibling());
				break;
			}
			act_sibl = next_sibl;
		}
	}

	CacheEntryID act_child = entry(id).first_descendant();
	while (act_child) {
		CacheEntryID next_child = entry(act_child).next_sibling();
		entry(act_child).set_father(father);
		entry(act_child).set_next_sibling(entry(father).first_descendant());
		entry(father).set_first_descendant(act_child);
		act_child = next_child;
	}
}

void ComponentCache::storeValueOf(CacheEntryID id, const mpz_class &model_count) {
	if (bypass()) {
		while (entry(id).first_descendant())
			cleanPollutionsInvolving(entry(id).first_descendant());
		return;
	}
	// Keep this traversal record and its descendants for pollution tracking,
	// but build neither a key nor a value for a rejected component.
	if (!entry(id).cacheEligible()) return;
	const bool invalid_snapshot = residual() && (!entry(id).hasPendingKey() ||
			entry(id).hasCompactKey() || !entry(id).templateRefs().empty());
	if (entry(id).storedSequence() != 0 || invalid_snapshot)
		throw logic_error("cache entry snapshot was already stored");
	if (insertion_sequence_ == UINT64_MAX)
		throw overflow_error("cache insertion sequence exhausted");
	// when storing the new model count the size of the model count
	// and hence that of the component will change
	cache_bytes_memory_usage_ -= entry(id).SizeInBytes();
	const uint64_t pool_before = templates_.sizeInBytes();

	unsigned int bucket_id;
	if (residual()) {
		CompactComponentKey key;
		vector<RowTemplateID> references;
		if (!compactKey(entry(id).pendingKey(), true, key, references))
			throw logic_error("could not intern a residual component key");
		entry(id).setCompactKey(std::move(key));
		entry(id).templateRefs() = std::move(references);
		entry(id).clearPendingKey();
		bucket_id = clip(entry(id).compactKey().hash);
	} else {
		bucket_id = clip(entry(id).hashkey());
	}
	entry(id).set_model_count(model_count);
	entry(id).set_creation_time(my_time_);
	// Finalize the entry/pool ledger before cleanup changes that same pool.
	cache_bytes_memory_usage_ += entry(id).SizeInBytes();
	cache_bytes_memory_usage_ -= pool_before;
	cache_bytes_memory_usage_ += templates_.sizeInBytes();
	if (max_age_inserts_ != 0 && isBucketAt(bucket_id))
		cleanStalePrefix(bucket_id, table_[bucket_id]->size());
	CacheBucket &bucket = at(bucket_id);
	const uint64_t bucket_before = bucket.getBytesMemoryUsage();
	bucket.push_back(id);
	entry(id).setStoredSequence(++insertion_sequence_);
	num_cache_inserts_++;
	cache_bytes_memory_usage_ += bucket.getBytesMemoryUsage() - bucket_before;
}

// --- Added by k-hasimt --- BEGIN
void ComponentCache::cleanAllDescendantsOf(CacheEntryID id, int comps) {
	CacheEntryID next_child = entry(id).first_descendant();
	int remainings = comps;
	while (next_child && remainings > 0) {
		CacheEntryID act_child = next_child;
		next_child = entry(act_child).next_sibling();
		cleanPollutionsInvolving(act_child);
		remainings--;
	}
	assert(remainings == 0);
}
// --- Added by k-hasimt --- END

} // namespace GPMC
