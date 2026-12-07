#include "ofci_claim_epoch_observer.h"
#include <cstdio>
#include <cstdlib>
static unsigned checks;
#define CHECK(x) do{checks++;if(!(x)){std::fprintf(stderr,"FAIL %s:%d: %s\n",__FILE__,__LINE__,#x);return 1;}}while(0)
struct Mem{uint8_t b[80];int fail;};
static bool rd(void*p,uint32_t a,uint8_t*v){Mem*m=(Mem*)p;if((int)a==m->fail||a>=80)return false;*v=m->b[a];return true;}
static uint64_t zero_reads;
static bool zero_rd(void*,uint32_t,uint8_t*v){zero_reads++;*v=0;return true;}
int main(){
	Mem m={{0},-1};for(unsigned i=0;i<80;i++)m.b[i]=(uint8_t)i;
	OfciClaimEpochObserver o;ofci_claim_epoch_init(&o,rd,&m);
	CHECK(ofci_claim_epoch_add_direct(&o,7,4,4,OFCI_CLAIM_DIRECT_OCCUPIED));
	CHECK(o.spans[0].epoch[0].valid&&o.scheduled_bytes==4);
	uint64_t h=o.spans[0].epoch[0].fnv1a;m.b[5]^=0xff;
	ofci_claim_epoch_snapshot(&o,OFCI_CLAIM_PUBLISH);
	CHECK(o.spans[0].epoch[1].fnv1a!=h);
	CHECK(o.spans[0].epoch[1].sequence>o.spans[0].epoch[0].sequence);
	m.fail=6;ofci_claim_epoch_snapshot(&o,OFCI_CLAIM_ATA856);
	CHECK(!o.spans[0].epoch[2].valid&&o.spans[0].epoch[2].bytes_read==2);
	ofci_claim_epoch_note_mmu_metadata(&o);CHECK(o.mmu_metadata_count==1&&o.span_count==1);

	/* A page-exact claim has one view; rounded claims are admitted atomically. */
	OfciClaimEpochObserver exact;ofci_claim_epoch_init(&exact,zero_rd,0);
	CHECK(OFCI_CLAIM_MAX_SPANS==128);
	CHECK(ofci_claim_epoch_add_direct_claim(&exact,1,0x1000,0x1000));
	CHECK(exact.span_count==1&&exact.scheduled_bytes==0x1000);
	OfciClaimEpochObserver almost;ofci_claim_epoch_init(&almost,zero_rd,0);
	for(unsigned i=0;i<OFCI_CLAIM_MAX_SPANS-1;i++)CHECK(ofci_claim_epoch_add_direct(&almost,i+1,i,1,OFCI_CLAIM_DIRECT_RESERVED));
	uint32_t before=almost.span_count;
	CHECK(!ofci_claim_epoch_add_direct_claim(&almost,OFCI_CLAIM_MAX_SPANS,0x2001,1));
	CHECK(almost.span_count==before&&almost.rejected_overflow==1);
	OfciClaimEpochObserver full;ofci_claim_epoch_init(&full,zero_rd,0);
	for(unsigned i=0;i<OFCI_CLAIM_MAX_SPANS-2;i++)CHECK(ofci_claim_epoch_add_direct(&full,i+1,i,1,OFCI_CLAIM_DIRECT_RESERVED));
	CHECK(ofci_claim_epoch_add_direct_claim(&full,OFCI_CLAIM_MAX_SPANS-1,0x2001,1));
	CHECK(full.span_count==OFCI_CLAIM_MAX_SPANS&&full.rejected_overflow==0);

	/* Neither a 4-GiB endpoint nor its page-rounded hull is representable. */
	OfciClaimEpochObserver edge;ofci_claim_epoch_init(&edge,zero_rd,0);
	CHECK(!ofci_claim_epoch_add_direct(&edge,1,0xfffffff0u,0x10,OFCI_CLAIM_DIRECT_RESERVED));
	CHECK(edge.span_count==0&&edge.rejected_wrap==1);
	CHECK(!ofci_claim_epoch_add_direct_claim(&edge,2,1,0xffffffffu));
	CHECK(edge.span_count==0&&edge.rejected_wrap==2);

	/* Budget is actual per-epoch read work, so overlap is charged again. */
	OfciClaimEpochObserver budget;ofci_claim_epoch_init(&budget,zero_rd,0);
	CHECK(ofci_claim_epoch_add_direct(&budget,1,0,OFCI_CLAIM_MAX_SCHEDULED_HASH_BYTES,OFCI_CLAIM_DIRECT_RESERVED));
	CHECK(budget.scheduled_bytes==OFCI_CLAIM_MAX_SCHEDULED_HASH_BYTES);
	CHECK(!ofci_claim_epoch_add_direct(&budget,2,1,1,OFCI_CLAIM_DIRECT_OCCUPIED));
	CHECK(budget.scheduled_bytes==OFCI_CLAIM_MAX_SCHEDULED_HASH_BYTES);
	before=budget.span_count;
	CHECK(!ofci_claim_epoch_add_direct_claim(&budget,3,OFCI_CLAIM_MAX_SCHEDULED_HASH_BYTES+1,1));
	CHECK(budget.span_count==before&&budget.rejected_budget==2);
	zero_reads=0;ofci_claim_epoch_snapshot(&budget,OFCI_CLAIM_PUBLISH);
	CHECK(zero_reads==OFCI_CLAIM_MAX_SCHEDULED_HASH_BYTES);

	setenv("NS_M18_OFCI_CLAIM_INTEGRITY","1",1);
	ofci_claim_epoch_configure(zero_rd,0);ofci_claim_epoch_reset();
	CHECK(ofci_claim_epoch_next_claim_id()==1&&ofci_claim_epoch_next_claim_id()==2);
	ofci_claim_epoch_reset();CHECK(ofci_claim_epoch_next_claim_id()==1);
	ofci_claim_epoch_ata_terminal(856,0x30,0x12,0x630,0x08,0);
	CHECK(ofci_claim_epoch_state()->ata856.seen==1&&!ofci_claim_epoch_state()->ata856.valid);
	CHECK(ofci_claim_epoch_state()->ata856.command==0x30&&ofci_claim_epoch_state()->ata856.seccount==0x12&&ofci_claim_epoch_state()->ata856.lba==0x630);
	ofci_claim_epoch_reset();ofci_claim_epoch_ata_terminal(856,0x30,0x12,0x630,0,1);
	CHECK(!ofci_claim_epoch_state()->ata856.valid);
	ofci_claim_epoch_reset();ofci_claim_epoch_ata_terminal(856,0x30,0x12,0x630,0,0);
	CHECK(ofci_claim_epoch_state()->ata856.valid&&ofci_claim_epoch_state()->ata856.status==0&&ofci_claim_epoch_state()->ata856.error==0);
	std::printf("test_ofci_claim_epoch_observer: PASS (%u checks)\n",checks);
}
