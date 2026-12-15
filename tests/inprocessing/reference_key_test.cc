#include "core/Counter.h"

#include <gmpxx.h>
#include <sstream>
#include <string>

class ReferenceCounter final : public GPMC::PBcounter {
public:
	explicit ReferenceCounter(GPMC::Configuration& config) : PBcounter(config) {}

	bool prepare(const std::string& formula) {
		std::istringstream input(formula);
		load(input);
		pbins.prepareRows();
		pbins.preprocessRows();
		if (pbins.inferredUnsat) return false;
		pbins.computeVarCoeffScore(config.coef_tdscore, false);
		setNbVars(pbins.vars, true);
		copyPBInsPhase();
		if (!addRows()) return false;
		import();
		cmpmgr.init(nVars(), constraints, ca, rows_, &simp_rows_);
		validateRows(true);
		return true;
	}

	GPMC::ReferenceKey key() {
		syncAssign();
		return cmpmgr.referenceKey(cmpmgr.topComponent(), assigns);
	}

	GPMC::ReferenceKey keyAfter(rs::Lit literal) {
		decide(literal);
		if (runPropagationWithoutLearnt(true)) return {};
		return key();
	}

	bool setSingle(size_t index, PBconstraint content, bool active) {
		if (index >= rows_.size() || rows_[index].group != NO_EQUALITY_GROUP)
			return false;
		return simp_rows_.set(rows_[index], content, active, decisionLevel());
	}

	bool setEquality(PBconstraint lower, PBconstraint upper) {
		if (groups_.size() != 1) return false;
		return simp_rows_.setGroup(
				groups_.front(), lower, true, upper, true, decisionLevel());
	}

	const PBconstraint& row(size_t index) const { return rows_.at(index).content; }
	const EqGroup& group() const { return groups_.front(); }

	PBconstraint groupRow(RowVersionID version) const {
		for (const RowInfo& row : rows_)
			if (row.version == version) return row.content;
		return {};
	}

	int split() {
		syncAssign();
		return cmpmgr.splitComponent(assigns);
	}

	bool scopedRestore() {
		const GPMC::ReferenceKey before = key();
		decide(1);
		PBconstraint changed = rows_.front().content;
		changed.coeffs.front()++;
		if (!simp_rows_.set(rows_.front(), changed, true, decisionLevel()))
			return false;
		backjumpTo(0);
		return key() == before;
	}

	bool cacheSnapshot() {
		if (rows_.size() != 1) return false;
		syncAssign();
		GPMC::ComponentCache& cache = cmpmgr.cache();
		if (!cache.residual()) return false;
		GPMC::Component& component = cmpmgr.topComponent();
		const GPMC::CacheEntryID root = component.id();
		if (root == 0 || !cache.entry(root).hasPendingKey() ||
				cache.entry(root).hasCompactKey() || cache.templateReferences() != 0)
			return false;

		PBconstraint changed = rows_.front().content;
		changed.coeffs.front()++;
		if (!simp_rows_.set(rows_.front(), changed, true, 0)) return false;
		cmpmgr.cacheModelCountOf(root, mpz_class(7));
		if (cache.entry(root).hasPendingKey() ||
				!cache.entry(root).hasCompactKey() || cache.templateReferences() != 1)
			return false;

		auto lookup = [&](bool expected) {
			const GPMC::CacheEntryID temporary = cache.createEntryFor(
					component, 0, cmpmgr, assigns);
			component.set_id(temporary);
			mpz_class count = 0;

			const bool hit = cache.requestValueOf(component, count);
			component.set_id(root);
			cache.eraseEntry(temporary);
			return hit == expected && (!hit || count == 7) &&
					cache.templateReferences() == 1;
		};
		if (!lookup(false)) return false;

		if (!simp_rows_.set(rows_.front(), rows_.front().content, true, 0))
			return false;
		if (!lookup(true)) return false;

		bool duplicate_store_rejected = false;
		try {
			cmpmgr.cacheModelCountOf(root, mpz_class(7));
		} catch (const std::logic_error&) {
			duplicate_store_rejected = true;
		}
		return duplicate_store_rejected && cache.templateReferences() == 1;
	}

	bool cacheLifecycle() {
		syncAssign();
		auto& cache = cmpmgr.cache();
		auto& component = cmpmgr.topComponent();
		const auto root = component.id();
		auto accounted = [&]() {
			return cache.checkMemoryAccounting();
		};
		if (!accounted() || cache.memoryUsageBytes() >= 1048576) return false;
		// All entries share one bucket and one template. Exercise removal of
		// several bucket elements, retained snapshots, and recycled entry IDs.
		for (unsigned cycle = 0; cycle < 3; ++cycle) {
			for (unsigned i = 0; i < 300; ++i) {
				const auto id = cache.createEntryFor(component, i + 1, cmpmgr, assigns);
				cache.entry(id).set_father(root);
				cache.add_descendant(root, id);
				mpz_class value = 1;
				mpz_mul_2exp(value.get_mpz_t(), value.get_mpz_t(), 1024);
				cache.storeValueOf(id, value);
				if (!accounted()) return false;
				cache.entry(id).eraseComponentStackID();
			}
			const auto active = cache.createEntryFor(component, 7, cmpmgr, assigns);
			cache.entry(active).set_father(root);
			cache.add_descendant(root, active);
			cache.storeValueOf(active, mpz_class(13));
			if (!cache.deleteEntries() || !cache.hasEntry(active) ||
					!cache.hasEntry(root) || !accounted()) return false;
			cache.entry(active).eraseComponentStackID();
			cache.deleteallentries();
			if (cache.entry(root).first_descendant() != 0 ||
					cache.templateReferences() != 0 || !accounted()) return false;
		}
		// Real byte-pressure eviction, including dynamically allocated GMP limbs.
		GPMC::CacheEntryID first = 0;
		uint64_t first_time = 0;
		mpz_class large = 1;
		mpz_mul_2exp(large.get_mpz_t(), large.get_mpz_t(), 65536);
		for (unsigned i = 0; i < 220; ++i) {
			const auto id = cache.createEntryFor(component, 1, cmpmgr, assigns);
			cache.entry(id).set_father(root);
			cache.add_descendant(root, id);
			cache.storeValueOf(id, large);
			cache.entry(id).eraseComponentStackID();
			if (!accounted()) return false;
			if (i == 0) { first = id; first_time = cache.entry(id).creation_time(); }
		}
		if (cache.hasEntry(first) && cache.entry(first).creation_time() == first_time)
			return false;
		cache.deleteallentries();
		// Cache reset must release populated entries and their template refs.
		cache.storeValueOf(root, mpz_class(17));
		cache.init(1, GPMC::CacheMode::RESIDUAL);
		return cache.templateReferences() == 0 && accounted();
	}

	bool lazyLifecycle(bool insert_cleanup) {
		syncAssign();
		auto& cache = cmpmgr.cache();
		auto& component = cmpmgr.topComponent();
		const auto root = component.id();
		cache.storeValueOf(root, mpz_class(31));
		if (cache.insertionSequence() != 1) return false;
		const auto root_sequence = cache.entry(root).storedSequence();
		struct Candidate { GPMC::CacheEntryID id; PBconstraint row; };
		std::unordered_map<size_t, Candidate> seen;
		Candidate older{}, newer{};
		auto insert = [&](long offset) {
			PBconstraint content = row(0);
			content.coeffs.front() += offset;
			setSingle(0, content, true);
			const auto id = cache.createEntryFor(component, 1, cmpmgr, assigns);
			cache.entry(id).set_father(root);
			cache.add_descendant(root, id);
			cache.storeValueOf(id, mpz_class(31));
			return Candidate{id, content};
		};
		// Find a real hash-bucket collision between different keys. Keep all
		// records active until setup is finished, so no stale entry can vanish.
		for (long offset = 1; offset <= 4096; ++offset) {
			const auto candidate = insert(offset);
			const auto bucket = cache.entry(candidate.id).compactKey().hash % cache.bucketCount();
			auto previous = seen.find(bucket);
			if (previous != seen.end()) {
				older = previous->second;
				newer = candidate;
				break;
			}
			seen.emplace(bucket, candidate);
		}
		if (older.id == 0 || newer.id == 0) return false;
		for (long offset = 10000; offset < 10003; ++offset) insert(offset);
		const auto sequence = cache.insertionSequence();
		const auto newer_sequence = cache.entry(newer.id).storedSequence();
		if (sequence - newer_sequence <= 1 || cache.lazyEvictions() != 0) return false;
		auto lookup = [&](const PBconstraint& content, bool expected) {
			setSingle(0, content, true);
			const auto id = cache.createEntryFor(component, 1, cmpmgr, assigns);
			component.set_id(id);
			mpz_class count = 0;

			const bool hit = cache.requestValueOf(component, count);
			component.set_id(root);
			cache.eraseEntry(id);
			return hit == expected && (!hit || count == 31) &&
					cache.insertionSequence() == sequence;
		};
		cache.entry(older.id).eraseComponentStackID();
		// The newer, expired, nonmatching entry is still pinned: skip it and hit
		// the older exact key. Pending creation and hits never advance age.
		if (!lookup(older.row, true) || cache.lazyEvictions() != 0) return false;
		cache.entry(newer.id).eraseComponentStackID();
		// An old exact key may still hit before the expiry check, without renewal.
		if (!lookup(newer.row, true) || cache.entry(newer.id).storedSequence() != newer_sequence)
			return false;
		const auto references = cache.templateReferences();
		if (insert_cleanup) {
			setSingle(0, older.row, true);
			const auto id = cache.createEntryFor(component, 1, cmpmgr, assigns);
			cache.entry(id).set_father(root);
			cache.add_descendant(root, id);
			cache.storeValueOf(id, mpz_class(31));
			if (cache.insertionSequence() != sequence + 1 ||
					cache.entry(id).storedSequence() != sequence + 1) return false;
		} else if (!lookup(older.row, false)) return false;
		// Newer stale mismatch causes both old keys to be removed. Insertion
		// also cleans stale keys before publishing the new entry in this bucket.
		return !cache.hasEntry(older.id) && !cache.hasEntry(newer.id) &&
				cache.hasEntry(root) && cache.entry(root).storedSequence() == root_sequence &&
				cache.lazyEvictions() == 2 &&
				cache.templateReferences() == references - 2 + (insert_cleanup ? 1 : 0) &&
				cache.checkMemoryAccounting();
	}

	bool templateChanges() {
		syncAssign();
		auto& cache = cmpmgr.cache();
		auto& component = cmpmgr.topComponent();
		const auto root = component.id();
		cache.storeValueOf(root, mpz_class(7));
		const auto original = cache.entry(root).templateRefs().at(0);
		PBconstraint changed = row(0);
		++changed.coeffs.front();
		if (!setSingle(0, changed, true)) return false;
		const auto coefficient_entry = cache.createEntryFor(component, 1, cmpmgr, assigns);
		cache.storeValueOf(coefficient_entry, mpz_class(9));
		const auto modified = cache.entry(coefficient_entry).templateRefs().at(0);
		if (modified == original) return false;
		++changed.rhs;
		if (!setSingle(0, changed, true)) return false;
		const auto rhs_entry = cache.createEntryFor(component, 1, cmpmgr, assigns);
		cache.storeValueOf(rhs_entry, mpz_class(5));
		if (cache.entry(rhs_entry).templateRefs().at(0) != modified ||
				cache.entry(rhs_entry).compactKey() == cache.entry(coefficient_entry).compactKey())
			return false;
		if (!setSingle(0, row(0), true)) return false;
		const auto temporary = cache.createEntryFor(component, 1, cmpmgr, assigns);
		component.set_id(temporary);
		mpz_class count = 0;

		const bool hit = cache.requestValueOf(component, count);
		component.set_id(root);
		cache.eraseEntry(temporary);
		cache.eraseEntry(coefficient_entry);
		cache.eraseEntry(rhs_entry);
		return hit && count == 7 && cache.templateReferences() == 1 &&
				cache.checkMemoryAccounting();
	}

	bool cacheRecordOrder() {
		syncAssign();
		auto& cache = cmpmgr.cache();
		auto& component = cmpmgr.topComponent();
		const auto root = component.id();
		const auto& pending = cache.entry(root).pendingKey();
		if (pending.records.size() < 2) return false;
		bool has_equality = false;
		for (const auto& record : pending.records) has_equality |= record.kind == 2;
		if (!has_equality) return false;
		bool shared_lhs = false;
		for (const auto& left : pending.records)
			for (const auto& right : pending.records)
				shared_lhs |= left.kind == 1 && right.kind == 1 &&
						left.lower.row_template == right.lower.row_template &&
						left.lower.gap != right.lower.gap;
		if (!shared_lhs) return false;
		uint64_t references = 0;
		std::vector<GPMC::ReferenceKey> singles;
		for (const auto& record : pending.records) {
			if (record.kind == 1) {
				if (std::find(singles.begin(), singles.end(), record.lower.row_template) == singles.end()) {
					singles.push_back(record.lower.row_template);
					++references;
				}
			} else references += record.lower.active + record.upper.active;
		}
		cmpmgr.cacheModelCountOf(root, mpz_class(11));
		const auto frozen = cache.entry(root).compactKey();
		if (cache.templateReferences() != references) return false;

		GPMC::Component reversed(component.nVars(), component.nlongCls());
		for (int i = 0; i < component.nVars(); ++i) reversed.pushVar(component[i]);
		reversed.closeVar();
		for (int i = component.nVars() + component.nlongCls(); i > component.nVars(); --i)
			reversed.pushClID(component[i]);
		reversed.closeClID();
		if (cmpmgr.referenceKey(component, assigns) != cmpmgr.referenceKey(reversed, assigns) ||
				cmpmgr.referenceKey(component, assigns, false) ==
				cmpmgr.referenceKey(reversed, assigns, false)) return false;
		const auto temporary = cache.createEntryFor(reversed, 0, cmpmgr, assigns);
		reversed.set_id(temporary);
		mpz_class count = 0;

		const bool hit = cache.requestValueOf(reversed, count);
		cache.eraseEntry(temporary);
		if (!hit || count != 11 || cache.templateReferences() != references ||
				!(cache.entry(root).compactKey() == frozen)) return false;
		// Removing the weaker >= row preserves the compact key. Keeping only
		// that weaker row changes it; equality records stay atomic throughout.
		auto lookup = [&](bool expected) {
			const auto id = cache.createEntryFor(component, 0, cmpmgr, assigns);
			component.set_id(id);
			const bool found = cache.requestValueOf(component, count);
			component.set_id(root);
			cache.eraseEntry(id);
			return found == expected && (!found || count == 11) &&
					cache.templateReferences() == references && cache.checkMemoryAccounting();
		};
		if (!setSingle(0, row(0), false) || !lookup(true)) return false;
		const size_t strong = rows_.size() - 1; // the equality occupies two rows
		if (!setSingle(0, row(0), true) || !setSingle(strong, row(strong), false) ||
				!lookup(false)) return false;
		return true;
	}

	bool gapSaturation() {
		PBconstraint changed = row(0);
		for (auto& coefficient : changed.coeffs) coefficient = 5;
		changed.rhs = 1;
		if (!setSingle(0, changed, true)) return false;
		const auto first = key();
		changed.rhs = 4;
		if (!setSingle(0, changed, true) || key() != first) return false;
		changed.rhs = 6;
		return setSingle(0, changed, true) && key() != first;
	}

	bool admission(bool eligible) {
		syncAssign();
		auto& cache = cmpmgr.cache();
		auto& component = cmpmgr.topComponent();
		const auto root = component.id();
		if (cache.entry(root).cacheEligible() != eligible) return false;
		if (cache.residual() && cache.entry(root).hasPendingKey() != eligible) return false;
		cache.storeValueOf(root, mpz_class(19));
		if (cache.insertionSequence() != (eligible ? 1u : 0u)) return false;
		const auto id = cache.createEntryFor(component, 1, cmpmgr, assigns);
		component.set_id(id);
		mpz_class count = 0;

		const bool hit = cache.requestValueOf(component, count);
		component.set_id(root);
		cache.eraseEntry(id);
		return hit == eligible && (!hit || count == 19) && cache.checkMemoryAccounting();
	}

	bool numericGapDominance() {
		if (rows_.size() != 2) return false;
		syncAssign();
		for (unsigned index = 0; index < 2; ++index) {
			PBconstraint content = row(index);
			for (auto& coefficient : content.coeffs) coefficient = 200;
			content.rhs = index == 0 ? 255 : 256;
			if (!setSingle(index, content, true)) return false;
		}
		auto& cache = cmpmgr.cache();
		auto& component = cmpmgr.topComponent();
		const auto root = component.id();
		const auto stored = cache.createEntryFor(component, 1, cmpmgr, assigns);
		cache.storeValueOf(stored, mpz_class(23));
		if (cache.entry(stored).templateRefs().size() != 1) return false;
		auto lookup = [&](bool expected) {
			const auto id = cache.createEntryFor(component, 1, cmpmgr, assigns);
			component.set_id(id);
			mpz_class count = 0;

			const bool hit = cache.requestValueOf(component, count);
			component.set_id(root);
			cache.eraseEntry(id);
			return hit == expected && (!hit || count == 23);
		};
		if (!setSingle(0, row(0), false) || !lookup(true)) return false;
		if (!setSingle(0, row(0), true) || !setSingle(1, row(1), false) ||
				!lookup(false)) return false;
		cache.eraseEntry(stored);
		return cache.templateReferences() == 0 && cache.checkMemoryAccounting();
	}
};

GPMC::ReferenceKey makeKey(const std::string& formula) {
	GPMC::Configuration config;
	config.cm.cacheMode = GPMC::CacheMode::BYPASS;
	ReferenceCounter counter(config);
	counter.init();
	if (!counter.prepare(formula)) return {};
	return counter.key();
}

int main() {
	const std::string ordered =
			"* #variable= 3 #constraint= 1\n"
			"+2 x1 +1 ~x2 +1 x3 >= 2 ;\n";
	const std::string reordered =
			"* #variable= 3 #constraint= 1\n"
			"+1 x3 +2 x1 +1 ~x2 >= 2 ;\n";
	const GPMC::ReferenceKey first = makeKey(ordered);
	const GPMC::ReferenceKey second = makeKey(reordered);
	if (first.bytes.empty() || first != second) return 1;

	const GPMC::ReferenceKey changed_coefficient = makeKey(
			"* #variable= 3 #constraint= 1\n"
			"+1 x1 +1 ~x2 +1 x3 >= 2 ;\n");
	const GPMC::ReferenceKey changed_gap = makeKey(
			"* #variable= 3 #constraint= 1\n"
			"+2 x1 +1 ~x2 +1 x3 >= 3 ;\n");
	if (first == changed_coefficient || first == changed_gap) return 2;

	const GPMC::ReferenceKey equality = makeKey(
			"* #variable= 2 #constraint= 1\n"
			"+1 x1 +1 x2 = 1 ;\n");
	const GPMC::ReferenceKey separate_directions = makeKey(
			"* #variable= 2 #constraint= 2\n"
			"+1 x1 +1 x2 >= 1 ;\n"
			"+1 x1 +1 x2 <= 1 ;\n");
	if (equality.bytes.empty() || equality == separate_directions) return 3;

	GPMC::Configuration config;
	config.cm.cacheMode = GPMC::CacheMode::BYPASS;
	ReferenceCounter residual(config);
	residual.init();
	if (!residual.prepare(
			"* #variable= 4 #constraint= 1\n"
			"+2 x1 +1 x2 +1 x3 +1 x4 >= 2 ;\n"))
		return 4;
	const GPMC::ReferenceKey before = residual.key();
	const GPMC::ReferenceKey after = residual.keyAfter(-1);
	if (after.bytes.empty() || before == after) return 5;

	const GPMC::ReferenceKey huge = makeKey(
			"* #variable= 3 #constraint= 1\n"
			"+900000000000000000 x1 +700000000000000000 x2 +1 x3 "
			">= 800000000000000000 ;\n");
	if (huge.bytes.empty()) return 6;

	GPMC::ReferenceKey collision_left = first;
	GPMC::ReferenceKey collision_right = changed_gap;
	collision_right.hash = collision_left.hash;
	if (collision_left == collision_right) return 7;

	GPMC::RowTemplatePool templates;
	GPMC::ReferenceKey template_a{{1, 2, 3}, 17};
	GPMC::ReferenceKey template_b{{1, 2, 4}, 17};
	if (templates.probe(template_a) != 0) return 8;
	const GPMC::RowTemplateID id_a = templates.acquire(template_a);
	if (id_a == 0 || templates.probe(template_a) != id_a) return 9;
	templates.release(id_a);
	if (templates.acquire(template_a) != id_a || templates.wakes() != 1)
		return 10;
	templates.release(id_a);
	const GPMC::RowTemplateID id_b = templates.acquire(template_b);
	if (id_b == 0 || id_b == id_a || templates.probe(template_b) != id_b)
		return 11;
	templates.release(id_b);
	templates.reclaim(true);
	if (templates.probe(template_a) != 0 || templates.probe(template_b) != 0 ||
			templates.reclaimed() != 2)
		return 12;

	ReferenceCounter overlay(config);
	overlay.init();
	if (!overlay.prepare(ordered)) return 13;
	const GPMC::ReferenceKey frozen = overlay.key();
	PBconstraint changed = overlay.row(0);
	changed.coeffs.front()++;
	if (!overlay.setSingle(0, changed, true) || overlay.key() == frozen)
		return 14;

	ReferenceCounter equality_overlay(config);
	equality_overlay.init();
	if (!equality_overlay.prepare(
			"* #variable= 2 #constraint= 1\n"
			"+1 x1 +1 x2 = 1 ;\n"))
		return 15;
	const GPMC::ReferenceKey equality_frozen = equality_overlay.key();
	const EqGroup& eq = equality_overlay.group();
	PBconstraint low = equality_overlay.groupRow(eq.lower);
	PBconstraint high = equality_overlay.groupRow(eq.upper);
	low.coeffs.front()++;
	if (!equality_overlay.setEquality(low, high) ||
			equality_overlay.key() == equality_frozen)
		return 16;

	const std::string bridge =
			"* #variable= 4 #constraint= 3\n"
			"+1 x1 +1 x2 >= 1 ;\n"
			"+1 x3 +1 x4 >= 1 ;\n"
			"+1 x2 +1 x3 >= 1 ;\n";
	ReferenceCounter connected(config);
	connected.init();
	if (!connected.prepare(bridge) || connected.split() != 1) return 17;
	ReferenceCounter separated(config);
	separated.init();
	if (!separated.prepare(bridge) ||
			!separated.setSingle(2, separated.row(2), false) ||
			separated.split() != 2)
		return 18;

	ReferenceCounter scoped(config);
	scoped.init();
	if (!scoped.prepare(ordered) || !scoped.scopedRestore()) return 19;

	GPMC::Configuration legacy_config;
	legacy_config.cm.cacheMode = GPMC::CacheMode::LEGACY;
	ReferenceCounter legacy_overlay(legacy_config);
	legacy_overlay.init();
	if (!legacy_overlay.prepare(ordered)) return 20;
	PBconstraint legacy_change = legacy_overlay.row(0);
	legacy_change.coeffs.front()++;
	if (!legacy_overlay.setSingle(0, legacy_change, true)) return 21;
	bool legacy_rejected = false;
	try {
		legacy_overlay.key();
	} catch (const std::logic_error&) {
		legacy_rejected = true;
	}
	if (!legacy_rejected) return 22;

	GPMC::Configuration residual_config;
	residual_config.cm.cacheMode = GPMC::CacheMode::RESIDUAL;
	ReferenceCounter snapshot(residual_config);
	snapshot.init();
	if (!snapshot.prepare(ordered) || !snapshot.cacheSnapshot()) return 23;
	for (bool single_sort : {false, true}) {
		residual_config.cm.cacheKeySingleSort = single_sort;
		ReferenceCounter records(residual_config);
		records.init();
		if (!records.prepare(
				"* #variable= 5 #constraint= 3\n"
				"+2 x1 +2 ~x2 +1 x3 +1 x4 >= 2 ;\n"
				"+1 x2 +1 x3 +1 x4 +1 x5 = 2 ;\n"
				"+2 x1 +2 ~x2 +1 x3 +1 x4 >= 3 ;\n") ||
				!records.cacheRecordOrder()) return 24;
	}
	GPMC::RowTemplatePool churn;
	uint64_t retained_bytes = 0;
	for (unsigned cycle = 0; cycle < 300; ++cycle) {
		GPMC::ReferenceKey key{{static_cast<uint8_t>(cycle), static_cast<uint8_t>(cycle >> 8)}, cycle};
		const auto id = churn.acquire(key);
		// Repeated wake/sleep must not allocate multiple queue records.
		for (unsigned wake = 0; wake < 300; ++wake) {
			churn.release(id);
			if (churn.acquire(key) != id) return 25;
		}
		if (cycle == 0) retained_bytes = churn.sizeInBytes();
		else if (churn.sizeInBytes() != retained_bytes) return 26;
		churn.reclaim(true); // still referenced: must stay alive
		if (churn.probe(key) != id || churn.references() != 1) return 27;
		churn.release(id);
		churn.reclaim(true);
		if (churn.probe(key) != 0 || churn.references() != 0 ||
				!churn.checkMemoryAccounting()) return 28;
	}
	residual_config.cm.cachesize = 1;
	ReferenceCounter lifecycle(residual_config);
	lifecycle.init();
	if (!lifecycle.prepare(ordered) || !lifecycle.cacheLifecycle()) return 29;
	legacy_config.cm.cachesize = 1;
	ReferenceCounter legacy_lifecycle(legacy_config);
	legacy_lifecycle.init();
	if (!legacy_lifecycle.prepare(ordered) || !legacy_lifecycle.cacheLifecycle()) return 30;
	ReferenceCounter saturation(residual_config);
	saturation.init();
	if (!saturation.prepare(ordered) || !saturation.gapSaturation()) return 31;
	for (auto mode : {GPMC::CacheMode::LEGACY, GPMC::CacheMode::RESIDUAL}) {
		for (unsigned limit : {2, 3}) {
			GPMC::Configuration admission_config;
			admission_config.cm.cacheMode = mode;
			admission_config.cm.cacheMaxCells = limit;
			ReferenceCounter admission(admission_config);
			admission.init();
			if (!admission.prepare(ordered) || !admission.admission(limit == 3)) return 32;
		}
	}
	ReferenceCounter numeric(residual_config);
	numeric.init();
	if (!numeric.prepare(
			"* #variable= 4 #constraint= 2\n"
			"+2 x1 +1 x2 +1 x3 +1 x4 >= 2 ;\n"
			"+2 x1 +1 x2 +1 x3 +1 x4 >= 3 ;\n") ||
			!numeric.numericGapDominance()) return 33;
	ReferenceCounter changes(residual_config);
	changes.init();
	if (!changes.prepare(ordered) || !changes.templateChanges()) return 34;
	for (bool insert_cleanup : {false, true}) {
		GPMC::Configuration lazy_config;
		lazy_config.cm.cacheMode = GPMC::CacheMode::RESIDUAL;
		lazy_config.cm.cachesize = 4;
		lazy_config.cm.cacheMaxAgeInserts = 1;
		ReferenceCounter lazy(lazy_config);
		lazy.init();
		if (!lazy.prepare(ordered) || !lazy.lazyLifecycle(insert_cleanup)) return 35;
	}
	return 0;
}
