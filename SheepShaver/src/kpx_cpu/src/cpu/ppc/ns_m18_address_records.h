#ifndef NS_M18_ADDRESS_RECORDS_H
#define NS_M18_ADDRESS_RECORDS_H

#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include <algorithm>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "ns_m18_addresses.inc"

struct NsM18AddressRecord {
	uint32_t lo;
	uint32_t hi;
	bool hi_inclusive;
	std::string space;
	std::string name;
	std::string meaning;
	std::string rom_format;
	std::string rom_path;
	std::string state;
	std::string owning_doc;
	std::string reading_tool;

	// --- derived at parse time; never read from the TSV ------------------
	// Precomputed so a lookup is integer/pointer work only. Before #1219 W2.1's
	// review these were recomputed per call as std::string comparisons against
	// literals, which cost ~15 us per lookup on an 827-record scan; the probe
	// emit path calls the symbolizer once or twice PER FIELD, so that tax landed
	// on the instrument, not on a cold path.
	//
	// scope: 0 means "identity-independent" (both ROM axes are `independent`).
	// Any other value is an opaque identity-scope id: two records with different
	// non-zero scopes describe MUTUALLY EXCLUSIVE ROM identities and cannot both
	// be true of the same running guest.
	unsigned scope;
	// base_name: `name` with a trailing " (...)" identity qualifier removed, e.g.
	// "ROMBase (admitted NewWorld path)" -> "ROMBase". Used ONLY to decide whether
	// two co-located records name the SAME THING under different qualifications.
	std::string base_name;
	// primary_symbol: this record carries the PRIMARY-SYMBOL token in `state`,
	// declaring it the address-only symbolizer's answer when several
	// equally-specific records share one address. See ns_m18_symbolize_address().
	bool primary_symbol;
};

static const char kNsM18AmbiguousAddress[] = "[ambiguous address record]";

static void ns_m18_address_fatal(const std::string &detail)
{
	fprintf(stderr, "[ADDRESS-TSV] FATAL %s\n", detail.c_str());
	abort();
}

static bool ns_m18_parse_hex8(const std::string &text, uint32_t *value)
{
	if (text.size() != 10 || text[0] != '0' || text[1] != 'x') return false;
	for (size_t i = 2; i < text.size(); ++i) {
		const char c = text[i];
		if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
	}
	char *end = NULL;
	const unsigned long parsed = strtoul(text.c_str(), &end, 16);
	if (end == text.c_str() || *end != '\0' || parsed > 0xffffffffUL) return false;
	*value = (uint32_t)parsed;
	return true;
}

static bool ns_m18_parse_address_field(const std::string &field, uint32_t *lo,
	uint32_t *hi, bool *hi_inclusive)
{
	if (ns_m18_parse_hex8(field, lo)) {
		*hi = *lo;
		*hi_inclusive = true;
		return true;
	}
	if (field.size() != 23 || field[0] != '[' || field[11] != ',' ||
		(field[22] != ']' && field[22] != ')')) return false;
	if (!ns_m18_parse_hex8(field.substr(1, 10), lo) ||
		!ns_m18_parse_hex8(field.substr(12, 10), hi)) return false;
	*hi_inclusive = field[22] == ']';
	return *hi_inclusive ? *lo <= *hi : *lo < *hi;
}

static bool ns_m18_axis_value(const std::string &value)
{
	return value == "newworld" || value == "oldworld" || value == "independent" ||
		value == "unknown";
}

static bool ns_m18_space_value(const std::string &value)
{
	return value == "arena" || value == "guest_memory" || value == "kdp" ||
		value == "loaded_system" || value == "low_memory" || value == "mmio" ||
		value == "rom" || value == "trampoline";
}

static bool ns_m18_contains(const std::string &text, const char *needle)
{
	return text.find(needle) != std::string::npos;
}

// An identity-scope id. 0 is reserved for "identity-independent" (both axes
// `independent`), which is the only scope that is true of every ROM identity;
// every other (format, path) pair gets its own non-zero id. Ids are derived from
// the axis enums the parser already validates, so an unknown axis cannot reach
// here.
static unsigned ns_m18_axis_id(const std::string &value)
{
	if (value == "newworld") return 1;
	if (value == "oldworld") return 2;
	if (value == "independent") return 3;
	return 4;   // "unknown"; ns_m18_axis_value() has already rejected anything else
}

static unsigned ns_m18_scope_id(const std::string &rom_format, const std::string &rom_path)
{
	if (rom_format == "independent" && rom_path == "independent") return 0;
	return ns_m18_axis_id(rom_format) * 8 + ns_m18_axis_id(rom_path);
}

// Strip one trailing " (...)" qualifier. The TSV's convention for two records of
// the same thing under different ROM identities is a parenthesised suffix
// ("ROMBase (admitted NewWorld path)" / "ROMBase (Mac OS ROM 1.1 path)"), so
// removing it answers "do these rows name the same entity?" without needing a
// tenth column. Only the trailing group is removed and only when the name still
// has content in front of it, so "Ticks" and "[0] 68k reset SSP" are unchanged.
static std::string ns_m18_base_name(const std::string &name)
{
	if (name.empty() || name[name.size() - 1] != ')') return name;
	const size_t open = name.rfind(" (");
	if (open == std::string::npos || open == 0) return name;
	return name.substr(0, open);
}

static std::vector<NsM18AddressRecord> ns_m18_parse_address_tsv_or_die(
	const std::string &data, const std::string &source)
{
	static const char expected_header[] =
		"address\tspace\tname\tmeaning\trom_format\trom_path\tstate\towning_doc\treading_tool";
	std::istringstream input(data);
	std::string line;
	if (!std::getline(input, line) || line != expected_header)
		ns_m18_address_fatal(source + ": exact TSV header required");

	std::vector<NsM18AddressRecord> out;
	std::vector<std::string> semantic_keys;
	size_t line_number = 1;
	while (std::getline(input, line)) {
		++line_number;
		if (!line.empty() && line[line.size() - 1] == '\r') line.erase(line.size() - 1);
		std::vector<std::string> fields;
		std::string field;
		std::istringstream row(line);
		while (std::getline(row, field, '\t')) fields.push_back(field);
		if (!line.empty() && line[line.size() - 1] == '\t') fields.push_back("");
		if (fields.size() != 9)
			ns_m18_address_fatal(source + ": line " + std::to_string(line_number) +
				": expected 9 tab-separated fields");
		for (size_t i = 0; i < fields.size(); ++i) {
			if (fields[i].empty())
				ns_m18_address_fatal(source + ": line " + std::to_string(line_number) +
					": blank field " + std::to_string(i + 1));
		}
		if (!ns_m18_axis_value(fields[4]) || !ns_m18_axis_value(fields[5]))
			ns_m18_address_fatal(source + ": line " + std::to_string(line_number) +
				": invalid ROM-axis enum");
		if (!ns_m18_space_value(fields[1]))
			ns_m18_address_fatal(source + ": line " + std::to_string(line_number) +
				": invalid address-space enum");
		if (fields[1] == "rom" && !ns_m18_contains(fields[6], "IDENTITY-PINNED") &&
			!ns_m18_contains(fields[6], "DERIVED:"))
			ns_m18_address_fatal(source + ": line " + std::to_string(line_number) +
				": ROM record lacks identity/derivation qualification");
		if ((fields[4] == "independent" || fields[5] == "independent") &&
			!ns_m18_contains(fields[6], "INDEPENDENT:") &&
			!ns_m18_contains(fields[6], "DERIVED:"))
			ns_m18_address_fatal(source + ": line " + std::to_string(line_number) +
				": independent axis lacks source/derivation backing");
		uint32_t lo = 0, hi = 0;
		bool hi_inclusive = true;
		if (!ns_m18_parse_address_field(fields[0], &lo, &hi, &hi_inclusive))
			ns_m18_address_fatal(source + ": line " + std::to_string(line_number) +
				": malformed or reversed address/range");
		const std::string semantic_key = fields[0] + "\t" + fields[2] + "\t" +
			fields[4] + "\t" + fields[5] + "\t" + fields[6];
		for (size_t i = 0; i < semantic_keys.size(); ++i) {
			if (semantic_keys[i] == semantic_key)
				ns_m18_address_fatal(source + ": line " + std::to_string(line_number) +
					": exact semantic duplicate");
		}
		semantic_keys.push_back(semantic_key);
		out.push_back({lo, hi, hi_inclusive, fields[1], fields[2], fields[3], fields[4],
			fields[5], fields[6], fields[7], fields[8],
			ns_m18_scope_id(fields[4], fields[5]), ns_m18_base_name(fields[2]),
			ns_m18_contains(fields[6], "PRIMARY-SYMBOL")});
	}
	if (out.empty()) ns_m18_address_fatal(source + ": no address records");
	return out;
}

static std::string ns_m18_read_address_tsv_or_die(const char *path)
{
	std::ifstream input(path, std::ios::in | std::ios::binary);
	if (!input.good()) ns_m18_address_fatal(std::string("cannot open ") + path);
	std::ostringstream data;
	data << input.rdbuf();
	if (input.bad()) ns_m18_address_fatal(std::string("cannot read ") + path);
	return data.str();
}

static const std::vector<NsM18AddressRecord> &ns_m18_address_records()
{
	static const std::vector<NsM18AddressRecord> records = [] {
		const char *override_path = getenv("NS_M18_ADDRESS_TSV");
		if (override_path != NULL) {
			if (override_path[0] == '\0') ns_m18_address_fatal("NS_M18_ADDRESS_TSV is empty");
			return ns_m18_parse_address_tsv_or_die(
				ns_m18_read_address_tsv_or_die(override_path), override_path);
		}
		return ns_m18_parse_address_tsv_or_die(kNsM18AddressesTsv, "embedded addresses.tsv");
	}();
	return records;
}

// Lookup index. Points (lo == hi, 783 of 827 rows) are sorted so a lookup is a
// binary search; the 43 range rows are scanned linearly. Built once, alongside
// the records, and never mutated afterwards.
struct NsM18AddressIndex {
	std::vector<const NsM18AddressRecord *> points;   // sorted ascending by lo
	std::vector<const NsM18AddressRecord *> ranges;
};

static bool ns_m18_point_lo_less(const NsM18AddressRecord *record, uint32_t addr)
{
	return record->lo < addr;
}

static const NsM18AddressIndex &ns_m18_address_index()
{
	static const NsM18AddressIndex index = [] {
		NsM18AddressIndex built;
		const std::vector<NsM18AddressRecord> &records = ns_m18_address_records();
		for (size_t i = 0; i < records.size(); ++i) {
			if (records[i].lo == records[i].hi && records[i].hi_inclusive)
				built.points.push_back(&records[i]);
			else
				built.ranges.push_back(&records[i]);
		}
		std::stable_sort(built.points.begin(), built.points.end(),
			[](const NsM18AddressRecord *a, const NsM18AddressRecord *b) {
				return a->lo < b->lo;
			});
		return built;
	}();
	return index;
}

// Visit every record whose address/range covers `addr`, in no particular order.
// Callers must therefore be order-independent -- the checker proves that by
// re-running the pinned set against a row-reversed TSV.
template <typename Visitor>
static void ns_m18_for_each_covering(uint32_t addr, Visitor &visit)
{
	const NsM18AddressIndex &index = ns_m18_address_index();
	std::vector<const NsM18AddressRecord *>::const_iterator it = std::lower_bound(
		index.points.begin(), index.points.end(), addr, ns_m18_point_lo_less);
	for (; it != index.points.end() && (*it)->lo == addr; ++it) visit(**it);
	for (size_t i = 0; i < index.ranges.size(); ++i) {
		const NsM18AddressRecord &record = *index.ranges[i];
		const bool below_end = record.hi_inclusive ? addr <= record.hi : addr < record.hi;
		if (addr >= record.lo && below_end) visit(record);
	}
}

// ns_m18_symbolize_address: name a guest address, or NULL when nothing covers it.
//
// The API takes no ROM identity, so the question it must answer honestly is not
// "which record is this?" but "is the answer the same whichever record applies?".
// Two co-located records are GENUINELY AMBIGUOUS only when a reader could be
// misled by picking either one; they are MERELY BOTH-PRESENT when they agree, or
// when the source of truth has already said which one is the address's name.
// Concretely:
//
//  1. Mutually exclusive identities that disagree. If the covering records span
//     more than one non-zero identity scope (e.g. a NewWorld-path record and a
//     Mac OS ROM 1.1-path record) AND they do not all name the same entity, no
//     address-only answer is safe -> "[ambiguous address record]". This is what
//     keeps identity-qualification meaningful: it is the reason ROM PCs carry a
//     #391 identity pin at all. When they DO all name the same entity
//     ("ROMBase (admitted NewWorld path)" / "ROMBase (Mac OS ROM 1.1 path)"),
//     the identity cannot change the answer, so the shared base name is emitted.
//  2. Otherwise the narrowest covering record wins, as before. A sole narrowest
//     record is named outright even when it is ROM-qualified -- the pre-W2.1
//     hand table did exactly this for every 0x5000xxxx milestone, and
//     CLAUDE.md/AGENTS.md sec.4 names that address world as a primary boot
//     investigation surface. Refusing to name it turned the migration into a
//     silent diagnostic regression (#1219 W2.1 final review, C1).
//  3. Several equally narrow records that name different things are
//     complementary facts, not contradictions (0x68060000 is both
//     "LA_EmulatorCode" and the shared-handler base). Picking by row order would
//     be unreproducible, so the choice is delegated to the source of truth: the
//     row that carries PRIMARY-SYMBOL in `state` is the address's name. With no
//     designation -- or more than one -- the answer stays ambiguous rather than
//     arbitrary.
//
// Returned pointers are into the never-mutated static record vector.
static const char *ns_m18_symbolize_address(uint32_t addr)
{
	// Pass 1: narrowest width, and whether mutually exclusive identity scopes
	// disagree about what lives here.
	struct ScopePass {
		uint64_t best_width;
		unsigned qualified_scope;
		bool scopes_conflict;
		const std::string *qualified_base;
		bool qualified_names_agree;
		bool any;
		void operator()(const NsM18AddressRecord &record) {
			any = true;
			const uint64_t width = (uint64_t)record.hi - record.lo;
			if (width < best_width) best_width = width;
			if (record.scope == 0) return;
			if (qualified_base == NULL) {
				qualified_scope = record.scope;
				qualified_base = &record.base_name;
				return;
			}
			if (record.scope != qualified_scope) scopes_conflict = true;
			if (record.base_name != *qualified_base) qualified_names_agree = false;
		}
	} scope_pass = {UINT64_MAX, 0, false, NULL, true, false};
	ns_m18_for_each_covering(addr, scope_pass);
	if (!scope_pass.any) return NULL;
	if (scope_pass.scopes_conflict && !scope_pass.qualified_names_agree)
		return kNsM18AmbiguousAddress;

	// Pass 2: among the narrowest records only, decide whether they agree and,
	// if not, whether the TSV designated one of them as the address's name.
	struct NarrowPass {
		uint64_t width;
		size_t count;
		const NsM18AddressRecord *first;
		bool base_names_agree;
		const NsM18AddressRecord *primary;
		size_t primary_count;
		void operator()(const NsM18AddressRecord &record) {
			if ((uint64_t)record.hi - record.lo != width) return;
			++count;
			if (first == NULL) first = &record;
			else if (record.base_name != first->base_name) base_names_agree = false;
			if (record.primary_symbol) { primary = &record; ++primary_count; }
		}
	} narrow_pass = {scope_pass.best_width, 0, NULL, true, NULL, 0};
	ns_m18_for_each_covering(addr, narrow_pass);

	if (narrow_pass.count == 1) return narrow_pass.first->name.c_str();
	if (narrow_pass.base_names_agree) return narrow_pass.first->base_name.c_str();
	if (narrow_pass.primary_count == 1) return narrow_pass.primary->name.c_str();
	return kNsM18AmbiguousAddress;
}

// --- crash-path safety (#1219 W2.1 final review, I1) -------------------------
// The pre-W2.1 symbolizer was a pure integer compare chain, so calling it from a
// SIGSEGV handler was safe. Building the record vector is not: it runs a
// thread-safe-static guard, parses a ~700 KB blob and allocates thousands of
// std::strings, any of which can deadlock or abort inside a fault handler -- and
// r24ring_dump_on_crash()'s symbolized tail is exactly such a caller. So the
// records are PRIMED off the crash path (when the ring arms), and the crash path
// uses the _if_primed variant, which never initialises anything.
static volatile sig_atomic_t ns_m18_address_records_primed = 0;

static void ns_m18_prime_address_records(void)
{
	(void)ns_m18_address_index();
	ns_m18_address_records_primed = 1;
}

static const char *ns_m18_symbolize_address_if_primed(uint32_t addr)
{
	if (!ns_m18_address_records_primed) return NULL;
	return ns_m18_symbolize_address(addr);
}

#endif
