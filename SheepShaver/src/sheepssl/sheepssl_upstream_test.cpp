// Exercise the production ready and send callbacks without starting a network connection.
#include <Network/Network.h>
#include <cassert>
#include <cerrno>

static nw_connection_state_changed_handler_t state_handler;
static nw_endpoint_t remote;
static int sends;

static void start_offline(nw_connection_t conn)
{
    nw_parameters_t params = nw_connection_copy_parameters(conn);
    __block bool prohibited = false;
    nw_parameters_iterate_prohibited_interface_types(params, ^bool(nw_interface_type_t type) {
        if (type == nw_interface_type_loopback) prohibited = true;
        return true;
    });
    nw_release(params);
    assert(prohibited);
    state_handler(nw_connection_state_ready, nullptr);
    Block_release(state_handler);
}

static void fail_send(nw_connection_t, dispatch_data_t, nw_content_context_t, bool,
                      nw_connection_send_completion_t completion)
{
    ++sends;
    completion(reinterpret_cast<nw_error_t>(&sends)); // opaque to the stub below
}

#define nw_connection_set_state_changed_handler(conn, handler) state_handler = Block_copy(handler)
#define nw_connection_start start_offline
// Stand in for a retained path with a retained endpoint, consumed only by
// the matching copy stub and nw_release.
#define nw_connection_copy_current_path(conn) ((void)(conn), reinterpret_cast<nw_path_t>(nw_retain(remote)))
#define nw_path_copy_effective_remote_endpoint(path) static_cast<nw_endpoint_t>(nw_retain(remote))
#define nw_connection_receive(...) ((void)0)
#define nw_connection_send fail_send
#define nw_error_get_error_code(error) EPIPE
#include "sheepssl_upstream.cpp"

int main()
{
    using namespace sheepssl;
    assert(!remote_allowed(nullptr, false));
    for (const char *ip : {"127.0.0.2", "::1", "::ffff:127.0.0.1", "0.0.0.0", "0.1.2.3",
                           "::", "10.0.2.255", "::ffff:10.0.2.2", "192.0.2.1", "2001:db8::1"}) {
        remote = nw_endpoint_create_host(ip, "443");
        const sockaddr *addr = nw_endpoint_get_address(remote);
        assert(addr);
        const bool allowed = !strcmp(ip, "192.0.2.1") || !strcmp(ip, "2001:db8::1");
        assert(remote_allowed(addr, true) == (allowed || strstr(ip, "127.") || !strcmp(ip, "::1")));
        Upstream up;
        assert(up.connect("peer.example", "443", 500) == allowed);
        if (!allowed) {
            assert(up.error() == "io:bad-host");
        } else {
            sends = 0;
            assert(!up.send(std::string(Upstream::kTxHighWater + 1, 'x')));
            assert(!up.send("retry"));
            assert(sends == 1 && up.error() == "io:" + std::to_string(EPIPE));
        }
        nw_release(remote);
    }
}
