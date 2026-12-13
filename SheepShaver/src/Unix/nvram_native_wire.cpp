#include "nvram_native_wire.h"
#include "nvram_launch_owner.h"
#include "nvram_ofci_bridge.h"
#include "nvram_bank_checkpoint.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <atomic>
void RequestHostForceQuit();
extern "C" void NSSetFatalExitCode(int);
namespace ns_nvram {
namespace {
bool enabled=false, diagnostics=false, bad=false, handed=false, owner_admitted=false;
LaunchOptions options;
std::vector<std::string> retained_args; // argv strings remain mutable/alive through PrefsInit.
LaunchOwner owner;
std::unique_ptr<OfNvramBridge> bridge;
std::unique_ptr<BankCheckpoint> checkpoint;
std::atomic<BankCheckpoint *> published{nullptr}; // Counter object retained through atexit.
of_ci_context *context=nullptr; // Owned here when enabled; glue borrows until process exit.
TrampOfciFlatRam ram{};
void *backing=nullptr;
unsigned backing_size=0, page_size=0;
bool refuse(const char *why) {
    bad=true;std::fprintf(stderr,"[NVRAM-NATIVE-WIRE] REFUSED %s\n",why);
    NSSetFatalExitCode(70);if(context) RequestHostForceQuit();return false;
}
// #81: name the LaunchOwner check and error in the refusal, so an admission failure is
// diagnosable from the boot log ("launch owner admission check=<name> error=<code>").
bool admit_owner(const char *what) {
    const Error e=owner.open(options);
    if(e==Error::ok) return true;
    char why[160];
    std::snprintf(why,sizeof why,"%s check=%s error=%s",what,
        owner.refused_check()?owner.refused_check():"unnamed",launch_error_name(e));
    return refuse(why);
}
void execute(void *,void (*job)(void *),void *arg) {
    // OF invocation is serialized and waits for this safe executor to finish.
    std::thread worker(job,arg);worker.join();
}
void partition_witness() {
    Bytes logical;
    if(owner.borrow()->firmware_snapshot(logical)!=Error::ok) return;
    // Read-only CHRP header walk, not a claim that Trampoline found this offset.
    for(size_t at=0;at+16<=logical.size();) {
        const size_t n=(size_t(logical[at+2])<<8|logical[at+3])*16;
        if(n<16 || n>logical.size()-at) break;
        if(logical[at]==0xa0 && !std::memcmp(logical.data()+at+4,"APL,MacOS75",11))
            std::fprintf(stderr,"[NVRAM-NATIVE-WIRE] OF-snapshot APL,MacOS75 payload=%04zx\n",at+16);
        at+=n;
    }
}
int callback(of_ci_context *ctx,of_cell *cells) try {
    const char *service=reinterpret_cast<const char *>(uintptr_t(cells[0]));
    const bool quiesce=!std::strcmp(service,"quiesce");
    if(quiesce && (cells[1]!=0 || cells[2]!=0)) {refuse("quiesce schema");return -1;}
    if(quiesce && (bad || handed)) {refuse("repeated/failed handoff");return -1;}
    const int result=of_ci_callback(ctx,cells);
    if(!quiesce || result!=OF_CI_OK) return result;
    // quiesce has no output cohort. All prior synchronous NVRAM results have
    // been delivered before this call. Never seal merely because bytes exist.
    if(diagnostics) partition_witness();
    if(!of_ci_nvram_can_seal(ctx) || tramp_ofci_legacy_nvram_failed() ||
       owner.borrow()->seal_firmware()!=Error::ok) {
        refuse("firmware seal");return -1;
    }
    checkpoint.reset(new BankCheckpoint(*owner.borrow()));
    if(!checkpoint->start()) {refuse("checkpoint start");return -1;}
    if(!checkpoint->bind_wave1(backing,backing_size,page_size)) {
        refuse("checkpoint backing bind");return -1;
    }
    published.store(checkpoint.get(),std::memory_order_release);handed=true;
    if(diagnostics) std::fprintf(stderr,"[NVRAM-NATIVE-WIRE] HANDOFF OF->checkpoint banks=ff004000,ff006000\n");
    return result;
} catch(...) {refuse("handoff exception");return -1;}
}
bool native_wire_enabled() {return enabled;}
bool native_wire_failed() {return bad;}
bool native_wire_context_active() {return context!=nullptr;}
// #2975/#2985: SIGTERM on the native-wire lanes.  The first TERM sets exit status 143 and asks
// the CPU to unwind (RequestHostForceQuit), so Quit() runs its normal teardown, NVRAM drain and
// exit dumps.  A raw default-action TERM is ruled out: it can land in Quit()'s non-atomic
// in-place SaveXPRAM.
// Each FURTHER TERM is another RequestHostForceQuit (native_wire_further_sigterms).  Why: a
// first request seen while a nested routine runs is parked until that routine returns
// (#2975); if the routine never returns, a further request ends one nested level (#2983's
// rule in check_spcflags), so repeated TERMs walk the CPU back to depth 1 instead of leaving
// only the launcher's KILL.  This was unsafe before #2985: a TERM that arrived after the CPU
// unwound reached ns_request_cpu_exec_return() while Quit()'s exit_emul_ppc() deleted the
// CPU object, a use-after-free.  ns_request_cpu_exec_return() now goes through NsCpuRef
// (sheepshaver_glue.cpp), so a late TERM is a no-op on the CPU side.
// NOT established: that a boot ever needs more than one TERM (no parked boot is on record),
// or anything about the non-native-wire route (#2971 ns_term_route.h, which still ends the
// process by SIGTERM on the first signal).
bool native_wire_handle_sigterm() {
    if(!enabled)return false;
    NSSetFatalExitCode(143);RequestHostForceQuit();return true; // Normal sigwait thread, never a signal handler.
}
void native_wire_further_sigterms(const sigset_t *set) {
    // Bounded by construction: sigwait blocks until the next TERM, so no busy loop, and this
    // detached thread ends with the process.  Only the request is repeated, never a kill.
    for(unsigned n=2;;++n) {
        int sig=0;
        if(sigwait(set,&sig)!=0) return; // Only an invalid set fails; do not spin on it.
        if(sig!=SIGTERM) {--n;continue;}
        std::fprintf(stderr,"[HOST-QUIT] SIGTERM %u on the native-wire thread; requesting another CPU unwind\n",n);
        NSSetFatalExitCode(143);RequestHostForceQuit();
    }
}
// Reporting must not be a prerequisite for the device or its durable drain.
// Quiet product launches skip even the counter-report lock/poll, while failures
// still use the unconditional refusal and checkpoint-drain error paths.
void native_wire_poll() {if(diagnostics) if(auto *p=published.load(std::memory_order_acquire))p->report_live(stderr,"cpu-poll");}
void native_wire_report() {if(auto *p=published.exchange(nullptr,std::memory_order_acq_rel)) if(diagnostics) {p->report_live(stderr,"exit");p->report_reads(stderr);}}

bool native_wire_parse(int &argc,char **argv) {
    const char *flag=std::getenv("NS_NVRAM_NATIVE_WIRE");
    if(flag && std::strcmp(flag,"0") && std::strcmp(flag,"1")) return refuse("switch must be 0 or 1");
    enabled=flag && !std::strcmp(flag,"1");
    const char *diag=std::getenv("NS_NVRAM_NATIVE_WIRE_DIAG");
    if(diag && std::strcmp(diag,"0") && std::strcmp(diag,"1")) return refuse("diagnostics must be 0 or 1");
    diagnostics=diag && !std::strcmp(diag,"1");
    if(diagnostics && !enabled) return refuse("diagnostics require wire");
    const char *genesis=std::getenv("NS_NVRAM_NATIVE_WIRE_GENESIS");
    if(genesis && (!enabled || std::strcmp(genesis,"erased"))) return refuse("genesis requires wire and erased");
    std::vector<std::string> args;for(int i=1;i<argc;++i) args.emplace_back(argv[i]);
    std::vector<std::string> remaining;
    const Error decoded=parse_launch_options(args,options,remaining);
    if(!enabled) return decoded==Error::missing || refuse("NVRAM options require switch");
    if(decoded!=Error::ok) return refuse("complete typed launch options required");
    options.erased_genesis=genesis!=nullptr;
    if(options.erased_genesis) std::fputs("[NVRAM-NATIVE-WIRE] GENESIS erased diagnostic; invalid checkpoints volatile\n",stderr);
    // #3360 Stage 3: NewWorld Restart runs in-process (same PID) and resets the
    // checkpoint/OF session via native_wire_reset_for_restart().
    std::fprintf(stderr,"[NVRAM-NATIVE-WIRE] config diagnostics=%u\n",unsigned(diagnostics));
    // Diagnostic policy is separate from functional ownership/cutover. In the
    // quiet lane leave caller instruments untouched, including explicit zeros;
    // setting them here would make product behavior depend on observer setup.
    if(diagnostics) {
    // Existing probes supply executed DR registers and CI call chronology.
    // Preserve an explicit DR target so diagnostics can observe another boundary;
    // the wire default only witnesses service publication, not every consumer.
    const char *probe=std::getenv("NS_PROBE_68K");
    if(!probe && setenv("NS_PROBE_68K","0x50007792:8@a0,a4",0)) return refuse("probe setup");
    std::fprintf(stderr,"[NVRAM-NATIVE-WIRE] NS_PROBE_68K source=%s value=%s\n",
        probe?"caller":"default",std::getenv("NS_PROBE_68K"));
    const char *names[]={"NS_PROBE_68K_ALLBANDS","NS_M18_OFCI_TRACE"};
    const char *values[]={"1","1"};
    for(unsigned i=0;i<2;++i) {
        const char *v=std::getenv(names[i]);
        if(v && std::strcmp(v,values[i])) return refuse("conflicting passive probe");
        if(setenv(names[i],values[i],0)) return refuse("probe setup");
    }
    }
    retained_args=std::move(remaining);
    int out=1;for(auto &arg:retained_args) argv[out++]=&arg[0];
    argc=out;argv[out]=nullptr;return true;
}
void native_wire_backing(void *host,unsigned size,unsigned page) {
    if(enabled) {backing=host;backing_size=size;page_size=page;}
}
of_ci_context *native_wire_create(bool exact,const TrampOfciFlatRam &flat) try {
    if(!enabled) return of_ci_create_core99();
    if(bad || context || !exact || !backing || !flat.host || !flat.size) {
        refuse("exact v02.28/one launch/actual allocations required");return nullptr;
    }
    if(!owner_admitted) {
        if(!admit_owner("launch owner admission")) return nullptr;
        owner_admitted=true;
        // The authentic raw-hardware carrier is a matcher hypothesis. Only the
        // guest may import its ROM parcel and publish the native service.
        std::fprintf(stderr,"[NVRAM-NATIVE-WIRE] OWNER admitted generation=%llu raw-hardware carrier\n",
            (unsigned long long)owner.snapshot()->generation);
    }
    ram=flat;bridge.reset(new OfNvramBridge(*owner.borrow()));
    const auto backend=bridge->callbacks(nullptr,execute);
    context=of_ci_create_core99_nvram_legacy_wire(&backend);
    if(!context) {refuse("legacy constructor");return nullptr;}
    return context;
} catch(...) {refuse("creator exception");return nullptr;}
bool native_wire_bind(of_ci_context *ctx) {
    if(!enabled) {ns_ofci_shim_bind(ctx,of_ci_callback);return true;}
    return (ctx==context && ns_ofci_shim_bind_legacy_nvram(ctx,&ram,callback)) || refuse("shim bind");
}
bool native_wire_save_banks(std::vector<uint8_t> *out) try {
    if(!enabled) {
        if(out) out->clear();
        return true;
    }
    if(!out || bad || !owner_admitted || !owner.borrow()) {
        return refuse("snapshot save on uninitialized/failed native wire");
    }
    if(owner.borrow()->phase()==DurableFlash::Phase::checkpoint) {
        out->resize(parameter_bytes);
        if(!owner.borrow()->checkpoint_copy(out->data())) {
            return refuse("checkpoint copy for snapshot save");
        }
        return true;
    }
    auto snap=owner.snapshot();
    if(!snap || snap->payload.size()!=parameter_payload_bytes) {
        return refuse("firmware snapshot unavailable for snapshot save");
    }
    out->assign(snap->payload.begin()+context_digest_bytes,snap->payload.end());
    return true;
} catch(...) {return refuse("native wire save exception");}
bool native_wire_restore_active_bank(const uint8_t *banks, size_t banks_len) try {
    if(!enabled) {
        if(banks && banks_len > 0) {
            return refuse("snapshot carries Core99 native NVRAM banks while native NVRAM wire is disabled");
        }
        return true;
    }
    if(bad || tramp_ofci_legacy_nvram_failed()) {
        return refuse("snapshot restore on failed native wire");
    }
    if(!banks || banks_len!=parameter_bytes) {
        return refuse("missing/invalid Core99 native NVRAM snapshot banks");
    }
    if(!owner_admitted) {
        if(!admit_owner("launch owner admission on restore")) return false;
        owner_admitted=true;
    }
    if(owner.borrow()->phase()==DurableFlash::Phase::firmware) {
        Bytes bank_bytes(banks,banks+banks_len);
        if(owner.borrow()->restore_banks_for_snapshot(bank_bytes)!=Error::ok) {
            return refuse("restore Core99 flash banks on restore");
        }
        if(owner.borrow()->seal_firmware()!=Error::ok) return refuse("firmware seal on restore");
    }
    if(!checkpoint && backing && backing_size && page_size) {
        checkpoint.reset(new BankCheckpoint(*owner.borrow()));
        if(!checkpoint->start()) return refuse("checkpoint start on restore");
        if(!checkpoint->bind_wave1(backing,backing_size,page_size)) {
            return refuse("checkpoint backing bind on restore");
        }
        published.store(checkpoint.get(),std::memory_order_release);
        handed=true;
    }
    return true;
} catch(...) {return refuse("native wire restore exception");}
bool native_wire_reset_for_restart() try {
    if(!enabled) return true;
    if(bad || !owner_admitted || tramp_ofci_legacy_nvram_failed()) {
        return refuse("restart reset on failed/unadmitted native wire");
    }
    if(checkpoint) {
        // Drain and join the checkpoint worker before detaching MMIO or
        // reopening firmware phase, and clear `published` while the counter
        // object is still alive so no racing atexit reader can use-after-free.
        const bool drained=checkpoint->close();
        native_wire_report();
        if(!checkpoint->unbind_wave1()) std::abort();
        checkpoint.reset();
        if(!drained) return refuse("checkpoint durability failed at restart");
        if(owner.borrow()->reopen_firmware_from_checkpoint()!=Error::ok) {
            return refuse("reopen firmware failed at restart");
        }
    } else if(!context || !of_ci_nvram_can_seal(context) ||
              owner.borrow()->phase()!=DurableFlash::Phase::firmware) {
        return refuse("firmware state invalid at restart");
    }
    // Tear down only the per-generation OF session. LaunchOwner stays open so
    // .storage.lock/owner.lock are never dropped and --nvram-create-transaction
    // is never re-consumed on generation 1+.
    ns_ofci_shim_bind(nullptr,nullptr);
    of_ci_destroy(context);context=nullptr;
    bridge.reset();
    handed=false;
    std::fprintf(stderr,"[NVRAM-NATIVE-WIRE] RESTART reset to firmware phase; owner lock retained\n");
    return true;
} catch(...) {return refuse("restart reset exception");}
void native_wire_close() {
    if(!enabled) return;
    if(checkpoint) {
        checkpoint->close();native_wire_report();
        if(!checkpoint->unbind_wave1()) std::abort();
        // Keep the stopped counter object alive for a racing atexit sample; owner reads are finished.
    }
    of_ci_destroy(context);context=nullptr;bridge.reset();owner.close();
    handed=false;owner_admitted=false;
}
}
