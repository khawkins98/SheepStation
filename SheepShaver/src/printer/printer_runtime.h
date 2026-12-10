/*
 *  printer_runtime.h - C++ lifecycle and LPD receiver API for the SheepStation
 *  PDF printer (Issue #13).
 */
#ifndef SHEEPSTATION_PRINTER_RUNTIME_H
#define SHEEPSTATION_PRINTER_RUNTIME_H

#include "printer_policy.h"

#include <cstdint>
#include <functional>
#include <string>

namespace printer {

struct LpdConfig {
	std::string output_dir;
	uint64_t max_job_bytes = 100ull * 1024ull * 1024ull; /* 100 MiB per job */
	uint64_t max_control_bytes = 64ull * 1024ull;        /* 64 KiB control file */
	uint64_t max_pdf_bytes = 256ull * 1024ull * 1024ull; /* 256 MiB PDF output cap */
	int idle_timeout_ms = 30000;                         /* 30 s per read */
	int gs_timeout_ms = 30000;                           /* 30 s Ghostscript cap */
	std::string path_env_override;                       /* empty -> use process PATH */
};

struct JobResult {
	bool is_job = false; /* false for lpq status queries or abort */
	uint64_t job_id = 0;
	uint64_t bytes = 0;
	std::string title;
	std::string out_path;
	std::string format = "ps"; /* "pdf" or "ps" */
	std::string status = "ok"; /* "ok" or error reason */
	std::string log_line;
};

/* Handle one accepted LPD connection on fd (takes ownership and closes fd).
 * Exposed so offline unit tests can exercise the full LPD receiver + Ghostscript
 * pipeline over an AF_UNIX socketpair without booting a guest. */
JobResult handle_lpd_connection(int fd, const LpdConfig &cfg, uint64_t job_id,
                                const std::function<void(const std::string &)> &log_fn = nullptr);

/* Locate `gs` in a colon-separated PATH string (empty if not found/executable). */
std::string find_gs_in_path(const char *path_env);

/* Emulator lifecycle hooks called from shared/Unix/ether_unix.cpp. */
void runtime_start(const SwitchDecision &decision, const std::string &output_dir);
void runtime_start_from_prefs(const char *pref_printer, const char *env_printer,
                              const char *pref_dir, const char *env_dir,
                              const char *home_dir, bool network_on, const char *backend);
void runtime_restart();
void runtime_stop();

} // namespace printer

#endif /* SHEEPSTATION_PRINTER_RUNTIME_H */
