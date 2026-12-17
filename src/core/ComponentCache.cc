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
#include "core/CacheKeyEncoding.h"
#include "utils/Output.h"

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

using CacheKeyEncoding::appendUnsigned;
using CacheKeyEncoding::readUnsigned;
using CacheKeyEncoding::appendDelta;
using CacheKeyEncoding::hashBytes;

static ResidualRowKey splitResidualRow(
		const vector<uint8_t>& input, size_t begin, size_t end) {
	ResidualRowKey row;
	row.active = true;
	size_t position = begin;
	if (readUnsigned(input, position, end) != CacheKeyEncoding::rowVersion)
		throw logic_error("unsupported cache row version");
	const uint64_t terms = readUnsigned(input, position, end);
	if (terms == 0) throw logic_error("empty residual cache row");
	uint64_t literal = 0;
	bool unit_coefficients = true;
	for (uint64_t i = 0; i < terms; ++i) {
		CacheKeyEncoding::readDelta(input, position, end, literal);
		if (position == end || input[position++] != 1)
			throw logic_error("invalid residual cache coefficient sign");
		const auto length = CacheKeyEncoding::readMagnitudeLength(input, position, end);
		if (!length) throw logic_error("zero residual cache coefficient");
		unit_coefficients &= length == 1 && input[position] == 1;
		position += length;
	}
	const size_t gap_begin = position;
	if (position == end) {
		if (!unit_coefficients) throw logic_error("missing residual cache gap");
	} else {
		const auto length = CacheKeyEncoding::readMagnitudeLength(input, position, end);
		if (unit_coefficients && length == 0) throw logic_error("noncanonical clause gap");
		position += length;
	}
	if (position != end) throw logic_error("trailing residual row data");
	row.row_template.bytes.assign(input.begin() + begin, input.begin() + gap_begin);
	row.row_template.hash = hashBytes(row.row_template.bytes);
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

void ComponentCache::init(uint64_t max_cells, uint64_t max_age_inserts,
		bool single_sort, bool profile_keys) {
	clearStorage();
	single_sort_ = single_sort;
	profile_keys_ = profile_keys;
	max_cells_ = max_cells;
	admission_skips_ = 0;
	max_age_inserts_ = max_age_inserts;
	insertion_sequence_ = 0;
	lazy_evictions_ = 0;
	duplicate_inserts_ = 0;
	key_build_calls_ = 0;
	key_build_seconds_ = 0;
	templates_ = RowTemplatePool();
	vector<CachedComponent*>().swap(entry_base_);
	vector<CacheEntryID>().swap(free_entry_base_slots_);
	vector<CacheEntryID>().swap(table_);
	oldest_ = newest_ = pending_oldest_ = pending_newest_ = 0;
	stored_entries_ = entry_limit_evictions_ = entry_limit_cleanups_ = bucket_grows_ = 0;
	entry_base_.push_back(new CachedComponent()); // dummy element
	const uint64_t bucket_count = enabled() ? 1024 : 1;
	table_.resize(bucket_count, 0);

	my_time_ = 0;
	num_occupied_buckets_ = 0;
	num_cache_hits_ = 0;
	num_cache_look_ups_ = 0;
	num_cache_inserts_ = 0;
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
	entry_base_.clear();
	table_.clear();
	oldest_ = newest_ = pending_oldest_ = pending_newest_ = 0;
	stored_entries_ = 0;
}

PendingComponentKey ComponentCache::pendingKey(
		const ReferenceKey& key) const {
	PendingComponentKey pending;
	const vector<uint8_t>& input = key.bytes;
	size_t position = 0;
	const uint64_t version = readUnsigned(input, position, input.size());
	if (version != CacheKeyEncoding::snapshotVersion) throw logic_error("unsupported residual cache key version");
	const uint64_t variables = readUnsigned(input, position, input.size());
	uint64_t previous_variable = 0;
	for (uint64_t i = 0; i < variables; ++i) {
		const uint64_t before = previous_variable;
		CacheKeyEncoding::readDelta(input, position, input.size(), previous_variable);
		if (i != 0 && before == previous_variable)
			throw logic_error("duplicate cache variable");
	}
	pending.variables.assign(input.begin(), input.begin() + position);

	const uint64_t records = readUnsigned(input, position, input.size());
	pending.records.reserve(records);
	for (uint64_t i = 0; i < records; ++i) {
		const uint64_t length = readUnsigned(input, position, input.size());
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
				const uint64_t row_length = readUnsigned(input, position, end);
				if (row_length > end - position)
					throw logic_error("truncated equality lower row");
				record.lower = splitResidualRow(
						input, position, position + static_cast<size_t>(row_length));
				position += static_cast<size_t>(row_length);
			}
			if (position >= end) throw logic_error("missing equality upper state");
			if (input[position++]) {
				const uint64_t row_length = readUnsigned(input, position, end);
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
// The omitted clause offset and an explicit zero offset both represent s=1.
// Subtracting one preserves the numeric order used for row dominance.
int compareCacheGap(const vector<uint8_t>& left, const vector<uint8_t>& right) {
	size_t lp = 0, rp = 0;
	const auto ln = left.empty() ? 0 : CacheKeyEncoding::readMagnitudeLength(left, lp, left.size());
	const auto rn = right.empty() ? 0 : CacheKeyEncoding::readMagnitudeLength(right, rp, right.size());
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
		CompactComponentKey& compact) {
	CacheKeyTimer timer(profile_keys_, key_build_seconds_, key_build_calls_);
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
	if (compact.bytes.empty() || compact.bytes.front() != CacheKeyEncoding::snapshotVersion)
		throw logic_error("invalid cache variable header");
	compact.bytes.front() = CacheKeyEncoding::compactVersion;
	appendUnsigned(records.size(), compact.bytes);
	uint64_t previous_single = 0, previous_lower = 0, previous_upper = 0;
	for (const auto& source : records) {
		compact.bytes.push_back(source.kind);
		auto appendRow = [&](const CompactRowReference& row, uint64_t& previous) {
			if (row.id == 0) {
				compact.bytes.push_back(CacheKeyEncoding::inactiveRow);
				return;
			}
			compact.bytes.push_back(row.gap->empty() ? CacheKeyEncoding::clauseGap
					: CacheKeyEncoding::explicitGap);
			appendDelta(row.id, previous, compact.bytes);
			compact.bytes.insert(compact.bytes.end(), row.gap->begin(), row.gap->end());
		};
		if (source.kind == 1) appendRow(source.lower, previous_single);
		else {
			// Equality records are sorted by (lower ID, upper ID, gaps).
			// Restart the upper sequence whenever the lower ID changes.
			if (source.lower.id != previous_lower) previous_upper = 0;
			appendRow(source.lower, previous_lower);
			appendRow(source.upper, previous_upper);
		}
	}
	compact.hash = hashBytes(compact.bytes);
	for (auto id : discarded) templates_.release(id);
	acquired.ids.clear(); // Remaining references are adopted by the caller.
	return true;
}

vector<RowTemplateID> CachedComponent::templateRefs() const {
	vector<RowTemplateID> references;
	if (hasCompactKey()) CacheKeyEncoding::visitTemplateIDs(compactKey().bytes,
			[&](RowTemplateID id) { references.push_back(id); });
	return references;
}

void ComponentCache::releaseTemplates(CachedComponent& component) {
	if (component.hasCompactKey()) CacheKeyEncoding::visitTemplateIDs(component.compactKey().bytes,
			[&](RowTemplateID id) { templates_.release(id); });
}

void ComponentCache::eraseEntry(CacheEntryID id, bool reclaim_templates) {
	CachedComponent* component = &entry(id);
	removeFromHashTable(id);
	unlinkOrder(id);
	cache_bytes_memory_usage_ -= component->SizeInBytes();
	const uint64_t pool_before = templates_.sizeInBytes();
	releaseTemplates(*component);
	if (reclaim_templates) templates_.reclaim(false);
	cache_bytes_memory_usage_ -= pool_before;
	cache_bytes_memory_usage_ += templates_.sizeInBytes();
	if (enabled()) {
		assert(live_entries_ > 0);
		--live_entries_;
	}
	delete component;
	entry_base_[id] = nullptr;
	cache_bytes_memory_usage_ -= free_entry_base_slots_.capacity() * sizeof(CacheEntryID);
	free_entry_base_slots_.push_back(id);
	cache_bytes_memory_usage_ += free_entry_base_slots_.capacity() * sizeof(CacheEntryID);
}

void ComponentCache::releaseCompletedEntry(CacheEntryID id) {
	if (id <= 1 || !hasEntry(id)) return;
	auto& node = entry(id);
	if (!node.deletable() || node.cacheEligible() || node.storedSequence() != 0) return;
	// Retain valid cached descendants and their immutable birth boundaries.
	removeFromDescendantsTree(id);
	eraseEntry(id);
}

uint64_t ComponentCache::recompute_bytes_memory_usage() {
	cache_bytes_memory_usage_ = sizeof(ComponentCache) + sizeof(CacheEntryID) * table_.capacity();
	cache_bytes_memory_usage_ += templates_.sizeInBytes() - sizeof(RowTemplatePool);
	cache_bytes_memory_usage_ += entry_base_.capacity() * sizeof(CachedComponent*);
	cache_bytes_memory_usage_ += free_entry_base_slots_.capacity() * sizeof(CacheEntryID);
	for (auto pentry : entry_base_)
		if (pentry != nullptr)
			cache_bytes_memory_usage_ += pentry->SizeInBytes();

	return cache_bytes_memory_usage_;
}

CacheEntryID ComponentCache::createEntryFor(Component& comp, unsigned stack_id,
		ComponentManager& manager, const vec<lbool>& assigns) {
	++my_time_;
	// Build before taking a slot, so a rejected snapshot cannot leave a live,
	// unaccounted entry in the cache.
	const uint64_t cells = static_cast<uint64_t>(comp.nVars()) * comp.nlongCls();
	const bool eligible = enabled() && cells <= max_cells_;
	unique_ptr<CachedComponent> component(new CachedComponent());
	component->setCacheEligible(eligible);
	if (enabled() && !eligible) ++admission_skips_;
	if (eligible) {
		CacheKeyTimer timer(profile_keys_, key_build_seconds_, key_build_calls_);
		component->setPendingKey(single_sort_ ? manager.pendingKey(comp, assigns)
				: pendingKey(manager.referenceKey(comp, assigns)));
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
	component->setBirthSequence(my_time_);
	appendOrder(id, false);
	cache_bytes_memory_usage_ += component->SizeInBytes();
	if (enabled()) {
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

void ComponentCache::cleanStaleSuffix(CacheEntryID first) {
	// Newest-to-oldest bucket chain. Pinned/root records remain linked even
	// inside an expired suffix. Save the next ID before unlinking either list.
	uint64_t removed = 0;
	for (CacheEntryID id = first; id;) {
		const CacheEntryID next = entry(id).bucket_older_;
		if (staleEntry(id)) {
			removeFromDescendantsTree(id);
			eraseEntry(id, false);
			++removed;
		}
		id = next;
	}
	if (removed) {
		lazy_evictions_ += removed;
		reclaimTemplates(true);
	}
}

bool ComponentCache::requestValueOf(Component &comp, mpz_class &rn) {
	if (!enabled()) return false;
	CachedComponent& snapshot = entry(comp.id());
	if (!snapshot.cacheEligible()) return false;
	++num_cache_look_ups_;
	CompactComponentKey key;
	unsigned bucket;
	{
		if (!snapshot.hasPendingKey() || snapshot.hasCompactKey())
			throw logic_error("residual cache lookup lost its entry snapshot");
		if (!compactKey(snapshot.pendingKey(), false, key)) return false;
		bucket = clip(key.hash);
	}
	if (!isBucketAt(bucket)) return false;
	// Newest first, like EDPLLSim. Check exact equality before expiry: an old
	// matching entry can still hit, but a hit never changes its insertion age.
	for (CacheEntryID id = table_[bucket]; id; id = entry(id).bucket_older_) {
		auto& candidate = entry(id);
		const bool equal = candidate.compactKey() == key;
		if (equal) {
			++num_cache_hits_;
			rn = candidate.model_count();
			return true;
		}
		if (staleEntry(id)) {
			cleanStaleSuffix(id);
			return false;
		}
	}
	return false;
}

void ComponentCache::appendOrder(CacheEntryID id, bool published) {
	auto& node = entry(id);
	auto& head = published ? oldest_ : pending_oldest_;
	auto& tail = published ? newest_ : pending_newest_;
	node.older_ = tail;
	node.newer_ = 0;
	if (tail) entry(tail).newer_ = id;
	else head = id;
	tail = id;
	if (published) ++stored_entries_;
}

void ComponentCache::unlinkOrder(CacheEntryID id) {
	auto& node = entry(id);
	const bool published = node.storedSequence() != 0;
	auto& head = published ? oldest_ : pending_oldest_;
	auto& tail = published ? newest_ : pending_newest_;
	if (node.older_) entry(node.older_).newer_ = node.newer_;
	else { assert(head == id); head = node.newer_; }
	if (node.newer_) entry(node.newer_).older_ = node.older_;
	else { assert(tail == id); tail = node.older_; }
	node.older_ = node.newer_ = 0;
	if (published) { assert(stored_entries_); --stored_entries_; }
}

uint64_t ComponentCache::evictOldestToCount(uint64_t desired, CacheEntryID protected_id) {
	uint64_t removed = 0;
	for (CacheEntryID id = oldest_; id && stored_entries_ > desired;) {
		const CacheEntryID next = entry(id).newer_;
		if (id > 1 && id != protected_id && entry(id).deletable()) {
			removeFromDescendantsTree(id);
			eraseEntry(id, false);
			++removed;
		}
		id = next;
	}
	return removed;
}

void ComponentCache::maybeCleanByEntryLimit(CacheEntryID protected_id) {
	const uint64_t limit = cleanLimitEntries();
	if (limit == 0 || stored_entries_ < limit) return;
	++entry_limit_cleanups_;
	entry_limit_evictions_ += evictOldestToCount(max<uint64_t>(1, stored_entries_ / 4), protected_id);
	reclaimTemplates(true);
}

void ComponentCache::maybeGrowBuckets() {
	// EDPLLSim: double above load two, up to 2^18 bucket heads.
	const size_t maximum = 1U << 18;
	if (stored_entries_ + 1 <= 2 * table_.size() || table_.size() >= maximum) return;
	vector<CacheEntryID> fresh(min(table_.size() * 2, maximum), 0);
	unsigned long occupied = 0;
	for (CacheEntryID id = oldest_; id; id = entry(id).newer_) {
		auto& node = entry(id);
		const auto bucket = node.compactKey().hash % fresh.size();
		node.bucket_newer_ = 0;
		node.bucket_older_ = fresh[bucket];
		if (fresh[bucket]) entry(fresh[bucket]).bucket_newer_ = id;
		else ++occupied;
		fresh[bucket] = id;
	}
	cache_bytes_memory_usage_ -= table_.capacity() * sizeof(CacheEntryID);
	table_.swap(fresh);
	cache_bytes_memory_usage_ += table_.capacity() * sizeof(CacheEntryID);
	num_occupied_buckets_ = occupied;
	++bucket_grows_;
}

bool ComponentCache::checkLinkConsistency() const {
	vector<uint8_t> seen(entry_base_.size(), 0);
	auto valid = [&](CacheEntryID id) { return id < entry_base_.size() && entry_base_[id]; };
	uint64_t published_count = 0;
	auto chain = [&](CacheEntryID head, CacheEntryID tail, bool published) {
		CacheEntryID previous = 0;
		uint64_t sequence = 0;
		for (CacheEntryID id = head; id;) {
			if (!valid(id) || seen[id]) return false;
			const auto& node = *entry_base_[id];
			if (node.older_ != previous || (node.storedSequence() != 0) != published) return false;
			if (published) {
				if (node.storedSequence() <= sequence) return false;
				sequence = node.storedSequence();
				++published_count;
			}
			seen[id] = published ? 2 : 1;
			previous = id;
			id = node.newer_;
		}
		return previous == tail;
	};
	if (!chain(pending_oldest_, pending_newest_, false) || !chain(oldest_, newest_, true) ||
			published_count != stored_entries_) return false;
	unsigned long occupied = 0;
	for (size_t bucket = 0; bucket < table_.size(); ++bucket) {
		CacheEntryID previous = 0;
		uint64_t sequence = UINT64_MAX;
		if (table_[bucket]) ++occupied;
		for (CacheEntryID id = table_[bucket]; id;) {
			if (!valid(id) || seen[id] != 2) return false;
			const auto& node = *entry_base_[id];
			if (node.bucket_newer_ != previous || node.storedSequence() > sequence ||
					node.compactKey().hash % table_.size() != bucket)
				return false;
			seen[id] |= 4;
			previous = id;
			sequence = node.storedSequence();
			id = node.bucket_older_;
		}
	}
	if (occupied != num_occupied_buckets_) return false;
	for (CacheEntryID id = 1; id < entry_base_.size(); ++id) {
		if (!entry_base_[id]) { if (seen[id]) return false; continue; }
		if (seen[id] != 1 && seen[id] != 6) return false;
		CacheEntryID previous = 0;
		size_t count = 0;
		for (CacheEntryID child = entry_base_[id]->first_descendant_; child;) {
			if (!valid(child) || ++count > entry_base_.size()) return false;
			const auto& node = *entry_base_[child];
			if (node.father_ != id || node.previous_sibling_ != previous) return false;
			previous = child;
			child = node.next_sibling_;
		}
	}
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

namespace GPMC {
void ComponentCache::cleanPollutionsInvolving(CacheEntryID id) {
	detachFromFather(id);
	// Collect before deletion, then release leaves before parents. A deep
	// decomposition must not consume one C++ call frame per cached descendant.
	vector<CacheEntryID> doomed{id};
	for (size_t i = 0; i < doomed.size(); ++i)
		for (CacheEntryID child = entry(doomed[i]).first_descendant(); child;
				child = entry(child).next_sibling())
			doomed.push_back(child);
	for (auto it = doomed.rbegin(); it != doomed.rend(); ++it) eraseEntry(*it, false);
	reclaimTemplates(true);
}

void ComponentCache::removeFromHashTable(CacheEntryID id) {
	auto& node = entry(id);
	if (node.storedSequence() == 0) return;
	unsigned int v = clip(node.compactKey().hash);
	if (node.bucket_newer_) entry(node.bucket_newer_).bucket_older_ = node.bucket_older_;
	else { assert(table_[v] == id); table_[v] = node.bucket_older_; }
	if (node.bucket_older_) entry(node.bucket_older_).bucket_newer_ = node.bucket_newer_;
	if (!table_[v]) --num_occupied_buckets_;
	node.bucket_older_ = node.bucket_newer_ = 0;
}

void ComponentCache::detachFromFather(CacheEntryID id) {
	auto& node = entry(id);
	if (node.previous_sibling_) entry(node.previous_sibling_).next_sibling_ = node.next_sibling_;
	else if (node.father_) {
		assert(entry(node.father_).first_descendant_ == id);
		entry(node.father_).first_descendant_ = node.next_sibling_;
	}
	if (node.next_sibling_) entry(node.next_sibling_).previous_sibling_ = node.previous_sibling_;
	node.previous_sibling_ = node.next_sibling_ = 0;
}

void ComponentCache::removeFromDescendantsTree(CacheEntryID id) {
	const CacheEntryID father = entry(id).father();
	assert(father && hasEntry(father));
	detachFromFather(id);
	CacheEntryID act_child = entry(id).first_descendant();
	while (act_child) {
		CacheEntryID next_child = entry(act_child).next_sibling();
		entry(act_child).set_father(father);
		add_descendant(father, act_child);
		act_child = next_child;
	}
	entry(id).set_first_descendant(0);
}

void ComponentCache::storeValueOf(CacheEntryID id, const mpz_class &model_count) {
	if (!enabled()) {
		while (entry(id).first_descendant())
			cleanPollutionsInvolving(entry(id).first_descendant());
		return;
	}
	// Keep this traversal record and its descendants for pollution tracking,
	// but build neither a key nor a value for a rejected component.
	if (entry(id).value_finalized_)
		throw logic_error("cache entry snapshot was already stored");
	if (!entry(id).cacheEligible()) return;
	const bool invalid_snapshot = !entry(id).hasPendingKey() || entry(id).hasCompactKey();
	if (entry(id).storedSequence() != 0 || invalid_snapshot)
		throw logic_error("cache entry snapshot was already stored");
	const uint64_t entry_before = entry(id).SizeInBytes();
	const uint64_t pool_before = templates_.sizeInBytes();

	unsigned int bucket_id;
	{
		CompactComponentKey key;
		if (!compactKey(entry(id).pendingKey(), true, key))
			throw logic_error("could not intern a residual component key");
		entry(id).setCompactKey(std::move(key));
		entry(id).clearPendingKey();
		bucket_id = clip(entry(id).compactKey().hash);
	}
	// Finalize the entry/pool ledger before cleanup changes that same pool.
	cache_bytes_memory_usage_ -= entry_before;
	cache_bytes_memory_usage_ += entry(id).SizeInBytes();
	cache_bytes_memory_usage_ -= pool_before;
	cache_bytes_memory_usage_ += templates_.sizeInBytes();
	// Avoid scanning a bucket for expiry while even the globally oldest
	// entry is young enough. The exact-key duplicate check still follows.
	if (max_age_inserts_ != 0 && oldest_ &&
			insertion_sequence_ - entry(oldest_).storedSequence() > max_age_inserts_)
		cleanStaleSuffix(table_[bucket_id]);
	for (CacheEntryID candidate = table_[bucket_id]; candidate;
			candidate = entry(candidate).bucket_older_) {
		const bool equal = entry(candidate).compactKey() == entry(id).compactKey();
		if (!equal) continue;
		// Exact components have one exact value. Search-tree nodes remain
		// distinct, but a duplicate must not own another resident payload.
		if (entry(candidate).model_count() != model_count)
			throw logic_error("equal cache keys have different exact model counts");
		discardDuplicatePayload(id);
		++duplicate_inserts_;
		return;
	}
	if (insertion_sequence_ == UINT64_MAX)
		throw overflow_error("cache insertion sequence exhausted");
	cache_bytes_memory_usage_ -= entry(id).SizeInBytes();
	entry(id).set_model_count(model_count);
	entry(id).value_finalized_ = true;
	cache_bytes_memory_usage_ += entry(id).SizeInBytes();
	maybeGrowBuckets();
	bucket_id = clip(entry(id).compactKey().hash);
	unlinkOrder(id); // pending -> published, preserving immutable birth identity
	auto& node = entry(id);
	node.bucket_older_ = table_[bucket_id];
	node.bucket_newer_ = 0;
	if (table_[bucket_id]) entry(table_[bucket_id]).bucket_newer_ = id;
	else ++num_occupied_buckets_;
	table_[bucket_id] = id;
	entry(id).setStoredSequence(++insertion_sequence_);
	appendOrder(id, true);
	num_cache_inserts_++;
	maybeCleanByEntryLimit(id);
}

void ComponentCache::discardDuplicatePayload(CacheEntryID id) {
	auto& node = entry(id);
	cache_bytes_memory_usage_ -= node.SizeInBytes();
	const uint64_t pool_before = templates_.sizeInBytes();
	releaseTemplates(node);
	templates_.reclaim(false);
	cache_bytes_memory_usage_ -= pool_before;
	cache_bytes_memory_usage_ += templates_.sizeInBytes();
	node.pending_key_ = PendingComponentKey();
	node.compact_key_ = CompactComponentKey();
	mpz_class zero;
	mpz_swap(node.model_count_.get_mpz_t(), zero.get_mpz_t());
	node.cache_eligible_ = false;
	node.value_finalized_ = true;
	cache_bytes_memory_usage_ += node.SizeInBytes();
}

// --- Added by k-hasimt --- BEGIN
void ComponentCache::cleanDescendantsSince(CacheEntryID id, uint64_t branch_start) {
	// Eviction may remove/reparent children, so the original split count is
	// not a valid boundary. Birth sequence survives storage and slot reuse.
	vector<CacheEntryID> parents{id};
	while (!parents.empty()) {
		const CacheEntryID parent = parents.back();
		parents.pop_back();
		CacheEntryID child = entry(parent).first_descendant();
		while (child) {
			const CacheEntryID next = entry(child).next_sibling();
			if (entry(child).birthSequence() > branch_start) cleanPollutionsInvolving(child);
			else parents.push_back(child);
			child = next;
		}
	}
}
// --- Added by k-hasimt --- END

} // namespace GPMC
