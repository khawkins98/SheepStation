#include "sysdeps.h"
#include "inactive_prefs.h"

prefs_desc platform_prefs_items[] = {{"dsp", TYPE_STRING, false, nullptr},
                                    {"mixer", TYPE_STRING, false, nullptr},
                                    {nullptr, TYPE_END, false, nullptr}};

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
	WarnInactivePrefs(stderr, getenv("OTHER_HOST") == nullptr,
	                  getenv("OTHER_ARCH") == nullptr, getenv("OTHER_ROM") == nullptr);
	printf("altivec=%d keyboardtype=%d bootdriver=%d\n", PrefsFindBool("altivec"),
	       PrefsFindInt32("keyboardtype"), PrefsFindInt32("bootdriver"));
	PrefsExit();
}
