/*
 *  ether_unix.cpp - Ethernet device driver, Unix specific stuff (Linux and FreeBSD)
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

#include "sysdeps.h"

/*
 *  NOTES concerning MacOS X issues:
 *  - poll() does not exist in 10.2.8, but is available in 10.4.4
 *  - select(), and very likely poll(), are not cancellation points. So
 *    the ethernet thread doesn't stop on exit. An explicit check is
 *    performed to workaround this problem.
 */
#if (defined __APPLE__ && defined __MACH__) || ! defined HAVE_POLL
#define USE_POLL 0
#else
#define USE_POLL 1
#endif

// Define to let the slirp library determine the right timeout for select()
#define USE_SLIRP_TIMEOUT 1

#ifdef HAVE_SYS_POLL_H
#include <sys/poll.h>
#endif

#ifdef __sun__
#define BSD_COMP 1
#endif

#include <sys/ioctl.h>
#include <sys/socket.h>

#ifdef ENABLE_MACOSX_ETHERHELPER

#ifdef __APPLE__
#include <net/if_dl.h>
#endif

#ifdef __linux__
#include <linux/if_packet.h>
#endif

#include <sys/socket.h>
#include <ifaddrs.h>
#endif

#include <sys/wait.h>
#include <netinet/in.h>
#include <fcntl.h>
#include <pthread.h>
#include <semaphore.h>
#include <errno.h>
#include <stdio.h>
#include <signal.h>
#include <atomic>
#include <map>
#include <string>

#if defined(__FreeBSD__) || defined (__sun__) || defined(sgi) || (defined(__APPLE__) && defined(__MACH__))
#include <net/if.h>
#endif

#if defined(HAVE_LINUX_IF_H) && defined(HAVE_LINUX_IF_TUN_H)
#include <linux/if.h>
#include <linux/if_tun.h>
#endif

#if defined(HAVE_NET_IF_H) && defined(HAVE_NET_IF_TUN_H)
#include <net/if.h>
#include <net/if_tun.h>
#endif

#ifdef HAVE_SLIRP
#include "libslirp.h"
#include "ctl.h"
#endif

#ifdef HAVE_LIBVDEPLUG
extern "C" {
#include <libvdeplug.h>
}
#include "vde_reconnect.h"
#endif

#include "cpu_emulation.h"
#include "main.h"
#if defined(SHEEPSHAVER) && defined(ENABLE_SHEEPSSL)
#include "sheepssl.h"
#include "sheepssl_runtime.h"
#endif
#ifdef SHEEPSHAVER
#include "printer.h"
#include "printer_runtime.h"
#include <pwd.h>
#endif
#include "macos_util.h"
#include "prefs.h"
#include "user_strings.h"
#include "ether.h"
#include "ether_defs.h"
#ifdef ENABLE_MACOSX_ETHERHELPER
#include "etherhelper_packet.h"
#endif

#ifndef NO_STD_NAMESPACE
using std::map;
#endif

#define DEBUG 0
#include "debug.h"

#define STATISTICS 0
#define MONITOR 0


// Ethernet device types
enum {
	NET_IF_SHEEPNET,
	NET_IF_ETHERTAP,
	NET_IF_TUNTAP,
	NET_IF_SLIRP,
	NET_IF_VDE,
	NET_IF_ETHERHELPER
};


#ifdef ENABLE_MACOSX_ETHERHELPER
extern "C" {
	extern FILE * run_tool(const char *if_name, const char *tool_name);
}
#endif

// Constants
#if ENABLE_TUNTAP
static const char ETHERCONFIG_FILE_NAME[] = DATADIR "/tunconfig";
#endif

// Global variables
static int fd = -1;							// fd of sheep_net device
static pthread_t ether_thread;				// Packet reception thread
static pthread_attr_t ether_thread_attr;	// Packet reception thread attributes
static bool thread_active = false;			// Flag: Packet reception thread installed
static std::atomic<bool> ether_thread_stop(false);
static int ether_wake_fds[2] = { -1, -1 };
static sem_t int_ack;						// Interrupt acknowledge semaphore
static bool udp_tunnel;						// Flag: UDP tunnelling active, fd is the socket descriptor
static int net_if_type = -1;				// Ethernet device type
static char *net_if_name = NULL;			// TUN/TAP device name
static const char *net_if_script = NULL;	// Network config script
static pthread_t slirp_thread;				// Slirp reception thread
static bool slirp_thread_active = false;	// Flag: Slirp reception threadinstalled
static std::atomic<bool> slirp_thread_stop(false);
static int slirp_wake_fds[2] = { -1, -1 };
static int slirp_output_fd = -1;			// fd of slirp output pipe
static int slirp_input_fds[2] = { -1, -1 };	// fds of slirp input pipe
#ifdef HAVE_LIBVDEPLUG
static VDECONN *vde_conn = NULL;
static pthread_mutex_t vde_mutex = PTHREAD_MUTEX_INITIALIZER;
static VdeReconnectPolicy vde_reconnect;
static bool vde_stopping = false;
static bool vde_restart_required = false;
static unsigned vde_generation = 0;
static unsigned vde_open_count = 0;
static unsigned vde_close_count = 0;
#endif
#ifdef SHEEPSHAVER
static bool net_open = false;				// Flag: initialization succeeded, network device open
static uint8 ether_addr[6];					// Our Ethernet address
#else
const bool ether_driver_opened = true;		// Flag: is the MacOS driver opened?
#endif


#ifdef ENABLE_MACOSX_ETHERHELPER
static uint8 packet_buffer[2048];
static EtherhelperStreamState etherhelper_stream;
#endif

// Attached network protocols, maps protocol type to MacOS handler address
static map<uint16, uint32> net_protocols;

// Prototypes
static void *receive_func(void *arg);
static void *slirp_receive_func(void *arg);
static int16 ether_do_add_multicast(uint8 *addr);
static int16 ether_do_del_multicast(uint8 *addr);
static int16 ether_do_write(uint32 arg);
static void ether_do_interrupt(void);
static void slirp_add_redirs();
static int slirp_add_redir(const char *redir_str);

#ifdef HAVE_LIBVDEPLUG
static VDECONN *vde_open_connection(void);
static void vde_close_connection(VDECONN *conn);
static bool vde_can_reconnect(void);
static void vde_request_reconnect(const char *operation, int error_number);
static bool vde_connection_ready(void);
#endif

#ifdef ENABLE_MACOSX_ETHERHELPER
static int get_mac_address(const char* dev, unsigned char *addr);
static bool open_ether_helper(const std::string &if_name);
static int read_packet(void);
#endif

#ifdef SHEEPSHAVER
// #2670 B3 modelled-NIC frame bridge (defined below, before the glue section).
static bool bridge_active(void);
static void bridge_rx_offer(const uint8 *frame, size_t len);
static void bridge_rx_flush(void);
static void bridge_tx_drain_slirp(void);
static int bridge_wake_fd(void);
#ifdef HAVE_LIBVDEPLUG
static void bridge_vde_receive_step(void);
#endif
#endif

/*
 *  Cooperative thread wake-pipe helpers (replaces async pthread_cancel teardown)
 */

static bool create_wake_pipe(int fds[2])
{
	if (pipe(fds) != 0) {
		fds[0] = -1;
		fds[1] = -1;
		return false;
	}
	for (int i = 0; i < 2; ++i) {
		const int fl = fcntl(fds[i], F_GETFL, 0);
		if (fl >= 0)
			(void)fcntl(fds[i], F_SETFL, fl | O_NONBLOCK);
		(void)fcntl(fds[i], F_SETFD, FD_CLOEXEC);
	}
	return true;
}

static void close_wake_pipe(int fds[2])
{
	for (int i = 0; i < 2; ++i) {
		if (fds[i] >= 0) {
			close(fds[i]);
			fds[i] = -1;
		}
	}
}

static void signal_wake_pipe(const int fds[2])
{
	if (fds[1] < 0)
		return;
	const uint8 b = 1;
	while (write(fds[1], &b, 1) < 0 && errno == EINTR)
		;
}

static void drain_wake_pipe(int rfd)
{
	if (rfd < 0)
		return;
	uint8 buf[64];
	while (read(rfd, buf, sizeof(buf)) > 0)
		;
}

static void wait_ether_wake_ms(int timeout_ms)
{
#if USE_POLL
	struct pollfd pf = { ether_wake_fds[0], POLLIN, 0 };
	if (pf.fd >= 0) {
		if (poll(&pf, 1, timeout_ms) > 0 && (pf.revents & POLLIN))
			drain_wake_pipe(pf.fd);
		return;
	}
#else
	if (ether_wake_fds[0] >= 0) {
		fd_set rfds;
		FD_ZERO(&rfds);
		FD_SET(ether_wake_fds[0], &rfds);
		struct timeval tv = { timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
		if (select(ether_wake_fds[0] + 1, &rfds, NULL, NULL, &tv) > 0 &&
		    FD_ISSET(ether_wake_fds[0], &rfds))
			drain_wake_pipe(ether_wake_fds[0]);
		return;
	}
#endif
	Delay_usec((uint32)timeout_ms * 1000u);
}

/*
 *  Start packet reception thread
 */

static bool start_thread(void)
{
	if (sem_init(&int_ack, 0, 0) < 0) {
		printf("WARNING: Cannot init semaphore");
		return false;
	}

	ether_thread_stop.store(false, std::memory_order_release);
	if (!create_wake_pipe(ether_wake_fds)) {
		sem_destroy(&int_ack);
		printf("WARNING: Cannot create Ethernet wake pipe");
		return false;
	}

	Set_pthread_attr(&ether_thread_attr, 1);
	thread_active = (pthread_create(&ether_thread, &ether_thread_attr, receive_func, NULL) == 0);
	if (!thread_active) {
		close_wake_pipe(ether_wake_fds);
		sem_destroy(&int_ack);
		printf("WARNING: Cannot start Ethernet thread");
		return false;
	}

#ifdef HAVE_SLIRP
	if (net_if_type == NET_IF_SLIRP) {
		slirp_thread_stop.store(false, std::memory_order_release);
		if (!create_wake_pipe(slirp_wake_fds) || slirp_wake_fds[0] >= FD_SETSIZE) {
			close_wake_pipe(slirp_wake_fds);
			printf("WARNING: Cannot create slirp wake pipe\n");
			return false;
		}
		slirp_thread_active = (pthread_create(&slirp_thread, NULL, slirp_receive_func, NULL) == 0);
		if (!slirp_thread_active) {
			close_wake_pipe(slirp_wake_fds);
			printf("WARNING: Cannot start slirp reception thread\n");
			return false;
		}
	}
#endif

	return true;
}


/*
 *  Stop packet reception thread
 */

static void stop_thread(void)
{
#ifdef HAVE_SLIRP
	if (slirp_thread_active) {
		slirp_thread_stop.store(true, std::memory_order_release);
		signal_wake_pipe(slirp_wake_fds);
		pthread_join(slirp_thread, NULL);
		slirp_thread_active = false;
	}
	close_wake_pipe(slirp_wake_fds);
#endif

	if (thread_active) {
		ether_thread_stop.store(true, std::memory_order_release);
		signal_wake_pipe(ether_wake_fds);
		sem_post(&int_ack);
		pthread_join(ether_thread, NULL);
		sem_destroy(&int_ack);
		thread_active = false;
	}
	close_wake_pipe(ether_wake_fds);
}


/*
 *  Execute network script up|down
 */

static bool execute_network_script(const char *action)
{
	if (net_if_script == NULL || net_if_name == NULL)
		return false;

	int pid = fork();
	if (pid >= 0) {
		if (pid == 0) {
			char *args[4];
			args[0] = (char *)net_if_script;
			args[1] = net_if_name;
			args[2] = (char *)action;
			args[3] = NULL;
			execv(net_if_script, args);
			exit(1);
		}
		int status;
		while (waitpid(pid, &status, 0) != pid);
		return WIFEXITED(status) && WEXITSTATUS(status) == 0;
	}

	return false;
}

#ifdef HAVE_LIBVDEPLUG
static VDECONN *vde_open_connection(void)
{
	struct vde_open_args args = {
		.port = 0,
		.group = NULL,
		.mode = 0700,
	};
	return vde_open(vde_sock, (char *)"macemu", &args);
}

static void vde_close_connection(VDECONN *conn)
{
	if (conn == NULL)
		return;
	vde_close(conn);
	__atomic_add_fetch(&vde_close_count, 1u, __ATOMIC_RELAXED);
}

static bool vde_can_reconnect(void)
{
	// Only the default endpoint and plain filesystem socket paths have bounded
	// local connect behavior. Other libvdeplug URL plugins may run helpers or use
	// remote transports with no bounded-open contract; preserve their startup
	// support but never reopen them from the receive thread during teardown.
	return vde_sock == NULL || strstr(vde_sock, "://") == NULL;
}

static void vde_request_reconnect(const char *operation, int error_number)
{
	pthread_mutex_lock(&vde_mutex);
	const bool reconnectable = vde_can_reconnect();
	const bool first = !vde_stopping && reconnectable &&
		vde_reconnect.fail(GetTicks_usec());
	const bool first_restart_required = !vde_stopping && !reconnectable &&
		!vde_restart_required;
	if (first_restart_required)
		vde_restart_required = true;
	const unsigned attempt = vde_reconnect.attempt();
	const unsigned delay_ms =
		(unsigned)(VdeReconnectPolicy::delay_us(attempt) / 1000);
	pthread_mutex_unlock(&vde_mutex);

	// The destination can be a command containing credentials. State and errno
	// are enough to diagnose transport recovery without echoing that preference.
	if (first)
		fprintf(stderr,
			"VDE-NET state=retrying attempt=%u delay_ms=%u cause=%s errno=%d\n",
			attempt, delay_ms, operation, error_number);
	else if (first_restart_required)
		fprintf(stderr,
			"VDE-NET state=failed reason=url-restart-required cause=%s errno=%d\n",
			operation, error_number);
}

static bool vde_connection_ready(void)
{
	VDECONN *old_conn = NULL;
	unsigned attempt = 0;
	bool should_retry = false;
	uint64 now = GetTicks_usec();

	pthread_mutex_lock(&vde_mutex);
	if (!vde_stopping && vde_reconnect.due(now)) {
		should_retry = true;
		attempt = vde_reconnect.attempt();
		old_conn = vde_conn;
		vde_conn = NULL;
		fd = -1;
	}
	const bool ready = !vde_stopping && !vde_restart_required &&
		!vde_reconnect.pending() && vde_conn != NULL;
	pthread_mutex_unlock(&vde_mutex);

	if (!should_retry)
		return ready;

	if (old_conn != NULL)
		vde_close_connection(old_conn);
	// Only local/default switch destinations reach this open. URL plugins have no
	// bounded-open contract, so vde_request_reconnect() deliberately leaves those
	// restart-required instead of risking an unbounded reset/shutdown join.
	VDECONN *new_conn = vde_open_connection();
	const int open_errno = errno;
	if (new_conn != NULL)
		__atomic_add_fetch(&vde_open_count, 1u, __ATOMIC_RELAXED);
	const int new_fd = new_conn != NULL ? vde_datafd(new_conn) : -1;

	pthread_mutex_lock(&vde_mutex);
	if (vde_stopping) {
		pthread_mutex_unlock(&vde_mutex);
		if (new_conn != NULL)
			vde_close_connection(new_conn);
		return false;
	}
	if (new_conn != NULL && new_fd >= 0) {
		vde_conn = new_conn;
		fd = new_fd;
		++vde_generation;
		vde_restart_required = false;
		vde_reconnect.connected();
		pthread_mutex_unlock(&vde_mutex);
		fprintf(stderr, "VDE-NET state=connected recovered_after_attempt=%u\n", attempt);
		return true;
	}
	if (new_conn != NULL)
		vde_close_connection(new_conn);
	vde_reconnect.retry_failed(GetTicks_usec());
	const unsigned next_attempt = vde_reconnect.attempt();
	const unsigned delay_ms =
		(unsigned)(VdeReconnectPolicy::delay_us(next_attempt) / 1000);
	const bool first_failed_state = vde_reconnect.failed_state() && next_attempt == 6;
	pthread_mutex_unlock(&vde_mutex);

	if (first_failed_state)
		fprintf(stderr,
			"VDE-NET state=failed attempts=%u next_delay_ms=%u errno=%d\n",
			next_attempt - 1, delay_ms, open_errno);
	else if (next_attempt < 6)
		fprintf(stderr,
			"VDE-NET state=retrying attempt=%u delay_ms=%u errno=%d\n",
			next_attempt, delay_ms, open_errno);
	return false;
}
#endif


/*
 *  Initialization
 */

bool ether_init(void)
{
	int val;
	char str[256];

	// Do nothing if no Ethernet device specified
	const char *name = PrefsFindString("ether");
#ifdef ENABLE_MACOSX_ETHERHELPER
	std::string slave_dev;
#endif
	if (name == NULL)
		return false;

	// Determine Ethernet device type
	net_if_type = -1;
	if (strncmp(name, "tap", 3) == 0) {
		net_if_type = NET_IF_ETHERTAP;
		printf("selected Ethernet device type tap\n");
	}
#if ENABLE_TUNTAP
	else if (strcmp(name, "tun") == 0) {
		net_if_type = NET_IF_TUNTAP;
		printf("selected Ethernet device type tun\n");
	}
#endif
#ifdef HAVE_SLIRP
	else if (strcmp(name, "slirp") == 0) {
		net_if_type = NET_IF_SLIRP;
		printf("selected Ethernet device type slirp\n");
	}
#endif
#ifdef HAVE_LIBVDEPLUG
	else if (strcmp(name, "vde") == 0) {
		net_if_type = NET_IF_VDE;
		printf("selected Ethernet device type VDE\n");
	}
	// Backported from kanjitalk755/macemu 06d8bc02 "Add support for VDE to SheepShaver":
	// the `vde:` prefix carries the destination VDE link in the ether pref so it persists.
	else if (strncmp(name, "vde:", 4) == 0) {
		net_if_type = NET_IF_VDE;
		vde_sock = strdup(name+4);
		printf("selected Ethernet device type VDE\n");
	}
#endif
#ifdef ENABLE_MACOSX_ETHERHELPER
	else if (strncmp(name, "etherhelper", 10) == 0)
		 net_if_type = NET_IF_ETHERHELPER;
#endif
	else {
		net_if_type = NET_IF_SHEEPNET;
		printf("selected Ethernet device type sheep_net\n");
	}

	// Don't raise SIGPIPE, let errno be set to EPIPE
	struct sigaction sigpipe_sa;
	if (sigaction(SIGPIPE, NULL, &sigpipe_sa) == 0) {
		if (sigpipe_sa.sa_handler == SIG_DFL || sigpipe_sa.sa_handler == SIG_IGN) {
			sigfillset(&sigpipe_sa.sa_mask);
			sigpipe_sa.sa_flags = 0;
			sigpipe_sa.sa_handler = SIG_IGN;
			sigaction(SIGPIPE, &sigpipe_sa, NULL);
		}
		// If something else in the process has installed a SIGPIPE handler (SDL kmsdrm?),
		// and wants to eat our unwanted signals instead, that's fine too.
	}

#ifdef HAVE_SLIRP
	// Initialize slirp library
	if (net_if_type == NET_IF_SLIRP) {
		if (slirp_init() < 0) {
			snprintf(str, sizeof(str), "%s", GetString(STR_SLIRP_NO_DNS_FOUND_WARN));
			WarningAlert(str);
			return false;
		}

		// Open slirp output pipe
		int fds[2];
		if (pipe(fds) < 0)
			return false;
		fd = fds[0];
		slirp_output_fd = fds[1];

		// Open slirp input pipe
		if (pipe(slirp_input_fds) < 0 || slirp_input_fds[0] >= FD_SETSIZE) {
			close_wake_pipe(slirp_input_fds);
			// Avoid leaking the output pipe when the input pipe fails
			// (provenance: Alexei Svitkine, asvitkine/macemu 0ee8105d81 / `asvitkine/macemu#11`, Tier 3 GPL-2.0-or-later).
			close(fds[0]);
			close(fds[1]);
			fd = -1;
			slirp_output_fd = -1;
			return false;
		}

		// Set up port redirects
		slirp_add_redirs();
	}
#endif

	// Open sheep_net or ethertap or TUN/TAP device
	char dev_name[16];
	switch (net_if_type) {
	case NET_IF_ETHERTAP:
		snprintf(dev_name, sizeof(dev_name), "/dev/%s", name);
		break;
	case NET_IF_TUNTAP:
		strcpy(dev_name, "/dev/net/tun");
		break;
	case NET_IF_SHEEPNET:
		strcpy(dev_name, "/dev/sheep_net");
		break;
#ifdef ENABLE_MACOSX_ETHERHELPER
	case NET_IF_ETHERHELPER: {
		std::string device(name);
		size_t pos;

		pos = device.find('/');
		if(pos != device.npos) {
			slave_dev = device.substr(pos + 1);
		}

		if(slave_dev.size() == 0) {
			WarningAlert("No network device specified.");
			return false;
		}

		return open_ether_helper(slave_dev);
	}

#endif
	}

#ifdef HAVE_LIBVDEPLUG
	if (net_if_type == NET_IF_VDE) {
		// Initial-open behavior is intentionally unchanged: a missing endpoint at
		// launch still fails initialization. Reconnection begins only after a
		// transport that was demonstrably healthy has broken.
		vde_stopping = false;
		vde_restart_required = false;
		vde_reconnect.connected();
		vde_generation = 0;
		vde_open_count = 0;
		vde_close_count = 0;
		errno = 0;
		vde_conn = vde_open_connection();
		if (!vde_conn) {
			const int open_error = errno;
			// Use the real open result for the app's startup notice, including for
			// libvdeplug URLs and externally managed switches.
			std::string endpoint = "the default socket (usually /tmp/vde.ctl)";
			if (vde_sock && *vde_sock)
				endpoint = vde_can_reconnect() ? vde_sock : "the configured VDE endpoint";
			for (char &ch : endpoint) {
				if (ch == '\n' || ch == '\r')
					ch = ' ';
			}
			fprintf(stderr, "VDE-NET state=open-failed VDE Bridge could not connect to %s (%s). "
				"Start the switch or check the configured endpoint and its permissions. Shut down this Mac if it is still running, then start it again.\n",
				endpoint.c_str(), open_error ? strerror(open_error) : "switch unavailable");
			return false;
		} else {
			vde_open_count = 1;
			/* for select/poll when this fd receive data, there are
			 * packets to recv(call vde_recv) */
			fd = vde_datafd(vde_conn);
			vde_generation = 1;
			fprintf(stderr, "VDE-NET state=connected initial=1\n");
		}
	}
#endif

	if (net_if_type != NET_IF_SLIRP && net_if_type != NET_IF_VDE) {
		fd = open(dev_name, O_RDWR);
		if (fd < 0) {
			snprintf(str, sizeof(str), GetString(STR_NO_SHEEP_NET_DRIVER_WARN), dev_name, strerror(errno));
			WarningAlert(str);
			goto open_error;
		}
	}

#if ENABLE_TUNTAP
	// Open TUN/TAP interface
	if (net_if_type == NET_IF_TUNTAP) {
		struct ifreq ifr;
		memset(&ifr, 0, sizeof(ifr));
		ifr.ifr_flags = IFF_TAP | IFF_NO_PI;
		strcpy(ifr.ifr_name, "tun%d");
		if (ioctl(fd, TUNSETIFF, (void *) &ifr) != 0) {
			snprintf(str, sizeof(str), GetString(STR_SHEEP_NET_ATTACH_WARN), strerror(errno));
			WarningAlert(str);
			goto open_error;
		}

		// Get network config script file path
		net_if_script = PrefsFindString("etherconfig");
		if (net_if_script == NULL)
			net_if_script = ETHERCONFIG_FILE_NAME;

		// Start network script up
		if (net_if_script == NULL) {
			snprintf(str, sizeof(str), GetString(STR_TUN_TAP_CONFIG_WARN), "script not found");
			WarningAlert(str);
			goto open_error;
		}
		net_if_name = strdup(ifr.ifr_name);
		if (!execute_network_script("up")) {
			snprintf(str, sizeof(str), GetString(STR_TUN_TAP_CONFIG_WARN), "script execute error");
			WarningAlert(str);
			goto open_error;
		}
		D(bug("Connected to host network interface: %s\n", net_if_name));
	}
#endif

#if defined(__linux__)
	// Attach sheep_net to selected Ethernet card
	if (net_if_type == NET_IF_SHEEPNET && ioctl(fd, SIOCSIFLINK, name) < 0) {
		snprintf(str, sizeof(str), GetString(STR_SHEEP_NET_ATTACH_WARN), strerror(errno));
		WarningAlert(str);
		goto open_error;
	}
#endif

	// Set nonblocking I/O
#ifdef USE_FIONBIO
	int nonblock = 1;
	if (ioctl(fd, FIONBIO, &nonblock) < 0) {
		snprintf(str, sizeof(str), GetString(STR_BLOCKING_NET_SOCKET_WARN), strerror(errno));
		WarningAlert(str);
		goto open_error;
	}
#else
	val = fcntl(fd, F_GETFL, 0);
	if (val < 0 || fcntl(fd, F_SETFL, val | O_NONBLOCK) < 0) {
		snprintf(str, sizeof(str), GetString(STR_BLOCKING_NET_SOCKET_WARN), strerror(errno));
		WarningAlert(str);
		goto open_error;
	}
#endif

	// Get Ethernet address
	if (net_if_type == NET_IF_ETHERTAP || net_if_type == NET_IF_TUNTAP) {
		pid_t p = getpid();	// If configured for multicast, ethertap requires that the lower 32 bit of the Ethernet address are our PID
		ether_addr[0] = 0xfe;
		ether_addr[1] = 0xfd;
		ether_addr[2] = p >> 24;
		ether_addr[3] = p >> 16;
		ether_addr[4] = p >> 8;
		ether_addr[5] = p;
#ifdef HAVE_SLIRP
	} else if (net_if_type == NET_IF_SLIRP) {
		ether_addr[0] = 0x52;
		ether_addr[1] = 0x54;
		ether_addr[2] = 0x00;
		ether_addr[3] = 0x12;
		ether_addr[4] = 0x34;
		ether_addr[5] = 0x56;
#endif
#ifdef HAVE_LIBVDEPLUG
	} else if (net_if_type == NET_IF_VDE) {
		ether_addr[0] = 0x52;
		ether_addr[1] = 0x54;
		ether_addr[2] = 0x00;
		ether_addr[3] = 0x12;
		ether_addr[4] = 0x34;
		ether_addr[5] = 0x56;
#endif
	} else
		ioctl(fd, SIOCGIFADDR, ether_addr);
	D(bug("Ethernet address %02x %02x %02x %02x %02x %02x\n", ether_addr[0], ether_addr[1], ether_addr[2], ether_addr[3], ether_addr[4], ether_addr[5]));

	// Start packet reception thread
	if (!start_thread())
		goto open_error;

	// Everything OK
	return true;

open_error:
	stop_thread();

	if (fd >= 0 && net_if_type != NET_IF_VDE) {
		close(fd);
		fd = -1;
	}
#ifdef HAVE_LIBVDEPLUG
	if (net_if_type == NET_IF_VDE && vde_conn != NULL) {
		vde_close_connection(vde_conn);
		vde_conn = NULL;
		fd = -1;
	}
#endif
	if (net_if_name) {
		free(net_if_name);
		net_if_name = NULL;
	}
	if (slirp_input_fds[0] >= 0) {
		close(slirp_input_fds[0]);
		slirp_input_fds[0] = -1;
	}
	if (slirp_input_fds[1] >= 0) {
		close(slirp_input_fds[1]);
		slirp_input_fds[1] = -1;
	}
	if (slirp_output_fd >= 0) {
		close(slirp_output_fd);
		slirp_output_fd = -1;
	}
	net_if_type = -1;
	return false;
}


/*
 *  Deinitialization
 */

void EtherGetMacAddress(uint8 out[6])
{
	if (!out)
		return;
	memcpy(out, ether_addr, 6);
}

void EtherSetMacAddress(const uint8 mac[6])
{
	if (!mac)
		return;
	memcpy(ether_addr, mac, 6);
}

void ether_exit(void)
{
	#ifdef HAVE_LIBVDEPLUG
	if (net_if_type == NET_IF_VDE) {
		pthread_mutex_lock(&vde_mutex);
		vde_stopping = true;
		pthread_mutex_unlock(&vde_mutex);
	}
	#endif

	// Stop reception threads
	stop_thread();

#if defined(SHEEPSHAVER) && defined(ENABLE_SHEEPSSL)
	// After the slirp thread has stopped, so no new hand-off can race the
	// teardown; closes every bridged connection (#3725).
	sheepssl::runtime_stop();
#endif
#ifdef SHEEPSHAVER
	printer::runtime_stop();
#endif

	// Shut down TUN/TAP interface
	if (net_if_type == NET_IF_TUNTAP)
		execute_network_script("down");

	// Free TUN/TAP device name and reset descriptors so repeated teardown is idempotent
	// (provenance: Alexei Svitkine, asvitkine/macemu 0ee8105d81 / `asvitkine/macemu#11`, Tier 3 GPL-2.0-or-later).
	if (net_if_name) {
		free(net_if_name);
		net_if_name = NULL;
	}

	// Close sheep_net device
	if (fd >= 0 && net_if_type != NET_IF_VDE) {
		close(fd);
		fd = -1;
	}

	// Close slirp input buffer
	if (slirp_input_fds[0] >= 0) {
		close(slirp_input_fds[0]);
		slirp_input_fds[0] = -1;
	}
	if (slirp_input_fds[1] >= 0) {
		close(slirp_input_fds[1]);
		slirp_input_fds[1] = -1;
	}

	// Close slirp output buffer
	if (slirp_output_fd >= 0) {
		close(slirp_output_fd);
		slirp_output_fd = -1;
	}

#ifdef HAVE_LIBVDEPLUG
	// Close vde_connection
	if (net_if_type == NET_IF_VDE) {
		pthread_mutex_lock(&vde_mutex);
		VDECONN *conn = vde_conn;
		vde_conn = NULL;
		fd = -1;
		vde_reconnect.connected();
		vde_restart_required = false;
		pthread_mutex_unlock(&vde_mutex);
		if (conn != NULL)
			vde_close_connection(conn);
		pthread_mutex_lock(&vde_mutex);
		fprintf(stderr, "VDE-NET state=stopped opens=%u closes=%u live=%u\n",
			vde_open_count, vde_close_count, vde_conn != NULL ? 1u : 0u);
		pthread_mutex_unlock(&vde_mutex);
	}
#endif
	net_if_type = -1;
#if STATISTICS
	// Show statistics
	printf("%ld messages put on write queue\n", num_wput);
	printf("%ld error acks\n", num_error_acks);
	printf("%ld packets transmitted (%ld raw, %ld normal)\n", num_tx_packets, num_tx_raw_packets, num_tx_normal_packets);
	printf("%ld tx packets dropped because buffer full\n", num_tx_buffer_full);
	printf("%ld packets received\n", num_rx_packets);
	printf("%ld packets passed upstream (%ld Fast Path, %ld normal)\n", num_rx_fastpath + num_unitdata_ind, num_rx_fastpath, num_unitdata_ind);
	printf("EtherIRQ called %ld times\n", num_ether_irq);
	printf("%ld rx packets dropped due to low memory\n", num_rx_no_mem);
	printf("%ld rx packets dropped because no stream found\n", num_rx_dropped);
	printf("%ld rx packets dropped because stream not ready\n", num_rx_stream_not_ready);
	printf("%ld rx packets dropped because no memory for unitdata_ind\n", num_rx_no_unitdata_mem);
#endif
}


#ifdef SHEEPSHAVER
/*
 *  #2670 B3: raw-frame bridge between a modelled NIC and slirp/VDE.
 *
 *  WHY: on the Mac OS 9.2.2 product path the guest's network card is the modelled
 *  Apple GMAC (dev_gmac, NS_NW_GMAC), driven by the ROM's own gmac lanLib. That
 *  NIC owns descriptor rings, not the HLE ENET driver's EtherIRQ/OT callbacks, so
 *  it needs whole Ethernet frames in and out. This mirrors what QEMU's net layer
 *  does between hw/net/sungem.c and net/slirp.c: TX frames go to the backend as
 *  they complete, RX frames are offered to the NIC and queued while it cannot
 *  receive (sungem_can_receive false -> queue, flushed later).
 *
 *  LOCKING CONTRACT (the failure this prevents is a host deadlock):
 *    EtherHostSendFrame runs under the GMAC MMIO region lock (guest TX kick), and
 *    the RX consumer TAKES that same lock from the slirp/VDE thread. So TX must
 *    never block on anything the RX thread holds or must drain: a blocking write
 *    to the slirp input pipe could wait on a full pipe while the slirp thread waits
 *    on the region lock in slirp_output. TX therefore copies into a bounded queue
 *    (fixed storage, no malloc: §2g) and drops when full; the slirp thread drains
 *    it with the queue mutex released before slirp_input(). Lock order is only
 *    GMAC region -> bridge_txq_lock / vde_mutex, never the reverse.
 *
 *  LIMITS (deliberate): only slirp and VDE are bridged; tap/sheep_net/etherhelper
 *  report "unsupported" and drop. Queues hold 64 frames each; a frame larger than
 *  1518 bytes is dropped and counted (slirp's MTU is 1500). Frames shorter than
 *  60 bytes are zero-padded on RX, as QEMU net/slirp.c (eth_pad_short_frame) does,
 *  because a real NIC never sees a runt from a real wire. The receipts below are
 *  observability only; nothing in them feeds back into frame handling.
 */
#include <atomic>
#include <poll.h>

enum {
	BRIDGE_FRAME_MAX = 1518,	// 1514 + VLAN tag slack; slirp never emits more than 1514
	BRIDGE_MIN_FRAME = 60,		// IEEE 802.3 minimum without FCS
	BRIDGE_QUEUE = 64,
	BRIDGE_LOG_CAP = 64,		// first frames per direction kept for the QEMU differential
	BRIDGE_LOG_HEAD = 48		// enough for Ethernet + SNAP + DDP or IPv4 + ports
};

struct BridgeFrame {
	uint16 len;
	uint8 data[BRIDGE_FRAME_MAX];
};

struct BridgeLogEntry {
	uint64 t_us;
	uint16 len;
	uint8 head[BRIDGE_LOG_HEAD];
};

static std::atomic<EtherFrameConsumer> bridge_consumer(NULL);
static void *bridge_consumer_opaque = NULL;

// TX queue: produced under the GMAC region lock, consumed by the slirp thread.
static pthread_mutex_t bridge_txq_lock = PTHREAD_MUTEX_INITIALIZER;
static BridgeFrame bridge_txq[BRIDGE_QUEUE];
static unsigned bridge_txq_head = 0, bridge_txq_count = 0;
static int bridge_wake_fds[2] = { -1, -1 };	// nonblocking; one byte per TX nudges select()

// RX queue: owned by the single host receive thread of the active backend
// (slirp thread for slirp, receive_func for VDE), so it needs no lock.
static BridgeFrame bridge_rxq[BRIDGE_QUEUE];
static unsigned bridge_rxq_head = 0, bridge_rxq_count = 0;

static std::atomic<uint64> br_tx_offered(0), br_tx_sent(0), br_tx_q_full(0),
	br_tx_oversize(0), br_tx_down(0), br_tx_send_err(0);
static std::atomic<uint64> br_rx_host(0), br_rx_delivered(0), br_rx_held(0),
	br_rx_q_full(0), br_rx_oversize(0), br_rx_padded(0);

// Frame-sequence receipts: each array has exactly one producer (TX: the region-lock
// holder; RX: the receive thread). The count is published with release order after
// the entry is written; the reporter reads it with acquire.
static BridgeLogEntry bridge_log_tx[BRIDGE_LOG_CAP], bridge_log_rx[BRIDGE_LOG_CAP];
static std::atomic<unsigned> bridge_log_tx_n(0), bridge_log_rx_n(0);
static unsigned bridge_log_tx_printed = 0, bridge_log_rx_printed = 0;
static std::atomic<uint64> bridge_log_t0(0);

static bool bridge_active(void)
{
	return bridge_consumer.load(std::memory_order_acquire) != NULL;
}

static void bridge_log(BridgeLogEntry *log, std::atomic<unsigned> &n,
                       const uint8 *frame, size_t len)
{
	const unsigned i = n.load(std::memory_order_relaxed);
	if (i >= BRIDGE_LOG_CAP)
		return;
	const uint64 now = GetTicks_usec();
	uint64 zero = 0;
	bridge_log_t0.compare_exchange_strong(zero, now);
	BridgeLogEntry &e = log[i];
	e.t_us = now;
	e.len = (uint16)len;
	memset(e.head, 0, sizeof(e.head));
	memcpy(e.head, frame, len < sizeof(e.head) ? len : sizeof(e.head));
	n.store(i + 1, std::memory_order_release);
}

static int bridge_wake_fd(void)
{
	return bridge_wake_fds[0];
}

void EtherAttachFrameConsumer(EtherFrameConsumer fn, void *opaque)
{
	if (bridge_wake_fds[0] < 0)
		create_wake_pipe(bridge_wake_fds);
	bridge_consumer_opaque = opaque;
	bridge_consumer.store(fn, std::memory_order_release);
}

static const char *bridge_backend(void)
{
	if (!net_open)
		return "off";
	switch (net_if_type) {
#ifdef HAVE_SLIRP
	case NET_IF_SLIRP: return "slirp";
#endif
#ifdef HAVE_LIBVDEPLUG
	case NET_IF_VDE: return "vde";
#endif
	default: return "unsupported";
	}
}

bool EtherHostSendFrame(const uint8 *frame, size_t len)
{
	br_tx_offered.fetch_add(1, std::memory_order_relaxed);
	bridge_log(bridge_log_tx, bridge_log_tx_n, frame, len);
	if (len > BRIDGE_FRAME_MAX || len < 14) {
		br_tx_oversize.fetch_add(1, std::memory_order_relaxed);
		return false;
	}
	if (!net_open) {
		br_tx_down.fetch_add(1, std::memory_order_relaxed);
		return false;
	}
#ifdef HAVE_SLIRP
	if (net_if_type == NET_IF_SLIRP) {
		pthread_mutex_lock(&bridge_txq_lock);
		const bool full = bridge_txq_count == BRIDGE_QUEUE;
		if (!full) {
			BridgeFrame &f = bridge_txq[(bridge_txq_head + bridge_txq_count) % BRIDGE_QUEUE];
			f.len = (uint16)len;
			memcpy(f.data, frame, len);
			bridge_txq_count++;
		}
		pthread_mutex_unlock(&bridge_txq_lock);
		if (full) {
			br_tx_q_full.fetch_add(1, std::memory_order_relaxed);
			return false;
		}
		// Nudge the slirp thread out of select(); a full wake pipe already guarantees it.
		const uint8 b = 1;
		ssize_t w = write(bridge_wake_fds[1], &b, 1);
		(void)w;
		return true;
	}
#endif
#ifdef HAVE_LIBVDEPLUG
	if (net_if_type == NET_IF_VDE) {
		// Same ownership rule as ether_do_write (#891): a send failure only asks the
		// receive thread to reconnect. vde_send on the datagram socket does not wait
		// on the GMAC lock, so holding the region lock here cannot form a cycle.
		pthread_mutex_lock(&vde_mutex);
		VDECONN *conn = vde_conn;
		const ssize_t sent = conn != NULL ? vde_send(conn, frame, len, 0) : -1;
		const int send_errno = conn != NULL ? errno : ENOTCONN;
		pthread_mutex_unlock(&vde_mutex);
		if (sent < 0) {
			br_tx_send_err.fetch_add(1, std::memory_order_relaxed);
			vde_request_reconnect("gmac-send", send_errno);
			return false;
		}
		br_tx_sent.fetch_add(1, std::memory_order_relaxed);
		return true;
	}
#endif
	br_tx_down.fetch_add(1, std::memory_order_relaxed);
	return false;
}

#ifdef HAVE_SLIRP
// Slirp thread only: move queued guest frames into slirp. The queue lock is never
// held across slirp_input, because slirp_input can call slirp_output -> consumer ->
// GMAC region lock, and the TX producer holds that lock while taking this one.
static void bridge_tx_drain_slirp(void)
{
	uint8 drain[64];
	while (read(bridge_wake_fds[0], drain, sizeof(drain)) > 0)
		;
	for (;;) {
		static uint8 buf[BRIDGE_FRAME_MAX];
		size_t len;
		pthread_mutex_lock(&bridge_txq_lock);
		if (bridge_txq_count == 0) {
			pthread_mutex_unlock(&bridge_txq_lock);
			break;
		}
		BridgeFrame &f = bridge_txq[bridge_txq_head];
		len = f.len;
		memcpy(buf, f.data, len);
		bridge_txq_head = (bridge_txq_head + 1) % BRIDGE_QUEUE;
		bridge_txq_count--;
		pthread_mutex_unlock(&bridge_txq_lock);
		slirp_input(buf, (int)len);
		br_tx_sent.fetch_add(1, std::memory_order_relaxed);
	}
}
#else
static void bridge_tx_drain_slirp(void) {}
#endif

// Receive thread only. Delivers queued frames in arrival order until the NIC asks
// to hold one (receiver disabled or ring full); the rest wait for the next pass.
static void bridge_rx_flush(void)
{
	EtherFrameConsumer fn = bridge_consumer.load(std::memory_order_acquire);
	while (fn != NULL && bridge_rxq_count != 0) {
		BridgeFrame &f = bridge_rxq[bridge_rxq_head];
		if (!fn(bridge_consumer_opaque, f.data, f.len)) {
			br_rx_held.fetch_add(1, std::memory_order_relaxed);
			return;
		}
		br_rx_delivered.fetch_add(1, std::memory_order_relaxed);
		bridge_rxq_head = (bridge_rxq_head + 1) % BRIDGE_QUEUE;
		bridge_rxq_count--;
	}
}

// Receive thread only: queue one host frame (padded to the 60-byte minimum), then flush.
static void bridge_rx_offer(const uint8 *frame, size_t len)
{
	br_rx_host.fetch_add(1, std::memory_order_relaxed);
	bridge_log(bridge_log_rx, bridge_log_rx_n, frame, len);
	if (len > BRIDGE_FRAME_MAX || len < 14) {
		br_rx_oversize.fetch_add(1, std::memory_order_relaxed);
		return;
	}
	if (bridge_rxq_count == BRIDGE_QUEUE) {
		// Bounded like QEMU's per-NIC queue: newest frame lost, counted.
		br_rx_q_full.fetch_add(1, std::memory_order_relaxed);
	} else {
		BridgeFrame &f = bridge_rxq[(bridge_rxq_head + bridge_rxq_count) % BRIDGE_QUEUE];
		memcpy(f.data, frame, len);
		if (len < BRIDGE_MIN_FRAME) {
			memset(f.data + len, 0, BRIDGE_MIN_FRAME - len);
			len = BRIDGE_MIN_FRAME;
			br_rx_padded.fetch_add(1, std::memory_order_relaxed);
		}
		f.len = (uint16)len;
		bridge_rxq_count++;
	}
	bridge_rx_flush();
}

#ifdef HAVE_LIBVDEPLUG
// receive_func's VDE step while bridged: bounded wait, receive at most one frame,
// and retry held frames at least every 20 ms (the existing VDE poll cadence).
static void bridge_vde_receive_step(void)
{
	struct pollfd pf = { fd, POLLIN, 0 };
	const int res = poll(&pf, 1, 20);
	if (res < 0) {
		if (errno != EINTR)
			vde_request_reconnect("gmac-wait", errno);
		return;
	}
	if (res > 0 && (pf.revents & (POLLERR | POLLHUP | POLLNVAL))) {
		vde_request_reconnect("gmac-poll", 0);
		return;
	}
	if (res > 0) {
		static uint8 buf[BRIDGE_FRAME_MAX];
		pthread_mutex_lock(&vde_mutex);
		VDECONN *conn = vde_conn;
		const ssize_t length = conn != NULL ? vde_recv(conn, buf, sizeof(buf), 0) : -1;
		const int recv_errno = conn != NULL ? errno : ENOTCONN;
		pthread_mutex_unlock(&vde_mutex);
		if (length == 0 || (length < 0 && recv_errno != EAGAIN && recv_errno != EWOULDBLOCK))
			vde_request_reconnect("gmac-receive", recv_errno);
		else if (length > 0)
			bridge_rx_offer(buf, (size_t)length);
	}
	bridge_rx_flush();
}
#endif

// Same classification as the differential's pcap summariser (tools side), so the
// QEMU sungem frame sequence and ours compare line by line.
static void bridge_classify(const BridgeLogEntry &e, char *out, size_t cap)
{
	const uint8 *f = e.head;
	const unsigned n = e.len < BRIDGE_LOG_HEAD ? e.len : BRIDGE_LOG_HEAD;
	if (n < 14) { snprintf(out, cap, "runt"); return; }
	const unsigned et = (f[12] << 8) | f[13];
	if (et < 0x600) {
		if (n >= 22 && f[14] == 0xAA && f[15] == 0xAA && f[16] == 0x03) {
			const unsigned st = (f[20] << 8) | f[21];
			if (st == 0x80F3) snprintf(out, cap, "aarp");
			else if (st == 0x809B && n >= 35) snprintf(out, cap, "ddp type=%u", f[34]);
			else snprintf(out, cap, "snap-%04x", st);
		} else
			snprintf(out, cap, "llc-%02x%02x", f[14], f[15]);
		return;
	}
	if (et == 0x0806 && n >= 22) { snprintf(out, cap, "arp op=%u", (f[20] << 8) | f[21]); return; }
	if (et == 0x0800 && n >= 34) {
		const unsigned ihl = (f[14] & 0xF) * 4, proto = f[23];
		if ((proto == 6 || proto == 17) && n >= 14 + ihl + 4)
			snprintf(out, cap, "ip %s %u>%u", proto == 17 ? "udp" : "tcp",
			         (f[14 + ihl] << 8) | f[15 + ihl], (f[16 + ihl] << 8) | f[17 + ihl]);
		else
			snprintf(out, cap, "ip proto=%u", proto);
		return;
	}
	snprintf(out, cap, "et-%04x", et);
}

static void bridge_print_log(const char *dir, const BridgeLogEntry *log,
                             std::atomic<unsigned> &n, unsigned &printed)
{
	const unsigned avail = n.load(std::memory_order_acquire);
	const uint64 t0 = bridge_log_t0.load(std::memory_order_relaxed);
	for (; printed < avail; ++printed) {
		const BridgeLogEntry &e = log[printed];
		char cls[48];
		bridge_classify(e, cls, sizeof(cls));
		const uint8 *d = e.head;
		const char *dst = (d[0] & d[1] & d[2] & d[3] & d[4] & d[5]) == 0xFF ? "bcast"
		                : (d[0] & 1) ? "mcast" : "ucast";
		fprintf(stderr, "[GMAC-FRAME] %s n=%u t=%.3f len=%u dst=%s %s%s\n", dir, printed + 1,
		        (e.t_us - t0) / 1e6, (unsigned)e.len, dst, cls,
		        printed + 1 == BRIDGE_LOG_CAP ? " [cap reached]" : "");
	}
}

void EtherBridgeReport(void)
{
	fprintf(stderr, "[GMAC-NET] backend=%s attached=%d tx={offered=%llu sent=%llu q-full=%llu "
	        "bad-size=%llu down=%llu send-err=%llu} rx={host=%llu delivered=%llu held=%llu "
	        "q-full=%llu bad-size=%llu padded=%llu}\n",
	        bridge_backend(), bridge_active() ? 1 : 0,
	        (unsigned long long)br_tx_offered.load(), (unsigned long long)br_tx_sent.load(),
	        (unsigned long long)br_tx_q_full.load(), (unsigned long long)br_tx_oversize.load(),
	        (unsigned long long)br_tx_down.load(), (unsigned long long)br_tx_send_err.load(),
	        (unsigned long long)br_rx_host.load(), (unsigned long long)br_rx_delivered.load(),
	        (unsigned long long)br_rx_held.load(), (unsigned long long)br_rx_q_full.load(),
	        (unsigned long long)br_rx_oversize.load(), (unsigned long long)br_rx_padded.load());
	bridge_print_log("tx", bridge_log_tx, bridge_log_tx_n, bridge_log_tx_printed);
	bridge_print_log("rx", bridge_log_rx, bridge_log_rx_n, bridge_log_rx_printed);
}
#endif // SHEEPSHAVER


/*
 *  Glue around low-level implementation
 */

#ifdef SHEEPSHAVER
#include "vm_guest_buffer.h"
#include "openfirmware_ci.h"

// Record the UDP ports and BOOTP transaction only on the two DHCP paths.
// Use byte loads because the IP header follows an unaligned Ethernet header.
static void trace_trial_bootp(const char *direction, const uint8 *frame, int len)
{
	if (len < 50 || frame[12] != 8 || frame[13] != 0 || frame[14] != 0x45 || frame[23] != 17)
		return;
	const unsigned src = (frame[34] << 8) | frame[35], dst = (frame[36] << 8) | frame[37];
	if (!((src == 68 && dst == 67) || (src == 67 && dst == 68)))
		return;
	fprintf(stderr, "[ETHER-NDRV] %s udp=%u>%u xid=%02x%02x%02x%02x len=%d\n",
	        direction, src, dst, frame[46], frame[47], frame[48], frame[49], len);
}

// Error codes
enum {
	eMultiErr		= -91,
	eLenErr			= -92,
	lapProtErr		= -94,
	excessCollsns	= -95
};

// SheepSSL (#3725): decide once per EtherInit whether the HTTPS bridge runs,
// and print the boot.log witness. A build without --with-sheepssl does
// nothing here at all, so its behaviour and its boot.log are exactly as
// before SheepSSL; the product default lives inside ENABLE_SHEEPSSL only.
static void sheepssl_ether_start(void)
{
#ifdef ENABLE_SHEEPSSL
	const char *backend = net_open ? EtherBackendName() : "off";
	const sheepssl::SwitchDecision d = sheepssl::decide_switch(
		true, PrefsFindString("sheepssl"), getenv("NS_SHEEPSSL"),
		SHEEPSSL_PRODUCT_DEFAULT_ON != 0, net_open, backend);
	// #47: the HTML simplifier's per-Mac pref, its env override and the
	// product default, resolved like the bridge switch above.
	const sheepssl::SimplifyDecision simplify = sheepssl::decide_html_simplify(
		PrefsFindString("sheepssl_simplify"), getenv("NS_SHEEPSSL_SIMPLIFY"),
		SHEEPSSL_SIMPLIFY_PRODUCT_DEFAULT_ON != 0);
	std::string dir;
	if (d.on) {
		const struct passwd *pw = getpwuid(getuid());
		dir = sheepssl::state_dir_for(getenv("NS_SHEEPSSL_DIR"), pw ? pw->pw_dir : NULL);
	}
	sheepssl::runtime_start(d, simplify, backend, dir);
#endif
}

static void printer_ether_start(void)
{
#ifdef SHEEPSHAVER
	const char *backend = net_open ? EtherBackendName() : "off";
	const struct passwd *pw = getpwuid(getuid());
	printer::runtime_start_from_prefs(
		PrefsFindString("printer"), getenv("NS_PRINTER"),
		PrefsFindString("printer_dir"), getenv("NS_PRINTER_DIR"),
		pw ? pw->pw_dir : NULL, net_open, backend);
#endif
}

// Initialize ethernet
void EtherInit(void)
{
	net_open = false;

	// Do nothing if the user disabled the network
	if (PrefsFindBool("nonet")) {
		sheepssl_ether_start();
		printer_ether_start();
		return;
	}

	net_open = ether_init();
	sheepssl_ether_start();
	printer_ether_start();
}

// Exit ethernet
void EtherExit(void)
{
	// Skip teardown if initialization never opened a backend (nonet or failed ether_init),
	// and clear net_open so repeated EtherExit() calls remain idempotent
	// (provenance: Alexei Svitkine, asvitkine/macemu 0ee8105d81 / `asvitkine/macemu#11`, Tier 3 GPL-2.0-or-later).
	if (!net_open)
		return;
	ether_exit();
	net_open = false;
}

void EtherResetHostTransport(void)
{
#if defined(SHEEPSHAVER) && defined(ENABLE_SHEEPSSL)
	// Same-PID guest Restart: no bridged connection, DNS-learned name or SSL
	// session may cross into the next Mac generation (#3725).
	if (net_if_type == NET_IF_SLIRP)
		sheepssl::runtime_restart();
#endif
#ifdef SHEEPSHAVER
	if (net_if_type == NET_IF_SLIRP)
		printer::runtime_restart();
#endif
#ifdef HAVE_LIBVDEPLUG
	if (net_if_type == NET_IF_VDE && thread_active) {
		// This is an emulator generation boundary, not the ROM's routine OP_RESET.
		// Stop the sole receive/reconnect owner before retiring its handle so an
		// outage callback cannot attach stale transport state to the next Mac.
		pthread_mutex_lock(&vde_mutex);
		vde_stopping = true;
		pthread_mutex_unlock(&vde_mutex);
		stop_thread();

		pthread_mutex_lock(&vde_mutex);
		VDECONN *conn = vde_conn;
		vde_conn = NULL;
		fd = -1;
		vde_reconnect.connected();
		pthread_mutex_unlock(&vde_mutex);
		vde_close_connection(conn);

		pthread_mutex_lock(&vde_mutex);
		vde_stopping = false;
		vde_restart_required = false;
		if (vde_can_reconnect())
			vde_reconnect.restart_now(GetTicks_usec());
		pthread_mutex_unlock(&vde_mutex);
		if (vde_can_reconnect() && !start_thread())
			fprintf(stderr, "VDE-NET state=failed reason=reset-thread-start\n");
		else if (!vde_can_reconnect())
			fprintf(stderr, "VDE-NET state=failed reason=url-reset-restart-required\n");
	}
#endif
}

const char *EtherBackendName(void)
{
	if (PrefsFindBool("nonet") || PrefsFindString("ether") == NULL)
		return "off";
	switch (net_if_type) {
#ifdef HAVE_LIBVDEPLUG
	case NET_IF_VDE:
		return "vde";
#endif
#ifdef HAVE_SLIRP
	case NET_IF_SLIRP:
		return "slirp";
#endif
	default:
		return "host";
	}
}

bool EtherVdeReconnectProbe(uint32 timeout_ms)
{
#ifdef HAVE_LIBVDEPLUG
	if (net_if_type != NET_IF_VDE)
		return false;

	// 0x88b5 is the IEEE local experimental EtherType. This frame exists only
	// before guest execution and proves the real libvdeplug send/reconnect path;
	// it must never be described as guest-authored traffic.
	uint8 frame[60] = {0};
	memset(frame, 0xff, 6);
	memcpy(frame + 6, ether_addr, 6);
	frame[12] = 0x88;
	frame[13] = 0xb5;
	memcpy(frame + 14, "NewSheep VDE reconnect probe", 28);

	pthread_mutex_lock(&vde_mutex);
	const unsigned initial_generation = vde_generation;
	VDECONN *conn = vde_conn;
	ssize_t sent = conn != NULL ? vde_send(conn, frame, sizeof(frame), 0) : -1;
	int send_errno = conn != NULL ? errno : ENOTCONN;
	pthread_mutex_unlock(&vde_mutex);
	if (sent < 0) {
		vde_request_reconnect("probe", send_errno);
		return false;
	}
	fprintf(stderr, "VDE-PROBE phase=armed generation=%u\n", initial_generation);

	const uint64 deadline = GetTicks_usec() + (uint64)timeout_ms * 1000;
	unsigned reported_generation = initial_generation;
	bool two_flaps_recovered = false;
	while (GetTicks_usec() < deadline) {
		Delay_usec(50000);
		pthread_mutex_lock(&vde_mutex);
		const unsigned generation = vde_generation;
		conn = vde_conn;
		sent = conn != NULL ? vde_send(conn, frame, sizeof(frame), 0) : -1;
		send_errno = conn != NULL ? errno : ENOTCONN;
		pthread_mutex_unlock(&vde_mutex);
		if (sent < 0) {
			vde_request_reconnect("probe", send_errno);
			continue;
		}
		if (generation > reported_generation) {
			fprintf(stderr, "VDE-PROBE phase=reconnected generation=%u\n", generation);
			reported_generation = generation;
		}
		if (generation >= initial_generation + 2) {
			fprintf(stderr, "VDE-PROBE phase=recovered generation=%u\n", generation);
			two_flaps_recovered = true;
			break;
		}
	}
	if (!two_flaps_recovered) {
		fprintf(stderr, "VDE-PROBE phase=timeout generation=%u FAIL\n", initial_generation);
		return false;
	}

	// Exercise the actual guest-reset hook after recovery. It must retire the
	// generation-3 handle and start exactly one new receive owner; merely testing
	// process exit would miss a stale reconnect crossing the reset boundary.
	EtherResetHostTransport();
	const uint64 reset_deadline = GetTicks_usec() + UINT64_C(5000000);
	while (GetTicks_usec() < reset_deadline) {
		Delay_usec(20000);
		pthread_mutex_lock(&vde_mutex);
		const unsigned generation = vde_generation;
		conn = vde_conn;
		sent = conn != NULL ? vde_send(conn, frame, sizeof(frame), 0) : -1;
		send_errno = conn != NULL ? errno : ENOTCONN;
		pthread_mutex_unlock(&vde_mutex);
		if (sent < 0) {
			vde_request_reconnect("probe-reset", send_errno);
			continue;
		}
		if (generation >= initial_generation + 3) {
			fprintf(stderr, "VDE-PROBE phase=reset generation=%u PASS\n", generation);
			return true;
		}
	}
	fprintf(stderr, "VDE-PROBE phase=reset-timeout FAIL\n");
#else
	(void)timeout_ms;
#endif
	return false;
}

static uint8 *ether_guest_span(uint32 addr, uint32 len, int access)
{
	if (len == 0 || (uint64)addr + (uint64)len > UINT64_C(0x100000000))
		return NULL;
#ifdef SHEEPSHAVER
	if (ns_m18_hle_guest_buffer_xlate_on())
		return vm_guest_buffer_host_access_ex(addr, len, access, NULL, NULL, NULL);
	if ((uint64)addr < (uint64)RAMBase ||
	    (uint64)addr + (uint64)len > (uint64)RAMBase + (uint64)RAMSize)
		return NULL;
#else
	(void)access;
	if ((uint64)addr + (uint64)len > (uint64)RAMSize)
		return NULL;
#endif
	return Mac2HostAddr(addr);
}

// Get ethernet hardware address
void AO_get_ethernet_address(uint32 arg)
{
	uint8 *addr = ether_guest_span(arg, 6, VMGB_ACCESS_WRITE);
	if (!addr)
		return;
	if (net_open)
		OTCopy48BitAddress(ether_addr, addr);
	else {
		addr[0] = 0x12;
		addr[1] = 0x34;
		addr[2] = 0x56;
		addr[3] = 0x78;
		addr[4] = 0x9a;
		addr[5] = 0xbc;
	}
	D(bug("AO_get_ethernet_address: got address %02x%02x%02x%02x%02x%02x\n", addr[0], addr[1], addr[2], addr[3], addr[4], addr[5]));
}

// Add multicast address
void AO_enable_multicast(uint32 addr)
{
	if (net_open) {
		uint8 *mac = ether_guest_span(addr, 6, VMGB_ACCESS_READ);
		if (mac)
			ether_do_add_multicast(mac);
	}
}

// Disable multicast address
void AO_disable_multicast(uint32 addr)
{
	if (net_open) {
		uint8 *mac = ether_guest_span(addr, 6, VMGB_ACCESS_READ);
		if (mac)
			ether_do_del_multicast(mac);
	}
}

// Transmit one packet
void AO_transmit_packet(uint32 mp)
{
	if (net_open) {
		switch (ether_do_write(mp)) {
		case noErr:
			num_tx_packets++;
			break;
		case excessCollsns:
			num_tx_buffer_full++;
			break;
		}
	}
}

// Copy packet data from message block to linear buffer
static inline int ether_arg_to_buffer(uint32 mp, uint8 *p)
{
	return ether_msgb_to_buffer(mp, p);
}

// Ethernet interrupt
void EtherIRQ(void)
{
	D(bug("EtherIRQ\n"));
	num_ether_irq++;
	const bool trace_first = EtherGuestImportsEnabled() && num_ether_irq == 1;
	if (trace_first)
		fprintf(stderr, "[ETHER-NDRV] first EtherIRQ entered\n");

	OTEnterInterrupt();
	ether_do_interrupt();
	OTLeaveInterrupt();
	if (trace_first)
		fprintf(stderr, "[ETHER-NDRV] first EtherIRQ OT bracket returned\n");

	// Acknowledge interrupt to reception thread
	D(bug(" EtherIRQ done\n"));
	sem_post(&int_ack);
}
#else
// Add multicast address
int16 ether_add_multicast(uint32 pb)
{
	return ether_do_add_multicast(Mac2HostAddr(pb + eMultiAddr));
}

// Disable multicast address
int16 ether_del_multicast(uint32 pb)
{
	return ether_do_del_multicast(Mac2HostAddr(pb + eMultiAddr));
}

// Transmit one packet
int16 ether_write(uint32 wds)
{
	return ether_do_write(wds);
}

// Copy packet data from WDS to linear buffer
static inline int ether_arg_to_buffer(uint32 wds, uint8 *p)
{
	return ether_wds_to_buffer(wds, p);
}

// Dispatch packet to protocol handler
static bool ether_dispatch_packet(uint32 p, uint32 length)
{
	// Get packet type
	uint16 type = ReadMacInt16(p + 12);

	// Look for protocol
	uint16 search_type = (type <= 1500 ? 0 : type);
	if (net_protocols.find(search_type) == net_protocols.end())
		return false;
	uint32 handler = net_protocols[search_type];

	// No default handler
	if (handler == 0)
		return false;

	// Copy header to RHA
	Mac2Mac_memcpy(ether_data + ed_RHA, p, 14);
	D(bug(" header %08x%04x %08x%04x %04x\n", ReadMacInt32(ether_data + ed_RHA), ReadMacInt16(ether_data + ed_RHA + 4), ReadMacInt32(ether_data + ed_RHA + 6), ReadMacInt16(ether_data + ed_RHA + 10), ReadMacInt16(ether_data + ed_RHA + 12)));

	// Call protocol handler
	M68kRegisters r = {};
	r.d[0] = type;									// Packet type
	r.d[1] = length - 14;							// Remaining packet length (without header, for ReadPacket)
	r.a[0] = p + 14;								// Pointer to packet (Mac address, for ReadPacket)
	r.a[3] = ether_data + ed_RHA + 14;				// Pointer behind header in RHA
	r.a[4] = ether_data + ed_ReadPacket;			// Pointer to ReadPacket/ReadRest routines
	D(bug(" calling protocol handler %08x, type %08x, length %08x, data %08x, rha %08x, read_packet %08x\n", handler, r.d[0], r.d[1], r.a[0], r.a[3], r.a[4]));
	Execute68k(handler, &r);
	return true;
}

// Ethernet interrupt
void EtherInterrupt(void)
{
	D(bug("EtherIRQ\n"));
	ether_do_interrupt();

	// Acknowledge interrupt to reception thread
	D(bug(" EtherIRQ done\n"));
	sem_post(&int_ack);
}
#endif


/*
 *  Reset
 */

void ether_reset(void)
{
	net_protocols.clear();
}


/*
 *  Add multicast address
 */

static int16 ether_do_add_multicast(uint8 *addr)
{
	switch (net_if_type) {
	case NET_IF_ETHERTAP:
	case NET_IF_SHEEPNET:
		if (ioctl(fd, SIOCADDMULTI, addr) < 0) {
			D(bug("WARNING: Couldn't enable multicast address\n"));
			if (net_if_type == NET_IF_ETHERTAP) {
				return noErr;
			} else {
				return eMultiErr;
			}
		}
		return noErr;
	default:
		return noErr;
	}
}


/*
 *  Delete multicast address
 */

static int16 ether_do_del_multicast(uint8 *addr)
{
	switch (net_if_type) {
	case NET_IF_ETHERTAP:
	case NET_IF_SHEEPNET:
		if (ioctl(fd, SIOCDELMULTI, addr) < 0) {
			D(bug("WARNING: Couldn't disable multicast address\n"));
			return eMultiErr;
		}
		return noErr;
	default:
		return noErr;
	}
}


/*
 *  Attach protocol handler
 */

int16 ether_attach_ph(uint16 type, uint32 handler)
{
	if (net_protocols.find(type) != net_protocols.end())
		return lapProtErr;
	net_protocols[type] = handler;
	return noErr;
}


/*
 *  Detach protocol handler
 */

int16 ether_detach_ph(uint16 type)
{
	if (net_protocols.erase(type) == 0)
		return lapProtErr;
	return noErr;
}


/*
 *  Transmit raw ethernet packet
 */

static int16 ether_do_write(uint32 arg)
{
	// Copy packet to buffer
	uint8 packet[1516], *p = packet;
	int len = 0;
#if defined(__linux__)
	if (net_if_type == NET_IF_ETHERTAP) {
		*p++ = 0;	// Linux ethertap discards the first 2 bytes
		*p++ = 0;
		len += 2;
	}
#endif
#ifdef SHEEPSHAVER
	if (EtherGuestImportsEnabled()) {
		// The full guest owns the mblk chain. Bound both the host copy and the
		// walk, and resolve each guest range before using its contents.
		uint32 mp = arg;
		for (unsigned blocks = 0; mp && blocks < 64; ++blocks) {
			const uint8 *block = vm_guest_buffer_host(mp, 20);
			if (!block)
				return eLenErr;
			uint32 fields[3];
			memcpy(fields, block + 8, sizeof(fields));
			mp = ntohl(fields[0]);
			const uint32 start = ntohl(fields[1]), end = ntohl(fields[2]);
			if (end < start || end - start > sizeof(packet) - len)
				return eLenErr;
			if (end > start) {
				const uint8 *bytes = vm_guest_buffer_host(start, end - start);
				if (!bytes)
					return eLenErr;
				memcpy(packet + len, bytes, end - start);
				len += end - start;
			}
		}
		if (mp || len < 14)
			return eLenErr;
		static unsigned tx_seen;
		if (++tx_seen <= 8) {
			trace_trial_bootp("guest-tx", packet, len);
			fprintf(stderr, "[ETHER-NDRV] backend-tx n=%u bytes=%d type=%02x%02x\n",
			        tx_seen, len, packet[12], packet[13]);
		}
	} else
#endif
	{
		// Legacy (host-side DLPI) path: same refusal as the guest-imports
		// branch above when the guest chain does not fit a frame.  The
		// copy is bounded to 1514 bytes, which fits packet[] after `len`.
		const int copied = ether_arg_to_buffer(arg, p);
		if (copied < 0)
			return eLenErr;
		len += copied;
	}

#if MONITOR
	bug("Sending Ethernet packet:\n");
	for (int i=0; i<len; i++) {
		bug("%02x ", packet[i]);
	}
	bug("\n");
#endif

	// Transmit packet
#ifdef HAVE_SLIRP
	if (net_if_type == NET_IF_SLIRP) {
		const int slirp_input_fd = slirp_input_fds[1];
		if (write(slirp_input_fd, &len, sizeof(len)) == (ssize_t)sizeof(len))
			(void)write(slirp_input_fd, packet, len);
		return noErr;
	} else
#endif
#ifdef HAVE_LIBVDEPLUG
	if (net_if_type == NET_IF_VDE) {
		// Backported from kanjitalk755/macemu 06d8bc02: send the actual frame length (was
		// sizeof(packet), which appended trailing garbage) and fail cleanly instead of
		// looping forever on error. #891 additionally leaves reconnect ownership with
		// the receive thread; a guest transmit can classify failure but never close a
		// handle that the poll/receive path may still be using.
		pthread_mutex_lock(&vde_mutex);
		VDECONN *conn = vde_conn;
		const ssize_t sent = conn != NULL ? vde_send(conn, packet, len, 0) : -1;
		const int send_errno = conn != NULL ? errno : ENOTCONN;
		pthread_mutex_unlock(&vde_mutex);
		if (sent < 0) {
			vde_request_reconnect("send", send_errno);
			return excessCollsns;
		}

		return noErr;
	} else
#endif
#ifdef ENABLE_MACOSX_ETHERHELPER
	if (net_if_type == NET_IF_ETHERHELPER) {
		unsigned short pkt_len;

		pkt_len = len;
		if (write(fd, &pkt_len, 2) < 2) {
			return excessCollsns;
		}

		if (write(fd, packet, len) < len) {
			return excessCollsns;
		}
		return noErr;
	} else
#endif
	if (write(fd, packet, len) < 0) {
		D(bug("WARNING: Couldn't transmit packet\n"));
		return excessCollsns;
	} else
		return noErr;
}


/*
 *  Start UDP packet reception thread
 */

bool ether_start_udp_thread(int socket_fd)
{
	fd = socket_fd;
	udp_tunnel = true;
	return start_thread();
}


/*
 *  Stop UDP packet reception thread
 */

void ether_stop_udp_thread(void)
{
	stop_thread();
	fd = -1;
}


/*
 *  SLIRP output buffer glue
 */

#ifdef HAVE_SLIRP
int slirp_can_output(void)
{
	return 1;
}

void slirp_output(const uint8 *packet, int len)
{
#ifdef SHEEPSHAVER
	// #2670 B3: a bridged NIC takes slirp's frames directly on this (the slirp)
	// thread; the byte pipe below has no frame boundaries a ring could rely on.
	if (bridge_active()) {
		if (len > 0)
			bridge_rx_offer(packet, (size_t)len);
		return;
	}
#endif
	const ssize_t written = write(slirp_output_fd, packet, len);
#ifdef SHEEPSHAVER
	static unsigned replies;
	if (EtherGuestImportsEnabled() && written == len && ++replies <= 8)
		trace_trial_bootp("slirp-pipe-write", packet, len);
#else
	(void)written;
#endif
}

void *slirp_receive_func(void *arg)
{
	(void)arg;
	const int slirp_input_fd = slirp_input_fds[0];
	if (slirp_input_fd < 0 || slirp_input_fd >= FD_SETSIZE)
		return NULL;

	while (!slirp_thread_stop.load(std::memory_order_acquire)) {
#ifdef SHEEPSHAVER
		// #2670 B3: guest TX queued by EtherHostSendFrame, then RX frames the NIC
		// asked to hold. Both run here so slirp stays single-threaded.
		const bool bridged = bridge_active();
		if (bridged) {
			bridge_tx_drain_slirp();
			bridge_rx_flush();
		}
#endif
		// Wait for packets to arrive
		fd_set rfds, wfds, xfds;
		int nfds;
		struct timeval tv;

		// ... in the input queue
		FD_ZERO(&rfds);
		FD_SET(slirp_input_fd, &rfds);
		tv.tv_sec = 0;
		tv.tv_usec = 0;
		if (select(slirp_input_fd + 1, &rfds, NULL, NULL, &tv) > 0) {
			int len = 0;
			uint8 packet[1516];
			if (read(slirp_input_fd, &len, sizeof(len)) == (ssize_t)sizeof(len) &&
			    len > 0 && len <= (int)sizeof(packet) &&
			    read(slirp_input_fd, packet, len) == len)
				slirp_input(packet, len);
		}
		if (slirp_thread_stop.load(std::memory_order_acquire))
			break;

		// ... in the output queue
		nfds = -1;
		FD_ZERO(&rfds);
		FD_ZERO(&wfds);
		FD_ZERO(&xfds);
		int timeout = slirp_select_fill(&nfds, &rfds, &wfds, &xfds);
#if ! USE_SLIRP_TIMEOUT
		timeout = 10000;
#endif
#ifdef SHEEPSHAVER
		if (bridged) {
			// Wake on guest TX; and cap the wait at 10 ms so frames the NIC held
			// (ring full / receiver off) are retried promptly once it can take them.
			const int wake = bridge_wake_fd();
			if (wake >= 0 && wake < FD_SETSIZE) {
				FD_SET(wake, &rfds);
				if (wake > nfds)
					nfds = wake;
			}
			if (timeout < 0 || timeout > 10000)
				timeout = 10000;
		}
#endif
		if (slirp_wake_fds[0] >= 0) {
			FD_SET(slirp_wake_fds[0], &rfds);
			if (slirp_wake_fds[0] > nfds)
				nfds = slirp_wake_fds[0];
		}
		tv.tv_sec = 0;
		tv.tv_usec = timeout;
		if (select(nfds + 1, &rfds, &wfds, &xfds, &tv) >= 0) {
			if (slirp_wake_fds[0] >= 0 && FD_ISSET(slirp_wake_fds[0], &rfds))
				drain_wake_pipe(slirp_wake_fds[0]);
			if (slirp_thread_stop.load(std::memory_order_acquire))
				break;
			slirp_select_poll(&rfds, &wfds, &xfds);
		}
	}
	return NULL;
}
#else
int slirp_can_output(void)
{
	return 0;
}

void slirp_output(const uint8 *packet, int len)
{
}
#endif


/*
 *  Packet reception thread
 */

static void *receive_func(void *arg)
{
	(void)arg;
	while (!ether_thread_stop.load(std::memory_order_acquire)) {

#ifdef HAVE_LIBVDEPLUG
		if (net_if_type == NET_IF_VDE && !vde_connection_ready()) {
			// Twenty milliseconds matches the existing receive cadence while the
			// policy owns the much slower 250 ms..5 s retry rate; wake pipe exits immediately.
			wait_ether_wake_ms(20);
			continue;
		}
#endif
#if defined(SHEEPSHAVER) && defined(HAVE_LIBVDEPLUG)
		// #2670 B3: a bridged NIC owns VDE frames; the HLE EtherIRQ path is not used.
		if (net_if_type == NET_IF_VDE && bridge_active()) {
			bridge_vde_receive_step();
			continue;
		}
#endif

		// Wait for packets to arrive
#if USE_POLL
		struct pollfd pfs[2] = {
			{fd, POLLIN, 0},
			{ether_wake_fds[0], POLLIN, 0},
		};
		nfds_t npfds = (ether_wake_fds[0] >= 0) ? 2 : 1;
		// VDE uses a finite wait so a send-side failure can hand ownership to
		// this thread even when the old data fd never reports a hangup.
		int res = poll(pfs, npfds, net_if_type == NET_IF_VDE ? 20 : -1);
		if (npfds == 2 && res > 0 && (pfs[1].revents & POLLIN))
			drain_wake_pipe(ether_wake_fds[0]);
		if (ether_thread_stop.load(std::memory_order_acquire))
			break;
		if (res == 0 || (res == -1 && errno == EINTR))
			continue;
		if (res > 0 && !(pfs[0].revents & (POLLIN | POLLERR | POLLHUP | POLLNVAL)))
			continue;
#ifdef HAVE_LIBVDEPLUG
		if (net_if_type == NET_IF_VDE && res > 0 &&
		    (pfs[0].revents & (POLLERR | POLLHUP | POLLNVAL))) {
			vde_request_reconnect("poll", 0);
			continue;
		}
#endif
#else
		fd_set rfds;
		FD_ZERO(&rfds);
		int max_fd = -1;
		if (fd >= 0) {
			FD_SET(fd, &rfds);
			max_fd = fd;
		}
		if (ether_wake_fds[0] >= 0) {
			FD_SET(ether_wake_fds[0], &rfds);
			if (ether_wake_fds[0] > max_fd)
				max_fd = ether_wake_fds[0];
		}
		struct timeval tv = { 0, 20000 };
		int res = (max_fd >= 0) ? select(max_fd + 1, &rfds, NULL, NULL, &tv) : 0;
		if (ether_wake_fds[0] >= 0 && res > 0 && FD_ISSET(ether_wake_fds[0], &rfds))
			drain_wake_pipe(ether_wake_fds[0]);
		if (ether_thread_stop.load(std::memory_order_acquire))
			break;
		if (res == 0 || (res == -1 && errno == EINTR))
			continue;
		if (res > 0 && (fd < 0 || !FD_ISSET(fd, &rfds)))
			continue;
#endif
		if (res <= 0) {
#ifdef HAVE_LIBVDEPLUG
			if (net_if_type == NET_IF_VDE) {
				if (errno == EINTR)
					continue;
				vde_request_reconnect("wait", errno);
				continue;
			}
#endif
			break;
		}

#ifdef ENABLE_MACOSX_ETHERHELPER
		if (net_if_type == NET_IF_ETHERHELPER) {
			if (read_packet() < 1) {
				break;
			}
		}
#endif
		if (ether_driver_opened) {
			// Trigger Ethernet interrupt
			D(bug(" packet received, triggering Ethernet interrupt\n"));
			#ifdef SHEEPSHAVER
			static unsigned offers;
			const bool trace_offer = EtherGuestImportsEnabled() && ++offers <= 8;
			if (trace_offer)
				fprintf(stderr, "[ETHER-NDRV] backend-readable offer=%u\n", offers);
#endif
			SetInterruptFlag(INTFLAG_ETHER);
			TriggerInterrupt();

			// Wait for interrupt acknowledge by EtherInterrupt() or stop wakeup.
			int ack = -1;
			while ((ack = sem_wait(&int_ack)) < 0 && errno == EINTR) {
				if (ether_thread_stop.load(std::memory_order_acquire))
					break;
			}
			if (ether_thread_stop.load(std::memory_order_acquire))
				break;
#ifdef SHEEPSHAVER
			if (trace_offer && ack == 0)
				fprintf(stderr, "[ETHER-NDRV] receive-thread acknowledged offer=%u\n", offers);
#else
			(void)ack;
#endif
		} else
			wait_ether_wake_ms(20);
	}
	return NULL;
}


/*
 *  Ethernet interrupt - activate deferred tasks to call IODone or protocol handlers
 */

void ether_do_interrupt(void)
{
	// Call protocol handler for received packets
	EthernetPacket ether_packet;
	uint32 packet = ether_packet.addr();
	ssize_t length;
	for (;;) {

#ifndef SHEEPSHAVER
		if (udp_tunnel) {

			// Read packet from socket
			struct sockaddr_in from;
			socklen_t from_len = sizeof(from);
			length = recvfrom(fd, Mac2HostAddr(packet), 1514, 0, (struct sockaddr *)&from, &from_len);
			if (length < 14)
				break;
			ether_udp_read(packet, length, &from);

		} else
#endif
#ifdef ENABLE_MACOSX_ETHERHELPER
		if (net_if_type == NET_IF_ETHERHELPER) {
			unsigned short *pkt_len;
			uint32 p = packet;

			pkt_len = (unsigned short *)packet_buffer;
			length = *pkt_len;
			memcpy(Mac2HostAddr(packet), pkt_len + 1, length);
			ether_dispatch_packet(p, length);
			break;
		} else
#endif
		{
#ifdef HAVE_LIBVDEPLUG
			if (net_if_type == NET_IF_VDE) {
				pthread_mutex_lock(&vde_mutex);
				VDECONN *conn = vde_conn;
				length = conn != NULL
					? vde_recv(conn, Mac2HostAddr(packet), 1514, 0) : -1;
				const int recv_errno = conn != NULL ? errno : ENOTCONN;
				pthread_mutex_unlock(&vde_mutex);
				if (length == 0 || (length < 0 && recv_errno != EAGAIN &&
				    recv_errno != EWOULDBLOCK))
					vde_request_reconnect("receive", recv_errno);
			} else
#endif
			{
				// Read packet from sheep_net device
#if defined(__linux__)
				length = read(fd, Mac2HostAddr(packet), net_if_type == NET_IF_ETHERTAP ? 1516 : 1514);
#else
				length = read(fd, Mac2HostAddr(packet), 1514);
#endif
			}

			if (length < 14)
				break;

#if MONITOR
			bug("Receiving Ethernet packet:\n");
			for (int i=0; i<length; i++) {
				bug("%02x ", ReadMacInt8(packet + i));
			}
			bug("\n");
#endif

			// Pointer to packet data (Ethernet header)
			uint32 p = packet;
#if defined(__linux__)
			if (net_if_type == NET_IF_ETHERTAP) {
				p += 2;			// Linux ethertap has two random bytes before the packet
				length -= 2;
			}
#endif

			// Dispatch packet
			/* A VDE peer seeing a guest transmit proves only the outbound half.
			 * This default-off probe reports after the emulated driver callback
			 * returns, so acceptance can distinguish a host socket receive from a
			 * frame that actually crossed the guest-driver boundary. The source
			 * address is enough to identify the controlled peer; cap the trace to
			 * avoid turning ordinary network traffic into an unbounded log. */
			static int rx_trace = -1;
			static unsigned rx_trace_count = 0;
			if (rx_trace < 0) {
				const char *value = getenv("NS_ETHER_RX_TRACE");
				rx_trace = value && *value && strcmp(value, "0") != 0;
			}
			const bool trace_this = rx_trace && rx_trace_count < 64;
			uint8 source[6];
			if (trace_this)
				for (unsigned i = 0; i < sizeof(source); ++i)
					source[i] = ReadMacInt8(p + 6 + i);
#ifdef USE_ETHER_FULL_DRIVER
			// InitStreamModule rejects a missing full-driver callback, so returning
			// from this call proves the registered guest callback ran.
			ether_dispatch_packet(p, length);
			const bool guest_handler_returned = true;
#else
			// The HLE path can receive a valid frame before any guest protocol has
			// registered a handler. Preserve that distinction in the trace rather
			// than treating a host receive as guest consumption.
			const bool guest_handler_returned = ether_dispatch_packet(p, length);
#endif
			if (trace_this && guest_handler_returned) {
				fprintf(stderr,
					"[ETHER-RX] n=%u ticks=%u len=%zd source="
					"%02x:%02x:%02x:%02x:%02x:%02x result=guest-driver-returned\n",
					++rx_trace_count, ReadMacInt32(0x16a), length,
					source[0], source[1], source[2], source[3], source[4], source[5]);
			}
		}
	}
}

// Helper function for port forwarding
static int get_str_sep(char *buf, int buf_size, const char **pp, int sep)
{
	const char *p, *p1;
	int len;
	p = *pp;
	p1 = strchr(p, sep);
	if (!p1)
		return -1;
	len = p1 - p;
	p1++;
	if (buf_size > 0) {
		if (len > buf_size - 1)
			len = buf_size - 1;
		memcpy(buf, p, len);
		buf[len] = '\0';
	}
	*pp = p1;
	return 0;
}

// Set up port forwarding for slirp
static void slirp_add_redirs()
{
	int index = 0;
	const char *str;
	while ((str = PrefsFindString("redir", index++)) != NULL) {
		slirp_add_redir(str);
	}
}

// Add a port forward/redirection for slirp
static int slirp_add_redir(const char *redir_str)
{
	// code adapted from qemu source
	struct in_addr guest_addr = {0};
	int host_port, guest_port;
	const char *p;
	char buf[256];
	int is_udp;
	char *end;
	char str[256];

	p = redir_str;
	if (!p || get_str_sep(buf, sizeof(buf), &p, ':') < 0) {
		goto fail_syntax;
	}
	if (!strcmp(buf, "tcp") || buf[0] == '\0') {
		is_udp = 0;
	} else if (!strcmp(buf, "udp")) {
		is_udp = 1;
	} else {
		goto fail_syntax;
	}

	if (get_str_sep(buf, sizeof(buf), &p, ':') < 0) {
		goto fail_syntax;
	}
	host_port = strtol(buf, &end, 0);
	if (*end != '\0' || host_port < 1 || host_port > 65535) {
		goto fail_syntax;
	}

	if (get_str_sep(buf, sizeof(buf), &p, ':') < 0) {
		goto fail_syntax;
	}
	// 0.0.0.0 doesn't seem to work, so default to a client address
	// if none is specified
	if (buf[0] == '\0' ?
			!inet_aton(CTL_LOCAL, &guest_addr) :
			!inet_aton(buf, &guest_addr)) {
		goto fail_syntax;
	}

	guest_port = strtol(p, &end, 0);
	if (*end != '\0' || guest_port < 1 || guest_port > 65535) {
		goto fail_syntax;
	}

	if (slirp_redir(is_udp, host_port, guest_addr, guest_port) < 0) {
		snprintf(str, sizeof(str), "could not set up host forwarding rule '%s'", redir_str);
		WarningAlert(str);
		return -1;
	}
	return 0;

 fail_syntax:
	snprintf(str, sizeof(str), "invalid host forwarding rule '%s'", redir_str);
	WarningAlert(str);
	return -1;
}

#ifdef ENABLE_MACOSX_ETHERHELPER
static int get_mac_address(const char* dev, unsigned char *addr)
{
	struct ifaddrs *ifaddrs, *next;
	int ret = -1;
#ifdef __APPLE__
	struct sockaddr_dl *sa;
#endif

#ifdef __linux__
	struct sockaddr_ll *sa;
#endif
	if (getifaddrs(&ifaddrs) != 0) {
		perror("getifaddrs");
		return -1;
	}

	next = ifaddrs;
	while (next != NULL) {
		switch (next->ifa_addr->sa_family) {
#ifdef __APPLE__
		case AF_LINK:
			if (!strcmp(dev, next->ifa_name)) {
				sa = (struct sockaddr_dl *)next->ifa_addr;
				memcpy(addr, LLADDR(sa), 6);
				ret = 0;
			}
			break;
#endif

#ifdef __linux__
		case AF_PACKET:
			if (!strcmp(dev, next->ifa_name)) {
				sa = (struct sockaddr_ll *)next->ifa_addr;
				memcpy(addr, sa->sll_addr, 6);
				ret = 0;
			}
			break;
#endif
		default:
			break;
		}
		next = next->ifa_next;
	}

	freeifaddrs(ifaddrs);

	return ret;
}

static bool open_ether_helper(const std::string &if_name)
{
	FILE *fp;
	char str[64];
	std::string dev_name;
	size_t pos;

	fp = run_tool(if_name.c_str(), "etherhelpertool");
	if (fp == NULL) {
		snprintf(str, sizeof(str), "Unable to run ether helper helper tool.");
		WarningAlert(str);
		return false;
	}

	pos = if_name.find('/');
	dev_name = if_name;
	if(pos != if_name.npos) {
		dev_name.erase(pos);
	}

	if(strncmp(if_name.c_str(), "tap", 3) != 0) {
		if (get_mac_address(dev_name.c_str(), ether_addr) != 0) {
			snprintf(str, sizeof(str), "Unable to find interface %s.",
				 dev_name.c_str());
			WarningAlert(str);
			return false;
		}
	} else {
		/* There is something special about this address. */
		pid_t p = getpid();
		ether_addr[0] = 0xfe;
		ether_addr[1] = 0xfd;
		ether_addr[2] = p >> 24;
		ether_addr[3] = p >> 16;
		ether_addr[4] = p >> 8;
		ether_addr[5] = p;
	}

	fd = dup(fileno(fp));
	fclose(fp);
	etherhelper_stream.reset();

	if (start_thread() == false) {
		close(fd);
		fd = -1;
		return false;
	}

	return true;
}

static int read_packet()
{
	return etherhelper_read_packet(fd, packet_buffer, sizeof(packet_buffer), &etherhelper_stream);
}

#endif
