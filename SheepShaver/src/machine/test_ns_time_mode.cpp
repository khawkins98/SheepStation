/* #2036: NS_TIME_MODE presets -- expansion, precedence, conflict and unsupported banners. */
#include "ns_time_mode.h"
#include <assert.h>
#include <map>
#include <string>

static std::map<std::string, std::string> env;
static const char *get(const char *n) { auto it = env.find(n); return it == env.end() ? nullptr : it->second.c_str(); }
static void set(const char *n, const char *v) { if (!env.count(n) || env[n].empty()) env[n] = v; }

static std::string run(NsTimeModeResult *r)
{
	char *buf = nullptr; size_t len = 0;
	FILE *f = open_memstream(&buf, &len);
	*r = ns_time_mode_apply(get, set, f);
	fclose(f);
	std::string s(buf, len); free(buf);
	return s;
}

int main()
{
	NsTimeModeResult r; std::string out; int n = 0;
	env.clear();
	out = run(&r);
	assert(r == NS_TIME_MODE_NONE && out.empty()); n++;                     /* unset: silent, no change */

	env = {{"NS_TIME_MODE", "deterministic"}};
	out = run(&r);
	assert(r == NS_TIME_MODE_APPLIED); n++;
	assert(env["NS_VIRT_TICK"] == "icount" && env["NS_VIRT_TB"] == "icount" && env["NS_VIRT_CLOCK"] == "icount"); n++;
	assert(env["NS_VIRT_EVENTS"] == "cpu" && env["NS_RTC_CLOCK"] == "vm"); n++;
	assert(out.find("NS_VIRT_TICK=icount(preset)") != std::string::npos); n++;
	assert(out.find("UNSUPPORTED") == std::string::npos); n++;

	env = {{"NS_TIME_MODE", "deterministic"}, {"NS_RTC_CLOCK", "host"}};  /* expert override */
	out = run(&r);
	assert(env["NS_RTC_CLOCK"] == "host"); n++;                            /* override kept */
	assert(out.find("NS_RTC_CLOCK=host(env)") != std::string::npos); n++;
	assert(out.find("UNSUPPORTED combination: NS_RTC_CLOCK=host overrides preset deterministic") != std::string::npos); n++;

	env = {{"NS_TIME_MODE", "host"}};
	out = run(&r);
	assert(r == NS_TIME_MODE_APPLIED && env["NS_GUEST_CLOCK"] == "host" && !env.count("NS_VIRT_TICK")); n++;

	env = {{"NS_TIME_MODE", "clamp"}};
	out = run(&r);
	assert(r == NS_TIME_MODE_APPLIED && env.size() == 1 && out == "[TIME-MODE] preset=clamp\n"); n++;

	env = {{"NS_TIME_MODE", "work"}};
	out = run(&r);
	assert(r == NS_TIME_MODE_INVALID && out.find("FATAL NS_TIME_MODE=work") != std::string::npos); n++;

	env = {{"NS_VIRT_TICK", "icount"}};                                    /* partial, no preset */
	out = run(&r);
	assert(r == NS_TIME_MODE_NONE && out.find("UNSUPPORTED combination: 1 of 4") != std::string::npos); n++;

	env = {{"NS_VIRT_TICK", "icount"}, {"NS_VIRT_TB", "icount"}, {"NS_VIRT_CLOCK", "icount"}, {"NS_VIRT_EVENTS", "cpu"}};
	out = run(&r);
	assert(out.empty()); n++;                                              /* full family by hand: no banner */

	env = {{"NS_VIRT_TICK", "0"}};                                          /* explicitly off is not partial use */
	out = run(&r);
	assert(out.empty()); n++;

	/* An EMPTY variable is unset (apply()'s own rule): the preset fills it, and the receipt is
	 * true. Before the fix the process setter used setenv(n, v, 0) and left it "". */
	env = {{"NS_TIME_MODE", "deterministic"}, {"NS_VIRT_TB", ""}};
	out = run(&r);
	assert(env["NS_VIRT_TB"] == "icount"); n++;
	assert(out.find("NS_VIRT_TB=icount(preset)") != std::string::npos); n++;
	assert(out.find("UNSUPPORTED") == std::string::npos); n++;

	/* deterministic + a non-host NS_GUEST_CLOCK: flagged (it is not in the preset's var list). */
	env = {{"NS_TIME_MODE", "deterministic"}, {"NS_GUEST_CLOCK", "clamp"}};
	out = run(&r);
	assert(r == NS_TIME_MODE_APPLIED); n++;
	assert(out.find("UNSUPPORTED combination: NS_GUEST_CLOCK=clamp overrides preset deterministic") != std::string::npos); n++;
	env = {{"NS_TIME_MODE", "deterministic"}, {"NS_GUEST_CLOCK", "OFF"}};       /* host alias */
	out = run(&r);
	assert(out.find("UNSUPPORTED") == std::string::npos); n++;
	env = {{"NS_TIME_MODE", "host"}, {"NS_GUEST_CLOCK", "clamp"}};             /* other presets: unchanged */
	out = run(&r);
	assert(out.find("NS_GUEST_CLOCK=clamp overrides preset host") != std::string::npos); n++;

	/* The real process setter main() uses: fills absent and empty, never replaces a value. */
	unsetenv("NS_TM_TEST_ABSENT");
	setenv("NS_TM_TEST_EMPTY", "", 1);
	setenv("NS_TM_TEST_SET", "host", 1);
	ns_time_mode_setenv_if_unset("NS_TM_TEST_ABSENT", "icount");
	ns_time_mode_setenv_if_unset("NS_TM_TEST_EMPTY", "icount");
	ns_time_mode_setenv_if_unset("NS_TM_TEST_SET", "icount");
	assert(strcmp(getenv("NS_TM_TEST_ABSENT"), "icount") == 0); n++;
	assert(strcmp(getenv("NS_TM_TEST_EMPTY"), "icount") == 0); n++;
	assert(strcmp(getenv("NS_TM_TEST_SET"), "host") == 0); n++;

	printf("test_ns_time_mode: RESULT: ALL PASS (%d checks)\n", n);
	return 0;
}
