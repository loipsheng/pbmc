#include "core/Counter.h"
#include "core/CacheKeyEncoding.h"

#include <limits>
#include <random>
#include <sstream>
#include <type_traits>

using namespace GPMC;
namespace encoding = GPMC::CacheKeyEncoding;

static mpz_class readBig(const std::vector<uint8_t>& bytes, size_t& at) {
	const uint8_t sign = bytes.at(at++);
	if (sign == 0) return 0;
	if (sign != 1 && sign != 2) throw std::logic_error("bad bigint sign");
	const auto length = encoding::readUnsigned(bytes, at, bytes.size());
	if (length == 0 || length > bytes.size() - at || bytes[at] == 0)
		throw std::logic_error("bad bigint magnitude");
	mpz_class result;
	mpz_import(result.get_mpz_t(), length, 1, 1, 1, 0, bytes.data() + at);
	at += length;
	return sign == 1 ? result : -result;
}

static mpz_class readGap(const std::vector<uint8_t>& bytes, size_t& at) {
	const auto length = encoding::readUnsigned(bytes, at, bytes.size());
	if (length > bytes.size() - at || (length && bytes[at] == 0))
		throw std::logic_error("bad gap offset");
	mpz_class offset;
	if (length) mpz_import(offset.get_mpz_t(), length, 1, 1, 1, 0, bytes.data() + at);
	at += length;
	return offset + 1;
}

// Decode the public format independently of the writer, including equality
// upper-ID restarts. It must recover the exact ordered ownership references.
static bool checkCompact(const CachedComponent& entry, bool require_saving = false) {
	const auto& bytes = entry.compactKey().bytes;
	size_t at = 0;
	if (encoding::readUnsigned(bytes, at, bytes.size()) != encoding::compactVersion) return false;
	const auto variables = encoding::readUnsigned(bytes, at, bytes.size());
	uint64_t previous = 0;
	for (uint64_t i = 0; i < variables; ++i) {
		const auto old = previous;
		encoding::readDelta(bytes, at, bytes.size(), previous);
		if (i && previous <= old) return false;
	}
	const auto count = encoding::readUnsigned(bytes, at, bytes.size());
	uint64_t single = 0, lower = 0, upper = 0;
	size_t delta_bytes = 0, absolute_bytes = 0;
	std::vector<RowTemplateID> references;
	auto row = [&](uint64_t& last) {
		const auto tag = bytes.at(at++);
		if (!tag) return uint64_t(0);
		if (tag != 1 && tag != 2) throw std::logic_error("bad row tag");
		const auto begin = at;
		const auto id = encoding::readDelta(bytes, at, bytes.size(), last);
		if (!id || (tag == 1 && readGap(bytes, at) <= 0)) throw std::logic_error("bad row key");
		// Measure only ID bytes, independently of the bigint read above.
		size_t end_id = begin;
		encoding::readUnsigned(bytes, end_id, bytes.size());
		delta_bytes += end_id - begin;
		std::vector<uint8_t> absolute;
		encoding::appendUnsigned(id, absolute);
		absolute_bytes += absolute.size();
		references.push_back(id);
		return id;
	};
	for (uint64_t i = 0; i < count; ++i) {
		const auto kind = bytes.at(at++);
		if (kind == 1) { if (!row(single)) return false; }
		else if (kind == 2) {
			const auto old_lower = lower;
			const auto current_lower = row(lower);
			if (current_lower != old_lower) upper = 0;
			row(upper);
		} else return false;
	}
	return at == bytes.size() && references == entry.templateRefs() &&
			(!require_saving || delta_bytes < absolute_bytes);
}

static bool codec() {
	static_assert(!std::is_copy_constructible<ComponentCache>::value, "cache owns raw records");
	static_assert(!std::is_copy_constructible<CachedComponent>::value, "intrusive nodes cannot be copied");
	const std::vector<std::pair<uint64_t, std::vector<uint8_t>>> examples = {
		{0, {0}}, {127, {127}}, {128, {128, 1}}, {16384, {128, 128, 1}},
		{UINT64_MAX, {255,255,255,255,255,255,255,255,255,1}}
	};
	for (const auto& example : examples) {
		std::vector<uint8_t> bytes;
		encoding::appendUnsigned(example.first, bytes);
		size_t at = 0;
		if (bytes != example.second || encoding::readUnsigned(bytes, at, bytes.size()) != example.first ||
				at != bytes.size()) return false;
	}
	for (const auto& malformed : std::vector<std::vector<uint8_t>>{
			{}, {128}, {128,0}, {255,255,255,255,255,255,255,255,255,2},
			{128,128,128,128,128,128,128,128,128,128,0}}) {
		size_t at = 0;
		try { encoding::readUnsigned(malformed, at, malformed.size()); return false; }
		catch (const std::logic_error&) {}
	}
	std::mt19937_64 random(0xCA4E20261216ULL);
	for (unsigned i = 0; i < 2000; ++i) {
		const auto value = random();
		std::vector<uint8_t> bytes;
		encoding::appendUnsigned(value, bytes);
		size_t at = 0;
		if (encoding::readUnsigned(bytes, at, bytes.size()) != value) return false;
	}
	for (const uint64_t value : {uint64_t(0), uint64_t(1), uint64_t(255), uint64_t(256),
			uint64_t(INT64_MAX), UINT64_MAX}) {
		std::vector<uint8_t> bytes;
		encoding::appendMagnitude(value, bytes);
		size_t at = 0;
		const auto length = encoding::readMagnitudeLength(bytes, at, bytes.size());
		if (length + at != bytes.size()) return false;
		uint64_t decoded = 0;
		while (at < bytes.size()) decoded = (decoded << 8) | bytes[at++];
		if (decoded != value) return false;
	}
	std::vector<uint8_t> deltas;
	uint64_t previous = 0;
	for (const auto value : {uint64_t(127), uint64_t(128), uint64_t(255), uint64_t(256)})
		encoding::appendDelta(value, previous, deltas);
	if (deltas != std::vector<uint8_t>({127,1,127,1})) return false;
	previous = UINT64_MAX;
	size_t at = 0;
	try { encoding::readDelta(std::vector<uint8_t>{1}, at, 1, previous); return false; }
	catch (const std::logic_error&) {}
	return true;
}

class AuditCounter : public PBcounter {
public:
	explicit AuditCounter(Configuration& config) : PBcounter(config) {}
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
		syncAssign();
		return true;
	}
	bool management(bool growth) {
		auto& cache = cmpmgr.cache();
		auto& component = cmpmgr.topComponent();
		const auto root = component.id();
		auto valid = [&] { return cache.checkMemoryAccounting() && cache.checkLinkConsistency(); };
		auto scope = [&](unsigned version, Component& target) {
			target.pushVar(0);
			target.pushVar(1 + version / 128);
			target.pushVar(64 + version % 128);
			target.closeVar(); target.closeClID();
		};
		unsigned version = 0;
		auto insert = [&](CacheEntryID father = 0) {
			Component distinct(3, 0);
			scope(version++, distinct);
			const auto id = cache.createEntryFor(distinct, 1, cmpmgr, assigns);
			cache.add_descendant(father ? father : root, id);
			cache.storeValueOf(id, mpz_class(8));
			return id;
		};
		cache.storeValueOf(root, mpz_class(31));
		if (!valid() || cache.bucketCount() != 1024) return false;
		std::vector<CacheEntryID> ids;
		if (growth) {
			for (unsigned i = 0; i < 5000; ++i) {
				ids.push_back(insert());
				if (i % 257 == 0 && !valid()) return false;
			}
			if (cache.bucketCount() != 4096 || cache.bucketGrows() != 2 ||
					cache.storedEntries() != 5001 || !valid()) return false;
		} else {
			if (cache.cleanLimitEntries() != 20) return false;
			for (unsigned i = 0; i < 18; ++i) ids.push_back(insert());
			const auto newest = insert(ids.front()); // Active child under an old parent.
			if (cache.entryLimitCleanups() == 0 || cache.entryLimitEvictions() != 0 || !valid()) return false;
			for (auto id : ids) cache.entry(id).eraseComponentStackID();
			const auto before = cache.storedEntries();
			const auto current = insert(); // Different key; not an insertion duplicate.
			if (cache.storedEntries() != (before + 1) / 4 ||
					cache.entryLimitEvictions() != before + 1 - (before + 1) / 4 ||
					!cache.hasEntry(newest) || cache.entry(newest).father() != root ||
					!cache.hasEntry(current) || cache.lazyEvictions() != 0 || !valid()) return false;
		}
		Component query_scope(3, 0);
		scope(version - 1, query_scope);
		const auto query = cache.createEntryFor(query_scope, 1, cmpmgr, assigns);
		query_scope.set_id(query);
		mpz_class count;
		const bool hit = cache.requestValueOf(query_scope, count);
		cache.eraseEntry(query);
		if (!hit || count != 8 || !valid()) return false;
		cache.deleteallentries();
		if (cache.storedEntries() != 1 || !cache.hasEntry(root) || !valid()) return false;
		cache.init();
		return cache.storedEntries() == 0 && cache.templateReferences() == 0 && valid();
	}
	bool layout() {
		if (nVars() != 300 || rows_.size() != 2) return false;
		Component sparse(4, 0);
		for (int variable : {127,128,255,256}) sparse.pushVar(variable);
		sparse.closeVar(); sparse.closeClID();
		const auto key = cmpmgr.pendingKey(sparse, assigns);
		if (key.variables != std::vector<uint8_t>({encoding::snapshotVersion,4,127,1,127,1})) return false;
		Component reversed(4, 0);
		for (int variable : {256,255,128,127}) reversed.pushVar(variable);
		reversed.closeVar(); reversed.closeClID();
		if (cmpmgr.pendingKey(reversed, assigns).variables != key.variables) return false;
		auto& cache = cmpmgr.cache();
		auto& component = cmpmgr.topComponent();
		CacheEntryID last = 0;
		for (unsigned version = 0; version < 130; ++version) {
			for (unsigned index = 0; index < 2; ++index) {
				auto content = rows_[index].content;
				content.coeffs.front() = 1000 + 2 * version + index;
				simp_rows_.set(rows_[index], content, true, 0);
			}
			last = cache.createEntryFor(component, 1, cmpmgr, assigns);
			cache.add_descendant(component.id(), last);
			cache.storeValueOf(last, mpz_class(17));
		}
		if (cache.entry(last).templateRefs().front() < 128 || !checkCompact(cache.entry(last), true))
			return false;
		const auto pending = cmpmgr.pendingKey(component, assigns);
		for (const auto& record : pending.records) {
			const auto& bytes = record.lower.row_template.bytes;
			size_t at = 0;
			if (encoding::readUnsigned(bytes, at, bytes.size()) != encoding::rowVersion ||
					encoding::readUnsigned(bytes, at, bytes.size()) != 300) return false;
			uint64_t literal = 0;
			for (unsigned i = 0; i < 300; ++i) {
				const auto code = encoding::readDelta(bytes, at, bytes.size(), literal);
				if (code / 2 != i || (code % 2) != (i % 4 == 0) || readBig(bytes, at) <= 0)
					return false;
			}
			if (at != bytes.size()) return false;
		}
		return cache.checkMemoryAccounting();
	}
	bool insertionDedup(const mpz_class& value) {
		auto& cache = cmpmgr.cache();
		auto& component = cmpmgr.topComponent();
		const auto root = component.id();
		cache.storeValueOf(root, value);
		const auto root_sequence = cache.entry(root).storedSequence();
		Component free_scope(2, 0);
		free_scope.pushVar(0); free_scope.pushVar(1);
		free_scope.closeVar(); free_scope.closeClID();
		const auto parent = cache.createEntryFor(free_scope, 1, cmpmgr, assigns);
		cache.add_descendant(root, parent);
		cache.storeValueOf(parent, mpz_class(4));
		const auto sequence = cache.insertionSequence();
		const auto references = cache.templateReferences();
		const auto mark = cache.traversalSequence();
		const auto duplicate = cache.createEntryFor(component, 1, cmpmgr, assigns);
		cache.add_descendant(parent, duplicate);
		const auto pending_bytes = cache.entry(duplicate).SizeInBytes();
		cache.storeValueOf(duplicate, value);
		if (cache.duplicateInserts() != 1 || cache.insertionSequence() != sequence ||
				cache.storedEntries() != 2 || cache.entry(root).storedSequence() != root_sequence ||
				cache.templateReferences() != references || !cache.hasEntry(duplicate) ||
				cache.entry(duplicate).cacheEligible() || cache.entry(duplicate).hasPendingKey() ||
				cache.entry(duplicate).hasCompactKey() ||
				cache.entry(duplicate).SizeInBytes() >= pending_bytes) return false;
		try { cache.storeValueOf(duplicate, value); return false; }
		catch (const std::logic_error&) {}
		const auto mismatch = cache.createEntryFor(component, 1, cmpmgr, assigns);
		try { cache.storeValueOf(mismatch, value + 1); return false; }
		catch (const std::logic_error&) {}
		if (cache.templateReferences() != references || !cache.entry(mismatch).hasPendingKey() ||
				!cache.checkMemoryAccounting() || !cache.checkLinkConsistency()) return false;
		cache.eraseEntry(mismatch);
		const auto query = cache.createEntryFor(component, 1, cmpmgr, assigns);
		component.set_id(query);
		mpz_class actual;
		const bool hit = cache.requestValueOf(component, actual);
		component.set_id(root);
		cache.eraseEntry(query);
		if (!hit || actual != value || cache.insertionSequence() != sequence ||
				cache.templateReferences() != references || !cache.checkLinkConsistency() ||
				!cache.checkMemoryAccounting()) return false;
		Component child_scope(2, 0);
		child_scope.pushVar(2); child_scope.pushVar(3);
		child_scope.closeVar(); child_scope.closeClID();
		const auto child = cache.createEntryFor(child_scope, 1, cmpmgr, assigns);
		cache.add_descendant(duplicate, child);
		cache.storeValueOf(child, mpz_class(4));
		cache.entry(duplicate).eraseComponentStackID();
		cache.releaseCompletedEntry(duplicate);
		if (cache.hasEntry(duplicate) || !cache.hasEntry(child) ||
				cache.entry(child).father() != parent || !cache.checkLinkConsistency()) return false;
		cache.cleanDescendantsSince(parent, mark);
		return !cache.hasEntry(duplicate) && !cache.hasEntry(child) &&
				cache.hasEntry(root) && cache.hasEntry(parent) &&
				cache.templateReferences() == references && cache.checkLinkConsistency() && cache.checkMemoryAccounting();
	}
	bool clauseGapEncoding() {
		if (rows_.size() != 2) return false;
		auto& cache = cmpmgr.cache();
		auto& component = cmpmgr.topComponent();
		const auto root = component.id();
		auto clause = rows_[0].content;
		clause.coeffs.assign(clause.coeffs.size(), 1);
		clause.rhs = 1;
		auto cardinality = clause;
		cardinality.rhs = 2;
		auto weighted = clause;
		weighted.coeffs.front() = 2;
		auto create = [&] { return cache.createEntryFor(component, 1, cmpmgr, assigns); };
		auto lookup = [&](bool expected, int count) {
			const auto id = create();
			component.set_id(id);
			mpz_class actual;
			const bool hit = cache.requestValueOf(component, actual);
			component.set_id(root);
			cache.eraseEntry(id);
			return hit == expected && (!hit || actual == count);
		};
		simp_rows_.set(rows_[0], clause, true, 0);
		simp_rows_.set(rows_[1], cardinality, false, 0);
		const auto one = create();
		const auto& clause_row = cache.entry(one).pendingKey().records.at(0).lower;
		if (!clause_row.gap.empty()) return false;
		const auto lhs = clause_row.row_template;
		cache.storeValueOf(one, mpz_class(15));
		const auto first_size = cache.entry(one).compactKey().bytes.size();
		if (!checkCompact(cache.entry(one)) || !lookup(true, 15)) return false;

		simp_rows_.set(rows_[1], cardinality, true, 0);
		const auto two = create();
		const auto& records = cache.entry(two).pendingKey().records;
		if (records.size() != 2 || !lookup(false, 0)) return false;
		bool found_explicit = false;
		for (const auto& record : records) {
			if (record.lower.row_template != lhs) return false;
			found_explicit |= record.lower.gap == std::vector<uint8_t>{1, 1};
		}
		if (!found_explicit) return false;
		cache.storeValueOf(two, mpz_class(11));
		if (!checkCompact(cache.entry(two)) ||
				cache.entry(two).compactKey().bytes.size() != first_size + 2 ||
				cache.entry(two).templateRefs() != cache.entry(one).templateRefs() ||
				cache.templateReferences() != 2 || !lookup(true, 11)) return false;
		simp_rows_.set(rows_[0], clause, false, 0);
		if (!lookup(true, 11)) return false;

		simp_rows_.set(rows_[1], weighted, true, 0);
		const auto other = create();
		if (cache.entry(other).pendingKey().records.at(0).lower.gap != std::vector<uint8_t>{0})
			return false;
		cache.storeValueOf(other, mpz_class(15));
		if (!checkCompact(cache.entry(other)) || !lookup(true, 15)) return false;
		for (auto id : {one, two, other}) cache.eraseEntry(id);
		return cache.templateReferences() == 0 && cache.checkLinkConsistency() && cache.checkMemoryAccounting();
	}
	bool equalities(bool mixed) {
		for (size_t i = 0; i < groups_.size(); ++i) {
			const auto& group = groups_[i];
			PBconstraint lower, upper;
			for (const auto& row : rows_) {
				if (row.version == group.lower) lower = row.content;
				if (row.version == group.upper) upper = row.content;
			}
			upper.coeffs.front() += i + 1;
			simp_rows_.setGroup(group, lower, !mixed || i % 3 != 0,
					upper, !mixed || i % 3 != 1, 0);
		}
		auto& cache = cmpmgr.cache();
		auto& component = cmpmgr.topComponent();
		if (mixed) {
			// Group zero has only its upper side active. An upper-only split
			// must encode the same group as a scope retaining its inactive mate.
			const auto& group = groups_.front();
			Component upper_only(component.nVars(), 1), paired(component.nVars(), 2);
			for (int i = 0; i < component.nVars(); ++i) {
				upper_only.pushVar(component[i]);
				paired.pushVar(component[i]);
			}
			upper_only.closeVar();
			paired.closeVar();
			const auto upper = cmpmgr.rowBind(group.upper).clid;
			upper_only.pushClID(upper);
			upper_only.closeClID();
			paired.pushClID(cmpmgr.rowBind(group.lower).clid);
			paired.pushClID(upper);
			paired.closeClID();
			if (cmpmgr.referenceKey(upper_only, assigns) != cmpmgr.referenceKey(paired, assigns)) return false;
		}
		const auto id = cache.createEntryFor(component, 1, cmpmgr, assigns);
		cache.storeValueOf(id, mpz_class(19));
		const bool valid = checkCompact(cache.entry(id));
		cache.eraseEntry(id);
		return valid && cache.checkMemoryAccounting();
	}
	bool gcdAndWideGap() {
		auto content = rows_.front().content;
		if (content.coeffs.size() != 4) return false;
		content.coeffs = {6,10,14,18};
		content.rhs = 15;
		simp_rows_.set(rows_.front(), content, true, 0);
		const auto scaled = cmpmgr.referenceKey(cmpmgr.topComponent(), assigns);
		content.coeffs = {3,5,7,9};
		content.rhs = 8;
		simp_rows_.set(rows_.front(), content, true, 0);
		if (cmpmgr.referenceKey(cmpmgr.topComponent(), assigns) != scaled) return false;
		content.rhs = 7; // floor would incorrectly identify this with 15/2.
		simp_rows_.set(rows_.front(), content, true, 0);
		if (cmpmgr.referenceKey(cmpmgr.topComponent(), assigns) == scaled) return false;
		// Even when several true coefficients together exceed Int, the row
		// must disappear as soon as its positive gap is covered.
		const Int limit = std::numeric_limits<Int>::max();
		content.coeffs = {limit, limit - 1, limit - 2, limit - 3};
		content.rhs = limit;
		simp_rows_.set(rows_.front(), content, true, 0);
		const auto wide = cmpmgr.pendingKey(cmpmgr.topComponent(), assigns);
		if (wide.records.size() != 1) return false;
		size_t offset = 0;
		if (readGap(wide.records.front().lower.gap, offset) != limit) return false;
		for (auto lit : content.lits) assigns[rs::toVar(lit) - 1] = lit > 0 ? l_True : l_False;
		if (!cmpmgr.pendingKey(cmpmgr.topComponent(), assigns).records.empty()) return false;
		syncAssign();
		content.coeffs = {3000000001L,3000000000L,3000000000L,3000000000L};
		content.rhs = 6000000001L;
		simp_rows_.set(rows_.front(), content, true, 0);
		if (cmpmgr.splitComponent(assigns) != 1) return false;
		const auto& pending = cmpmgr.cache().entry(cmpmgr.topComponent().id()).pendingKey();
		size_t at = 0;
		return pending.records.size() == 1 &&
				readGap(pending.records.front().lower.gap, at) == mpz_class("6000000001") &&
				at == pending.records.front().lower.gap.size();
	}
	bool zeroHit() {
		// The three pairwise disequalities form an odd Boolean XOR cycle.
		// Their exact count is zero, but no single row is a root conflict.
		auto& cache = cmpmgr.cache();
		const auto root = cmpmgr.topComponent().id();
		cache.storeValueOf(root, mpz_class(0));
		return cmpmgr.splitComponent(assigns) == -1 &&
				!cmpmgr.topDecision().hasModel() && cmpmgr.topDecision().totalModels() == 0 &&
				!cmpmgr.topDecision().hasUnprocessedSplitComp() &&
				cache.hasEntry(root) && cache.entry(root).first_descendant() == 0 &&
				cache.checkMemoryAccounting();
	}
	bool zeroHitAfterMiss() {
		Component unsat(3, 6);
		for (int variable : {2,3,4}) unsat.pushVar(variable);
		unsat.closeVar();
		for (const auto& row : rows_)
			if (row.group != NO_EQUALITY_GROUP) unsat.pushClID(cmpmgr.rowBind(row.version).clid);
		unsat.closeClID();
		auto& cache = cmpmgr.cache();
		const auto root = cmpmgr.topComponent().id();
		const auto known_zero = cache.createEntryFor(unsat, 1, cmpmgr, assigns);
		cache.add_descendant(root, known_zero);
		cache.storeValueOf(known_zero, mpz_class(0));
		// The x1/x2 OR is visited first and misses. A later zero hit must
		// discard that pending component as well as its management record.
		return cmpmgr.splitComponent(assigns) == -1 && cmpmgr.topComponent().id() == root &&
				!cmpmgr.topDecision().hasUnprocessedSplitComp() && !cmpmgr.topDecision().hasModel() &&
				cache.entry(root).first_descendant() == known_zero &&
				cache.entry(known_zero).next_sibling() == 0 && cache.checkMemoryAccounting();
	}
};

static bool pollution() {
	ComponentManager manager;
	Component component(2, 0);
	component.pushVar(0); component.pushVar(1); component.closeVar(); component.closeClID();
	ComponentCache cache;
	cache.init(0);
	Glucose::vec<Glucose::lbool> assigns; assigns.growTo(2, l_Undef);
	const auto root = cache.createEntryFor(component, 1, manager, assigns);
	auto child = [&](CacheEntryID parent, unsigned pinned) {
		const auto id = cache.createEntryFor(component, pinned, manager, assigns);
		cache.add_descendant(parent, id);
		return id;
	};
	const auto old = child(root, 1);
	const auto mark = cache.traversalSequence();
	const auto evicted = child(root, 0);
	cache.cleanDescendantsSince(root, mark);
	if (cache.hasEntry(evicted)) return false;
	if (!cache.hasEntry(old) || cache.entry(root).first_descendant() != old) return false;
	// Reuse the evicted slot and create a deep subtree. It belongs to this
	// branch by birth sequence, regardless of numeric ID or later storage.
	auto current = child(root, 0);
	if (current != evicted) return false;
	for (unsigned i = 0; i < 12000; ++i) current = child(current, 0);
	cache.cleanDescendantsSince(root, mark);
	return cache.hasEntry(old) && cache.entry(root).first_descendant() == old &&
			cache.entry(old).first_descendant() == 0 && cache.checkMemoryAccounting();
}

int main() {
	if (!codec()) return 1;
	if (!pollution()) return 2;
	if (ComponentCache::cleanLimitForAge(0) != 0 ||
			ComponentCache::cleanLimitForAge(defaultCacheMaxAgeInserts) != 2048000 ||
			ComponentCache::cleanLimitForAge(UINT64_MAX) != UINT64_MAX) return 8;
	for (bool growth : {false, true}) {
		Configuration management_config;

		management_config.cm.cacheMaxCells = INT32_MAX;
		management_config.cm.cacheMaxAgeInserts = growth ? 0 : 1;
		AuditCounter management(management_config);
		management.init();
		if (!management.prepare("* #variable= 300 #constraint= 1\n"
			"+2 x1 +1 x2 +1 x3 +1 x4 >= 2 ;\n") || !management.management(growth)) return 9;
	}
	{
		Configuration gap_config;
		AuditCounter gap(gap_config);
		gap.init();
		if (!gap.prepare("* #variable= 4 #constraint= 2\n"
				"+2 x1 +1 x2 +1 x3 +1 x4 >= 2 ;\n"
				"+1 x1 +2 x2 +1 x3 +1 x4 >= 2 ;\n") || !gap.clauseGapEncoding()) return 11;
	}

	for (int value : {0, 31}) {
		Configuration dedup_config;

		dedup_config.cm.cacheMaxAgeInserts = 0;
		AuditCounter dedup(dedup_config);
		dedup.init();
		if (!dedup.prepare("* #variable= 4 #constraint= 1\n"
			"+2 x1 +1 x2 +1 x3 +1 x4 >= 2 ;\n") || !dedup.insertionDedup(mpz_class(value))) return 10;
	}

	Configuration config;
	config.cm.cacheMaxCells = INT32_MAX;
	std::ostringstream formula;
	formula << "* #variable= 300 #constraint= 2\n";
	for (int rhs : {1,2}) {
		for (unsigned i = 0; i < 300; ++i)
			formula << "+1 " << (i % 4 == 0 ? "~x" : "x") << (i + 1) << ' ';
		formula << ">= " << rhs << " ;\n";
	}
	AuditCounter layout(config);
	layout.init();
	if (!layout.prepare(formula.str()) || !layout.layout()) return 3;
	AuditCounter equality(config);
	equality.init();
	if (!equality.prepare("* #variable= 6 #constraint= 3\n"
		"+1 x1 +1 x2 +1 x3 +1 x4 = 2 ;\n"
		"+1 x1 +1 x2 +1 x3 +1 x4 = 2 ;\n"
		"+1 x3 +1 x4 +1 x5 +1 x6 = 2 ;\n") ||
			!equality.equalities(false) || !equality.equalities(true)) return 4;
	AuditCounter gcd(config);
	gcd.init();
	if (!gcd.prepare("* #variable= 4 #constraint= 1\n"
		"+2 x1 +1 x2 +1 x3 +1 x4 >= 2 ;\n") || !gcd.gcdAndWideGap()) return 5;
	AuditCounter zero(config);
	zero.init();
	if (!zero.prepare("* #variable= 3 #constraint= 3\n"
		"+1 x1 +1 x2 = 1 ;\n+1 x2 +1 x3 = 1 ;\n+1 x1 +1 x3 = 1 ;\n") ||
			!zero.zeroHit()) return 6;
	AuditCounter later_zero(config);
	later_zero.init();
	if (!later_zero.prepare("* #variable= 5 #constraint= 4\n"
		"+1 x1 +1 x2 >= 1 ;\n+1 x3 +1 x4 = 1 ;\n"
		"+1 x4 +1 x5 = 1 ;\n+1 x3 +1 x5 = 1 ;\n") ||
			!later_zero.zeroHitAfterMiss()) return 7;
	return 0;
}
