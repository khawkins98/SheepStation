/*
 *  prefs.cpp - Preferences handling
 *
 *  Basilisk II (C) 1997-2008 Christian Bauer
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

#include <map>
#include <string>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <ctype.h>
#include <errno.h>
#include <stdint.h>

#include "sysdeps.h"
#include "sys.h"
#include "prefs.h"
#include "prefs_parse.h"


// Prefs items are stored in a linked list of these nodes
struct prefs_node {
	prefs_node *next;
	const char *name;
	prefs_type type;
	void *data;
};

// List of prefs nodes
static prefs_node *the_prefs = NULL;

// SavePrefs writes built-in values too. A matching file value cannot distinguish
// a user choice from generated boilerplate, whereas a CLI assignment can.
enum pref_source { internal_pref, file_pref, cli_pref };
static pref_source assignment_source = internal_pref;
struct pref_selection {
	std::string initial;
	bool has_initial = false;
	bool selected = false;
	bool cli = false;
};
static std::map<std::string, pref_selection> selections;

static void record_assignment(const char *name, const std::string &value)
{
	if (assignment_source == internal_pref)
		return;
	pref_selection &selection = selections[name];
	selection.cli = assignment_source == cli_pref;
	selection.selected = selection.cli || !selection.has_initial || selection.initial != value;
}

// A legacy coercion still replaces the stored value. Clear the previous
// selection if that replacement came from malformed text: it no longer
// describes the effective value. A rejected CLI boolean never replaces it.
static void discard_coerced_selection(const prefs_desc &desc, const char *raw)
{
	bool valid = true;
	if (desc.type == TYPE_BOOLEAN && assignment_source == file_pref) {
		valid = !strcmp(raw, "true") || !strcmp(raw, "false");
	} else if (desc.type == TYPE_INT32 &&
	           (!strcmp(desc.name, "bootdrive") || !strcmp(desc.name, "bootdriver"))) {
		// Only these numeric controls emit inactive warnings. CLI atoi reads
		// decimal; files use base zero with an optional binary scale suffix.
		char *end;
		long long value = strtoll(raw, &end, assignment_source == file_pref ? 0 : 10);
		valid = end != raw;
		long long scale = 1;
		if (assignment_source == file_pref && *end && strchr("KkMmGg", *end)) {
			switch (tolower(static_cast<unsigned char>(*end++))) {
			case 'k': scale = 1024; break;
			case 'm': scale = 1024 * 1024; break;
			case 'g': scale = 1024 * 1024 * 1024; break;
			}
		}
		while (isspace(static_cast<unsigned char>(*end))) ++end;
		valid = valid && !*end && value >= (-2147483647LL - 1) / scale &&
		        value <= 2147483647LL / scale;
	}
	if (!valid)
		selections[desc.name].selected = false;
}

bool PrefsSelectedForStartup(const char *name, bool cli_only)
{
	auto it = selections.find(name);
	return it != selections.end() && it->second.selected && (!cli_only || it->second.cli);
}

// Prototypes
static const prefs_desc *find_prefs_desc(const char *name);

static bool parse_jit_cache_size(const char *value, bool from_cli, int32 &bytes)
{
	// The CLI has documented KiB, while prefs files (including saved numeric
	// values) and the JIT glue use bytes. A suffix selects a binary unit in
	// either source, and storing bytes lets a CLI override survive save/reload.
	errno = 0;
	char *end;
	long long count = strtoll(value, &end, from_cli ? 10 : 0);
	if (end == value || errno == ERANGE || count < 0)
		return false;

	int32 multiplier = from_cli ? 1024 : 1;
	const char *number_end = end;
	switch (tolower((unsigned char)*end)) {
		case 'k': multiplier = 1024; end++; break;
		case 'm': multiplier = 1024 * 1024; end++; break;
		case 'g': multiplier = 1024 * 1024 * 1024; end++; break;
	}
	if (!from_cli) {
		// The legacy file loader scaled the first suffix letter and ignored
		// the rest. Keep the complete KB/MB/GB spellings without taking junk.
		if (end != number_end && tolower((unsigned char)*end) == 'b')
			end++;
		while (isspace((unsigned char)*end))
			end++;
	}
	if (*end && (from_cli || (*end != '#' && *end != ';')))
		return false;

	// Check before scaling so an out-of-range value cannot wrap into a small
	// cache request or the zero value that selects the default.
	if (count > INT32_MAX / multiplier)
		return false;
	bytes = (int32)(count * multiplier);
	return true;
}


/*
 *  Initialize preferences
 */

void PrefsInit(const char *vmdir, int &argc, char **&argv)
{
	// Set defaults
	AddPrefsDefaults();
	AddPlatformPrefsDefaults();

	// Snapshot the installed defaults once, including platform overrides.
	for (prefs_node *p = the_prefs; p; p = p->next) {
		pref_selection &selection = selections[p->name];
		selection.has_initial = true;
		switch (p->type) {
		case TYPE_STRING: selection.initial = static_cast<char *>(p->data); break;
		case TYPE_BOOLEAN: selection.initial = *static_cast<bool *>(p->data) ? "1" : "0"; break;
		case TYPE_INT32: selection.initial = std::to_string(*static_cast<int32 *>(p->data)); break;
		default: break;
		}
	}

	// Load preferences from settings file
	LoadPrefs(vmdir);

	assignment_source = cli_pref;
	// Override prefs with command line options
	for (int i=1; i<argc; i++) {

		// Options are of the form '--keyword'
		const char *option = argv[i];
		if (!option || strlen(option) < 3 || option[0] != '-' || option[1] != '-')
			continue;
		const char *keyword = option + 2;

		// Find descriptor for keyword
		const prefs_desc *d = find_prefs_desc(keyword);
		if (d == NULL)
			continue;
		argv[i] = NULL;
		const bool jit_cache_size = d->type == TYPE_INT32 && !strcmp(keyword, "jitcachesize");

		// Get value
		if (i + 1 >= argc ||
		    (jit_cache_size && (!argv[i + 1] || !strncmp(argv[i + 1], "--", 2)))) {
			fprintf(stderr, "Option '%s' must be followed by a value\n", option);
			continue;
		}
		i++;
		const char *value = argv[i];
		argv[i] = NULL;

		// Add/replace prefs item
		switch (d->type) {
			case TYPE_STRING:
				if (d->multiple)
					PrefsAddString(keyword, value);
				else
					PrefsReplaceString(keyword, value);
				break;

			case TYPE_BOOLEAN: {
				if (!strcmp(value, "true") || !strcmp(value, "on") || !strcmp(value, "yes"))
					PrefsReplaceBool(keyword, true);
				else if (!strcmp(value, "false") || !strcmp(value, "off") || !strcmp(value, "no"))
					PrefsReplaceBool(keyword, false);
				else
					fprintf(stderr, "Value for option '%s' must be 'true' or 'false'\n", option);
				break;
			}

			case TYPE_INT32: {
				int32 size;
				if (!jit_cache_size) {
					// Same result as the old atoi() for every value that fits;
					// out-of-range input is reported instead of being undefined.
					if (prefs_parse_int32(value, true, &size))
						PrefsReplaceInt32(keyword, size);
					else
						fprintf(stderr, "Value for option '%s' does not fit in a 32-bit signed integer: '%s'\n", option, value);
				} else if (parse_jit_cache_size(value, true, size))
					PrefsReplaceInt32(keyword, size);
				else
					fprintf(stderr, "Invalid value for '%s': '%s' (expected nonnegative KiB or K/M/G size fitting in 32-bit signed bytes)\n", option, value);
				break;
			}

			default:
				break;
		}
		discard_coerced_selection(*d, value);
	}

	assignment_source = internal_pref;

	// Remove processed arguments
	for (int i=1; i<argc; i++) {
		int k;
		for (k=i; k<argc; k++)
			if (argv[k] != NULL)
				break;
		if (k > i) {
			k -= i;
			for (int j=i+k; j<argc; j++)
				argv[j-k] = argv[j];
			argc -= k;
		}
	}

#ifdef SHEEPSHAVER
	// System specific initialization
	prefs_init();
#endif
}


/*
 *  Deinitialize preferences
 */

void PrefsExit(void)
{
#ifdef SHEEPSHAVER
	// System specific deinitialization
	prefs_exit();
#endif

	// Free prefs list
	prefs_node *p = the_prefs, *next;
	while (p) {
		next = p->next;
		free((void *)p->name);
		free(p->data);
		delete p;
		p = next;
	}
	the_prefs = NULL;
	selections.clear();
}


/*
 *  Print preferences options help
 */

static void print_options(const prefs_desc *list)
{
	while (list->type != TYPE_END) {
		if (list->help) {
			const char *typestr, *defstr;
			char numstr[32];
			switch (list->type) {
				case TYPE_STRING:
					typestr = "STRING";
					defstr = PrefsFindString(list->name);
					if (defstr == NULL)
						defstr = "none";
					break;
				case TYPE_BOOLEAN:
					typestr = "BOOL";
					if (PrefsFindBool(list->name))
						defstr = "true";
					else
						defstr = "false";
					break;
				case TYPE_INT32:
					typestr = "NUMBER";
					snprintf(numstr, sizeof(numstr), "%d", PrefsFindInt32(list->name));
					// The stored byte count would be read as KiB if copied
					// into a CLI command. The help text gives the JIT default.
					defstr = !strcmp(list->name, "jitcachesize") ? NULL : numstr;
					break;
				default:
					typestr = "<unknown>";
					defstr = "none";
					break;
			}
			printf("  --%s %s\n    %s", list->name, typestr, list->help);
			if (defstr)
				printf(" [default=%s]", defstr);
			printf("\n");
		}
		list++;
	}
}

void PrefsPrintUsage(void)
{
	printf("\nGeneral options:\n");
	print_options(common_prefs_items);
	printf("\nPlatform-specific options:\n");
	print_options(platform_prefs_items);
	printf("\nBoolean options are specified as '--OPTION true|on|yes' or\n'--OPTION false|off|no'.\n");
}


/*
 *  Find preferences descriptor by keyword
 */

static const prefs_desc *find_prefs_desc(const char *name, const prefs_desc *list)
{
	while (list->type != TYPE_ANY) {
		if (strcmp(list->name, name) == 0)
			return list;
		list++;
	}
	return NULL;
}

static const prefs_desc *find_prefs_desc(const char *name)
{
	const prefs_desc *d = find_prefs_desc(name, common_prefs_items);
	if (d == NULL)
		d = find_prefs_desc(name, platform_prefs_items);
	return d;
}


/*
 *  Set prefs items
 */

static void add_data(const char *name, prefs_type type, void *data, int size)
{
	void *d = malloc(size);
	if (d == NULL)
		return;
	memcpy(d, data, size);
	prefs_node *p = new prefs_node;
	p->next = 0;
	p->name = strdup(name);
	p->type = type;
	p->data = d;
	if (the_prefs) {
		prefs_node *prev = the_prefs;
		while (prev->next)
			prev = prev->next;
		prev->next = p;
	} else
		the_prefs = p;
}

void PrefsAddString(const char *name, const char *s)
{
	add_data(name, TYPE_STRING, (void *)s, strlen(s) + 1);
}

void PrefsAddBool(const char *name, bool b)
{
	add_data(name, TYPE_BOOLEAN, &b, sizeof(bool));
}

void PrefsAddInt32(const char *name, int32 val)
{
	add_data(name, TYPE_INT32, &val, sizeof(int32));
}


/*
 *  Replace prefs items
 */

static prefs_node *find_node(const char *name, prefs_type type, int index = 0)
{
	prefs_node *p = the_prefs;
	int i = 0;
	while (p) {
		if ((type == TYPE_ANY || p->type == type) && !strcmp(p->name, name)) {
			if (i == index)
				return p;
			else
				i++;
		}
		p = p->next;
	}
	return NULL;
}

void PrefsReplaceString(const char *name, const char *s, int index)
{
	record_assignment(name, s);
	prefs_node *p = find_node(name, TYPE_STRING, index);
	if (p) {
		free(p->data);
		p->data = strdup(s);
	} else
		add_data(name, TYPE_STRING, (void *)s, strlen(s) + 1);
}

void PrefsReplaceBool(const char *name, bool b)
{
	record_assignment(name, b ? "1" : "0");
	prefs_node *p = find_node(name, TYPE_BOOLEAN);
	if (p)
		*(bool *)(p->data) = b;
	else
		add_data(name, TYPE_BOOLEAN, &b, sizeof(bool));
}

void PrefsReplaceInt32(const char *name, int32 val)
{
	record_assignment(name, std::to_string(val));
	prefs_node *p = find_node(name, TYPE_INT32);
	if (p)
		*(int32 *)(p->data) = val;
	else
		add_data(name, TYPE_INT32, &val, sizeof(int32));
}


/*
 *  Get prefs items
 */

const char *PrefsFindString(const char *name, int index)
{
	prefs_node *p = find_node(name, TYPE_STRING, index);
	if (p)
		return (char *)(p->data);
	else
		return NULL;
}

extern "C" const char *PrefsFindStringC(const char *name, int index)
{
	return PrefsFindString(name, index);
}

bool PrefsFindBool(const char *name)
{
	prefs_node *p = find_node(name, TYPE_BOOLEAN, 0);
	if (p)
		return *(bool *)(p->data);
	else
		return false;
}

int32 PrefsFindInt32(const char *name)
{
	prefs_node *p = find_node(name, TYPE_INT32, 0);
	if (p)
		return *(int32 *)(p->data);
	else
		return 0;
}


/*
 *  Remove prefs items
 */

void PrefsRemoveItem(const char *name, int index)
{
	prefs_node *p = find_node(name, TYPE_ANY, index);
	if (p) {
		free((void *)p->name);
		free(p->data);
		prefs_node *q = the_prefs;
		if (q == p) {
			// Unlink only the head; setting the_prefs = NULL here discarded
			// every later prefs item along with it. Tier 3 port of asvitkine's
			// identical one-line fix to BasiliskII/src/prefs.cpp,
			// kanjitalk755/macemu 052ed9c02f (GPL-2.0-or-later).
			the_prefs = p->next;
			delete p;
			return;
		}
		while (q) {
			if (q->next == p) {
				q->next = p->next;
				delete p;
				return;
			}
			q = q->next;
		}
	}
}


/*
 *  Load prefs from stream (utility function for LoadPrefs() implementation)
 */

void LoadPrefsFromStream(FILE *f)
{
	const pref_source previous = assignment_source;
	assignment_source = file_pref;
	char line[2048];
	while(fgets(line, sizeof(line), f)) {
		// Remove newline, if present
		int len = strlen(line);
		if (len > 0 && line[len-1] == '\n') {
			line[len-1] = '\0';
			len--;
		}
		if (len == 0)
			continue;

		// Comments begin with "#" or ";"
		if (line[0] == '#' || line[0] == ';')
			continue;

		// Terminate string after keyword
		char *p = line;
		while (*p && !isspace(*p)) p++;
		if (*p != '\0')
			*p++ = 0;

		// Skip whitespace until value
		while (*p && isspace(*p)) p++;
		char *keyword = line;
		char *value = p;
		// A CRLF line ending leaves '\r' on the value: a boolean then
		// compared unequal to "true" and a path named a file that does not
		// exist.  No pref value legitimately ends in CR.
		{
			size_t value_len = strlen(value);
			if (value_len > 0 && value[value_len - 1] == '\r')
				value[value_len - 1] = '\0';
		}
		// Look for keyword first in prefs item list
		const prefs_desc *desc = find_prefs_desc(keyword);
		if (desc == NULL) {
			printf("WARNING: Unknown preferences keyword '%s'\n", keyword);
			continue;
		}

		// Booleans are matched against the exact text "true", so a trailing
		// space silently stored false.  Trimmed for booleans only: a string
		// value (a path) may end in a space on purpose.  The accepted words
		// are unchanged.
		if (desc->type == TYPE_BOOLEAN)
			prefs_trim_trailing_space(value);

		int32 i = 0;
		if (desc->type == TYPE_INT32) {
			if (!strcmp(keyword, "jitcachesize")) {
				if (!parse_jit_cache_size(value, false, i)) {
					fprintf(stderr, "Invalid jitcachesize preference: '%s' (expected nonnegative bytes or K/KB, M/MB, G/GB size fitting in 32-bit signed bytes)\n", value);
					continue;
				}
			} else {
				// Refuse what used to wrap (prefs_parse.h): keep the
				// previous value and say so, rather than store e.g. a
				// negative ramsize for `ramsize 2G`.
				if (!prefs_parse_int32(value, false, &i)) {
					fprintf(stderr, "Invalid %s preference: '%s' (does not fit in a 32-bit signed integer; line ignored)\n", keyword, value);
					continue;
				}
			}
		}

		// Log non-default pref values at startup
		printf("  %s = %s\n", keyword, value);

		// Add item to prefs
		switch (desc->type) {
			case TYPE_STRING:
				if (desc->multiple)
					PrefsAddString(keyword, value);
				else
					PrefsReplaceString(keyword, value);
				break;
			case TYPE_BOOLEAN:
				PrefsReplaceBool(keyword, !strcmp(value, "true"));
				break;
			case TYPE_INT32:
				PrefsReplaceInt32(keyword, i);
				break;
			default:
				break;
		}
		discard_coerced_selection(*desc, value);
	}
	assignment_source = previous;
}


/*
 *  Save settings to stream (utility function for SavePrefs() implementation)
 */

static void write_prefs(FILE *f, const prefs_desc *list)
{
	while (list->type != TYPE_ANY) {
		switch (list->type) {
			case TYPE_STRING: {
				int index = 0;
				const char *str;
				while ((str = PrefsFindString(list->name, index++)) != NULL)
					fprintf(f, "%s %s\n", list->name, str);
				break;
			}
			case TYPE_BOOLEAN:
				fprintf(f, "%s %s\n", list->name, PrefsFindBool(list->name) ? "true" : "false");
				break;
			case TYPE_INT32:
				fprintf(f, "%s %d\n", list->name, PrefsFindInt32(list->name));
				break;
			default:
				break;
		}
		list++;
	}
}

void SavePrefsToStream(FILE *f)
{
	write_prefs(f, common_prefs_items);
	write_prefs(f, platform_prefs_items);
}

static void write_pref_value(FILE *f, const char *keyword, const prefs_desc *desc)
{
	switch (desc->type) {
		case TYPE_STRING:
			if (desc->multiple) {
				int index = 0;
				const char *str;
				while ((str = PrefsFindString(keyword, index++)) != NULL)
					fprintf(f, "%s %s\n", keyword, str);
			} else {
				const char *str = PrefsFindString(keyword);
				if (str) fprintf(f, "%s %s\n", keyword, str);
			}
			break;
		case TYPE_BOOLEAN:
			fprintf(f, "%s %s\n", keyword, PrefsFindBool(keyword) ? "true" : "false");
			break;
		case TYPE_INT32:
			fprintf(f, "%s %d\n", keyword, PrefsFindInt32(keyword));
			break;
		default:
			break;
	}
}

static bool is_in_list(const char *name, const char **written, int count)
{
	for (int i = 0; i < count; i++)
		if (strcmp(written[i], name) == 0) return true;
	return false;
}

void SavePrefsToStreamMerging(const char *original_path, FILE *out)
{
	const int MAX_WRITTEN = 256;
	const char *written[MAX_WRITTEN];
	int written_count = 0;

	FILE *orig = fopen(original_path, "r");
	if (orig) {
		char line[2048];
		while (fgets(line, sizeof(line), orig)) {
			int len = strlen(line);
			if (len > 0 && line[len-1] == '\n') {
				line[len-1] = '\0';
				len--;
			}

			if (len == 0 || line[0] == '#' || line[0] == ';') {
				fprintf(out, "%s\n", line);
				continue;
			}

			char keyword[256];
			strncpy(keyword, line, sizeof(keyword));
			keyword[sizeof(keyword)-1] = '\0';
			char *p = keyword;
			while (*p && !isspace(*p)) p++;
			*p = '\0';

			const prefs_desc *desc = find_prefs_desc(keyword);
			if (!desc) {
				fprintf(out, "%s\n", line);
				continue;
			}

			if (!is_in_list(keyword, written, written_count)) {
				write_pref_value(out, keyword, desc);
				if (written_count < MAX_WRITTEN)
					written[written_count++] = desc->name;
			}
		}
		fclose(orig);
	}

	const prefs_desc *lists[] = { common_prefs_items, platform_prefs_items };
	for (int l = 0; l < 2; l++) {
		const prefs_desc *list = lists[l];
		while (list->type != TYPE_ANY) {
			if (!is_in_list(list->name, written, written_count)) {
				write_pref_value(out, list->name, list);
			}
			list++;
		}
	}
}
