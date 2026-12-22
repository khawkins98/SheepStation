#include "usb_mass_storage.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { failures++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)
static uint8_t media[4][USB_MSD_BLOCK_SIZE];
static int rd(void *, uint64_t lba, uint8_t *b) { if (lba >= 4) return -1; memcpy(b, media[lba], 512); return 0; }
static int rd_fail(void *, uint64_t, uint8_t *) { return -1; }
static int wr(void *, uint64_t lba, const uint8_t *b) { if (lba >= 4) return -1; memcpy(media[lba], b, 512); return 0; }
static void control(UsbMassStorage *d, uint8_t type, uint8_t req, uint16_t value)
{
	uint8_t s[8] = {type,req,(uint8_t)value,(uint8_t)(value >> 8),0,0,0,0}, r[64];
	CHECK(UsbMassStorageControl(d, s, r, sizeof r) >= 0);
}
static void cbw(UsbMassStorage *d, uint32_t tag, uint32_t len, bool in,
	const uint8_t *cdb, unsigned cdb_len)
{
	uint8_t b[31] = {'U','S','B','C'}; size_t actual = 0;
	b[4]=tag; b[8]=(uint8_t)len; b[9]=(uint8_t)(len>>8); b[10]=(uint8_t)(len>>16); b[11]=(uint8_t)(len>>24);
	b[12]=in ? 0x80 : 0; b[14]=(uint8_t)cdb_len; memcpy(b+15,cdb,cdb_len);
	CHECK(UsbMassStorageBulkOut(d,b,sizeof b,&actual)==USB_MSD_PACKET_ACK && actual==31);
}
static void drain_csw(UsbMassStorage *d, uint8_t expected)
{
	uint8_t b[13]; size_t n=0; CHECK(UsbMassStorageBulkIn(d,b,sizeof b,&n)==USB_MSD_PACKET_ACK);
	CHECK(n==13 && b[0]=='U' && b[1]=='S' && b[2]=='B' && b[3]=='S' && b[12]==expected);
}
int main()
{
	for (unsigned i=0;i<sizeof media;i++) ((uint8_t*)media)[i]=(uint8_t)i;
	UsbMassStorageBackend backend={NULL,rd,wr,4,true}; UsbMassStorage d;
	UsbMassStorageReset(&d,&backend);
	uint8_t setup[8]={0x80,6,0,1,0,0,18,0}, reply[64];
	CHECK(UsbMassStorageControl(&d,setup,reply,sizeof reply)==18 && reply[1]==1);
	setup[3]=2; setup[6]=32; CHECK(UsbMassStorageControl(&d,setup,reply,sizeof reply)==32 && reply[14]==8 && reply[15]==6 && reply[16]==0x50);
	control(&d,0,5,7); control(&d,0,9,1); CHECK(d.address==7 && d.configured==1);
	uint8_t maxlun[8]={0xa1,0xfe,0,0,0,0,1,0}; CHECK(UsbMassStorageControl(&d,maxlun,reply,sizeof reply)==1 && reply[0]==0);

	uint8_t inquiry[6]={0x12,0,0,0,36,0}; cbw(&d,1,36,true,inquiry,6);
	size_t n=0; CHECK(UsbMassStorageBulkIn(&d,reply,64,&n)==USB_MSD_PACKET_ACK && n==36);
	CHECK(memcmp(reply+8,"NEWSHEEP",8)==0); drain_csw(&d,0);
	/* A host may allocate a larger IN window; the device returns its bounded
	 * payload and accounts for the unused bytes in CSW residue. */
	cbw(&d,11,64,true,inquiry,6);
	CHECK(UsbMassStorageBulkIn(&d,reply,64,&n)==USB_MSD_PACKET_ACK && n==36);
	uint8_t residue_csw[13]; size_t residue_n=0;
	CHECK(UsbMassStorageBulkIn(&d,residue_csw,sizeof residue_csw,&residue_n)==USB_MSD_PACKET_ACK);
	CHECK(residue_n==13 && residue_csw[8]==28 && residue_csw[9]==0 && residue_csw[12]==0);
	uint8_t cap[10]={0x25}; cbw(&d,2,8,true,cap,10);
	CHECK(UsbMassStorageBulkIn(&d,reply,8,&n)==USB_MSD_PACKET_ACK && n==8);
	CHECK(reply[3]==3 && reply[6]==2 && reply[7]==0); drain_csw(&d,0);

	uint8_t read10[10]={0x28,0,0,0,0,1,0,0,1,0}; cbw(&d,3,512,true,read10,10);
	uint8_t got[512]; size_t total=0;
	while(total<512){ CHECK(UsbMassStorageBulkIn(&d,got+total,64,&n)==USB_MSD_PACKET_ACK); total+=n; }
	CHECK(memcmp(got,media[1],512)==0 && d.blocks_read==1); drain_csw(&d,0);

	uint8_t write10[10]={0x2a,0,0,0,0,2,0,0,1,0}; uint8_t put[512]; memset(put,0xa5,sizeof put);
	cbw(&d,4,512,false,write10,10); total=0;
	while(total<512){ CHECK(UsbMassStorageBulkOut(&d,put+total,64,&n)==USB_MSD_PACKET_ACK); total+=n; }
	drain_csw(&d,0); CHECK(memcmp(media[2],put,512)==0 && d.blocks_written==1);

	/* BOT direction/length fields are an I/O authorization boundary, not
	 * advisory metadata. Phase errors must reach no backend block. */
	uint8_t before[512]; memcpy(before,media[2],sizeof before);
	cbw(&d,40,1,false,write10,10); drain_csw(&d,2);
	CHECK(memcmp(media[2],before,sizeof before)==0 && d.blocks_written==1);
	cbw(&d,41,512,false,read10,10); drain_csw(&d,2);
	CHECK(d.blocks_read==1);
	cbw(&d,42,513,false,write10,10); drain_csw(&d,2);
	CHECK(memcmp(media[2],before,sizeof before)==0 && d.blocks_written==1);

	UsbMassStorageBackend failed_backend={NULL,rd_fail,NULL,4,false};
	UsbMassStorageReset(&d,&failed_backend); control(&d,0,9,1);
	cbw(&d,43,512,true,read10,10);
	CHECK(UsbMassStorageBulkIn(&d,reply,sizeof reply,&n)==USB_MSD_PACKET_ACK && n==0);
	/* The failed data request terminates short; only the following IN request
	 * may consume the command-status wrapper. */
	drain_csw(&d,1); CHECK(d.backend_errors==1 && d.blocks_read==0);

	backend.writable=false; UsbMassStorageReset(&d,&backend); control(&d,0,9,1);
	cbw(&d,5,512,false,write10,10); drain_csw(&d,1);
	uint8_t sense[6]={3,0,0,0,18,0}; cbw(&d,6,18,true,sense,6);
	CHECK(UsbMassStorageBulkIn(&d,reply,18,&n)==USB_MSD_PACKET_ACK && reply[2]==7 && reply[12]==0x27); drain_csw(&d,0);
	uint8_t eject[6]={0x1b,0,0,0,2,0}; cbw(&d,7,0,false,eject,6); drain_csw(&d,1);

	uint8_t bad[31]={0}; CHECK(UsbMassStorageBulkOut(&d,bad,31,&n)==USB_MSD_PACKET_ACK);
	CHECK(d.malformed_cbws==1 && UsbMassStorageBulkIn(&d,reply,1,&n)==USB_MSD_PACKET_STALL);
	uint8_t reset[8]={0x21,0xff}; CHECK(UsbMassStorageControl(&d,reset,reply,sizeof reply)==0);

	/* Exercise the production file adapter as well as the injected in-memory
	 * seam: alignment and read-only policy are part of the media contract. */
	char path[]="/tmp/newsheep-usb-msd.XXXXXX";
	int fd=mkstemp(path); CHECK(fd>=0);
	if(fd>=0){
		uint8_t block[USB_MSD_BLOCK_SIZE]; memset(block,0x5a,sizeof block);
		CHECK(write(fd,block,sizeof block)==(ssize_t)sizeof block);
		close(fd);
		UsbMassStorageBackend file_backend={};
		CHECK(UsbMassStorageBackendOpenFile(path,false,&file_backend)==0);
		CHECK(file_backend.total_blocks==1 && !file_backend.writable && file_backend.write_block==NULL);
		memset(block,0,sizeof block);
		CHECK(file_backend.read_block(file_backend.opaque,0,block)==0 && block[0]==0x5a);
		UsbMassStorageBackendCloseFile(&file_backend);
		fd=open(path,O_WRONLY|O_APPEND); CHECK(fd>=0);
		if(fd>=0){ uint8_t extra=0; CHECK(write(fd,&extra,1)==1); close(fd); }
		CHECK(UsbMassStorageBackendOpenFile(path,false,&file_backend)!=0);
		unlink(path);
	}
	printf("RESULT: %s (%d checks)\n",failures?"FAIL":"ALL PASS",checks);
	return failures?1:0;
}
