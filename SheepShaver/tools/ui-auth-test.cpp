#include "ui_auth.h"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <chrono>
#include <pthread.h>
#include <atomic>
static std::string output;
static uint64_t now_ns=1000000000;
static int clock_bad,wait_real;
static int test_clock(clockid_t,struct timespec *t) {
    if(clock_bad)return -1;
    uint64_t tns=wait_real ? (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count() : now_ns;
    t->tv_sec=tns/1000000000;t->tv_nsec=tns%1000000000;return 0;
}
static void ns_vm_cont_pause(){std::this_thread::sleep_for(std::chrono::milliseconds(1));}
static void ns_vm_cont_out(const char *s){output+=s;}
static int no_exit(void (*)(void)){return 0;}
static unsigned char ram[65536],rom[256],emu_rom[256],tail[256],physical[256];
static uint8_t *ROMBaseHost=rom;
static uint32_t RAMBase=0,RAMSize=sizeof(ram);
static uint64_t ns_m18_natmem_emu_base=0x100000000ULL;
volatile uint32_t ns_m18_vm_shadow_active_flag;
NsVmShadowActiveGeometry ns_m18_vm_shadow_geometry;
static const uint64_t NATMEM_OFFSET=0x200000000ULL;
/* #2851 PK-8: the binding's newclassic view arm; every fixture case is a non-PK profile. */
static bool MachineProfileIsNewClassic(void){return false;}
static uint32_t ROMBase=0x50000000;
static const uint32_t ROM_SIZE=0x400000,ROM_AREA_SIZE=0x500000;
static int s_vm_sel_census_state=1;
struct powerpc_registers { uint64_t gpr[32]; };
typedef uint64_t mach_vm_size_t;
typedef uint64_t mach_vm_address_t;
static int mach_task_self(){return 1;}
static const int KERN_SUCCESS=0;
static unsigned reads;static int copy_bad,short_copy;
static int mach_vm_read_overwrite(int,uint64_t host,uint64_t n,uint64_t dest,uint64_t *copied) {
    ++reads;*copied=0;if(copy_bad)return 1;
    const uint8_t *src=NULL;
    if(host>=ns_m18_natmem_emu_base && host+n<=ns_m18_natmem_emu_base+sizeof(ram))src=ram+(host-ns_m18_natmem_emu_base);
    else if(host>=ns_m18_natmem_emu_base+0x50078c00 && host+n<=ns_m18_natmem_emu_base+0x50078d00)src=emu_rom+(host-ns_m18_natmem_emu_base-0x50078c00);
    else if(host>=(uintptr_t)ROMBaseHost+0x78c00 && host+n<=(uintptr_t)ROMBaseHost+0x78d00)src=rom+(host-(uintptr_t)ROMBaseHost-0x78c00);
    else if(host>=NATMEM_OFFSET+0x3000 && host+n<=NATMEM_OFFSET+0x3100)src=physical+(host-NATMEM_OFFSET-0x3000);
    else if(host>=0x300000000ULL && host+n<=0x300000100ULL)src=tail+(host-0x300000000ULL);
    if(!src)return 1;
    *copied=short_copy?n-1:n;memcpy((void *)(uintptr_t)dest,src,(size_t)*copied);return 0;
}
#ifndef __APPLE__
#define __APPLE__ 1
#endif
#ifndef __MACH__
#define __MACH__ 1
#endif
#define clock_gettime test_clock
#define atexit no_exit
/* ACTUAL_BINDING */
#undef clock_gettime
#undef atexit

static void reset() {
    memset(&s_ui_auth,0,sizeof(s_ui_auth));memset(&s_ui_auth_snapshot,0,sizeof(s_ui_auth_snapshot));
    memset(&s_ui_af0_live,0,sizeof(s_ui_af0_live));
    s_ui_auth_state=-1;s_ui_auth_owner_ready=0;s_vm_sel_census_state=1;output.clear();
    ns_m18_natmem_emu_base=0x100000000ULL;ns_m18_vm_shadow_active_flag=0;
    ns_m18_vm_shadow_geometry={};copy_bad=short_copy=clock_bad=wait_real=0;now_ns=1000000000;
    memset(ram,0,sizeof(ram));setenv("NS_UI_AUTH","1",1);ns_ui_auth_arm();assert(s_ui_auth_state==1);
}
static void store32(unsigned ea,uint32_t n) {for(unsigned i=0;i<4;++i)ram[ea+i]=(uint8_t)(n>>(24-8*i));}
static void reader_controls() {
    reset();NsUiView v=ns_ui_auth_view();
    ROMBase=0x60000000;v=ns_ui_auth_view();assert(v.rom_base==0x60000000);
    const unsigned initial_reads=reads;NsUiRom relocated=ns_ui_rom(v,ns_ui_auth_copy,NULL);
    assert(relocated.emu.status==NS_UI_BOUNDS && relocated.primary.status==NS_UI_UNAVAILABLE && !relocated.equal && reads==initial_reads);
    ROMBase=0x50000000;v=ns_ui_auth_view();
    NsUiBytes b=ns_ui_read(v,0xaf0,2,ns_ui_auth_copy,NULL);assert(b.status==NS_UI_OK && !b.bytes[0]);
    unsigned before=reads;v.emu=0;assert(ns_ui_read(v,0xaf0,2,ns_ui_auth_copy,NULL).status==NS_UI_UNAVAILABLE && reads==before);
    v=ns_ui_auth_view();v.emu=UINT64_MAX-1;assert(ns_ui_read(v,0xaf0,2,ns_ui_auth_copy,NULL).status==NS_UI_UNAVAILABLE && reads==before);
    v=ns_ui_auth_view();assert(ns_ui_read(v,0xfffffff0,32,ns_ui_auth_copy,NULL).status==NS_UI_BOUNDS);
    assert(ns_ui_read(v,65530,16,ns_ui_auth_copy,NULL).status==NS_UI_BOUNDS);
    copy_bad=1;assert(ns_ui_read(v,0xaf0,2,ns_ui_auth_copy,NULL).status==NS_UI_READ_FAILED);copy_bad=0;
    short_copy=1;assert(ns_ui_read(v,0xaf0,2,ns_ui_auth_copy,NULL).status==NS_UI_READ_FAILED);short_copy=0;
    v.shadow=1;v.geometry={0x2000,0x3000,0x100,0x3100,NS_VM_SHADOW_ACTIVE_SUBPAGE,0,0x300000000ULL};
    physical[0]=0xaa;tail[0]=0xbb;
    b=ns_ui_read(v,0x2000,16,ns_ui_auth_copy,NULL);assert(b.status==NS_UI_OK && b.domain==2 && b.bytes[0]==0xaa);
    b=ns_ui_read(v,0x2100,16,ns_ui_auth_copy,NULL);assert(b.status==NS_UI_OK && b.domain==3 && b.bytes[0]==0xbb);
    before=reads;const uint64_t nat=v.nat;v.nat=0;assert(ns_ui_read(v,0x2000,16,ns_ui_auth_copy,NULL).status==NS_UI_UNAVAILABLE && reads==before);v.nat=nat;
    v.geometry.tail_host_base=0;assert(ns_ui_read(v,0x2100,16,ns_ui_auth_copy,NULL).status==NS_UI_UNAVAILABLE && reads==before);v.geometry.tail_host_base=0x300000000ULL;
    before=reads;assert(ns_ui_read(v,0x1ff8,16,ns_ui_auth_copy,NULL).status==NS_UI_CROSSING && reads==before);
    assert(ns_ui_read(v,0x20f8,16,ns_ui_auth_copy,NULL).status==NS_UI_CROSSING && reads==before);
    v=ns_ui_auth_view();store32(0x9d6,0x4000);store32(0x4086,0x5000);store32(0x5000,0x6000);ram[0x6000]=3;ram[0x6001]='A';
    NsUiState state=ns_ui_capture(v,ns_ui_auth_copy,NULL);assert(state.title.status==NS_UI_OK && state.title.bytes[1]=='A');
    store32(0x5000,0);assert(ns_ui_capture(v,ns_ui_auth_copy,NULL).title.status==NS_UI_NULL);
    store32(0x9d6,0xffffffff);assert(ns_ui_capture(v,ns_ui_auth_copy,NULL).window.status==NS_UI_BOUNDS);
    memset(rom,0x55,256);memset(emu_rom,0x55,256);assert(ns_ui_rom(v,ns_ui_auth_copy,NULL).equal);
    emu_rom[0]^=1;assert(!ns_ui_rom(v,ns_ui_auth_copy,NULL).equal);
    v.rom_host=0;assert(ns_ui_rom(v,ns_ui_auth_copy,NULL).primary.status==NS_UI_UNAVAILABLE);
}
int main() {
    unsetenv("NS_UI_AUTH");ns_ui_auth_arm();assert(s_ui_auth_state==0 && output.empty());
    /* #2235: UI-AUTH arms WITHOUT the census now; only the Darwin copy is required. */
    s_ui_auth_state=-1;s_vm_sel_census_state=0;setenv("NS_UI_AUTH","1",1);ns_ui_auth_arm();assert(s_ui_auth_state==1 && output.find("UNARMABLE")==std::string::npos && output.find("[UI-AUTH] ARMED")!=std::string::npos);
    reader_controls();reset();powerpc_registers r={};r.gpr[24]=0x50000000;
    ns_ui_auth_observe(&r);assert(s_ui_auth.phase[0].samples==1 && s_ui_auth.phase[0].read_status[NS_UI_OK]==3);
    uint64_t clocks=s_ui_auth.clock_calls;for(unsigned i=0;i<4096;++i)ns_ui_auth_observe(&r);
    assert(s_ui_auth.clock_calls==clocks+1 && s_ui_auth.phase[0].samples==1);
    ns_m18_vm_shadow_active_flag=1;ns_ui_auth_observe(&r);assert(s_ui_auth.phase[1].samples==1 && s_ui_auth.phase[1].rom_samples==1 && !s_ui_auth.phase[1].band_captured);
    r.gpr[24]=0x50078c2e;ns_ui_auth_observe(&r);assert(s_ui_auth.phase[1].rom_samples==2 && s_ui_auth.phase[1].band_captured && s_ui_auth.phase[1].first_band.meta.raw==0x50078c2e);
    for(unsigned i=0;i<70;++i){now_ns+=100000000;ram[0xaf1]=(unsigned char)(i%3+1);emu_rom[0]=(unsigned char)i;s_ui_auth.phase[1].countdown=1;ns_ui_auth_observe(&r);}
    assert(s_ui_auth.phase[1].n==64 && s_ui_auth.phase[1].overflow>0 && s_ui_auth.phase[1].rom_n==8 && s_ui_auth.phase[1].rom_overflow>0);
    now_ns+=100000000;ram[0xaf1]=10;s_ui_auth.phase[1].countdown=1;ns_ui_auth_observe(&r);
    assert(s_ui_auth.phase[1].last.value.error.bytes[1]==10 && s_ui_auth.phase[1].error_n==4);
    assert(s_ui_auth.phase[1].error_code[3]==10 && s_ui_auth.phase[1].first_error[3].meta.ns==now_ns);
    const uint64_t witness=s_ui_auth.phase[1].witness;
    wait_real=1;output.clear();ns_ui_auth_summary();assert(output.find("end=CPU_SNAPSHOT")!=std::string::npos && output.find("END end=CPU_SNAPSHOT")!=std::string::npos);
    assert(output.find("kind=FIRST_ERROR_CODE index=10 ns="+std::to_string(now_ns))!=std::string::npos);
    const std::string frozen_output=output;
    ns_ui_auth_observe(&r);assert(s_ui_auth_snapshot.value.phase[1].witness==witness);
    output.clear();ns_ui_auth_summary();assert(output==frozen_output);
    reset();ns_ui_auth_observe(&r);wait_real=1;std::thread reporter([]{ns_ui_auth_summary();});reporter.join();
    assert(output.find("SNAPSHOT UNAVAILABLE")!=std::string::npos && output.find("[UI-AUTH] BEGIN")==std::string::npos);
    ns_ui_auth_observe(&r);assert(s_ui_auth_snapshot.state==2); // late ACK cannot retroactively print a report
    reset();ns_ui_auth_observe(&r);wait_real=1;std::thread timely([]{ns_ui_auth_summary();});
    while(__atomic_load_n(&s_ui_auth_snapshot.state,__ATOMIC_ACQUIRE)!=1)std::this_thread::yield();
    ns_ui_auth_observe(&r);timely.join();assert(output.find("[UI-AUTH] END")!=std::string::npos);
    reset();clock_bad=1;std::thread failed_clock([]{ns_ui_auth_summary();});failed_clock.join();
    assert(output.find("wait-clock-failed")!=std::string::npos && output.find("[UI-AUTH] BEGIN")==std::string::npos);
    /* #2235 AF0-LIVE: the first readable value prints from=none, an unchanged value
     * prints nothing, every change prints once, and a flapping value stops at 256
     * lines plus exactly one CAP line. */
    {
        reset();ns_m18_vm_shadow_active_flag=0;r.gpr[24]=0x50000000;output.clear();
        auto count=[](const char *what){size_t n=0,p=0;while((p=output.find(what,p))!=std::string::npos){++n;++p;}return n;};
        auto sample=[&](unsigned char lo){now_ns+=100000000;ram[0xaf0]=0;ram[0xaf1]=lo;s_ui_auth.phase[0].countdown=1;ns_ui_auth_observe(&r);};
        sample(0);assert(output.find("[UI-AUTH] AF0-LIVE t_ms=0 phase=0 from=none to=0000\n")!=std::string::npos);
        sample(0);assert(count("[UI-AUTH] AF0-LIVE t_ms=")==1);
        sample(2);assert(output.find("AF0-LIVE t_ms=200 phase=0 from=0000 to=0002\n")!=std::string::npos);
        assert(count("[UI-AUTH] AF0-LIVE t_ms=")==2);
        /* HOLD: no line inside 60 s without a change, then exactly one. */
        for(unsigned i=0;i<500;++i)sample(2);
        assert(count("[UI-AUTH] AF0-LIVE HOLD ")==0);
        for(unsigned i=0;i<200;++i)sample(2);
        assert(count("[UI-AUTH] AF0-LIVE HOLD ")==1 && output.find("phase=0 value=0002 samples=600")!=std::string::npos);
        for(unsigned i=0;i<400;++i)sample((unsigned char)(3+(i&1)));
        assert(count("[UI-AUTH] AF0-LIVE t_ms=")==256 && count("[UI-AUTH] AF0-LIVE CAP")==1);
    }
    /* #2927 C4 stage 3b: UI-AUTH independent of arena C dispatches (ns_ui_auth_service). */
    {
        /* served requests sample on their own: no ns_ui_auth_observe call at all */
        reset();r.gpr[24]=0x50000000;ram[0xaf0]=0;ram[0xaf1]=0;
        for(unsigned i=0;i<10;++i){now_ns+=100000000;ns_ui_auth_service(&r,0x50001000u);}
        assert(s_ui_auth.phase[0].samples==10 && s_ui_auth.service_served==10 && s_ui_auth.service_samples==10);
        assert(s_ui_auth.phase[0].witness==0);   /* the witness stays "arena C dispatches seen" */
        /* stride: served 50 ms apart -> every other one samples; 85 ms apart -> each samples */
        const uint64_t before=s_ui_auth.phase[0].samples;
        for(unsigned i=0;i<10;++i){now_ns+=50000000;ns_ui_auth_service(&r,0x50001000u);}
        assert(s_ui_auth.phase[0].samples==before+5);
        for(unsigned i=0;i<10;++i){now_ns+=85000000;ns_ui_auth_service(&r,0x50001000u);}
        assert(s_ui_auth.phase[0].samples==before+15);
        /* an $AF0 change is seen through the service path alone */
        output.clear();ram[0xaf1]=0x0a;now_ns+=100000000;ns_ui_auth_service(&r,0x50001000u);
        assert(output.find("to=000a")!=std::string::npos && s_ui_auth.phase[0].error_n==1 && s_ui_auth.phase[0].error_code[0]==0x0a);
        /* in-band: only at an arena PC, as the dispatch hook */
        r.gpr[24]=0x50078c10;ns_ui_auth_service(&r,0x50001000u);assert(!s_ui_auth.phase[0].band_captured);
        ns_ui_auth_service(&r,0x68061000u);assert(s_ui_auth.phase[0].band_captured && s_ui_auth.phase[0].first_band.meta.raw==0x50078c10);
        r.gpr[24]=0x50000000;
        /* another thread's call does nothing (CPU-owned state) */
        const uint64_t served=s_ui_auth.service_served;
        std::thread other([&]{ns_ui_auth_service(&r,0x50001000u);});other.join();
        assert(s_ui_auth.service_served==served);
        printf("ui-auth: service samples without dispatch PASS\n");
    }
    {
        /* exit with ZERO arena C dispatches: the owner thread publishes at its next service
         * point (check_spcflags on the 60 Hz tick, simulated here every ~16 ms of real time) */
        reset();wait_real=1;output.clear();
        std::atomic<bool> done{false};
        std::thread exiting([&]{ns_ui_auth_summary();done=true;});
        unsigned services=0;
        while(!done.load()){ns_ui_auth_service(&r,0x50001000u);++services;std::this_thread::sleep_for(std::chrono::milliseconds(16));}
        exiting.join();
        assert(output.find("[UI-AUTH] BEGIN")!=std::string::npos && output.find("[UI-AUTH] END")!=std::string::npos);
        assert(output.find("[UI-AUTH] SERVICE served=")!=std::string::npos);
        assert(output.find("SNAPSHOT UNAVAILABLE")==std::string::npos && services<=16);
        printf("ui-auth: exit snapshot served without dispatch PASS (%u service points)\n",services);
    }
    {
        /* unarmed: the service point is a no-op (one load), but still counted for the fixture */
        reset();s_ui_auth_state=0;const uint64_t calls=ns_ui_auth_service_calls(),served=s_ui_auth.service_served;
        ns_ui_auth_service(&r,0x50001000u);
        assert(ns_ui_auth_service_calls()==calls+1 && s_ui_auth.service_served==served);
        printf("ui-auth: unarmed service point is a no-op PASS\n");
    }
    printf("ui-auth: PASS state_bytes=%zu output_bytes=%zu\n",sizeof(s_ui_auth),output.size());
}
