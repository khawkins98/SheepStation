"""Persistent-connection framing tests for rpc_method_get_optional_string_arg."""

from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
RPC_CPP = ROOT / "SheepShaver/src/Unix/rpc_unix.cpp"
RPC_DIR = ROOT / "SheepShaver/src/Unix"

SYSDEPS_H = """#ifndef TEST_SYSDEPS_H
#define TEST_SYSDEPS_H
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#endif
"""

DEBUG_H = """#ifndef TEST_DEBUG_H
#define TEST_DEBUG_H
#define bug(...) do {} while (0)
#if DEBUG
#define D(x) x
#else
#define D(x)
#endif
#endif
"""

TEST_CPP = """#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "rpc_unix.cpp"

namespace {

static std::atomic<int> g_handler_calls{0};
static std::string g_last_nonce;
static std::string g_next_reply;

static int test_handle_ui_snapshot(rpc_connection_t *conn) {
    char *caller_nonce = NULL;
    int err = rpc_method_get_optional_string_arg(conn, &caller_nonce);
    if (err != RPC_ERROR_NO_ERROR) {
        free(caller_nonce);
        return err;
    }
    g_handler_calls.fetch_add(1, std::memory_order_relaxed);
    g_last_nonce = caller_nonce ? caller_nonce : "(null)";
    free(caller_nonce);
    return rpc_method_send_reply(conn, RPC_TYPE_STRING, g_next_reply.c_str(), RPC_TYPE_INVALID);
}

static void send_i32(int fd, int32_t v) {
    uint32_t net = htonl((uint32_t)v);
    const uint8_t *p = (const uint8_t *)&net;
    size_t sent = 0;
    while (sent < sizeof(net)) {
        ssize_t n = send(fd, p + sent, sizeof(net) - sent, 0);
        assert(n > 0);
        sent += (size_t)n;
    }
}

static void send_bytes(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, p + sent, len - sent, 0);
        assert(n > 0);
        sent += (size_t)n;
    }
}

static void send_string_arg(int fd, const std::string &s) {
    send_i32(fd, RPC_TYPE_STRING);
    send_i32(fd, (int32_t)s.size());
    if (!s.empty()) {
        send_bytes(fd, s.data(), s.size());
    }
}

static int32_t recv_i32(int fd) {
    uint32_t net = 0;
    uint8_t *p = (uint8_t *)&net;
    size_t got = 0;
    while (got < sizeof(net)) {
        ssize_t n = recv(fd, p + got, sizeof(net) - got, 0);
        assert(n > 0);
        got += (size_t)n;
    }
    return (int32_t)ntohl(net);
}

static std::string recv_string_payload(int fd) {
    int32_t len = recv_i32(fd);
    assert(len >= 0);
    std::string out((size_t)len, '\\0');
    size_t got = 0;
    while (got < (size_t)len) {
        ssize_t n = recv(fd, &out[got], (size_t)len - got, 0);
        assert(n > 0);
        got += (size_t)n;
    }
    return out;
}

static std::string expect_ok_reply(int fd) {
    int32_t marker = recv_i32(fd);
    assert(marker == RPC_MESSAGE_REPLY);
    int32_t ty = recv_i32(fd);
    assert(ty == RPC_TYPE_STRING);
    std::string body = recv_string_payload(fd);
    int32_t end_m = recv_i32(fd);
    assert(end_m == RPC_MESSAGE_END);
    int32_t ack_m = recv_i32(fd);
    assert(ack_m == RPC_MESSAGE_ACK);
    return body;
}

}  // namespace

int main() {
    int sv[2] = {-1, -1};
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);

    rpc_connection_t *srv = (rpc_connection_t *)calloc(1, sizeof(rpc_connection_t));
    assert(srv != NULL);
    srv->type = RPC_CONNECTION_SERVER;
    srv->status = RPC_STATUS_IDLE;
    srv->socket = sv[0];
    srv->server_socket = -1;

    static const rpc_method_descriptor_t descs[] = {
        { RPC_METHOD_UI_SNAPSHOT, test_handle_ui_snapshot },
    };
    assert(rpc_method_add_callbacks(srv, descs, 1) == RPC_ERROR_NO_ERROR);

    const std::string big_payload(32768, 'X');
    std::vector<int> dispatch_results;
    std::thread server_thread([&]() {
        // Expect exactly 8 dispatches on the single persistent socketpair connection.
        for (int i = 0; i < 8; i++) {
            dispatch_results.push_back(rpc_dispatch(srv));
        }
    });

    int cli = sv[1];

    // 1. 0 args: [START, 17, END]
    g_next_reply = "{\\"nonce\\":\\"rpc-1\\"}";
    send_i32(cli, RPC_MESSAGE_START);
    send_i32(cli, RPC_METHOD_UI_SNAPSHOT);
    send_i32(cli, RPC_MESSAGE_END);
    assert(expect_ok_reply(cli) == g_next_reply);
    assert(g_handler_calls.load() == 1);
    assert(g_last_nonce == "(null)");

    // 2. 1 string arg + >16 KiB reply: [START, 17, STRING, "nonce-1", END]
    g_next_reply = "{\\"nonce\\":\\"nonce-1\\",\\"pad\\":\\"" + big_payload + "\\"}";
    send_i32(cli, RPC_MESSAGE_START);
    send_i32(cli, RPC_METHOD_UI_SNAPSHOT);
    send_string_arg(cli, "nonce-1");
    send_i32(cli, RPC_MESSAGE_END);
    std::string r2 = expect_ok_reply(cli);
    assert(r2.size() > 32768 && r2 == g_next_reply);
    assert(g_handler_calls.load() == 2);
    assert(g_last_nonce == "nonce-1");

    // 3. 1 non-string arg -> RPC_MESSAGE_FAILURE, handler does NOT run, stream stays synced
    send_i32(cli, RPC_MESSAGE_START);
    send_i32(cli, RPC_METHOD_UI_SNAPSHOT);
    send_i32(cli, RPC_TYPE_INT32);
    send_i32(cli, 42);
    send_i32(cli, RPC_MESSAGE_END);
    assert(recv_i32(cli) == RPC_MESSAGE_FAILURE);
    assert(g_handler_calls.load() == 2);

    // 3b. Next valid request on the SAME persistent connection succeeds
    g_next_reply = "{\\"nonce\\":\\"after-nonstring\\"}";
    send_i32(cli, RPC_MESSAGE_START);
    send_i32(cli, RPC_METHOD_UI_SNAPSHOT);
    send_string_arg(cli, "after-nonstring");
    send_i32(cli, RPC_MESSAGE_END);
    assert(expect_ok_reply(cli) == g_next_reply);
    assert(g_handler_calls.load() == 3);
    assert(g_last_nonce == "after-nonstring");

    // 4. 2 args -> RPC_MESSAGE_FAILURE WITHOUT executing handler/reply, stream stays synced
    send_i32(cli, RPC_MESSAGE_START);
    send_i32(cli, RPC_METHOD_UI_SNAPSHOT);
    send_string_arg(cli, "n");
    send_i32(cli, RPC_TYPE_INT32);
    send_i32(cli, 42);
    send_i32(cli, RPC_MESSAGE_END);
    assert(recv_i32(cli) == RPC_MESSAGE_FAILURE);
    assert(g_handler_calls.load() == 3);

    // 4b. Next valid request on the SAME persistent connection succeeds
    g_next_reply = "{\\"nonce\\":\\"after-two-args\\"}";
    send_i32(cli, RPC_MESSAGE_START);
    send_i32(cli, RPC_METHOD_UI_SNAPSHOT);
    send_i32(cli, RPC_MESSAGE_END);
    assert(expect_ok_reply(cli) == g_next_reply);
    assert(g_handler_calls.load() == 4);
    assert(g_last_nonce == "(null)");

    // 5. 2 args with trailing CHAR array -> RPC_MESSAGE_FAILURE, stream stays synced
    send_i32(cli, RPC_MESSAGE_START);
    send_i32(cli, RPC_METHOD_UI_SNAPSHOT);
    send_string_arg(cli, "n2");
    send_i32(cli, RPC_TYPE_ARRAY);
    send_i32(cli, RPC_TYPE_CHAR);
    send_i32(cli, 4);
    send_bytes(cli, "wxyz", 4);
    send_i32(cli, RPC_MESSAGE_END);
    assert(recv_i32(cli) == RPC_MESSAGE_FAILURE);
    assert(g_handler_calls.load() == 4);

    // 6. Empty string 1-arg on the SAME persistent connection succeeds
    g_next_reply = "{\\"nonce\\":\\"empty-str\\"}";
    send_i32(cli, RPC_MESSAGE_START);
    send_i32(cli, RPC_METHOD_UI_SNAPSHOT);
    send_string_arg(cli, "");
    send_i32(cli, RPC_MESSAGE_END);
    assert(expect_ok_reply(cli) == g_next_reply);
    assert(g_handler_calls.load() == 5);
    assert(g_last_nonce == "(null)");

    server_thread.join();
    assert(dispatch_results.size() == 8);
    assert(dispatch_results[0] == RPC_METHOD_UI_SNAPSHOT);
    assert(dispatch_results[1] == RPC_METHOD_UI_SNAPSHOT);
    assert(dispatch_results[2] == RPC_MESSAGE_FAILURE);
    assert(dispatch_results[3] == RPC_METHOD_UI_SNAPSHOT);
    assert(dispatch_results[4] == RPC_MESSAGE_FAILURE);
    assert(dispatch_results[5] == RPC_METHOD_UI_SNAPSHOT);
    assert(dispatch_results[6] == RPC_MESSAGE_FAILURE);
    assert(dispatch_results[7] == RPC_METHOD_UI_SNAPSHOT);

    close(cli);
    rpc_exit(srv);
    printf("PASS\\n");
    return 0;
}
"""


class RpcOptionalArgTest(unittest.TestCase):
    def test_persistent_socketpair_framing(self):
        with tempfile.TemporaryDirectory(prefix="rpc-optional-arg-") as tmpdir:
            tmp = Path(tmpdir)
            (tmp / "sysdeps.h").write_text(SYSDEPS_H, encoding="utf-8")
            (tmp / "debug.h").write_text(DEBUG_H, encoding="utf-8")
            shutil.copy2(RPC_CPP, tmp / "rpc_unix.cpp")
            shutil.copy2(RPC_DIR / "rpc.h", tmp / "rpc.h")
            cpp = tmp / "test_rpc_optional_arg.cpp"
            exe = tmp / "test_rpc_optional_arg"
            cpp.write_text(TEST_CPP, encoding="utf-8")

            build = subprocess.run(
                [
                    "c++",
                    "-std=c++17",
                    "-Wall",
                    "-Wextra",
                    "-pthread",
                    "-I",
                    str(tmp),
                    str(cpp),
                    "-o",
                    str(exe),
                ],
                capture_output=True,
                text=True,
                check=False, timeout=120,
            )
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)

            run = subprocess.run([str(exe)], capture_output=True, text=True, check=False, timeout=30)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            self.assertIn("PASS", run.stdout)


if __name__ == "__main__":
    unittest.main(verbosity=2)
