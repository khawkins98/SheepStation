/* Synthetic observations only; this fixture makes no guest-coverage claim. */
#include <assert.h>
#include <stdlib.h>
#ifndef NS_EXEC_HEADER
#define NS_EXEC_HEADER "../src/kpx_cpu/src/cpu/ppc/vm_execution_map.h"
#endif
#include NS_EXEC_HEADER
static struct NsExecutionMap m;
static char output[NS_EXEC_OUTPUT_MAX+1];
static size_t used;
static int writer(void *unused,const char *s,size_t n) {
    (void)unused;assert(used+n<sizeof(output));memcpy(output+used,s,n);used+=n;output[used]=0;return 1;
}
static int truncate_output(void *unused,const char *s,size_t n) {
    if(used+n>1024)return 0;
    return writer(unused,s,n);
}
static int refuse(void *unused,const char *s,size_t n) {(void)unused;(void)s;(void)n;return 0;}
static struct NsExecKey key(uint32_t pc,uint32_t content) {
    struct NsExecKey k;memset(&k,0,sizeof(k));k.pc_ok=k.bytes_ok=1;k.pc=pc;k.words[0]=content;return k;
}
static void start(void) {ns_exec_init(&m,1);assert(ns_exec_start(&m,1000,1));used=0;output[0]=0;}
static void sample(uint64_t elapsed,unsigned lane,uint32_t pc,uint32_t content) {
    ns_exec_witness(&m,lane);ns_exec_sample(&m,1000+elapsed,lane,key(pc,content));
}
static void report(void) {size_t bytes;assert(ns_exec_report(&m,writer,NULL,&bytes));assert(bytes==used);}
static void early_late(void) {
    unsigned i;start();
    for(i=0;i<6000;++i)sample(i,NS_EXEC_DR68K_RAW,0x100,1);
    for(i=0;i<12;++i)sample(UINT64_C(128000000000)+i,NS_EXEC_DR68K_RAW,0x900+i,2);
    ns_exec_finish(&m,UINT64_C(150000000000)+1000);report();
    assert(m.bin[0][1].samples==6000 && m.bin[64][1].samples==12);
    assert(m.bin[64][1].first[0].key.pc==0x900);
    assert(m.bin[64][1].tail[(m.bin[64][1].tail_next+NS_EXEC_TAIL-1)%NS_EXEC_TAIL].key.pc==0x90b);
    assert(strstr(output,"BIN bin=63 lane=1 state=UNOBSERVED"));
    assert(strstr(output,"BIN bin=64 lane=1 state=SAMPLED"));
}
static void transitions(void) {
    unsigned i;start();sample(0,1,1,1);sample(1,1,2,2);
    for(i=2;i<12000;++i)sample(i,1,2,2);
    sample(12000,1,3,3);
    assert(m.bin[0][1].samples==12001 && m.bin[0][1].freq[1].count==11999);
    assert(m.bin[0][1].nfirst==3 && m.bin[0][1].ntail==3 && m.bin[0][1].transitions==3);
    assert(m.bin[0][1].tail[0].key.pc==1 && m.bin[0][1].tail[1].key.pc==2 && m.bin[0][1].tail[2].key.pc==3);
}
static void witnesses(void) {
    unsigned i;start();
    for(i=0;i<99;++i)ns_exec_witness(&m,0);
    ns_exec_sample(&m,1000+UINT64_C(5000000000),0,key(1,2));
    sample(UINT64_C(5100000000),0,1,2);
    assert(m.witness[0]==100 && m.bin[2][0].samples==2 && m.bin[2][0].freq[0].count==2);
    assert(m.bin[2][0].cross_bin_spans==1 && m.bin[2][0].span_begin_ns==0);
    assert(m.bin[2][0].span_end_ns==UINT64_C(5100000000) && m.max_unchecked[0]==99);
    ns_exec_witness(&m,0);ns_exec_finish(&m,1000+UINT64_C(5500000000));report();
    assert(m.pending[0]==1 && m.witness[1]==0);
    assert(strstr(output,"lane=1 state=UNOBSERVED partial=1"));
    assert(strstr(output,"unplaced_tail=1") && strstr(output,"sampling_coverage=UNOBSERVED"));
}
static void completeness(void) {
    start();sample(1,0,3,4);report();
    assert(!ns_exec_receipt_complete(&m) && strstr(output,"END structural_complete=0"));
    ns_exec_finish(&m,1002);assert(ns_exec_receipt_complete(&m));
    ns_exec_witness(&m,0);assert(m.postfinish_writes==1 && !ns_exec_receipt_complete(&m));
    assert(m.witness[0]==1);
    ns_exec_init(&m,0);assert(!ns_exec_start(&m,1000,1));ns_exec_witness(&m,0);assert(!m.witness[0]);
    ns_exec_init(&m,1);assert(!ns_exec_start(&m,1000,0));assert(!m.started);
}
static void content(void) {
    struct NsExecKey k;start();sample(0,1,7,0);sample(1,1,7,1);
    assert(m.bin[0][1].nfreq==2); /* Same address, changed actual 16-byte window. */
    k=key(7,0);k.bytes_ok=0;k.bytes_read_failed=1;ns_exec_witness(&m,1);ns_exec_sample(&m,1002,1,k);
    k.pc_ok=0;k.pc_read_failed=1;ns_exec_witness(&m,1);ns_exec_sample(&m,1003,1,k);
    assert(m.bin[0][1].nfreq==4 && m.bin[0][1].samples==4);
    assert(m.bin[0][1].pc_unreadable==1 && m.bin[0][1].bytes_unreadable==2);
    k.pc_read_failed=k.bytes_read_failed=0;ns_exec_witness(&m,1);ns_exec_sample(&m,1004,1,k);
    assert(m.bin[0][1].pc_unknown==1 && m.bin[0][1].bytes_unknown==1 && m.bin[0][1].nfreq==5);
}
static void caps(void) {
    unsigned i;start();for(i=0;i<40;++i)sample(i,0,i,i);
    assert(m.bin[0][0].nfreq==16 && m.bin[0][0].overflow==24);
    assert(m.bin[0][0].tail[(m.bin[0][0].tail_next+7)%8].key.pc==39);
    for(i=0;i<20;++i)ns_exec_mark(&m,1040+i,i);
    assert(m.marker_n==16 && m.marker_overflow==4);
    assert(m.marker[0].id==0 && m.marker[15].id==15 && m.marker[15].elapsed_ns==55);
    sample(NS_EXEC_BINS*NS_EXEC_BIN_NS,0,90,0);assert(m.overrun && m.pending[0]==1);
    ns_exec_finish(&m,1001+NS_EXEC_BINS*NS_EXEC_BIN_NS);assert(!ns_exec_receipt_complete(&m));
    start();sample(NS_EXEC_BIN_NS,0,99,2);ns_exec_finish(&m,1000+NS_EXEC_BIN_NS);report();
    assert(strstr(output,"BIN bin=1 lane=0 state=SAMPLED partial=1"));
    start();sample(NS_EXEC_BINS*NS_EXEC_BIN_NS-1,0,99,2);
    ns_exec_finish(&m,1000+NS_EXEC_BINS*NS_EXEC_BIN_NS);assert(ns_exec_receipt_complete(&m));
}
static void clocks(void) {
    start();sample(10,0,1,1);sample(9,0,2,2);assert(m.clock_errors==1 && m.pending[0]==1);
    ns_exec_finish(&m,1020);assert(!ns_exec_receipt_complete(&m));
    start();ns_exec_witness(&m,10);assert(m.invalid_lane==1);
    ns_exec_sample(&m,1001,0,key(1,1));assert(m.unwitnessed[0]==1);
}
static void bounds(void) {
    unsigned b,l,i;size_t bytes;
    start();
    for(b=0;b<NS_EXEC_BINS;++b)for(i=0;i<40;++i)for(l=0;l<NS_EXEC_LANES;++l)
        sample(b*NS_EXEC_BIN_NS+i,l,UINT32_MAX-i,UINT32_MAX);
    /* Max-width counters exercise serialization bounds without billions of calls. */
    for(b=0;b<NS_EXEC_BINS;++b)for(l=0;l<NS_EXEC_LANES;++l){
        struct NsExecBinLane *p=&m.bin[b][l];
        p->samples=p->witness_delta=p->pc_unreadable=p->bytes_unreadable=p->overflow=UINT64_MAX;
        p->max_unchecked_callbacks=p->cross_bin_spans=p->transitions=UINT64_MAX;
        p->pc_unknown=p->bytes_unknown=UINT64_MAX;
        for(i=0;i<NS_EXEC_FREQ;++i)p->freq[i].count=UINT64_MAX;
    }
    for(l=0;l<NS_EXEC_LANES;++l){
        m.witness[l]=m.pending[l]=m.max_unchecked[l]=m.unwitnessed[l]=UINT64_MAX;
    }
    for(i=0;i<NS_EXEC_MARKERS;++i)ns_exec_mark(&m,1000+NS_EXEC_BINS*NS_EXEC_BIN_NS,UINT64_MAX-i);
    ns_exec_finish(&m,1000+NS_EXEC_BINS*NS_EXEC_BIN_NS);report();
    assert(sizeof(m)<=512u*1024u && used<=NS_EXEC_OUTPUT_MAX);
    assert(strstr(output,"[EXEC-MAP] END structural_complete=1"));
    assert(!ns_exec_report(&m,refuse,NULL,&bytes) && !bytes);
    printf("state_bytes=%zu output_bytes=%zu budget_bytes=%u\n",sizeof(m),used,NS_EXEC_OUTPUT_MAX);
    used=0;output[0]=0;
    assert(!ns_exec_report(&m,truncate_output,NULL,&bytes));
    assert(strstr(output,"[EXEC-MAP] BEGIN") && !strstr(output,"[EXEC-MAP] END"));
}
int main(int argc,char **argv) {
    assert(argc==2);
    if(!strcmp(argv[1],"early_late"))early_late();
    else if(!strcmp(argv[1],"transitions"))transitions();
    else if(!strcmp(argv[1],"witnesses"))witnesses();
    else if(!strcmp(argv[1],"completeness"))completeness();
    else if(!strcmp(argv[1],"content"))content();
    else if(!strcmp(argv[1],"caps"))caps();
    else if(!strcmp(argv[1],"clocks"))clocks();
    else if(!strcmp(argv[1],"bounds"))bounds();
    else assert(0);
    puts("vm-execution-map: PASS");return 0;
}
