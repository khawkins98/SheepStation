#include "ns_2043_pio_observer.h"
#include "dev_ata.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void core_contract()
{
	uint8_t sector[512]={}; sector[0x130]=6; sector[0x131]=4;
	ns2043::Source s={}; ns2043::Receipt r={}; ns2043::Association a={};
	s.open(1,ns2043::kTargetLba,0x40,17,sector);
	assert(!s.active && !s.targets); // disabled means no token or counts
	s.enabled=true;
	s.open(1,ns2043::kTargetLba,0x40,17,sector);
	assert(s.active && s.current.word==0x604 && s.events[0].kind==1);
	uint64_t before=s.generation;
	s.consume(1,0x130,2,0x0406);
	assert(s.fresh(before,r) && r.offset==0x130 && r.value==0x604);
	// The actual W8 cache slot and a relocated native read, including DR=0.
	assert(a.load(r,0x01036a78,0xa01e0000,0,0x604));
	assert(a.store(s.generation,0x01036a7c,0xb01f0010,0x0fc5f330,0,0x604));
	assert(a.ea-a.receipt.offset==0x0fc5f200);
	assert(a.complete(s.generation,0x01036a7c,0xb01f0010,0x0fc5f330));
	assert(!a.complete(s.generation,0x01036a7c,0xb01f0010,0x0fc5f330));
	assert(a.load(r,0xb4438,0xa01e0000,0xd032,0x604));
	assert(!a.store(s.generation,0xb4440,0xb01f0010,0xfc5f330,0xd032,0x604));
	assert(!a.load(r,0xb4438,0xa01e0000,0xd032,0)); // unequal served value
	assert(a.load(r,0xb4438,0xa01e0000,0xd032,0x604));
	s.consume(1,0x132,2,0); // any later FIFO consumption invalidates the association
	assert(!a.store(s.generation,0xb443c,0xb01f0010,0xfc5f330,0xd032,0x604));
	s.invalidate(); assert(!s.fresh(before,r));
	sector[0x130]=0;
	s.open(1,ns2043::kTargetLba,0x40,18,sector);
	assert(s.active && s.current.word==4 && s.events[s.count-1].kind==1);
	before=s.generation; s.consume(2,0x130,2,0x0400);
	assert(!s.fresh(before,r)); // different device cannot inherit target ownership
	for (unsigned i=0;i<9;i++) s.open(1,ns2043::kTargetLba,0x40,19+i,sector);
	assert(s.capped && !s.active && !s.fresh(before,r));
	assert(s.count<=ns2043::kEventCap);
	ns2043::Source overflow={}; overflow.enabled=true;
	for(unsigned i=0;i<ns2043::kEventCap+1;i++) overflow.record(1,r);
	assert(overflow.lost==1 && !overflow.fresh(0,r));
}

static int backend_read(void *, uint64_t lba, uint8_t *out)
{
	memset(out,0,512);
	if(lba==ns2043::kTargetLba) { out[0x130]=6; out[0x131]=4; }
	return 0;
}
static void transport_contract()
{
	setenv("NS_M18_2043_PIO_ASSOC","1",1);
	AtaBackend b={}; b.total_sectors=ns2043::kTargetLba+2; b.read_sector=backend_read;
	AtaDevice d; const uint32_t base=0xf3020000;
	AtaReset(&d,base,&b);
	AtaWrite(&d,base+0x60,1,0x40);
	AtaWrite(&d,base+0x20,1,2);
	AtaWrite(&d,base+0x30,1,ns2043::kTargetLba&255);
	AtaWrite(&d,base+0x40,1,(ns2043::kTargetLba>>8)&255);
	AtaWrite(&d,base+0x50,1,(ns2043::kTargetLba>>16)&255);
	AtaWrite(&d,base+0x70,1,0x20);
	assert(d.cur_lba==ns2043::kTargetLba+1); // receipt must not read this as served LBA
	ns2043::Receipt r={};
	for(unsigned i=0;i<0x130;i+=2) assert(AtaRead(&d,base,2)==0);
	const uint64_t before=ns_2043_pio_generation();
	assert(AtaRead(&d,base,2)==0x0406); // observer preserves ATA's LE transport value
	assert(ns_2043_pio_receipt(before,&r) && r.value==0x604 && r.offset==0x130);
	for(unsigned i=0x132;i<512;i+=2) assert(AtaRead(&d,base,2)==0);
	assert(!ns_2043_pio_receipt(before,&r));
	assert(d.sectors_read==2 && d.data_idx==0 && d.data_len==512);
	ns_2043_pio_flush();
}
int main()
{
	core_contract(); transport_contract();
	puts("test_ns_2043_pio_observer: PASS (state + real ATA transport; no guest claim)");
}
