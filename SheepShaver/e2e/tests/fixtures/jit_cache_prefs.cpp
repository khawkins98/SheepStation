#include "sysdeps.h"
#include "prefs.h"

prefs_desc platform_prefs_items[] = {{nullptr, TYPE_END, false, nullptr}};

void AddPlatformPrefsDefaults() {}
void SysAddSerialPrefs() {}
void prefs_init() {}
void prefs_exit() {}

void LoadPrefs(const char *path)
{
	FILE *prefs = fopen(path, "r");
	if (!prefs) {
		perror(path);
		exit(1);
	}
	LoadPrefsFromStream(prefs);
	fclose(prefs);
}

int main(int argc, char **argv)
{
	if (argc < 2)
		return 1;
	const char *path = argv[1];
	// Use a private config file in place of loading the host user's preferences.
	argv[1] = argv[0];
	argv++;
	argc--;
	PrefsInit(path, argc, argv);
	PrefsPrintUsage();
	printf("cache=%d ram=%d argc=%d\n", PrefsFindInt32("jitcachesize"),
	       PrefsFindInt32("ramsize"), argc);
	// #3741: the harness clipboard default relies on argv beating the prefs file.
	printf("noclipboard=%d\n", PrefsFindBool("noclipboard") ? 1 : 0);

	FILE *saved = tmpfile();
	if (!saved)
		return 1;
	SavePrefsToStream(saved);
	rewind(saved);
	PrefsExit();
	LoadPrefsFromStream(saved);
	printf("reloaded=%d\n", PrefsFindInt32("jitcachesize"));
	PrefsExit();
	fclose(saved);
}
