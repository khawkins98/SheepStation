/*
 *  rpc_unix.cpp - Remote Procedure Calls, Unix specific backend
 *
 *  Basilisk II (C) 1997-2008 Christian Bauer
 *  Contributed by Gwenole Beauchesne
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

/*
 *  NOTES:
 *  - this is subject to rewrite but the API is to be kept intact
 *  - this RPC system is very minimal and only suited for 1:1 communication
 *
 *  TODO:
 *  - better failure conditions
 *  - windows rpc
 */

#include "sysdeps.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stddef.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <netinet/in.h>

#include "rpc.h"

#define DEBUG 0
#include "debug.h"

#define NON_BLOCKING_IO 0


/* ====================================================================== */
/* === PThreads Glue                                                  === */
/* ====================================================================== */

//#define USE_THREADS

#ifndef USE_THREADS
#define pthread_t void *
#define pthread_join(th, ret)

#undef  pthread_mutex_t
#define pthread_mutex_t volatile int
#undef  pthread_mutex_lock
#define pthread_mutex_lock(m) -1
#undef  pthread_mutex_unlock
#define pthread_mutex_unlock(m) -1
#undef  PTHREAD_MUTEX_INITIALIZER
#define PTHREAD_MUTEX_INITIALIZER 0
#endif


/* ====================================================================== */
/* === RPC Connection Handling                                        === */
/* ====================================================================== */

// Connection type
enum {
  RPC_CONNECTION_SERVER,
  RPC_CONNECTION_CLIENT,
};

// Connection status
enum {
  RPC_STATUS_IDLE,
  RPC_STATUS_BUSY,
};

// Client / Server connection
struct rpc_connection_t {
  int type;
  int status;
  int socket;
  char *socket_path;
  int server_socket;
  int server_thread_active;
  pthread_t server_thread;
  rpc_method_descriptor_t *callbacks;
  int n_callbacks;
  rpc_peer_authorize_callback_t authorize_callback;
  int consumed_end;
  int send_offset;
  char send_buffer[BUFSIZ];
};

static inline void _rpc_configure_socket(int fd)
{
  if (fd < 0)
    return;
#ifdef SO_NOSIGPIPE
  // Prevent EPIPE from killing the process with SIGPIPE on Darwin/BSD.
  int yes = 1;
  (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes));
#endif
}

int rpc_peer_is_same_uid(rpc_connection_t *connection)
{
  if (!connection || connection->socket < 0)
    return 0;
#if defined(__APPLE__)
  uid_t uid;
  gid_t gid;
  return getpeereid(connection->socket, &uid, &gid) == 0 && uid == geteuid();
#elif defined(__linux__) && defined(SO_PEERCRED)
  struct ucred cred;
  socklen_t size = sizeof(cred);
  return getsockopt(connection->socket, SOL_SOCKET, SO_PEERCRED, &cred, &size) == 0 &&
      size == sizeof(cred) && cred.uid == geteuid();
#else
  return 0;
#endif
}

int rpc_peer_is_local_process(rpc_connection_t *connection, int expected)
{
  if (!connection || connection->socket < 0 || expected <= 0)
    return 0;
#if defined(__APPLE__)
  pid_t pid;
  socklen_t size = sizeof(pid);
  return rpc_peer_is_same_uid(connection) &&
      getsockopt(connection->socket, SOL_LOCAL, LOCAL_PEERPID, &pid, &size) == 0 &&
      size == sizeof(pid) && pid == expected;
#elif defined(__linux__) && defined(SO_PEERCRED)
  struct ucred cred;
  socklen_t size = sizeof(cred);
  return getsockopt(connection->socket, SOL_SOCKET, SO_PEERCRED, &cred, &size) == 0 &&
      size == sizeof(cred) && cred.uid == geteuid() && cred.pid == expected;
#else
  (void)expected;
  return 0;
#endif
}
#define return_error(ERROR) do { error = (ERROR); goto do_return; } while (0)

// Set connection status (XXX protect connection with a lock?)
static inline void rpc_connection_set_status(rpc_connection_t *connection, int status)
{
  connection->status = status;
}

// Returns TRUE if the connection is busy (e.g. waiting for a reply)
int rpc_connection_busy(rpc_connection_t *connection)
{
  return connection && connection->status == RPC_STATUS_BUSY;
}

// Resolve the per-user socket directory without creating or modifying it.
// Prefers a validated owner-only $XDG_RUNTIME_DIR/sheepshaver-rpc, otherwise
// falls back to /tmp/sheepshaver-rpc-<euid>.
static int _rpc_resolve_socket_dir(char *dir_out, size_t dir_cap)
{
  if (dir_out == NULL || dir_cap == 0)
    return -1;

  const uid_t euid = geteuid();
  const char *xdg = getenv("XDG_RUNTIME_DIR");
  if (xdg != NULL && xdg[0] == '/') {
    char xdg_clean[PATH_MAX];
    size_t xdg_len = strlen(xdg);
    while (xdg_len > 1 && xdg[xdg_len - 1] == '/')
      --xdg_len;
    if (xdg_len < sizeof(xdg_clean)) {
      memcpy(xdg_clean, xdg, xdg_len);
      xdg_clean[xdg_len] = '\0';
      struct stat xdg_st;
      if (lstat(xdg_clean, &xdg_st) == 0 &&
          S_ISDIR(xdg_st.st_mode) &&
          xdg_st.st_uid == euid &&
          (xdg_st.st_mode & 077) == 0) {
        int n = snprintf(dir_out, dir_cap, "%s/sheepshaver-rpc", xdg_clean);
        if (n < 0 || (size_t)n >= dir_cap)
          return -1;
        return 0;
      }
    }
  }

  int n = snprintf(dir_out, dir_cap, "/tmp/sheepshaver-rpc-%lu", (unsigned long)euid);
  if (n < 0 || (size_t)n >= dir_cap)
    return -1;
  return 0;
}

// Verify an existing socket directory is a real directory owned by EUID
// with no group/world access bits (never a symlink).
static int _rpc_verify_socket_dir(const char *dir)
{
  struct stat st;
  if (lstat(dir, &st) != 0)
    return -1;
  if (!S_ISDIR(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 077) != 0) {
    errno = EACCES;
    return -1;
  }
  return 0;
}

// Create (0700) and verify the per-user socket directory, failing closed if
// the path is a symlink, owned by another UID, or group/world accessible.
static int _rpc_ensure_socket_dir(char *dir_out, size_t dir_cap)
{
  if (_rpc_resolve_socket_dir(dir_out, dir_cap) != 0)
    return -1;
  if (mkdir(dir_out, 0700) != 0 && errno != EEXIST)
    return -1;
  if (_rpc_verify_socket_dir(dir_out) != 0)
    return -1;
  return 0;
}

const char *rpc_connection_socket_path(const rpc_connection_t *connection)
{
  return connection ? connection->socket_path : NULL;
}

// Prepare socket path for addr.sun_path[] inside the per-user 0700 directory.
static int _rpc_socket_path(char **pathp, const char *ident, char *dir_out, size_t dir_cap, bool create_dir)
{
  if (pathp == NULL || ident == NULL || ident[0] == '\0')
    return 0;
  if (strcmp(ident, ".") == 0 || strstr(ident, "..") != NULL)
    return 0;

  if (create_dir) {
    if (_rpc_ensure_socket_dir(dir_out, dir_cap) != 0)
      return 0;
  } else {
    if (_rpc_resolve_socket_dir(dir_out, dir_cap) != 0)
      return 0;
    struct stat st;
    if (lstat(dir_out, &st) == 0) {
      if (!S_ISDIR(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 077) != 0)
        return 0;
    } else if (errno != ENOENT) {
      return 0;
    }
  }

  const size_t dir_len = strlen(dir_out);
  const size_t ident_len = strlen(ident);
  const size_t total_len = dir_len + 1 + ident_len;
  struct sockaddr_un dummy_addr;
  if (total_len == 0 || total_len >= sizeof(dummy_addr.sun_path))
    return 0;

  char *path = (char *)malloc(total_len + 1);
  if (path == NULL)
    return 0;
  memcpy(path, dir_out, dir_len);
  path[dir_len] = '/';
  for (size_t i = 0; i < ident_len; i++) {
    char ch = ident[i];
    if (ch == '/')
      ch = '_';
    path[dir_len + 1 + i] = ch;
  }
  path[total_len] = '\0';
  if (*pathp)
    free(*pathp);
  *pathp = path;
  return (int)total_len;
}

// Initialize server-side RPC system
rpc_connection_t *rpc_init_server(const char *ident)
{
  D(bug("rpc_init_server ident='%s'\n", ident));

  rpc_connection_t *connection;
  struct sockaddr_un addr;
  socklen_t addr_len;
  char socket_dir[PATH_MAX];

  if (ident == NULL)
	return NULL;

  connection = (rpc_connection_t *)malloc(sizeof(*connection));
  if (connection == NULL)
	return NULL;
  connection->type = RPC_CONNECTION_SERVER;
  connection->status = RPC_STATUS_IDLE;
  connection->socket = -1;
  connection->socket_path = NULL;
  connection->server_thread_active = 0;
  connection->callbacks = NULL;
  connection->n_callbacks = 0;
  connection->authorize_callback = NULL;
  connection->consumed_end = 0;

  if ((connection->server_socket = socket(AF_UNIX, SOCK_STREAM, 0)) < 0) {
	perror("server socket");
	free(connection);
	return NULL;
  }

  memset(&addr, 0, sizeof(addr));
  addr.sun_family = AF_UNIX;
  int path_len = _rpc_socket_path(&connection->socket_path, ident, socket_dir, sizeof(socket_dir), true);
  if (path_len <= 0 || (size_t)path_len >= sizeof(addr.sun_path)) {
	close(connection->server_socket);
	free(connection->socket_path);
	free(connection);
	return NULL;
  }
  memcpy(&addr.sun_path[0], connection->socket_path, (size_t)path_len + 1);
  addr_len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + (size_t)path_len + 1);

  // Only reclaim a stale socket inode after the 0700 directory passed verification.
  struct stat sock_st;
  if (lstat(connection->socket_path, &sock_st) == 0 && S_ISSOCK(sock_st.st_mode))
	unlink(connection->socket_path);

  if (bind(connection->server_socket, (struct sockaddr *)&addr, addr_len) < 0) {
	perror("server bind");
	close(connection->server_socket);
	free(connection->socket_path);
	free(connection);
	return NULL;
  }

  // Restrict filesystem sockets to owner-only access before listen() so
  // non-owner local UIDs cannot connect during startup.
  // Same rule as `console_frame.rs`: chmod the per-user UDS path directly.
  if (connection->socket_path && connection->socket_path[0] != '\0') {
	if (chmod(connection->socket_path, 0600) < 0) {
	  perror("server chmod");
	  unlink(connection->socket_path);
	  close(connection->server_socket);
	  free(connection->socket_path);
	  free(connection);
	  return NULL;
	}
  }

  if (listen(connection->server_socket, 16) < 0) {
	perror("server listen");
	if (connection->socket_path && connection->socket_path[0] != '\0')
	  unlink(connection->socket_path);
	close(connection->server_socket);
	free(connection->socket_path);
	free(connection);
	return NULL;
  }

  return connection;
}

// Initialize client-side RPC system
rpc_connection_t *rpc_init_client(const char *ident)
{
  D(bug("rpc_init_client ident='%s'\n", ident));

  rpc_connection_t *connection;
  struct sockaddr_un addr;
  socklen_t addr_len;
  char socket_dir[PATH_MAX];

  if (ident == NULL)
	return NULL;

  connection = (rpc_connection_t *)malloc(sizeof(*connection));
  if (connection == NULL)
	return NULL;
  connection->type = RPC_CONNECTION_CLIENT;
  connection->status = RPC_STATUS_IDLE;
  connection->socket_path = NULL;
  connection->server_socket = -1;
  connection->callbacks = NULL;
  connection->n_callbacks = 0;
  connection->authorize_callback = NULL;
  connection->consumed_end = 0;

  if ((connection->socket = socket(AF_UNIX, SOCK_STREAM, 0)) < 0) {
	perror("client socket");
	free(connection);
	return NULL;
  }
  _rpc_configure_socket(connection->socket);

  memset(&addr, 0, sizeof(addr));
  addr.sun_family = AF_UNIX;
  int path_len = _rpc_socket_path(&connection->socket_path, ident, socket_dir, sizeof(socket_dir), false);
  if (path_len <= 0 || (size_t)path_len >= sizeof(addr.sun_path)) {
	close(connection->socket);
	free(connection->socket_path);
	free(connection);
	return NULL;
  }
  memcpy(&addr.sun_path[0], connection->socket_path, (size_t)path_len + 1);
  addr_len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + (size_t)path_len + 1);

  // Wait at most 5 seconds for server to initialize
  const int N_CONNECT_WAIT_DELAY = 10;
  int n_connect_attempts = 5000 / N_CONNECT_WAIT_DELAY;
  if (n_connect_attempts == 0)
	n_connect_attempts = 1;
  while (n_connect_attempts > 0) {
	if (_rpc_verify_socket_dir(socket_dir) == 0) {
	  if (connect(connection->socket, (struct sockaddr *)&addr, addr_len) == 0)
		break;
	  if (n_connect_attempts > 1 && errno != ECONNREFUSED && errno != ENOENT) {
		perror("client_connect");
		close(connection->socket);
		free(connection->socket_path);
		free(connection);
		return NULL;
	  }
	} else if (errno != ENOENT) {
	  close(connection->socket);
	  free(connection->socket_path);
	  free(connection);
	  return NULL;
	}
	n_connect_attempts--;
	usleep(N_CONNECT_WAIT_DELAY);
  }
  if (n_connect_attempts == 0) {
	close(connection->socket);
	free(connection->socket_path);
	free(connection);
	return NULL;
  }

  return connection;
}

// Close RPC connection
int rpc_exit(rpc_connection_t *connection)
{
  D(bug("rpc_exit\n"));

  if (connection == NULL)
	return RPC_ERROR_CONNECTION_NULL;

  if (connection->socket_path) {
	if (connection->type == RPC_CONNECTION_SERVER && connection->socket_path[0])
	  unlink(connection->socket_path);
	free(connection->socket_path);
  }

  if (connection->type == RPC_CONNECTION_SERVER) {
	if (connection->server_thread_active) {
	  connection->server_thread_active = 0;
	  if (connection->socket != -1)
		shutdown(connection->socket, SHUT_RDWR);
	  pthread_join(connection->server_thread, NULL);
	}
	if (connection->socket != -1) {
	  close(connection->socket);
	  connection->socket = -1;
	}
	if (connection->server_socket != -1) {
	  close(connection->server_socket);
	  connection->server_socket = -1;
	}
  }
  else {
	if (connection->socket != -1)
	  close(connection->socket);
  }

  if (connection->callbacks)
	free(connection->callbacks);
  free(connection);

  return RPC_ERROR_NO_ERROR;
}

// Wait for a message to arrive on the connection port
static inline int _rpc_wait_dispatch(rpc_connection_t *connection, int timeout)
{
	struct timeval tv;
	tv.tv_sec  = timeout / 1000000;
	tv.tv_usec = timeout % 1000000;

	fd_set rfds;
	FD_ZERO(&rfds);
	FD_SET(connection->socket, &rfds);
	return select(connection->socket + 1, &rfds, NULL, NULL, &tv);
}

int rpc_wait_dispatch(rpc_connection_t *connection, int timeout)
{
	if (connection == NULL)
		return RPC_ERROR_CONNECTION_NULL;
	if (connection->type != RPC_CONNECTION_SERVER)
		return RPC_ERROR_CONNECTION_TYPE_MISMATCH;

	return _rpc_wait_dispatch(connection, timeout);
}

#ifdef USE_THREADS
// Process incoming messages in the background
static void *rpc_server_func(void *arg)
{
  rpc_connection_t *connection = (rpc_connection_t *)arg;

  int ret = rpc_listen_socket(connection);
  if (ret < 0)
	return NULL;

  connection->server_thread_active = 1;
  while (connection->server_thread_active && connection->socket != -1) {
	// wait for data to arrive
	int ret = _rpc_wait_dispatch(connection, 50000);
	if (ret == 0)
	  continue;
	if (ret < 0)
	  break;

	rpc_dispatch(connection);
  }
  connection->server_thread_active = 0;
  return NULL;
}
#endif

// Return listen socket of RPC connection
int rpc_listen_socket(rpc_connection_t *connection)
{
  D(bug("rpc_listen_socket\n"));

  if (connection == NULL)
	return RPC_ERROR_CONNECTION_NULL;
  if (connection->type != RPC_CONNECTION_SERVER)
	return RPC_ERROR_CONNECTION_TYPE_MISMATCH;

  struct sockaddr_un addr;
  socklen_t addr_len = sizeof(addr);
  if ((connection->socket = accept(connection->server_socket, (struct sockaddr *)&addr, &addr_len)) < 0) {
	perror("server accept");
	return RPC_ERROR_ERRNO_SET;
  }
  _rpc_configure_socket(connection->socket);

#if NON_BLOCKING_IO
  int val = fcntl(connection->socket, F_GETFL, 0);
  if (val < 0) {
	perror("server fcntl F_GETFL");
	return RPC_ERROR_ERRNO_SET;
  }
  if (fcntl(connection->socket, F_SETFL, val | O_NONBLOCK) < 0) {
	perror("server fcntl F_SETFL");
	return RPC_ERROR_ERRNO_SET;
  }
#endif

  return connection->socket;
}

// Non-blocking accept: returns RPC_ERROR_NO_ERROR if a client connected,
// RPC_ERROR_ERRNO_SET with errno=EAGAIN if no client is waiting.
int rpc_listen_socket_nb(rpc_connection_t *connection)
{
  if (connection == NULL)
    return RPC_ERROR_CONNECTION_NULL;
  if (connection->type != RPC_CONNECTION_SERVER)
    return RPC_ERROR_CONNECTION_TYPE_MISMATCH;
  if (connection->socket >= 0)
    return RPC_ERROR_NO_ERROR; // already have a client

  // Use select to check if anyone is waiting
  fd_set rfds;
  FD_ZERO(&rfds);
  FD_SET(connection->server_socket, &rfds);
  struct timeval tv = {0, 0}; // immediate return
  int ready = select(connection->server_socket + 1, &rfds, NULL, NULL, &tv);
  if (ready <= 0)
    return RPC_ERROR_ERRNO_SET; // no client waiting

  struct sockaddr_un addr;
  socklen_t addr_len = sizeof(addr);
  connection->socket = accept(connection->server_socket, (struct sockaddr *)&addr, &addr_len);
  if (connection->socket < 0)
    return RPC_ERROR_ERRNO_SET;
  _rpc_configure_socket(connection->socket);

  return RPC_ERROR_NO_ERROR;
}

int rpc_server_fd(rpc_connection_t *connection)
{
  return connection ? connection->server_socket : -1;
}

int rpc_connection_fd(rpc_connection_t *connection)
{
  return connection ? connection->socket : -1;
}

rpc_connection_t *rpc_accept_peer_nb(rpc_connection_t *server)
{
  if (server == NULL || server->type != RPC_CONNECTION_SERVER || server->server_socket < 0)
    return NULL;

  // Toggle O_NONBLOCK around accept() so an aborted handshake between poll()
  // readiness and accept() can never block the caller, while keeping the
  // accepted stream blocking (cleared below) for framed rpc_dispatch() I/O.
  const int saved_flags = fcntl(server->server_socket, F_GETFL, 0);
  if (saved_flags >= 0 && !(saved_flags & O_NONBLOCK))
    (void)fcntl(server->server_socket, F_SETFL, saved_flags | O_NONBLOCK);

  struct sockaddr_un addr;
  socklen_t addr_len = sizeof(addr);
  const int client_fd = accept(server->server_socket, (struct sockaddr *)&addr, &addr_len);
  const int accept_errno = errno;

  if (saved_flags >= 0 && !(saved_flags & O_NONBLOCK))
    (void)fcntl(server->server_socket, F_SETFL, saved_flags);

  if (client_fd < 0) {
    errno = accept_errno;
    return NULL;
  }

  const int client_flags = fcntl(client_fd, F_GETFL, 0);
  if (client_flags >= 0 && (client_flags & O_NONBLOCK))
    (void)fcntl(client_fd, F_SETFL, client_flags & ~O_NONBLOCK);
  _rpc_configure_socket(client_fd);

  rpc_connection_t *peer = (rpc_connection_t *)calloc(1, sizeof(*peer));
  if (peer == NULL) {
    close(client_fd);
    return NULL;
  }
  peer->type = RPC_CONNECTION_SERVER;
  peer->status = RPC_STATUS_IDLE;
  peer->socket = client_fd;
  peer->socket_path = NULL;
  peer->server_socket = -1;
  peer->server_thread_active = 0;
  peer->authorize_callback = server->authorize_callback;
  if (server->callbacks && server->n_callbacks > 0) {
    peer->callbacks = (rpc_method_descriptor_t *)malloc(
        (size_t)server->n_callbacks * sizeof(peer->callbacks[0]));
    if (peer->callbacks == NULL) {
      close(client_fd);
      free(peer);
      return NULL;
    }
    memcpy(peer->callbacks, server->callbacks,
           (size_t)server->n_callbacks * sizeof(peer->callbacks[0]));
    peer->n_callbacks = server->n_callbacks;
  }
  return peer;
}

int rpc_close_peer(rpc_connection_t *peer)
{
  if (peer == NULL)
    return RPC_ERROR_CONNECTION_NULL;
  if (peer->socket >= 0) {
    close(peer->socket);
    peer->socket = -1;
  }
  if (peer->callbacks) {
    free(peer->callbacks);
    peer->callbacks = NULL;
  }
  peer->n_callbacks = 0;
  free(peer);
  return RPC_ERROR_NO_ERROR;
}

int rpc_disconnect_peer(rpc_connection_t *connection)
{
  if (connection == NULL)
    return RPC_ERROR_CONNECTION_NULL;
  if (connection->type != RPC_CONNECTION_SERVER)
    return RPC_ERROR_CONNECTION_TYPE_MISMATCH;
  if (connection->socket >= 0) {
    close(connection->socket);
    connection->socket = -1;
  }
  rpc_connection_set_status(connection, RPC_STATUS_IDLE);
  return RPC_ERROR_NO_ERROR;
}

// Listen for incoming messages on RPC connection
#ifdef USE_THREADS
int rpc_listen(rpc_connection_t *connection)
{
  D(bug("rpc_listen\n"));

  if (pthread_create(&connection->server_thread, NULL, rpc_server_func, connection) != 0) {
	perror("server thread");
	return RPC_ERROR_ERRNO_SET;
  }

  return RPC_ERROR_NO_ERROR;
}
#endif


/* ====================================================================== */
/* === Message Passing                                                === */
/* ====================================================================== */

// Message markers
enum {
  RPC_MESSAGE_START		= -3000,
  RPC_MESSAGE_END		= -3001,
  RPC_MESSAGE_ACK		= -3002,
  RPC_MESSAGE_REPLY		= -3003,
  RPC_MESSAGE_FAILURE	= -3004,
};

// Message type
struct rpc_message_t {
  int socket;
  int offset;
  unsigned char buffer[BUFSIZ];
};

// User-defined marshalers
static struct {
  rpc_message_descriptor_t *descs;
  int last;
  int count;
} g_message_descriptors = { NULL, 0, 0 };
#ifdef USE_THREADS
static pthread_mutex_t g_message_descriptors_lock = PTHREAD_MUTEX_INITIALIZER;
#endif

// Add a user-defined marshaler
static int rpc_message_add_callback(const rpc_message_descriptor_t *desc)
{
  D(bug("rpc_message_add_callback\n"));

  const int N_ENTRIES_ALLOC = 8;
  int error = RPC_ERROR_NO_ERROR;

  pthread_mutex_lock(&g_message_descriptors_lock);
  if (g_message_descriptors.descs == NULL) {
	g_message_descriptors.count = N_ENTRIES_ALLOC;
	if ((g_message_descriptors.descs = (rpc_message_descriptor_t *)malloc(g_message_descriptors.count * sizeof(g_message_descriptors.descs[0]))) == NULL) {
	  pthread_mutex_unlock(&g_message_descriptors_lock);
	  return RPC_ERROR_NO_MEMORY;
	}
	g_message_descriptors.last = 0;
  }
  else if (g_message_descriptors.last >= g_message_descriptors.count) {
	g_message_descriptors.count += N_ENTRIES_ALLOC;
	if ((g_message_descriptors.descs = (rpc_message_descriptor_t *)realloc(g_message_descriptors.descs, g_message_descriptors.count * sizeof(g_message_descriptors.descs[0]))) == NULL) {
	  pthread_mutex_unlock(&g_message_descriptors_lock);
	  return RPC_ERROR_NO_MEMORY;
	}
  }

  // XXX only one callback per ID
  int i;
  for (i = 0; i < g_message_descriptors.last; i++) {
	if (g_message_descriptors.descs[i].id == desc->id) {
	  pthread_mutex_unlock(&g_message_descriptors_lock);
	  return RPC_ERROR_NO_ERROR;
	}
  }

  g_message_descriptors.descs[g_message_descriptors.last++] = *desc;
  pthread_mutex_unlock(&g_message_descriptors_lock);
  return error;
}

// Add user-defined marshalers
int rpc_message_add_callbacks(const rpc_message_descriptor_t *descs, int n_descs)
{
  D(bug("rpc_message_add_callbacks\n"));

  int i, error;
  for (i = 0; i < n_descs; i++) {
	if ((error = rpc_message_add_callback(&descs[i])) < 0)
	  return error;
  }

  return RPC_ERROR_NO_ERROR;
}

// Find user-defined marshaler
static rpc_message_descriptor_t *rpc_message_find_descriptor(int id)
{
  D(bug("rpc_message_find_descriptor\n"));

  if (g_message_descriptors.descs) {
	int i;
	for (i = 0; i < g_message_descriptors.count; i++) {
	  if (g_message_descriptors.descs[i].id == id)
		return &g_message_descriptors.descs[i];
	}
  }

  return NULL;
}

// Initialize message
static inline void rpc_message_init(rpc_message_t *message, rpc_connection_t *connection)
{
  message->socket = connection->socket;
  message->offset = 0;
}

// Send BYTES
static inline int _rpc_message_send_bytes(rpc_message_t *message, unsigned char *bytes, int count)
{
  int sent = 0;
  while (sent < count) {
#ifdef MSG_NOSIGNAL
	ssize_t n = send(message->socket, bytes + sent, count - sent, MSG_NOSIGNAL);
#else
	ssize_t n = send(message->socket, bytes + sent, count - sent, 0);
#endif
	if (n < 0 && errno == EINTR)
	  continue;
	if (n <= 0)
	  return RPC_ERROR_ERRNO_SET;
	sent += (int)n;
  }
  return RPC_ERROR_NO_ERROR;
}

// Send message on wire
static inline int rpc_message_flush(rpc_message_t *message)
{
  int error = _rpc_message_send_bytes(message, message->buffer, message->offset);
  message->offset = 0;
  return error;
}

// Send BYTES (public interface, may need to flush internal buffer)
int rpc_message_send_bytes(rpc_message_t *message, unsigned char *bytes, int count)
{
  if (message->offset > 0) {
	int error = rpc_message_flush(message);
	if (error != RPC_ERROR_NO_ERROR)
	  return error;
  }
  return _rpc_message_send_bytes(message, bytes, count);
}

// Send BYTES (buffered)
static inline void _rpc_message_send_bytes_buffered(rpc_message_t *message, unsigned char *bytes, int count)
{
  memcpy(&message->buffer[message->offset], bytes, count);
  message->offset += count;
}

// Send CHAR
int rpc_message_send_char(rpc_message_t *message, char c)
{
  D(bug("  send CHAR '%c'\n", c));

  unsigned char e_value = c;
  if (message->offset + sizeof(e_value) >= sizeof(message->buffer)) {
	int error = rpc_message_flush(message);
	if (error != RPC_ERROR_NO_ERROR)
	  return error;
  }
  _rpc_message_send_bytes_buffered(message, (unsigned char *)&e_value, sizeof(e_value));
  return RPC_ERROR_NO_ERROR;
}

// Send INT32
int rpc_message_send_int32(rpc_message_t *message, int32_t value)
{
  D(bug("  send INT32 %d\n", value));

  int32_t e_value = htonl(value);
  if (message->offset + sizeof(e_value) >= sizeof(message->buffer)) {
	int error = rpc_message_flush(message);
	if (error != RPC_ERROR_NO_ERROR)
	  return error;
  }
  _rpc_message_send_bytes_buffered(message, (unsigned char *)&e_value, sizeof(e_value));
  return RPC_ERROR_NO_ERROR;
}

// Send UINT32
int rpc_message_send_uint32(rpc_message_t *message, uint32_t value)
{
  D(bug("  send UINT32 %u\n", value));

  uint32_t e_value = htonl(value);
  if (message->offset + sizeof(e_value) >= sizeof(message->buffer)) {
	int error = rpc_message_flush(message);
	if (error != RPC_ERROR_NO_ERROR)
	  return error;
  }
  _rpc_message_send_bytes_buffered(message, (unsigned char *)&e_value, sizeof(e_value));
  return RPC_ERROR_NO_ERROR;
}

// Send STRING
int rpc_message_send_string(rpc_message_t *message, const char *str)
{
  D(bug("  send STRING \"%s\"\n", str));

  int error, length = str ? strlen(str) : 0;
  uint32_t e_value = htonl(length);
  if (message->offset + sizeof(e_value) >= sizeof(message->buffer)) {
	error = rpc_message_flush(message);
	if (error != RPC_ERROR_NO_ERROR)
	  return error;
  }
  _rpc_message_send_bytes_buffered(message, (unsigned char *)&e_value, sizeof(e_value));
  error = rpc_message_flush(message);
  if (error != RPC_ERROR_NO_ERROR)
	return error;
  D(bug("str=%p\n", str));
  return _rpc_message_send_bytes(message, (unsigned char *)str, length);
}

// Send message arguments
static int rpc_message_send_args(rpc_message_t *message, va_list args)
{
  int type;
  rpc_message_descriptor_t *desc;
  while ((type = va_arg(args, int)) != RPC_TYPE_INVALID) {
	int error = rpc_message_send_int32(message, type);
	if (error != RPC_ERROR_NO_ERROR)
	  return error;
	switch (type) {
	case RPC_TYPE_CHAR:
	  error = rpc_message_send_char(message, (char )va_arg(args, int));
	  break;
	case RPC_TYPE_BOOLEAN:
	case RPC_TYPE_INT32:
	  error = rpc_message_send_int32(message, va_arg(args, int));
	  break;
	case RPC_TYPE_UINT32:
	  error = rpc_message_send_uint32(message, va_arg(args, unsigned int));
	  break;
	case RPC_TYPE_STRING:
	  error = rpc_message_send_string(message, va_arg(args, char *));
	  break;
	case RPC_TYPE_ARRAY: {
	  int i;
	  int array_type = va_arg(args, int32_t);
	  int array_size = va_arg(args, uint32_t);
	  if ((error = rpc_message_send_int32(message, array_type)) < 0)
		return error;
	  if ((error = rpc_message_send_uint32(message, array_size)) < 0)
		return error;
	  switch (array_type) {
	  case RPC_TYPE_CHAR: {
		unsigned char *array = va_arg(args, unsigned char *);
		error = rpc_message_flush(message);
		if (error != RPC_ERROR_NO_ERROR)
		  return error;
		error = _rpc_message_send_bytes(message, array, array_size);
		break;
	  }
	  case RPC_TYPE_BOOLEAN:
	  case RPC_TYPE_INT32: {
		int32_t *array = va_arg(args, int32_t *);
		for (i = 0; i < array_size; i++) {
		  if ((error = rpc_message_send_int32(message, array[i])) < 0)
			break;
		}
		break;
	  }
	  case RPC_TYPE_UINT32: {
		uint32_t *array = va_arg(args, uint32_t *);
		for (i = 0; i < array_size; i++) {
		  if ((error = rpc_message_send_uint32(message, array[i])) < 0)
			break;
		}
		break;
	  }
	  case RPC_TYPE_STRING: {
		char **array = va_arg(args, char **);
		for (i = 0; i < array_size; i++) {
		  if ((error = rpc_message_send_string(message, array[i])) < 0)
			break;
		}
		break;
	  }
	  default:
		if ((desc = rpc_message_find_descriptor(array_type)) != NULL) {
		  uint8_t *array = va_arg(args, uint8_t *);
		  for (i = 0; i < array_size; i++) {
			if ((error = desc->send_callback(message, &array[i * desc->size])) < 0)
			  break;
		  }
		}
		else {
		  fprintf(stderr, "unknown array arg type %d to send\n", type);
		  error = RPC_ERROR_MESSAGE_ARGUMENT_UNKNOWN;
		}
		break;
	  }
	  break;
	}
	default:
	  if ((desc = rpc_message_find_descriptor(type)) != NULL)
		error = desc->send_callback(message, va_arg(args, uint8_t *));
	  else {
		fprintf(stderr, "unknown arg type %d to send\n", type);
		error = RPC_ERROR_MESSAGE_ARGUMENT_UNKNOWN;
	  }
	  break;
	}
	if (error != RPC_ERROR_NO_ERROR)
	  return error;
  }
  return RPC_ERROR_NO_ERROR;
}

// Receive raw BYTES
static inline int _rpc_message_recv_bytes(rpc_message_t *message, unsigned char *bytes, int count)
{
  do {
	int n = recv(message->socket, bytes, count, 0);
	if (n > 0) {
	  count -= n;
	  bytes += n;
	}
	else if (n == -1 && errno == EINTR)
	  continue;
	else {
#if NON_BLOCKING_IO
	  if (errno == EAGAIN || errno == EWOULDBLOCK) {
		// wait for data to arrive
		fd_set rfds;
		FD_ZERO(&rfds);
		FD_SET(message->socket, &rfds);
		int ret = select(message->socket + 1, &rfds, NULL, NULL, NULL);
		if (ret > 0)
		  continue;
	  }
#endif
	  return RPC_ERROR_ERRNO_SET;
	}
  } while (count > 0);
  return RPC_ERROR_NO_ERROR;
}

int rpc_message_recv_bytes(rpc_message_t *message, unsigned char *bytes, int count)
{
  return _rpc_message_recv_bytes(message, bytes, count);
}

// Receive CHAR
int rpc_message_recv_char(rpc_message_t *message, char *ret)
{
  char r_value;
  int error;
  if ((error = _rpc_message_recv_bytes(message, (unsigned char *)&r_value, sizeof(r_value))) < 0)
	return error;
  *ret = r_value;
  D(bug("  recv CHAR '%c'\n", *ret));
  return RPC_ERROR_NO_ERROR;
}

// Receive INT32
int rpc_message_recv_int32(rpc_message_t *message, int32_t *ret)
{
  int32_t r_value;
  int error;
  if ((error = _rpc_message_recv_bytes(message, (unsigned char *)&r_value, sizeof(r_value))) < 0)
	return error;
  *ret = ntohl(r_value);
  D(bug("  recv INT32 %d\n", *ret));
  return RPC_ERROR_NO_ERROR;
}

// Receive UINT32
int rpc_message_recv_uint32(rpc_message_t *message, uint32_t *ret)
{
  uint32_t r_value;
  int error;
  if ((error = _rpc_message_recv_bytes(message, (unsigned char *)&r_value, sizeof(r_value))) < 0)
	return error;
  *ret = ntohl(r_value);
  D(bug("  recv UINT32 %u\n", *ret));
  return RPC_ERROR_NO_ERROR;
}

// Receive STRING
int rpc_message_recv_string(rpc_message_t *message, char **ret)
{
  char *str;
  int length;
  uint32_t r_value;
  int error;
  if ((error = _rpc_message_recv_bytes(message, (unsigned char *)&r_value, sizeof(r_value))) < 0)
	return error;
  length = ntohl(r_value);
  if (length < 0 || length > (16 * 1024 * 1024))
	return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
  if (length == 0) {
	str = NULL;
  } else {
	if ((str = (char *)malloc(length + 1)) == NULL)
	  return RPC_ERROR_NO_MEMORY;
	if ((error = _rpc_message_recv_bytes(message, (unsigned char *)str, length)) < 0) {
	  free(str);
	  return error;
	}
	str[length] = '\0';
  }
  *ret = str;
  D(bug("  recv STRING \"%s\"\n", *ret));
  return RPC_ERROR_NO_ERROR;
}

static constexpr uint32_t MAX_RPC_ARRAY_BYTES = 16u * 1024u * 1024u;

// Receive message arguments
static int rpc_message_recv_args(rpc_message_t *message, va_list args)
{
  int expected_type, error;
  rpc_message_descriptor_t *desc;

  while ((expected_type = va_arg(args, int)) != RPC_TYPE_INVALID) {
	void *p_value = va_arg(args, void *);
	int32_t type;
	if ((error = rpc_message_recv_int32(message, &type)) < 0)
	  return error;
	if (type != expected_type)
	  return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	switch (type) {
	case RPC_TYPE_CHAR:
	  error = rpc_message_recv_char(message, (char *)p_value);
	  break;
	case RPC_TYPE_BOOLEAN:
	case RPC_TYPE_INT32:
	  error = rpc_message_recv_int32(message, (int32_t *)p_value);
	  break;
	case RPC_TYPE_UINT32:
	  error = rpc_message_recv_uint32(message, (uint32_t *)p_value);
	  break;
	case RPC_TYPE_STRING:
	  error = rpc_message_recv_string(message, (char **)p_value);
	  break;
	case RPC_TYPE_ARRAY: {
	  uint32_t i;
	  int32_t array_type;
	  uint32_t array_size;
	  if ((error = rpc_message_recv_int32(message, &array_type)) < 0)
		return error;
	  if ((error = rpc_message_recv_uint32(message, &array_size)) < 0)
		return error;
	  uint32_t *size_out = (uint32_t *)va_arg(args, void *);
	  void **data_out = (void **)va_arg(args, void *);
	  *size_out = 0;
	  *data_out = NULL;
	  switch (array_type) {
	  case RPC_TYPE_CHAR: {
		if (array_size > MAX_RPC_ARRAY_BYTES / sizeof(unsigned char))
		  return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
		if (array_size == 0) {
		  *size_out = 0;
		  *data_out = NULL;
		  break;
		}
		unsigned char *array;
		if ((array = (unsigned char *)malloc(array_size * sizeof(*array))) == NULL)
		  return RPC_ERROR_NO_MEMORY;
		error = _rpc_message_recv_bytes(message, array, (int)array_size);
		if (error != RPC_ERROR_NO_ERROR) {
		  free(array);
		  return error;
		}
		*size_out = array_size;
		*data_out = (void *)array;
		break;
	  }
	  case RPC_TYPE_BOOLEAN:
	  case RPC_TYPE_INT32: {
		if (array_size > MAX_RPC_ARRAY_BYTES / sizeof(int))
		  return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
		if (array_size == 0) {
		  *size_out = 0;
		  *data_out = NULL;
		  break;
		}
		int *array;
		if ((array = (int *)malloc(array_size * sizeof(*array))) == NULL)
		  return RPC_ERROR_NO_MEMORY;
		for (i = 0; i < array_size; i++) {
		  int32_t value;
		  if ((error = rpc_message_recv_int32(message, &value)) < 0) {
		    free(array);
			return error;
		  }
		  array[i] = value;
		}
		*size_out = array_size;
		*data_out = (void *)array;
		break;
	  }
	  case RPC_TYPE_UINT32: {
		if (array_size > MAX_RPC_ARRAY_BYTES / sizeof(unsigned int))
		  return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
		if (array_size == 0) {
		  *size_out = 0;
		  *data_out = NULL;
		  break;
		}
		unsigned int *array;
		if ((array = (unsigned int *)malloc(array_size * sizeof(*array))) == NULL)
		  return RPC_ERROR_NO_MEMORY;
		for (i = 0; i < array_size; i++) {
		  uint32_t value;
		  if ((error = rpc_message_recv_uint32(message, &value)) < 0) {
		    free(array);
			return error;
		  }
		  array[i] = value;
		}
		*size_out = array_size;
		*data_out = (void *)array;
		break;
	  }
	  case RPC_TYPE_STRING: {
		if (array_size > MAX_RPC_ARRAY_BYTES / sizeof(char *))
		  return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
		if (array_size == 0) {
		  *size_out = 0;
		  *data_out = NULL;
		  break;
		}
		char **array;
		if ((array = (char **)malloc(array_size * sizeof(*array))) == NULL)
		  return RPC_ERROR_NO_MEMORY;
		for (i = 0; i < array_size; i++) {
		  char *str;
		  if ((error = rpc_message_recv_string(message, &str)) < 0) {
		    for (uint32_t k = 0; k < i; k++)
			  free(array[k]);
		    free(array);
			return error;
		  }
		  array[i] = str;
		}
		*size_out = array_size;
		*data_out = (void *)array;
		break;
	  }
	  default:
		if ((desc = rpc_message_find_descriptor(array_type)) != NULL) {
		  if (desc->size <= 0 || array_size > MAX_RPC_ARRAY_BYTES / (uint32_t)desc->size)
			return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
		  if (array_size == 0) {
			*size_out = 0;
			*data_out = NULL;
			break;
		  }
		  char *array;
		  if ((array = (char *)malloc(array_size * (size_t)desc->size)) == NULL)
			return RPC_ERROR_NO_MEMORY;
		  for (i = 0; i < array_size; i++) {
			if ((error = desc->recv_callback(message, &array[i * (uint32_t)desc->size])) < 0) {
			  free(array);
			  return error;
			}
		  }
		  *size_out = array_size;
		  *data_out = array;
		}
		else {
		  fprintf(stderr, "unknown array arg type %d to receive\n", type);
		  error = RPC_ERROR_MESSAGE_ARGUMENT_UNKNOWN;
		}
		break;
	  }
	  break;
	}
	default:
	  if ((desc = rpc_message_find_descriptor(type)) != NULL)
		error = desc->recv_callback(message, p_value);
	  else {
		fprintf(stderr, "unknown arg type %d to send\n", type);
		error = RPC_ERROR_MESSAGE_ARGUMENT_UNKNOWN;
	  }
	  break;
	}
	if (error != RPC_ERROR_NO_ERROR)
	  return error;
  }
  return RPC_ERROR_NO_ERROR;
}

// Skip message argument
static int rpc_message_skip_arg(rpc_message_t *message, int type)
{
  unsigned char dummy[BUFSIZ];
  int error = RPC_ERROR_GENERIC;
  switch (type) {
  case RPC_TYPE_CHAR:
	error = _rpc_message_recv_bytes(message, dummy, 1);
	break;
  case RPC_TYPE_BOOLEAN:
  case RPC_TYPE_INT32:
  case RPC_TYPE_UINT32:
	error = _rpc_message_recv_bytes(message, dummy, 4);
	break;
  case RPC_TYPE_STRING: {
	int32_t length;
	if ((error = rpc_message_recv_int32(message, &length)) < 0)
	  return error;
	if (length < 0)
	  return RPC_ERROR_GENERIC;
	while ((size_t)length >= sizeof(dummy)) {
	  if ((error = _rpc_message_recv_bytes(message, dummy, sizeof(dummy))) < 0)
		return error;
	  length -= (int32_t)sizeof(dummy);
	}
	if (length > 0) {
	  if ((error = _rpc_message_recv_bytes(message, dummy, length)) < 0)
		return error;
	}
	break;
  }
  case RPC_TYPE_ARRAY: {
	int32_t array_type;
	uint32_t array_size, i;
	if ((error = rpc_message_recv_int32(message, &array_type)) < 0)
	  return error;
	if ((error = rpc_message_recv_uint32(message, &array_size)) < 0)
	  return error;
	if (array_type == RPC_TYPE_ARRAY)
	  return RPC_ERROR_MESSAGE_ARGUMENT_UNKNOWN;
	if (array_type == RPC_TYPE_CHAR) {
	  if (array_size > MAX_RPC_ARRAY_BYTES)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	  while (array_size >= sizeof(dummy)) {
		if ((error = _rpc_message_recv_bytes(message, dummy, sizeof(dummy))) < 0)
		  return error;
		array_size -= (uint32_t)sizeof(dummy);
	  }
	  if (array_size > 0) {
		if ((error = _rpc_message_recv_bytes(message, dummy, (int)array_size)) < 0)
		  return error;
	  }
	} else {
	  const uint32_t max_elems = (array_type == RPC_TYPE_STRING)
		  ? (MAX_RPC_ARRAY_BYTES / (uint32_t)sizeof(char *))
		  : (MAX_RPC_ARRAY_BYTES / 4u);
	  if (array_size > max_elems)
		return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
	  for (i = 0; i < array_size; i++) {
		if ((error = rpc_message_skip_arg(message, array_type)) < 0)
		  return error;
	  }
	}
	break;
  }
  default:
	fprintf(stderr, "unknown arg type %d to receive\n", type);
	break;
  }
  return error;
}

// Drain remaining argument tokens starting at `tag` through RPC_MESSAGE_END
// so persistent connections stay frame-synchronized after argument errors.
static int rpc_message_drain_to_end(rpc_connection_t *connection, rpc_message_t *message, int32_t tag)
{
  while (tag != RPC_MESSAGE_END) {
	int error = rpc_message_skip_arg(message, tag);
	if (error != RPC_ERROR_NO_ERROR)
	  return error;
	error = rpc_message_recv_int32(message, &tag);
	if (error != RPC_ERROR_NO_ERROR)
	  return error;
  }
  connection->consumed_end = 1;
  return RPC_ERROR_NO_ERROR;
}

// Dispatch message received in the server loop
int rpc_dispatch(rpc_connection_t *connection)
{
  if (connection == NULL)
	return RPC_ERROR_CONNECTION_NULL;

  rpc_message_t message;
  rpc_message_init(&message, connection);
  connection->consumed_end = 0;

  int32_t method, value, ret = RPC_MESSAGE_FAILURE;
  if (rpc_message_recv_int32(&message, &value) != RPC_ERROR_NO_ERROR ||
	  value != RPC_MESSAGE_START)
	return ret;

  D(bug("receiving message\n"));
  if (rpc_message_recv_int32(&message, &method) == RPC_ERROR_NO_ERROR) {
	// Central per-dispatch peer gate (same rule as `console_frame.rs`): enforce peer credentials
	// before any handler reads arguments or mutates emulator state.
	if (connection->authorize_callback &&
		connection->authorize_callback(connection) <= 0) {
	  connection->consumed_end = 0;
	  rpc_message_send_int32(&message, RPC_MESSAGE_FAILURE);
	  rpc_message_flush(&message);
	  return RPC_ERROR_GENERIC;
	}
	if (connection->callbacks != NULL) {
	  int i;
	  for (i = 0; i < connection->n_callbacks; i++) {
		if (connection->callbacks[i].id == method) {
		  connection->consumed_end = 0;
		  if (connection->callbacks[i].callback) {
			const int cb_ret = connection->callbacks[i].callback(connection);
			if (cb_ret == RPC_DEFERRED_REPLY) {
			  if (connection->consumed_end ||
				  (rpc_message_recv_int32(&message, &value) == RPC_ERROR_NO_ERROR && value == RPC_MESSAGE_END)) {
				connection->consumed_end = 0;
				return method;
			  }
			  // Deferred handler did not end cleanly at RPC_MESSAGE_END; fail instead of handing off.
			  ret = RPC_MESSAGE_FAILURE;
			} else if (cb_ret == RPC_ERROR_NO_ERROR) {
			  if (connection->consumed_end ||
				  (rpc_message_recv_int32(&message, &value) == RPC_ERROR_NO_ERROR && value == RPC_MESSAGE_END))
				ret = RPC_MESSAGE_ACK;
			  else {
				fprintf(stderr, "corrupted message handler %d\n", method);
				for (;;) {
				  if (rpc_message_skip_arg(&message, value) != RPC_ERROR_NO_ERROR)
					break;
				  if (rpc_message_recv_int32(&message, &value) != RPC_ERROR_NO_ERROR)
					break;
				  if (value == RPC_MESSAGE_END)
					break;
				}
			  }
			}
		  }
		  break;
		}
	  }
	}
  }
  connection->consumed_end = 0;
  rpc_message_send_int32(&message, ret);
  rpc_message_flush(&message);
  D(bug("  -- message received\n"));
  return ret == RPC_MESSAGE_ACK ? method : ret;
}


/* ====================================================================== */
/* === Method Callbacks Handling                                      === */
/* ====================================================================== */

int rpc_set_peer_authorize_callback(rpc_connection_t *connection, rpc_peer_authorize_callback_t callback)
{
  if (connection == NULL)
	return RPC_ERROR_CONNECTION_NULL;
  if (connection->type != RPC_CONNECTION_SERVER)
	return RPC_ERROR_CONNECTION_TYPE_MISMATCH;
  connection->authorize_callback = callback;
  return RPC_ERROR_NO_ERROR;
}

// Add a user-defined method callback (server side)
static int rpc_method_add_callback(rpc_connection_t *connection, const rpc_method_descriptor_t *desc)
{
  const int N_ENTRIES_ALLOC = 8;
  int i;

  // pre-allocate up to N_ENTRIES_ALLOC entries
  if (connection->callbacks == NULL) {
	if ((connection->callbacks = (rpc_method_descriptor_t *)calloc(N_ENTRIES_ALLOC, sizeof(connection->callbacks[0]))) == NULL)
	  return RPC_ERROR_NO_MEMORY;
	connection->n_callbacks = N_ENTRIES_ALLOC;
  }

  // look for a free slot
  for (i = connection->n_callbacks - 1; i >= 0; i--) {
	if (connection->callbacks[i].callback == NULL)
	  break;
  }

  // none found, reallocate
  if (i < 0) {
	if ((connection->callbacks = (rpc_method_descriptor_t *)realloc(connection->callbacks, (connection->n_callbacks + N_ENTRIES_ALLOC) * sizeof(connection->callbacks[0]))) == NULL)
	  return RPC_ERROR_NO_MEMORY;
	i = connection->n_callbacks;
	memset(&connection->callbacks[i], 0, N_ENTRIES_ALLOC * sizeof(connection->callbacks[0]));
	connection->n_callbacks += N_ENTRIES_ALLOC;
  }

  D(bug("rpc_method_add_callback for method %d in slot %d\n", desc->id, i));
  connection->callbacks[i] = *desc;
  return RPC_ERROR_NO_ERROR;
}

// Add user-defined method callbacks (server side)
int rpc_method_add_callbacks(rpc_connection_t *connection, const rpc_method_descriptor_t *descs, int n_descs)
{
  D(bug("rpc_method_add_callbacks\n"));

  if (connection == NULL)
	return RPC_ERROR_CONNECTION_NULL;
  if (connection->type != RPC_CONNECTION_SERVER)
	return RPC_ERROR_CONNECTION_TYPE_MISMATCH;

  while (--n_descs >= 0) {
	int error = rpc_method_add_callback(connection, &descs[n_descs]);
	if (error != RPC_ERROR_NO_ERROR)
	  return error;
  }

  return RPC_ERROR_NO_ERROR;
}

// Remove a user-defined method callback (common code)
int rpc_method_remove_callback_id(rpc_connection_t *connection, int id)
{
  D(bug("rpc_method_remove_callback_id\n"));

  if (connection->callbacks) {
	int i;
	for (i = 0; i < connection->n_callbacks; i++) {
	  if (connection->callbacks[i].id == id) {
		connection->callbacks[i].callback = NULL;
		return RPC_ERROR_NO_ERROR;
	  }
	}
  }

  return RPC_ERROR_GENERIC;
}

// Remove user-defined method callbacks (server side)
int rpc_method_remove_callbacks(rpc_connection_t *connection, const rpc_method_descriptor_t *callbacks, int n_callbacks)
{
  D(bug("rpc_method_remove_callbacks\n"));

  if (connection == NULL)
	return RPC_ERROR_CONNECTION_NULL;
  if (connection->type != RPC_CONNECTION_SERVER)
	return RPC_ERROR_CONNECTION_TYPE_MISMATCH;

  while (--n_callbacks >= 0) {
	int error = rpc_method_remove_callback_id(connection, callbacks[n_callbacks].id);
	if (error != RPC_ERROR_NO_ERROR)
	  return error;
  }

  return RPC_ERROR_NO_ERROR;
}


/* ====================================================================== */
/* === Remote Procedure Call (method invocation)                      === */
/* ====================================================================== */

// Invoke remote procedure (client side)
int rpc_method_invoke(rpc_connection_t *connection, int method, ...)
{
  D(bug("rpc_method_invoke method=%d\n", method));

  rpc_message_t message;
  int error;
  va_list args;

  if (connection == NULL)
	return RPC_ERROR_CONNECTION_NULL;
  if (connection->type != RPC_CONNECTION_CLIENT)
	return RPC_ERROR_CONNECTION_TYPE_MISMATCH;

  rpc_message_init(&message, connection);
  error = rpc_message_send_int32(&message, RPC_MESSAGE_START);
  if (error != RPC_ERROR_NO_ERROR)
	return error;
  error = rpc_message_send_int32(&message, method);
  if (error != RPC_ERROR_NO_ERROR)
	return error;
  va_start(args, method);
  error = rpc_message_send_args(&message, args);
  va_end(args);
  if (error != RPC_ERROR_NO_ERROR)
	return error;
  error = rpc_message_send_int32(&message, RPC_MESSAGE_END);
  if (error != RPC_ERROR_NO_ERROR)
	return error;
  error = rpc_message_flush(&message);
  if (error != RPC_ERROR_NO_ERROR)
	return error;
  return RPC_ERROR_NO_ERROR;
}

// Retrieve procedure arguments (server side)
int rpc_method_get_args(rpc_connection_t *connection, ...)
{
  D(bug("rpc_method_get_args\n"));

  int error;
  va_list args;
  rpc_message_t message;

  if (connection == NULL)
	return RPC_ERROR_CONNECTION_NULL;
  if (connection->type != RPC_CONNECTION_SERVER)
	return RPC_ERROR_CONNECTION_TYPE_MISMATCH;

  rpc_message_init(&message, connection);
  va_start(args, connection);
  error = rpc_message_recv_args(&message, args);
  va_end(args);

  return error;
}

// Validate the complete empty argument frame before a handler publishes state.
// rpc_method_get_args(..., RPC_TYPE_INVALID) leaves END validation to dispatch,
// which is too late for state that must already be visible when its ACK is sent.
int rpc_method_get_no_args(rpc_connection_t *connection)
{
  if (connection == NULL)
    return RPC_ERROR_CONNECTION_NULL;
  if (connection->type != RPC_CONNECTION_SERVER)
    return RPC_ERROR_CONNECTION_TYPE_MISMATCH;
  rpc_message_t message;
  rpc_message_init(&message, connection);
  int32_t tag = 0;
  const int error = rpc_message_recv_int32(&message, &tag);
  if (error != RPC_ERROR_NO_ERROR)
    return error;
  if (tag != RPC_MESSAGE_END) {
    rpc_message_drain_to_end(connection, &message, tag);
    return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
  }
  connection->consumed_end = 1;
  return RPC_ERROR_NO_ERROR;
}

// Retrieve a single optional string argument (server side) and verify that
// RPC_MESSAGE_END follows immediately:
// - 0 args ([END]) or 1 string arg ([STRING, s, END]): consumes END, sets
//   connection->consumed_end = 1, and returns RPC_ERROR_NO_ERROR.
// - non-string or 2+ args: drains remaining tokens through RPC_MESSAGE_END so a
//   persistent connection stays aligned, and returns RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH
//   before the handler executes or transmits a REPLY.
int rpc_method_get_optional_string_arg(rpc_connection_t *connection, char **ret)
{
  D(bug("rpc_method_get_optional_string_arg\n"));

  if (ret)
	*ret = NULL;
  if (connection == NULL)
	return RPC_ERROR_CONNECTION_NULL;
  if (connection->type != RPC_CONNECTION_SERVER)
	return RPC_ERROR_CONNECTION_TYPE_MISMATCH;

  rpc_message_t message;
  rpc_message_init(&message, connection);

  int32_t tag = 0;
  int error = rpc_message_recv_int32(&message, &tag);
  if (error != RPC_ERROR_NO_ERROR)
	return error;
  if (tag == RPC_MESSAGE_END) {
	connection->consumed_end = 1;
	return RPC_ERROR_NO_ERROR;
  }
  if (tag != RPC_TYPE_STRING) {
	rpc_message_drain_to_end(connection, &message, tag);
	return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
  }

  char *str = NULL;
  error = rpc_message_recv_string(&message, &str);
  if (error != RPC_ERROR_NO_ERROR)
	return error;

  int32_t next_tag = 0;
  error = rpc_message_recv_int32(&message, &next_tag);
  if (error != RPC_ERROR_NO_ERROR) {
	free(str);
	return error;
  }
  if (next_tag != RPC_MESSAGE_END) {
	free(str);
	rpc_message_drain_to_end(connection, &message, next_tag);
	return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
  }

  connection->consumed_end = 1;
  if (ret)
	*ret = str;
  else
	free(str);
  return RPC_ERROR_NO_ERROR;
}

// One REQUIRED bounded printable-ASCII string, validated through END before
// publication. No allocation, no C-prefix truncation: embedded NUL/control/high
// bytes and oversized bodies are rejected after draining their complete frame.
// This is opt-in for small host controls; legacy string decoding is unchanged.
int rpc_method_get_ascii_arg(rpc_connection_t *connection, char *out, int capacity)
{
  if (!connection) return RPC_ERROR_CONNECTION_NULL;
  if (connection->type != RPC_CONNECTION_SERVER) return RPC_ERROR_CONNECTION_TYPE_MISMATCH;
  if (!out || capacity < 1) return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
  out[0] = 0;
  rpc_message_t message;
  rpc_message_init(&message, connection);
  int32_t tag = 0;
  int error = rpc_message_recv_int32(&message, &tag);
  if (error != RPC_ERROR_NO_ERROR) return error;
  if (tag != RPC_TYPE_STRING) {
    rpc_message_drain_to_end(connection, &message, tag);
    return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
  }
  int32_t length = 0;
  error = rpc_message_recv_int32(&message, &length);
  if (error != RPC_ERROR_NO_ERROR) return error;
  bool valid = length > 0 && length < capacity;
  unsigned char chunk[128];
  int32_t remaining = length > 0 ? length : 0;
  int offset = 0;
  while (remaining > 0) {
    const int count = remaining > (int)sizeof(chunk) ? (int)sizeof(chunk) : remaining;
    error = _rpc_message_recv_bytes(&message, chunk, count);
    if (error != RPC_ERROR_NO_ERROR) return error;
    if (valid) {
      for (int i = 0; i < count; ++i) {
        if (chunk[i] < 32 || chunk[i] > 126) valid = false;
        out[offset + i] = (char)chunk[i];
      }
      offset += count;
    }
    remaining -= count;
  }
  error = rpc_message_recv_int32(&message, &tag);
  if (error != RPC_ERROR_NO_ERROR) return error;
  if (tag != RPC_MESSAGE_END) {
    rpc_message_drain_to_end(connection, &message, tag);
    out[0] = 0;
    return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;
  }
  connection->consumed_end = 1;
  if (!valid) { out[0] = 0; return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH; }
  out[offset] = 0;
  return RPC_ERROR_NO_ERROR;
}

// Wait for a reply from the remote procedure (client side)
int rpc_method_wait_for_reply(rpc_connection_t *connection, ...)
{
  D(bug("rpc_method_wait_for_reply\n"));

  int error, type;
  int32_t ret;
  va_list args;
  rpc_message_t message;

  if (connection == NULL)
	return RPC_ERROR_CONNECTION_NULL;
  if (connection->type != RPC_CONNECTION_CLIENT)
	return RPC_ERROR_CONNECTION_TYPE_MISMATCH;

  rpc_connection_set_status(connection, RPC_STATUS_BUSY);

  rpc_message_init(&message, connection);
  va_start(args, connection);
  type = va_arg(args, int);
  va_end(args);

  if (type != RPC_TYPE_INVALID) {
	error = rpc_message_recv_int32(&message, &ret);
	if (error != RPC_ERROR_NO_ERROR)
	  return_error(error);
	if (ret != RPC_MESSAGE_REPLY) {
	  D(bug("TRUNCATED 1 [%d]\n", ret));
	  return_error(RPC_ERROR_MESSAGE_TRUNCATED);
	}
	va_start(args, connection);
	error = rpc_message_recv_args(&message, args);
	va_end(args);
	if (error != RPC_ERROR_NO_ERROR)
	  return_error(error);
	error = rpc_message_recv_int32(&message, &ret);
	if (error != RPC_ERROR_NO_ERROR)
	  return_error(error);
	if (ret != RPC_MESSAGE_END) {
	  D(bug("TRUNCATED 2 [%d]\n", ret));
	  return_error(RPC_ERROR_MESSAGE_TRUNCATED);
	}
  }

  error = rpc_message_recv_int32(&message, &ret);
  if (error != RPC_ERROR_NO_ERROR)
	return_error(error);
  if (ret != RPC_MESSAGE_ACK) {
	D(bug("TRUNCATED 3 [%d]\n", ret));
	return_error(RPC_ERROR_MESSAGE_TRUNCATED);
  }

  return_error(RPC_ERROR_NO_ERROR);

 do_return:
  rpc_connection_set_status(connection, RPC_STATUS_IDLE);
  return error;
}

// Send a reply to the client (server side)
int rpc_method_send_reply(rpc_connection_t *connection, ...)
{
  D(bug("rpc_method_send_reply\n"));

  rpc_message_t message;
  int error;
  va_list args;

  if (connection == NULL)
	return RPC_ERROR_GENERIC;
  if (connection->type != RPC_CONNECTION_SERVER)
	return RPC_ERROR_GENERIC;

  rpc_message_init(&message, connection);
  error = rpc_message_send_int32(&message, RPC_MESSAGE_REPLY);
  if (error != RPC_ERROR_NO_ERROR)
	return error;
  va_start(args, connection);
  error = rpc_message_send_args(&message, args);
  va_end(args);
  if (error != RPC_ERROR_NO_ERROR)
	return error;
  error = rpc_message_send_int32(&message, RPC_MESSAGE_END);
  if (error != RPC_ERROR_NO_ERROR)
	return error;
  error = rpc_message_flush(&message);
  if (error != RPC_ERROR_NO_ERROR)
	return error;
  return RPC_ERROR_NO_ERROR;
}

int rpc_method_send_ack(rpc_connection_t *connection)
{
  if (connection == NULL)
	return RPC_ERROR_CONNECTION_NULL;
  if (connection->type != RPC_CONNECTION_SERVER)
	return RPC_ERROR_CONNECTION_TYPE_MISMATCH;
  rpc_message_t message;
  rpc_message_init(&message, connection);
  const int error = rpc_message_send_int32(&message, RPC_MESSAGE_ACK);
  if (error != RPC_ERROR_NO_ERROR)
	return error;
  return rpc_message_flush(&message);
}
