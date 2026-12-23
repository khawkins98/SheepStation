#include "printer.h"
#include "printer_policy.h"
#include "printer_runtime.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace printer;

namespace {

int g_failures = 0;

#define CHECK(cond) do { \
	if (!(cond)) { \
		std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << ": " #cond "\n"; \
		++g_failures; \
	} \
} while (0)

const char kMinimalValidPS[] =
	"%!PS-Adobe-3.0\n"
	"%%BoundingBox: 0 0 612 792\n"
	"%%Pages: 1\n"
	"%%EndComments\n"
	"%%Page: 1 1\n"
	"/Helvetica findfont 14 scalefont setfont\n"
	"72 720 moveto (SheepStation Printer Unit Test) show\n"
	"showpage\n"
	"%%EOF\n";

bool send_all(int fd, const void *buf, size_t n)
{
	const char *p = static_cast<const char *>(buf);
	size_t off = 0;
	while (off < n) {
		ssize_t r = send(fd, p + off, n - off, 0);
		if (r <= 0) return false;
		off += static_cast<size_t>(r);
	}
	return true;
}

bool send_str(int fd, const std::string &s)
{
	return send_all(fd, s.data(), s.size());
}

int recv_ack(int fd)
{
	uint8_t b = 0xff;
	ssize_t r = recv(fd, &b, 1, 0);
	if (r != 1) return -1;
	return static_cast<int>(b);
}

std::string recv_all(int fd)
{
	std::string out;
	char buf[1024];
	while (true) {
		ssize_t r = recv(fd, buf, sizeof(buf), 0);
		if (r <= 0) break;
		out.append(buf, static_cast<size_t>(r));
	}
	return out;
}

bool file_exists(const std::string &path)
{
	struct stat st;
	return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

std::string read_file_bytes(const std::string &path)
{
	std::ifstream ifs(path, std::ios::binary);
	std::ostringstream oss;
	oss << ifs.rdbuf();
	return oss.str();
}

std::string make_temp_dir()
{
	char tmpl[] = "/tmp/ss-printer-test-XXXXXX";
	char *d = mkdtemp(tmpl);
	assert(d != nullptr);
	return std::string(d);
}

void test_routing()
{
	const uint32_t special = inet_addr("10.0.2.0");
	const uint32_t alias = inet_addr("10.0.2.2");
	const uint32_t dns = inet_addr("10.0.2.3");
	const uint32_t ext = inet_addr("93.184.216.34");
	const unsigned ctl_alias = 2;

	/* 10.0.2.2:515 routes to printer ONLY when enabled */
	CHECK(host_service_route_decide(1, alias, htons(515), special, ctl_alias) == HOST_SERVICE_PRINTER);
	CHECK(host_service_route_decide(0, alias, htons(515), special, ctl_alias) == HOST_SERVICE_NONE);

	/* Other alias ports still connect to loopback */
	CHECK(host_service_route_decide(1, alias, htons(4430), special, ctl_alias) == HOST_SERVICE_NONE);
	CHECK(host_service_route_decide(1, alias, htons(80), special, ctl_alias) == HOST_SERVICE_NONE);
	CHECK(host_service_route_decide(1, alias, htons(516), special, ctl_alias) == HOST_SERVICE_NONE);

	/* Non-alias hosts on port 515 are NOT intercepted */
	CHECK(host_service_route_decide(1, dns, htons(515), special, ctl_alias) == HOST_SERVICE_NONE);
	CHECK(host_service_route_decide(1, ext, htons(515), special, ctl_alias) == HOST_SERVICE_NONE);
}

void test_switch_policy()
{
	auto d = decide_switch(nullptr, nullptr, true, true, "slirp");
	CHECK(d.on && d.source == "default(auto)");

	d = decide_switch("off", nullptr, true, true, "slirp");
	CHECK(!d.on && d.reason == "pref-off");

	d = decide_switch("on", "off", true, true, "slirp");
	CHECK(!d.on && d.source == "env" && d.reason == "env-off");

	d = decide_switch("on", nullptr, true, false, "slirp");
	CHECK(!d.on && d.reason == "network-off");

	d = decide_switch("on", nullptr, true, true, "vde");
	CHECK(!d.on && d.reason == "backend-not-slirp");

	d = decide_switch("bogus", nullptr, false, true, "slirp");
	CHECK(!d.on && d.pref_refused);

	CHECK(output_dir_for(nullptr, nullptr, "/Users/alice") == "/Users/alice/Documents/SheepStation Prints");
	CHECK(output_dir_for("/custom/dir", nullptr, "/Users/alice") == "/custom/dir");
	CHECK(output_dir_for("/custom/dir", "/env/dir", "/Users/alice") == "/env/dir");
}

void test_sanitizing_and_mac_roman()
{
	/* Mac Roman: 0x8e = é (C3 A9), 0xaa = ™ (E2 84 A2), 0xdb = € (E2 82 AC) */
	CHECK(mac_roman_to_utf8("Caf\x8e") == "Caf\xc3\xa9");
	CHECK(mac_roman_to_utf8("Mac\xaa 10\xdb") == "Mac\xe2\x84\xa2 10\xe2\x82\xac");

	CHECK(sanitize_job_title("Caf\x8e Menu") == "Caf\xc3\xa9 Menu");
	CHECK(sanitize_job_title("2026/12:Q4 Report") == "2026-12-Q4 Report");
	CHECK(sanitize_job_title("") == "Untitled");
	CHECK(sanitize_job_title("   ") == "Untitled");
	CHECK(sanitize_job_title("///:::") == "Untitled");
	CHECK(sanitize_job_title("..hidden") == "hidden");
	CHECK(sanitize_job_title("-rf") == "rf");
	CHECK(sanitize_job_title("../../../etc/passwd") == "etc-passwd");
	CHECK(sanitize_job_title("\xca\xca") == "Untitled");
	CHECK(sanitize_job_title("Line1\nLine2\r\tEnd") == "Line1 Line2 End");

	/* output_dir_for ~ expansion and safety */
	CHECK(output_dir_for("~/Prints", nullptr, "/Users/alice") == "/Users/alice/Prints");
	CHECK(output_dir_for("~", nullptr, "/Users/alice") == "/Users/alice");
	CHECK(output_dir_for("relative/dir", nullptr, "/Users/alice").empty());
	CHECK(output_dir_for("/tmp/bad\nline", nullptr, "/Users/alice").empty());

	/* format_job_log prevents newline injection & status spoofing via title/path */
	const std::string spoof_log = format_job_log(
		42, 100, "x format=pdf status=ok", "/tmp/dir with space/x format=pdf\nstatus=ok.ps", "ps", "converter-failed");
	CHECK(spoof_log.find('\n') == std::string::npos);
	CHECK(spoof_log.find(" out=/tmp/dir%20with%20space/x%20format=pdf?status=ok.ps format=ps status=converter-failed") != std::string::npos);

	CHECK(unique_candidate_name("Report", ".pdf", 1) == "Report.pdf");
	CHECK(unique_candidate_name("Report", ".pdf", 2) == "Report 2.pdf");
	CHECK(unique_candidate_name("Report", ".ps", 3) == "Report 3.ps");

	/* Control file parsing */
	ControlFileInfo c = parse_control_file("Hmac9\nPalice\nldfA001\nNfile.txt\nJMy Title\n");
	CHECK(c.host == "mac9" && c.user == "alice" && c.preferred_title() == "My Title");
	ControlFileInfo c2 = parse_control_file("H\nP\nNfallback\n");
	CHECK(c2.preferred_title() == "fallback");
	ControlFileInfo c3 = parse_control_file("J   \nNRealName\n");
	CHECK(c3.preferred_title() == "RealName");

	uint64_t cnt = 0;
	std::string nm;
	CHECK(parse_subcommand_header("647486 dfA074", cnt, nm) && cnt == 647486 && nm == "dfA074");
	CHECK(parse_subcommand_header("0 dfA000", cnt, nm) && cnt == 0 && nm == "dfA000");
	CHECK(!parse_subcommand_header("99999999999999999999999999 dfA001", cnt, nm));
	CHECK(!parse_subcommand_header("sheepstation", cnt, nm));
	CHECK(!parse_subcommand_header("123", cnt, nm));
	CHECK(!parse_subcommand_header("-5 dfA001", cnt, nm));
}

JobResult run_lpd_dialog(const LpdConfig &cfg, uint64_t job_id,
                         std::function<void(int)> client_fn,
                         std::vector<std::string> *logs = nullptr)
{
	int sv[2] = {-1, -1};
	assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
	std::thread client([fd = sv[0], fn = std::move(client_fn)]() {
		fn(fd);
		close(fd);
	});
	JobResult r = handle_lpd_connection(sv[1], cfg, job_id, [&](const std::string &line) {
		if (logs) logs->push_back(line);
	});
	client.join();
	return r;
}

void test_lpd_protocols_and_security()
{
	const std::string tmp_dir = make_temp_dir();
	const bool have_gs = !find_gs_in_path(getenv("PATH")).empty();
	std::cout << "  [info] gs in PATH: " << (have_gs ? "yes" : "no") << "\n";

	LpdConfig cfg;
	cfg.output_dir = tmp_dir;
	cfg.idle_timeout_ms = 2000;
	cfg.gs_timeout_ms = 5000;

	/* 1. Control-then-data (standard + LaserWriter 8 quirks: repeated 0x02 queue + stray NUL) */
	{
		std::vector<std::string> logs;
		JobResult r = run_lpd_dialog(cfg, 1, [&](int fd) {
			CHECK(send_str(fd, "\x02sheepstation\n"));
			CHECK(recv_ack(fd) == 0);
			/* Repeated 0x02 queue quirk from Phase 0 */
			CHECK(send_str(fd, "\x02sheepstation\n"));
			CHECK(recv_ack(fd) == 0);
			/* Control file first with Mac Roman title */
			std::string ctrl = "H\nP\nldfA001\nUdfA001\nNCaf\x8e/2026:Notes\nJCaf\x8e/2026:Notes\n";
			CHECK(send_str(fd, "\x02" + std::to_string(ctrl.size()) + " cfA001\n"));
			CHECK(recv_ack(fd) == 0);
			CHECK(send_str(fd, ctrl));
			CHECK(send_all(fd, "\x00", 1));
			CHECK(recv_ack(fd) == 0);
			/* Stray leading NUL quirk from Phase 0 before data subcommand */
			std::string ps(kMinimalValidPS);
			std::string data_hdr;
			data_hdr.push_back('\0');
			data_hdr.push_back('\x03');
			data_hdr += std::to_string(ps.size()) + " dfA001\n";
			CHECK(send_str(fd, data_hdr));
			CHECK(recv_ack(fd) == 0);
			CHECK(send_str(fd, ps));
			CHECK(send_all(fd, "\x00", 1));
			CHECK(recv_ack(fd) == 0);
		}, &logs);
		CHECK(r.is_job);
		CHECK(r.title == "Caf\xc3\xa9-2026-Notes");
		CHECK(logs.size() == 1);
		if (have_gs) {
			CHECK(r.format == "pdf" && r.status == "ok");
			CHECK(file_exists(r.out_path));
			CHECK(read_file_bytes(r.out_path).substr(0, 5) == "%PDF-");
			CHECK(r.out_path == tmp_dir + "/Caf\xc3\xa9-2026-Notes.pdf");
		} else {
			CHECK(r.format == "ps" && r.status == "no-converter");
		}
	}

	/* 2. Data-then-control (reverse subcommand order) + collision test on same title */
	{
		JobResult r = run_lpd_dialog(cfg, 2, [&](int fd) {
			CHECK(send_str(fd, "\x02sheepstation\n"));
			CHECK(recv_ack(fd) == 0);
			std::string ps(kMinimalValidPS);
			CHECK(send_str(fd, "\x03" + std::to_string(ps.size()) + " dfA002\n"));
			CHECK(recv_ack(fd) == 0);
			CHECK(send_str(fd, ps));
			CHECK(send_all(fd, "\x00", 1));
			CHECK(recv_ack(fd) == 0);
			std::string ctrl = "Hmac9\nPuser\nJCaf\x8e/2026:Notes\n";
			CHECK(send_str(fd, "\x02" + std::to_string(ctrl.size()) + " cfA002\n"));
			CHECK(recv_ack(fd) == 0);
			CHECK(send_str(fd, ctrl));
			CHECK(send_all(fd, "\x00", 1));
			CHECK(recv_ack(fd) == 0);
		});
		CHECK(r.is_job);
		if (have_gs) {
			CHECK(r.format == "pdf" && r.status == "ok");
			CHECK(r.out_path == tmp_dir + "/Caf\xc3\xa9-2026-Notes 2.pdf");
			CHECK(file_exists(r.out_path));
		}
	}

	/* 3. lpq status queries (0x03 short and 0x04 long) */
	for (uint8_t qop : {uint8_t(3), uint8_t(4)}) {
		std::vector<std::string> logs;
		std::string reply;
		JobResult r = run_lpd_dialog(cfg, 3, [&](int fd) {
			std::string cmd;
			cmd.push_back(static_cast<char>(qop));
			cmd += "sheepstation\n";
			CHECK(send_str(fd, cmd));
			reply = recv_all(fd);
		}, &logs);
		CHECK(!r.is_job);
		CHECK(logs.empty());
		CHECK(reply.find("no entries") != std::string::npos);
	}

	/* 4. Truncated job */
	{
		JobResult r = run_lpd_dialog(cfg, 4, [&](int fd) {
			CHECK(send_str(fd, "\x02sheepstation\n"));
			CHECK(recv_ack(fd) == 0);
			CHECK(send_str(fd, "\x03" "1000 dfA004\n"));
			CHECK(recv_ack(fd) == 0);
			CHECK(send_str(fd, "short"));
			/* Close without sending remaining 995 bytes */
		});
		CHECK(r.is_job && r.status == "truncated" && r.out_path.empty());
	}

	/* 5. Over-cap job (advertised count > max_job_bytes) */
	{
		LpdConfig cap_cfg = cfg;
		cap_cfg.max_job_bytes = 64;
		JobResult r = run_lpd_dialog(cap_cfg, 5, [&](int fd) {
			CHECK(send_str(fd, "\x02sheepstation\n"));
			CHECK(recv_ack(fd) == 0);
			CHECK(send_str(fd, "\x03" "128 dfA005\n"));
			CHECK(recv_ack(fd) == 1); /* NAK */
		});
		CHECK(r.is_job && r.status == "over-cap" && r.out_path.empty());
	}

	/* 6. Idle timeout */
	{
		LpdConfig to_cfg = cfg;
		to_cfg.idle_timeout_ms = 250;
		JobResult r = run_lpd_dialog(to_cfg, 6, [&](int fd) {
			CHECK(send_str(fd, "\x02sheepstation\n"));
			CHECK(recv_ack(fd) == 0);
			CHECK(send_str(fd, "\x03" "500 dfA006\n"));
			CHECK(recv_ack(fd) == 0);
			/* Stall longer than idle_timeout_ms */
			usleep(450 * 1000);
		});
		CHECK(r.is_job && r.status == "timeout" && r.out_path.empty());
	}

	/* 7. No-gs fallback: hides gs from PATH -> saves .ps with status=no-converter */
	{
		LpdConfig nogs_cfg = cfg;
		nogs_cfg.path_env_override = "/nonexistent-bin-dir";
		JobResult r = run_lpd_dialog(nogs_cfg, 7, [&](int fd) {
			CHECK(send_str(fd, "\x02sheepstation\n"));
			CHECK(recv_ack(fd) == 0);
			std::string ctrl = "H\nP\nJNoGS Test\n";
			CHECK(send_str(fd, "\x02" + std::to_string(ctrl.size()) + " cfA007\n"));
			CHECK(recv_ack(fd) == 0);
			CHECK(send_str(fd, ctrl));
			CHECK(send_all(fd, "\x00", 1));
			CHECK(recv_ack(fd) == 0);
			std::string ps(kMinimalValidPS);
			CHECK(send_str(fd, "\x03" + std::to_string(ps.size()) + " dfA007\n"));
			CHECK(recv_ack(fd) == 0);
			CHECK(send_str(fd, ps));
			CHECK(send_all(fd, "\x00", 1));
			CHECK(recv_ack(fd) == 0);
		});
		CHECK(r.is_job && r.format == "ps" && r.status == "no-converter");
		CHECK(r.out_path == tmp_dir + "/NoGS Test.ps");
		CHECK(file_exists(r.out_path));
		CHECK(read_file_bytes(r.out_path) == kMinimalValidPS);
	}

	/* 8. Hostile PostScript #1: infinite loop -> killed by timeout, status=converter-timeout */
	if (have_gs) {
		LpdConfig loop_cfg = cfg;
		loop_cfg.gs_timeout_ms = 800;
		const std::string loop_ps = "%!PS-Adobe-3.0\n{ } loop\n";
		JobResult r = run_lpd_dialog(loop_cfg, 8, [&](int fd) {
			CHECK(send_str(fd, "\x02sheepstation\n"));
			CHECK(recv_ack(fd) == 0);
			std::string ctrl = "H\nP\nJHostile Loop\n";
			CHECK(send_str(fd, "\x02" + std::to_string(ctrl.size()) + " cfA008\n"));
			CHECK(recv_ack(fd) == 0);
			CHECK(send_str(fd, ctrl));
			CHECK(send_all(fd, "\x00", 1));
			CHECK(recv_ack(fd) == 0);
			CHECK(send_str(fd, "\x03" + std::to_string(loop_ps.size()) + " dfA008\n"));
			CHECK(recv_ack(fd) == 0);
			CHECK(send_str(fd, loop_ps));
			CHECK(send_all(fd, "\x00", 1));
			CHECK(recv_ack(fd) == 0);
		});
		CHECK(r.is_job && r.format == "ps" && r.status == "converter-timeout");
		CHECK(file_exists(r.out_path));
	}

	/* 9. Hostile PostScript #2: -dSAFER file access attempt -> rejected, status=converter-failed */
	if (have_gs) {
		const std::string forbidden_target = tmp_dir + "/should-never-exist.txt";
		const std::string safer_ps =
			"%!PS-Adobe-3.0\n(" + forbidden_target + ") (w) file (pwned) writestring\nshowpage\n";
		JobResult r = run_lpd_dialog(cfg, 9, [&](int fd) {
			CHECK(send_str(fd, "\x02sheepstation\n"));
			CHECK(recv_ack(fd) == 0);
			std::string ctrl = "H\nP\nJHostile Safer\n";
			CHECK(send_str(fd, "\x02" + std::to_string(ctrl.size()) + " cfA009\n"));
			CHECK(recv_ack(fd) == 0);
			CHECK(send_str(fd, ctrl));
			CHECK(send_all(fd, "\x00", 1));
			CHECK(recv_ack(fd) == 0);
			CHECK(send_str(fd, "\x03" + std::to_string(safer_ps.size()) + " dfA009\n"));
			CHECK(recv_ack(fd) == 0);
			CHECK(send_str(fd, safer_ps));
			CHECK(send_all(fd, "\x00", 1));
			CHECK(recv_ack(fd) == 0);
		});
		CHECK(r.is_job && r.format == "ps" && r.status == "converter-failed");
		CHECK(!file_exists(forbidden_target));
		CHECK(file_exists(r.out_path));
	}

	/* 12. Security: GS_OPTIONS scrubbing, -P- flag, FD leak closure, and % in output_dir */
	const std::string kMinimalPs = "%!PS-Adobe-3.0\nshowpage\n%%EOF\n";
	{
		const std::string pct_dir = tmp_dir + "/100% %d Prints";
		const std::string bin_dir = tmp_dir + "/fake-gs-bin";
		const std::string marker_file = tmp_dir + "/gs_env_audit.txt";
		mkdir(bin_dir.c_str(), 0755);

		/* Open a sentinel FD (including a high FD >= 1024 if ulimit permits) WITHOUT O_CLOEXEC
		 * to verify posix_spawn(POSIX_SPAWN_CLOEXEC_DEFAULT) closes it in the child. */
		int raw_pipe[2] = {-1, -1};
		CHECK(pipe(raw_pipe) == 0);
		int high_fd = dup2(raw_pipe[0], 1030);
		const int sentinel_fd = (high_fd >= 0) ? high_fd : raw_pipe[0];
		close(raw_pipe[1]);
		if (high_fd >= 0) close(raw_pipe[0]);

		const std::string fake_gs = bin_dir + "/gs";
		{
			std::ofstream f(fake_gs);
			f << "#!/bin/sh\n";
			f << "echo \"GS_OPTIONS=${GS_OPTIONS:-UNSET}\" > \"" << marker_file << "\"\n";
			f << "echo \"ARGS=$*\" >> \"" << marker_file << "\"\n";
			f << "if ( : <&" << sentinel_fd << " ) 2>/dev/null; then echo \"FD_LEAK=YES\" >> \"" << marker_file << "\"; else echo \"FD_LEAK=NO\" >> \"" << marker_file << "\"; fi\n";
			f << "printf '%%PDF-1.4\\n1 0 obj<<>>endobj\\n' > out.pdf\n";
			f << "exit 0\n";
		}
		chmod(fake_gs.c_str(), 0755);
		setenv("GS_OPTIONS", "-dNOSAFER -c quit", 1);

		LpdConfig pct_cfg = cfg;
		pct_cfg.output_dir = pct_dir;
		pct_cfg.path_env_override = bin_dir;
		JobResult r = run_lpd_dialog(pct_cfg, 12, [&](int fd) {
			CHECK(send_str(fd, "\x02sheepstation\n"));
			CHECK(recv_ack(fd) == 0);
			const std::string cf = "JPctTest\n";
			CHECK(send_str(fd, "\x02" + std::to_string(cf.size()) + " cfA012\n"));
			CHECK(recv_ack(fd) == 0);
			CHECK(send_str(fd, cf));
			CHECK(send_all(fd, "\x00", 1));
			CHECK(recv_ack(fd) == 0);
			CHECK(send_str(fd, "\x03" + std::to_string(kMinimalPs.size()) + " dfA012\n"));
			CHECK(recv_ack(fd) == 0);
			CHECK(send_str(fd, kMinimalPs));
			CHECK(send_all(fd, "\x00", 1));
			CHECK(recv_ack(fd) == 0);
		});
		unsetenv("GS_OPTIONS");
		close(sentinel_fd);

		CHECK(r.is_job && r.format == "pdf" && r.status == "ok");
		CHECK(file_exists(r.out_path));
		std::ifstream mf(marker_file);
		std::string audit((std::istreambuf_iterator<char>(mf)), std::istreambuf_iterator<char>());
		CHECK(audit.find("GS_OPTIONS=UNSET") != std::string::npos);
		CHECK(audit.find("-P-") != std::string::npos);
		CHECK(audit.find("-dSAFER") != std::string::npos);
		CHECK(audit.find("FD_LEAK=NO") != std::string::npos);
	}

	/* 13. Security: live PDF bomb size cap kills gs mid-run with status=pdf-over-cap */
	{
		const std::string bomb_bin = tmp_dir + "/bomb-gs-bin";
		mkdir(bomb_bin.c_str(), 0755);
		const std::string fake_gs = bomb_bin + "/gs";
		{
			std::ofstream f(fake_gs);
			f << "#!/bin/sh\n";
			f << "dd if=/dev/zero of=out.pdf bs=1024 count=64 2>/dev/null\n";
			f << "sleep 5\n";
			f << "exit 0\n";
		}
		chmod(fake_gs.c_str(), 0755);

		LpdConfig bomb_cfg = cfg;
		bomb_cfg.path_env_override = bomb_bin;
		bomb_cfg.max_pdf_bytes = 4096;
		bomb_cfg.gs_timeout_ms = 5000;
		const auto t0 = std::chrono::steady_clock::now();
		JobResult r = run_lpd_dialog(bomb_cfg, 13, [&](int fd) {
			CHECK(send_str(fd, "\x02sheepstation\n"));
			CHECK(recv_ack(fd) == 0);
			const std::string cf = "JBomb\n";
			CHECK(send_str(fd, "\x02" + std::to_string(cf.size()) + " cfA013\n"));
			CHECK(recv_ack(fd) == 0);
			CHECK(send_str(fd, cf));
			CHECK(send_all(fd, "\x00", 1));
			CHECK(recv_ack(fd) == 0);
			CHECK(send_str(fd, "\x03" + std::to_string(kMinimalPs.size()) + " dfA013\n"));
			CHECK(recv_ack(fd) == 0);
			CHECK(send_str(fd, kMinimalPs));
			CHECK(send_all(fd, "\x00", 1));
			CHECK(recv_ack(fd) == 0);
		});
		const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::steady_clock::now() - t0).count();
		CHECK(r.is_job && r.format == "ps" && r.status == "pdf-over-cap");
		CHECK(ms < 3000);
	}

	/* 14. Protocol: duplicate control subcommand rejected; abort 0x01; EOF-delimited count==0 */
	{
		JobResult dup = run_lpd_dialog(cfg, 14, [&](int fd) {
			CHECK(send_str(fd, "\x02sheepstation\n"));
			CHECK(recv_ack(fd) == 0);
			const std::string cf = "JFirst\n";
			CHECK(send_str(fd, "\x02" + std::to_string(cf.size()) + " cfA014\n"));
			CHECK(recv_ack(fd) == 0);
			CHECK(send_str(fd, cf));
			CHECK(send_all(fd, "\x00", 1));
			CHECK(recv_ack(fd) == 0);
			CHECK(send_str(fd, "\x02" + std::to_string(cf.size()) + " cfA014\n"));
			CHECK(recv_ack(fd) == 1);
		});
		CHECK(dup.is_job && dup.status == "bad-subcommand");

		JobResult abt = run_lpd_dialog(cfg, 15, [&](int fd) {
			CHECK(send_str(fd, "\x02sheepstation\n"));
			CHECK(recv_ack(fd) == 0);
			CHECK(send_str(fd, "\x01\n"));
			CHECK(recv_ack(fd) == 0);
		});
		CHECK(!abt.is_job && abt.status == "aborted");

		LpdConfig eof_cfg = cfg;
		eof_cfg.path_env_override = "/nonexistent-dir";
		JobResult eof_job = run_lpd_dialog(eof_cfg, 16, [&](int fd) {
			CHECK(send_str(fd, "\x02sheepstation\n"));
			CHECK(recv_ack(fd) == 0);
			const std::string cf = "JEofDoc\n";
			CHECK(send_str(fd, "\x02" + std::to_string(cf.size()) + " cfA016\n"));
			CHECK(recv_ack(fd) == 0);
			CHECK(send_str(fd, cf));
			CHECK(send_all(fd, "\x00", 1));
			CHECK(recv_ack(fd) == 0);
			CHECK(send_str(fd, "\x03" "0 dfA016\n"));
			CHECK(recv_ack(fd) == 0);
			CHECK(send_str(fd, kMinimalPs));
		});
		CHECK(eof_job.is_job && eof_job.format == "ps" && eof_job.status == "no-converter");

		/* Live LaserWriter 8.7.1 quirk: trailing 0x00 byte right before EOF after data ACK. */
		JobResult nul_eof = run_lpd_dialog(eof_cfg, 17, [&](int fd) {
			CHECK(send_str(fd, "\x02sheepstation\n"));
			CHECK(recv_ack(fd) == 0);
			const std::string cf = "JNulEof\n";
			CHECK(send_str(fd, "\x02" + std::to_string(cf.size()) + " cfA017\n"));
			CHECK(recv_ack(fd) == 0);
			CHECK(send_str(fd, cf));
			CHECK(send_all(fd, "\x00", 1));
			CHECK(recv_ack(fd) == 0);
			CHECK(send_str(fd, "\x03" + std::to_string(kMinimalPs.size()) + " dfA017\n"));
			CHECK(recv_ack(fd) == 0);
			CHECK(send_str(fd, kMinimalPs));
			CHECK(send_all(fd, "\x00", 1));
			CHECK(recv_ack(fd) == 0);
			/* Trailing NUL followed by immediate TCP FIN (no LF) */
			CHECK(send_all(fd, "\x00", 1));
		});
		CHECK(nul_eof.is_job && nul_eof.format == "ps" && nul_eof.status == "no-converter");

		/* Non-NUL truncated subcommand line followed by EOF must still fail with io-error. */
		JobResult trunc_cmd = run_lpd_dialog(eof_cfg, 18, [&](int fd) {
			CHECK(send_str(fd, "\x02sheepstation\n"));
			CHECK(recv_ack(fd) == 0);
			CHECK(send_str(fd, "\x02" "10 cfA018")); /* missing \n */
		});
		CHECK(trunc_cmd.is_job && trunc_cmd.status == "io-error");

		/* Live LaserWriter 8.7.1 quirk: 4x repeated 0x02 <queue>\n + repeated 0x03 data header. */
		JobResult lw8_repeat = run_lpd_dialog(eof_cfg, 19, [&](int fd) {
			for (int i = 0; i < 4; ++i) {
				CHECK(send_str(fd, "\x02sheepstation\n"));
				CHECK(recv_ack(fd) == 0);
			}
			const std::string cf = "JRepeatHdr\n";
			CHECK(send_str(fd, "\x02" + std::to_string(cf.size()) + " cfA019\n"));
			CHECK(recv_ack(fd) == 0);
			CHECK(send_str(fd, cf));
			CHECK(send_all(fd, "\x00", 1));
			CHECK(recv_ack(fd) == 0);
			const std::string dhdr = "\x03" + std::to_string(kMinimalPs.size()) + " dfA019\n";
			CHECK(send_str(fd, dhdr));
			CHECK(recv_ack(fd) == 0);
			/* Duplicate 0x03 header before the real PostScript body */
			CHECK(send_str(fd, dhdr));
			CHECK(recv_ack(fd) == 0);
			CHECK(send_str(fd, kMinimalPs));
			CHECK(send_all(fd, "\x00", 1));
			CHECK(recv_ack(fd) == 0);
		});
		CHECK(lw8_repeat.is_job && lw8_repeat.format == "ps" && lw8_repeat.status == "no-converter");
		CHECK(lw8_repeat.bytes == kMinimalPs.size());
	}

	/* 15. Runtime lifecycle: host_service_attach cap returns HOST_SERVICE_ATTACH_REFUSED (-2),
	 * runtime_restart aborts old stalled generation, runtime_stop cleanly disables. */
	{
		const uint32_t special = inet_addr("10.0.2.0");
		const uint32_t alias = inet_addr("10.0.2.2");
		const uint16_t p515 = htons(515);

		SwitchDecision d = decide_switch("on", nullptr, true, true, "slirp");
		runtime_start(d, tmp_dir);

		std::vector<int> held;
		for (int i = 0; i < 8; ++i) {
			int fd = host_service_attach(alias, p515, special, 2);
			CHECK(fd >= 0);
			if (fd >= 0) held.push_back(fd);
		}
		/* 9th connection must return HOST_SERVICE_ATTACH_REFUSED (-2), never -1 fallthrough! */
		CHECK(host_service_attach(alias, p515, special, 2) == HOST_SERVICE_ATTACH_REFUSED);

		/* runtime_restart starts a fresh generation and wakes/aborts stalled old sockets */
		runtime_restart();
		int fresh = host_service_attach(alias, p515, special, 2);
		CHECK(fresh >= 0);
		if (fresh >= 0) close(fresh);
		for (int fd : held) close(fd);

		runtime_stop();
		CHECK(host_service_attach(alias, p515, special, 2) == -1);
	}

	/* 16. Issue #34: managed Ghostscript fallback (PATH wins, managed fallback works, symlink refused) */
	{
		const std::string mgd_root = tmp_dir + "/managed-gs";
		const std::string mgd_bin_dir = mgd_root + "/bin";
		const std::string mgd_gs = mgd_bin_dir + "/gs";
		const std::string sys_dir = tmp_dir + "/sys-gs";
		const std::string sys_gs = sys_dir + "/gs";
		mkdir(mgd_root.c_str(), 0755);
		mkdir(mgd_bin_dir.c_str(), 0755);
		mkdir(sys_dir.c_str(), 0755);
		{
			std::ofstream f(mgd_gs);
			f << "#!/bin/sh\nprintf '%%PDF-1.4\\n1 0 obj<<>>endobj\\n' > out.pdf\nexit 0\n";
		}
		chmod(mgd_gs.c_str(), 0755);
		{
			std::ofstream f(sys_gs);
			f << "#!/bin/sh\nexit 0\n";
		}
		chmod(sys_gs.c_str(), 0755);

		/* PATH takes precedence over managed_gs_path */
		CHECK(find_gs_in_path(sys_dir.c_str(), mgd_gs.c_str()) == sys_gs);
		/* When PATH lacks gs, managed_gs_path is used */
		CHECK(find_gs_in_path("/nonexistent-path-dir", mgd_gs.c_str()) == mgd_gs);
		/* default_managed_gs_path honors NS_PRINTER_GS_DIR, trims, case-insensitive disable, rejects invalid */
		CHECK(default_managed_gs_path("/Users/alice", nullptr).find("tools/ghostscript/bin/gs") != std::string::npos);
		CHECK(default_managed_gs_path("/Users/alice", mgd_root.c_str()) == mgd_gs);
		CHECK(default_managed_gs_path("/Users/alice", ("  " + mgd_root + "  ").c_str()) == mgd_gs);
		CHECK(default_managed_gs_path("/Users/alice", "off").empty());
		CHECK(default_managed_gs_path("/Users/alice", " OFF ").empty());
		CHECK(default_managed_gs_path("/Users/alice", "false").empty());
		CHECK(default_managed_gs_path("/Users/alice", "relative/dir").empty());
		CHECK(default_managed_gs_path("/Users/alice", "/tmp/bad\ndir").empty());

		/* Packaged Finder PATH (bundled Python bin prepended to launchd default) must match
		 * bare launchd default behavior; strict custom PATH must not fall back to Homebrew. */
		const std::string launchd_found = find_gs_in_path("/usr/bin:/bin:/usr/sbin:/sbin", nullptr);
		const std::string bundled_launchd =
			"/Applications/SheepStation.app/Contents/Resources/python/bin:/usr/bin:/bin:/usr/sbin:/sbin";
		CHECK(find_gs_in_path(bundled_launchd.c_str(), nullptr) == launchd_found);
		CHECK(find_gs_in_path("/usr/bin:/bin", nullptr).empty());

		/* End-to-end LPD conversion via managed_gs_path when PATH hides gs */
		LpdConfig mgd_cfg = cfg;
		mgd_cfg.path_env_override = "/nonexistent-path-dir";
		mgd_cfg.managed_gs_path = mgd_gs;
		JobResult r = run_lpd_dialog(mgd_cfg, 20, [&](int fd) {
			CHECK(send_str(fd, "\x02sheepstation\n"));
			CHECK(recv_ack(fd) == 0);
			const std::string cf = "JManagedGs\n";
			CHECK(send_str(fd, "\x02" + std::to_string(cf.size()) + " cfA020\n"));
			CHECK(recv_ack(fd) == 0);
			CHECK(send_str(fd, cf));
			CHECK(send_all(fd, "\x00", 1));
			CHECK(recv_ack(fd) == 0);
			CHECK(send_str(fd, "\x03" + std::to_string(kMinimalPs.size()) + " dfA020\n"));
			CHECK(recv_ack(fd) == 0);
			CHECK(send_str(fd, kMinimalPs));
			CHECK(send_all(fd, "\x00", 1));
			CHECK(recv_ack(fd) == 0);
		});
		CHECK(r.is_job && r.format == "pdf" && r.status == "ok");

		/* Symlink at managed_gs_path leaf, bin/, or ghostscript/ root must be refused */
		const std::string sym_gs = mgd_bin_dir + "/gs-link";
		CHECK(symlink(mgd_gs.c_str(), sym_gs.c_str()) == 0);
		CHECK(find_gs_in_path("/nonexistent-path-dir", sym_gs.c_str()).empty());

		const std::string sym_root = tmp_dir + "/managed-gs-link";
		CHECK(symlink(mgd_root.c_str(), sym_root.c_str()) == 0);
		CHECK(find_gs_in_path("/nonexistent-path-dir", (sym_root + "/bin/gs").c_str()).empty());

		const std::string sym_parent = tmp_dir + "/managed-gs-binlink";
		mkdir(sym_parent.c_str(), 0755);
		CHECK(symlink(mgd_bin_dir.c_str(), (sym_parent + "/bin").c_str()) == 0);
		CHECK(find_gs_in_path("/nonexistent-path-dir", (sym_parent + "/bin/gs").c_str()).empty());
	}

	/* Cleanup temp test dir */
	std::string rm_cmd = "rm -rf " + tmp_dir;
	if (system(rm_cmd.c_str()) != 0) {}
}

} // namespace

int main()
{
	test_routing();
	test_switch_policy();
	test_sanitizing_and_mac_roman();
	test_lpd_protocols_and_security();

	if (g_failures != 0) {
		std::cerr << "printer_unit_test: FAIL (" << g_failures << " check(s) failed)\n";
		return 1;
	}
	std::cout << "printer_unit_test: PASS\n";
	return 0;
}
