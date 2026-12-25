#ifndef PBMC_CACHE_KEY_ENCODING_H
#define PBMC_CACHE_KEY_ENCODING_H

#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <vector>

namespace GPMC { namespace CacheKeyEncoding {

constexpr uint64_t snapshotVersion = 4;
constexpr uint64_t compactVersion = 5;
constexpr uint64_t rowVersion = 1;

constexpr uint8_t inactiveRow = 0;
constexpr uint8_t explicitGap = 1;
constexpr uint8_t clauseGap = 2;

inline void appendUnsigned(uint64_t value, std::vector<uint8_t>& output) {
	do {
		uint8_t byte = static_cast<uint8_t>(value & 0x7fU);
		value >>= 7;
		if (value) byte |= 0x80U;
		output.push_back(byte);
	} while (value);
}

inline uint64_t readUnsigned(const std::vector<uint8_t>& input,
		size_t& position, size_t end) {
	if (end > input.size() || position > end)
		throw std::logic_error("invalid cache integer bounds");
	uint64_t value = 0;
	for (unsigned shift = 0; shift < 64 && position < end; shift += 7) {
		const uint8_t byte = input[position++];
		// At bit 63 only one payload bit remains; reject overflow/continuation.
		if (shift == 63 && byte > 1)
			throw std::logic_error("overflowing cache integer");
		value |= static_cast<uint64_t>(byte & 0x7fU) << shift;
		if (!(byte & 0x80U)) {
			if (shift && byte == 0)
				throw std::logic_error("noncanonical cache integer");
			return value;
		}
	}
	throw std::logic_error("truncated cache integer");
}

// A nonnegative magnitude is a ULEB128 byte count followed by big-endian
// bytes. Zero has length zero. For a gap the magnitude represents s - 1.
inline void appendMagnitude(uint64_t value, std::vector<uint8_t>& output) {
	// The input catalog and overlays store positive Int coefficients/degrees.
	// Their magnitude length fits in a single ULEB128 byte.
	uint8_t length = 0;
	for (auto rest = value; rest; rest >>= 8) ++length;
	output.push_back(length);
	while (length) output.push_back(static_cast<uint8_t>(value >> (8 * --length)));
}

inline size_t readMagnitudeLength(const std::vector<uint8_t>& input,
		size_t& position, size_t end) {
	const auto length = readUnsigned(input, position, end);
	if (length > end - position || (length && input[position] == 0))
		throw std::logic_error("invalid cache magnitude");
	return static_cast<size_t>(length);
}

inline void appendDelta(uint64_t value, uint64_t& previous,
		std::vector<uint8_t>& output) {
	if (value < previous) throw std::logic_error("descending cache ID");
	appendUnsigned(value - previous, output);
	previous = value;
}

inline uint64_t readDelta(const std::vector<uint8_t>& input,
		size_t& position, size_t end, uint64_t& previous) {
	const uint64_t delta = readUnsigned(input, position, end);
	if (delta > std::numeric_limits<uint64_t>::max() - previous)
		throw std::logic_error("overflowing cache ID delta");
	previous += delta;
	return previous;
}

inline uint64_t hashBytes(const std::vector<uint8_t>& bytes) {
	uint64_t hash = 14695981039346656037ULL;
	for (uint8_t byte : bytes) {
		hash ^= byte;
		hash *= 1099511628211ULL;
	}
	return hash;
}

// Walk ownership references without storing another 64-bit ID array in every
// resident entry. All boundaries are determined by tags, counts and varints.
template <class Visitor>
void visitTemplateIDs(const std::vector<uint8_t>& bytes, Visitor visit) {
	size_t at = 0;
	if (readUnsigned(bytes, at, bytes.size()) != compactVersion)
		throw std::logic_error("unsupported compact cache version");
	const auto variables = readUnsigned(bytes, at, bytes.size());
	uint64_t previous = 0;
	for (uint64_t i = 0; i < variables; ++i) {
		const auto before = previous;
		readDelta(bytes, at, bytes.size(), previous);
		if (i && before == previous) throw std::logic_error("duplicate cache variable");
	}
	const auto records = readUnsigned(bytes, at, bytes.size());
	uint64_t single = 0, lower = 0, upper = 0;
	auto row = [&](uint64_t& last) {
		if (at == bytes.size()) throw std::logic_error("missing cache row state");
		const auto tag = bytes[at++];
		if (tag == inactiveRow) return uint64_t(0);
		if (tag != explicitGap && tag != clauseGap)
			throw std::logic_error("invalid cache row state");
		const auto id = readDelta(bytes, at, bytes.size(), last);
		if (!id) throw std::logic_error("invalid cache template ID");
		if (tag == explicitGap) {
			const auto length = readMagnitudeLength(bytes, at, bytes.size());
			at += length;
		}
		visit(id);
		return id;
	};
	for (uint64_t i = 0; i < records; ++i) {
		if (at == bytes.size()) throw std::logic_error("missing cache record kind");
		const auto kind = bytes[at++];
		if (kind == 1) {
			if (!row(single)) throw std::logic_error("inactive single cache row");
		} else if (kind == 2) {
			const auto old_lower = lower;
			const auto current_lower = row(lower);
			if (current_lower != old_lower) upper = 0;
			if (!row(upper) && !current_lower)
				throw std::logic_error("empty equality cache record");
		} else throw std::logic_error("invalid cache record kind");
	}
	if (at != bytes.size()) throw std::logic_error("trailing compact cache data");
}

} } // namespace GPMC::CacheKeyEncoding
#endif
