// LibFuzzer + ASan harness for shared/slirp's `slirp_input`.
// Technique reference: SavantEnvs/macemu `274123c42cc5069fef65ecc100960e5a54ff3621`
// (`mayhem/slirp/slirp_input_fuzz.c`, authored by `fas-devbot`; written fresh here).

#include <cstddef>
#include <cstdint>
#include <unistd.h>

extern "C" {
#include "slirp.h"
#include "libslirp.h"
#include "socket.h"
#include "udp.h"
#include "tcp_timer.h"

int slirp_can_output(void)
{
    return 1;
}

void slirp_output(const uint8_t * /*pkt*/, int /*pkt_len*/)
{
}

// Stub out host LPD service attach and prefs lookup so fuzzing slirp never
// spawns host subprocesses, creates spool dirs, or touches host prefs.
int host_service_attach(uint32_t /*faddr*/, uint16_t /*fport*/,
                        uint32_t /*special_addr*/, unsigned /*alias_lastbyte*/)
{
    return -1;
}

const char *PrefsFindStringC(const char * /*name*/, int /*index*/)
{
    return nullptr;
}
}  // extern "C"

namespace {

bool ensure_slirp_init()
{
    static const bool ok = (slirp_init() == 0);
    return ok;
}

void drain_socket_list(struct socket *head)
{
    struct socket *so = head->so_next;
    while (so != head) {
        struct socket *next = so->so_next;
        if (so->s >= 0) {
            close(so->s);
            so->s = -1;
        }
        sofree(so);
        so = next;
    }
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (!ensure_slirp_init() || !data || size == 0 || size > 4096)
        return 0;

    slirp_input(data, static_cast<int>(size));
    if_start();

    // Reclaim any sockets or queued fragment/timer state so millions of fuzz inputs
    // remain deterministic and never exhaust host file descriptors or mbufs.
    drain_socket_list(&tcb);
    drain_socket_list(&udb);
    ip_slowtimo();
    tcp_slowtimo();
    return 0;
}
