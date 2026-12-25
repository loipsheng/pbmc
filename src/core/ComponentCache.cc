/*
Copyright (c) 2025 Grabtaxi Holdings Pte Ltd (GRAB), All rights reserved.

Use of this source code is governed by an MIT-style license that can be found in the LICENSE file
*/

#include <algorithm>
#include <boost/container/small_vector.hpp>
#include <cstring>
#include <stdexcept>
#include <memory>
#include <gmpxx.h>
#include "core/Component.h"
#include "core/CacheKeyEncoding.h"

using namespace GPMC;
using namespace std;

using CacheKeyEncoding::appendUnsigned;
using CacheKeyEncoding::appendDelta;
using CacheKeyEncoding::hashBytes;

RowTemplatePool::RowTemplatePool() {
	entries_.emplace_back();
}

RowTemplateID RowTemplatePool::find(const ReferenceKey& key) const {
	auto bucket = index_.find(key.hash);
	if (bucket == index_.end()) return 0;
	for (RowTemplateID id : bucket->second) {
		assert(id < entries_.size() && entries_[id].alive);
		if (entries_[id].key == key) return id;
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

void ComponentCache::init(uint64_t max_cells, uint64_t max_age_inserts) {
	// All templates belong to this cache. Dropping the pool together with
	// its entries needs no per-key reference decoding.
	entry_base_ = decltype(entry_base_)(1); // ID zero is the null link
	free_entry_base_slots_ = vector<CacheEntryID>();
	templates_ = RowTemplatePool();
	max_cells_ = max_cells;
	max_age_inserts_ = max_age_inserts;
	table_ = vector<CacheEntryID>(enabled() ? 1024 : 1, 0);
	oldest_ = newest_ = 0;
	my_time_ = insertion_sequence_ = stored_entries_ = 0;
	admission_skips_ = lazy_evictions_ = duplicate_inserts_ = 0;
	entry_limit_evictions_ = entry_limit_cleanups_ = bucket_grows_ = 0;
	num_cache_hits_ = num_cache_look_ups_ = 0;
	peak_live_entries_ = entry_bytes_ = 0;
}

namespace {
// The omitted clause offset and an explicit zero offset both represent s=1.
// Subtracting one preserves the numeric order used for row dominance.
int compareCacheGap(const vector<uint8_t>& left, const vector<uint8_t>& right) {
	// Canonical nonempty encoding length grows strictly with magnitude length.
	// Equal lengths have identical length prefixes and big-endian payloads.
	const size_t left_size = max<size_t>(1, left.size());
	const size_t right_size = max<size_t>(1, right.size());
	if (left_size != right_size) return left_size < right_size ? -1 : 1;
	if (left_size == 1) return 0;
	return std::memcmp(left.data(), right.data(), left_size);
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
	struct AcquiredReferences {
		RowTemplatePool& pool;
		boost::container::small_vector<RowTemplateID, 8> ids;
		~AcquiredReferences() { for (auto id : ids) pool.release(id); }
	} acquired{templates_, {}};
	if (take_references) acquired.ids.reserve(pending.records.size() * 2);
	boost::container::small_vector<CompactRecordReference, 4> records;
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
		assert((source.kind == 1 && record.lower.id) ||
				(source.kind == 2 && (record.lower.id || record.upper.id)));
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
	boost::container::small_vector<RowTemplateID, 4> discarded;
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
	assert(!pending.variables.empty() && pending.variables.front() == CacheKeyEncoding::snapshotVersion);
	compact.bytes.reserve(pending.variables.size() + 1 + records.size() * 3);
	compact.bytes.push_back(CacheKeyEncoding::compactVersion);
	compact.bytes.insert(compact.bytes.end(), pending.variables.begin() + 1, pending.variables.end());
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

void ComponentCache::releaseTemplates(const CompactComponentKey& key) {
	CacheKeyEncoding::visitTemplateIDs(key.bytes,
			[&](RowTemplateID id) { templates_.release(id); });
}

void ComponentCache::eraseEntry(CacheEntryID id, bool reclaim_templates) {
	auto& node = entry(id);
	if (node.storedSequence()) {
		removeFromHashTable(id);
		unlinkOrder(id);
		releaseTemplates(node.compactKey());
		if (reclaim_templates) templates_.reclaim();
	}
	entry_bytes_ -= node.SizeInBytes();
	entry_base_[id].reset();
	free_entry_base_slots_.push_back(id);
}

void ComponentCache::releaseCompletedEntry(CacheEntryID id) {
	if (id <= 1 || !hasEntry(id)) return;
	auto& node = entry(id);
	if (!node.deletable() || node.cacheEligible()) return;
	// Retain valid cached descendants and their immutable birth boundaries.
	removeFromDescendantsTree(id);
	eraseEntry(id);
}

uint64_t ComponentCache::memoryUsageBytes() const {
	return sizeof(ComponentCache) + entry_bytes_ + templates_.sizeInBytes() - sizeof(RowTemplatePool)
			+ entry_base_.capacity() * sizeof(entry_base_.front())
			+ (table_.capacity() + free_entry_base_slots_.capacity()) * sizeof(CacheEntryID);
}

bool ComponentCache::checkMemoryAccounting() const {
	uint64_t total = 0;
	for (const auto& node : entry_base_)
		if (node) total += node->SizeInBytes();
	return total == entry_bytes_ && templates_.checkMemoryAccounting();
}

CacheEntryID ComponentCache::createEntryFor(Component& comp, unsigned stack_id,
		ComponentManager& manager, const vec<lbool>& assigns) {
	auto node = make_unique<CachedComponent>();
	if (enabled()) {
		const uint64_t cells = static_cast<uint64_t>(comp.nVars()) * comp.nlongCls();
		if (cells <= max_cells_) node->key_ = manager.pendingKey(comp, assigns);
		else ++admission_skips_;
	}
	node->setComponentStackID(stack_id);
	node->setBirthSequence(++my_time_);
	CacheEntryID id;
	if (free_entry_base_slots_.empty()) {
		id = entry_base_.size();
		entry_base_.push_back(std::move(node));
	} else {
		id = free_entry_base_slots_.back();
		free_entry_base_slots_.pop_back();
		entry_base_[id] = std::move(node);
	}
	entry_bytes_ += entry(id).SizeInBytes();
	if (enabled()) {
		const uint64_t live = entry_base_.size() - 1 - free_entry_base_slots_.size();
		peak_live_entries_ = max(peak_live_entries_, live);
	}
	return id;
}

bool ComponentCache::staleEntry(CacheEntryID id) const {
	const auto& candidate = entry_base_[id];
	return max_age_inserts_ != 0 && id > 1 && candidate->deletable() &&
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
		templates_.reclaim(true);
	}
}

bool ComponentCache::requestValueOf(Component &comp, mpz_class &rn) {
	const auto& snapshot = entry(comp.id());
	if (!snapshot.hasPendingKey()) return false;
	++num_cache_look_ups_;
	CompactComponentKey key;
	if (!compactKey(snapshot.pendingKey(), false, key)) return false;
	const auto bucket = clip(key.hash);
	// Newest first, like EDPLLSim. Check exact equality before expiry: an old
	// matching entry can still hit, but a hit never changes its insertion age.
	for (CacheEntryID id = table_[bucket]; id; id = entry(id).bucket_older_) {
		auto& candidate = entry(id);
		if (candidate.compactKey() == key) {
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

void ComponentCache::appendOrder(CacheEntryID id) {
	auto& node = entry(id);
	node.older_ = newest_;
	if (newest_) entry(newest_).newer_ = id;
	else oldest_ = id;
	newest_ = id;
	++stored_entries_;
}

void ComponentCache::unlinkOrder(CacheEntryID id) {
	auto& node = entry(id);
	if (node.older_) entry(node.older_).newer_ = node.newer_;
	else oldest_ = node.newer_;
	if (node.newer_) entry(node.newer_).older_ = node.older_;
	else newest_ = node.older_;
	--stored_entries_;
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
	templates_.reclaim(true);
}

void ComponentCache::maybeGrowBuckets() {
	// EDPLLSim: double above load two, up to 2^18 bucket heads.
	const size_t maximum = 1U << 18;
	if (stored_entries_ + 1 <= 2 * table_.size() || table_.size() >= maximum) return;
	table_.assign(min(table_.size() * 2, maximum), 0);
	for (CacheEntryID id = oldest_; id; id = entry(id).newer_) linkBucket(id);
	++bucket_grows_;
}

void ComponentCache::linkBucket(CacheEntryID id) {
	auto& node = entry(id);
	auto& head = table_[clip(node.compactKey().hash)];
	node.bucket_newer_ = 0;
	node.bucket_older_ = head;
	if (head) entry(head).bucket_newer_ = id;
	head = id;
}

bool ComponentCache::checkLinkConsistency() const {
	vector<uint8_t> seen(entry_base_.size(), 0);
	auto valid = [&](CacheEntryID id) { return id < entry_base_.size() && entry_base_[id]; };
	uint64_t published_count = 0;
	CacheEntryID last = 0;
	for (CacheEntryID id = oldest_; id; id = entry_base_[id]->newer_) {
		if (!valid(id) || seen[id]) return false;
		const auto& node = *entry_base_[id];
		if (node.older_ != last || !node.storedSequence() ||
				(last && entry_base_[last]->storedSequence() >= node.storedSequence())) return false;
		seen[id] = 1;
		last = id;
		++published_count;
	}
	if (last != newest_ || published_count != stored_entries_) return false;
	for (size_t bucket = 0; bucket < table_.size(); ++bucket) {
		CacheEntryID previous = 0;
		uint64_t sequence = UINT64_MAX;
		for (CacheEntryID id = table_[bucket]; id;) {
			if (!valid(id) || seen[id] != 1) return false;
			const auto& node = *entry_base_[id];
			if (node.bucket_newer_ != previous || node.storedSequence() > sequence ||
					node.compactKey().hash % table_.size() != bucket)
				return false;
			seen[id] = 2;
			previous = id;
			sequence = node.storedSequence();
			id = node.bucket_older_;
		}
	}
	for (CacheEntryID id = 1; id < entry_base_.size(); ++id) {
		if (!entry_base_[id]) { if (seen[id]) return false; continue; }
		const auto& item = *entry_base_[id];
		const bool published = item.storedSequence() != 0;
		if (seen[id] != (published ? 2 : 0) || item.hasCompactKey() != published) return false;
		if (!published && (item.older_ || item.newer_ || item.bucket_older_ || item.bucket_newer_))
			return false;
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
	templates_.reclaim(true);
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
	templates_.reclaim(true);
}

void ComponentCache::removeFromHashTable(CacheEntryID id) {
	auto& node = entry(id);
	unsigned int v = clip(node.compactKey().hash);
	if (node.bucket_newer_) entry(node.bucket_newer_).bucket_older_ = node.bucket_older_;
	else { assert(table_[v] == id); table_[v] = node.bucket_older_; }
	if (node.bucket_older_) entry(node.bucket_older_).bucket_newer_ = node.bucket_newer_;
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
	auto& node = entry(id);
	if (holds_alternative<monostate>(node.key_)) return; // admission rejected
	if (!node.hasPendingKey()) throw logic_error("cache entry snapshot was already stored");

	CompactComponentKey key;
	if (!compactKey(node.pendingKey(), true, key))
		throw logic_error("could not intern a residual component key");

	// Acquisition pins the templates even when a stale key in this bucket
	// holds their last previous references.
	const auto bucket = clip(key.hash);
	if (max_age_inserts_ && oldest_ &&
			insertion_sequence_ - entry(oldest_).storedSequence() > max_age_inserts_)
		cleanStaleSuffix(table_[bucket]);
	for (CacheEntryID candidate = table_[bucket]; candidate;
			candidate = entry(candidate).bucket_older_) {
		if (!(entry(candidate).compactKey() == key)) continue;
		releaseTemplates(key);
		templates_.reclaim();
		if (entry(candidate).model_count() != model_count)
			throw logic_error("equal cache keys have different exact model counts");
		// Keep the search-tree node and its birth sequence only.
		entry_bytes_ -= node.pendingKey().sizeInBytes();
		node.key_ = CachedComponent::Duplicate{};
		++duplicate_inserts_;
		return;
	}

	const auto before = node.SizeInBytes();
	node.set_model_count(model_count);
	node.key_ = std::move(key);
	entry_bytes_ = entry_bytes_ - before + node.SizeInBytes();
	maybeGrowBuckets();
	linkBucket(id);
	node.setStoredSequence(++insertion_sequence_);
	appendOrder(id);
	maybeCleanByEntryLimit(id);
}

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

} // namespace GPMC
