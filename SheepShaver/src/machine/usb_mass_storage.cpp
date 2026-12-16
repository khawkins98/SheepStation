#include "usb_mass_storage.h"
#include <errno.h>
#include <string.h>
#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>

enum { PHASE_CBW, PHASE_DATA_IN, PHASE_DATA_OUT, PHASE_CSW, PHASE_STALLED };
enum { SENSE_NONE = 0, SENSE_NOT_READY = 2, SENSE_ILLEGAL = 5,
	SENSE_UNIT_ATTENTION = 6, SENSE_DATA_PROTECT = 7 };

static uint32_t le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint32_t be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8) | p[3];
}
static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8) | p[1]; }
static void put_le32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static void put_be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

static const uint8_t device_descriptor[18] = {
	18, 1, 0x10, 0x01, 0, 0, 0, USB_MSD_EP0_MAX_PACKET,
	0x4b, 0x05, 0x02, 0x00, 0x00, 0x01, 0, 0, 0, 1
};
static const uint8_t config_descriptor[32] = {
	9, 2, 32, 0, 1, 1, 0, 0x80, 50,
	9, 4, 0, 0, 2, 8, 6, 0x50, 0,
	7, 5, USB_MSD_EP_OUT, 2, USB_MSD_BULK_MAX_PACKET, 0, 0,
	7, 5, USB_MSD_EP_IN, 2, USB_MSD_BULK_MAX_PACKET, 0, 0
};

static void set_sense(UsbMassStorage *d, uint8_t key, uint8_t asc, uint8_t ascq)
{
	d->sense_key = key; d->sense_asc = asc; d->sense_ascq = ascq;
}
static void prepare_csw(UsbMassStorage *d, uint8_t status)
{
	put_le32(d->csw, 0x53425355u);
	put_le32(d->csw + 4, d->tag);
	/* A malformed or failed command must never wrap residue into a plausible
	 * huge transfer. Backend I/O is admitted only inside the declared CBW
	 * window, but retain this clamp as the final truth boundary. */
	put_le32(d->csw + 8, d->transferred < d->host_transfer_len
	                           ? d->host_transfer_len - d->transferred : 0);
	d->csw[12] = status;
	d->command_status = status;
	d->csw_pos = 0;
	d->blocks_left = 0;
	d->block_pos = d->block_valid = 0;
	d->phase = PHASE_CSW;
	if (status != 0) d->command_failures++;
}
static void fail_command(UsbMassStorage *d, uint8_t key, uint8_t asc)
{
	set_sense(d, key, asc, 0);
	prepare_csw(d, 1);
}

void UsbMassStorageReset(UsbMassStorage *d, const UsbMassStorageBackend *backend)
{
	UsbMassStorageBackend saved = {};
	if (backend) saved = *backend;
	memset(d, 0, sizeof(*d));
	d->backend = saved;
	d->phase = PHASE_CBW;
}

int UsbMassStorageControl(UsbMassStorage *d, const uint8_t s[8],
	uint8_t *reply, size_t cap)
{
	const uint16_t value = (uint16_t)s[2] | ((uint16_t)s[3] << 8);
	const uint16_t length = (uint16_t)s[6] | ((uint16_t)s[7] << 8);
	if (s[0] == 0x80 && s[1] == 6) {
		const uint8_t *src = NULL; size_t n = 0;
		if ((value >> 8) == 1) { src = device_descriptor; n = sizeof device_descriptor; }
		else if ((value >> 8) == 2) { src = config_descriptor; n = sizeof config_descriptor; }
		else return -1;
		if (n > length) n = length; if (n > cap) n = cap;
		memcpy(reply, src, n); return (int)n;
	}
	if (s[0] == 0x00 && s[1] == 5) { d->address = (uint8_t)value; return 0; }
	if (s[0] == 0x00 && s[1] == 9 && value <= 1) {
		d->configured = (uint8_t)value; return 0;
	}
	if (s[0] == 0x80 && s[1] == 8 && cap && length) {
		reply[0] = d->configured; return 1;
	}
	/* USB Mass Storage Bulk-Only 1.0: one logical unit and a reset that
	 * discards partial wrappers/data without inventing command completion. */
	if (s[0] == 0xa1 && s[1] == 0xfe && cap && length) { reply[0] = 0; return 1; }
	if (s[0] == 0x21 && s[1] == 0xff) {
		d->phase = PHASE_CBW; d->cbw_pos = 0; d->block_pos = d->block_valid = 0;
		return 0;
	}
	return -1;
}

static bool prepare_static_reply(UsbMassStorage *d, const uint8_t *src, size_t n)
{
	if (n > sizeof d->block) return false;
	memcpy(d->block, src, n); d->blocks_left = 0;
	d->block_pos = 0; d->block_valid = (uint16_t)n;
	d->phase = PHASE_DATA_IN; return true;
}

static bool require_data_case(UsbMassStorage *d, bool in, uint32_t expected)
{
	const bool cbw_in = (d->cbw[12] & 0x80u) != 0;
	/* This bounded model accepts only the thirteen BOT cases it can complete
	 * without guessing host intent. A direction or length mismatch is a phase
	 * error, and no backend callback may run. */
	const bool length_ok = in ? d->host_transfer_len >= expected
	                          : d->host_transfer_len == expected;
	if (!length_ok || (expected != 0 && cbw_in != in)) {
		prepare_csw(d, 2);
		return false;
	}
	return true;
}

static void execute_cbw(UsbMassStorage *d)
{
	const uint8_t *c = d->cbw + 15;
	d->tag = le32(d->cbw + 4);
	d->host_transfer_len = le32(d->cbw + 8);
	d->transferred = 0;
	d->cdb_len = d->cbw[14] & 31u;
	d->block_pos = d->block_valid = 0;
	if (le32(d->cbw) != 0x43425355u || d->cbw[13] != 0 ||
	    (d->cbw[12] & 0x7fu) != 0 ||
	    d->cdb_len == 0 || d->cdb_len > 16) {
		d->malformed_cbws++; d->phase = PHASE_STALLED; return;
	}
	d->cbws++;
	switch (c[0]) {
	case 0x00: /* TEST UNIT READY */
		if (!require_data_case(d, false, 0)) break;
		if (!d->backend.read_block || !d->backend.total_blocks)
			fail_command(d, SENSE_NOT_READY, 0x3a);
		else prepare_csw(d, 0);
		break;
	case 0x03: { /* REQUEST SENSE */
		uint8_t r[18] = {0x70, 0, d->sense_key, 0,0,0,0,10, 0,0,0,0,
		                 d->sense_asc, d->sense_ascq, 0,0,0,0};
		size_t n = c[4] < sizeof r ? c[4] : sizeof r;
		if (!require_data_case(d, true, (uint32_t)n)) break;
		prepare_static_reply(d, r, n); set_sense(d, SENSE_NONE, 0, 0); break;
	}
	case 0x12: { /* INQUIRY: generic removable direct-access, never Iomega identity. */
		uint8_t r[36] = {0x00,0x80,0x02,0x02,31};
		memcpy(r + 8, "NEWSHEEP", 8); memcpy(r + 16, "USB REMOVABLE   ", 16);
		memcpy(r + 32, "1.00", 4);
		size_t n = c[4] < sizeof r ? c[4] : sizeof r;
		if (!require_data_case(d, true, (uint32_t)n)) break;
		prepare_static_reply(d, r, n); break;
	}
	case 0x1a: { /* MODE SENSE(6), header only: WP is a backend fact. */
		uint8_t r[4] = {3,0,(uint8_t)(d->backend.writable ? 0 : 0x80),0};
		const uint32_t n = c[4] < 4 ? c[4] : 4;
		if (!require_data_case(d, true, n)) break;
		prepare_static_reply(d, r, n); break;
	}
	case 0x1b: /* START STOP UNIT */
	case 0x1e: /* PREVENT/ALLOW MEDIUM REMOVAL */
		/* There is no host media-change state machine yet. Reporting success for
		 * eject/prevent would leave TEST UNIT READY contradicting the command. */
		fail_command(d, SENSE_ILLEGAL, 0x20); break;
	case 0x25: { /* READ CAPACITY(10) */
		if (!require_data_case(d, true, 8)) break;
		if (!d->backend.total_blocks) { fail_command(d, SENSE_NOT_READY, 0x3a); break; }
		uint8_t r[8]; put_be32(r, (uint32_t)(d->backend.total_blocks - 1));
		put_be32(r + 4, USB_MSD_BLOCK_SIZE); prepare_static_reply(d, r, 8); break;
	}
	case 0x28: /* READ(10) */
	case 0x2a: { /* WRITE(10) */
		d->lba = be32(c + 2); d->blocks_left = be16(c + 7);
		const uint32_t expected = d->blocks_left * USB_MSD_BLOCK_SIZE;
		if (!require_data_case(d, c[0] == 0x28, expected)) break;
		if (!d->blocks_left) { prepare_csw(d, 0); break; }
		if (d->lba + d->blocks_left < d->lba ||
		    d->lba + d->blocks_left > d->backend.total_blocks) {
			fail_command(d, SENSE_ILLEGAL, 0x21); break;
		}
		if (c[0] == 0x28 && !d->backend.read_block) {
			fail_command(d, SENSE_NOT_READY, 0x3a); break;
		}
		if (c[0] == 0x2a && (!d->backend.writable || !d->backend.write_block)) {
			fail_command(d, SENSE_DATA_PROTECT, 0x27); break;
		}
		d->phase = c[0] == 0x28 ? PHASE_DATA_IN : PHASE_DATA_OUT; break;
	}
	default: fail_command(d, SENSE_ILLEGAL, 0x20); break;
	}
}

UsbMassStoragePacketResult UsbMassStorageBulkOut(UsbMassStorage *d,
	const uint8_t *data, size_t len, size_t *actual)
{
	*actual = 0;
	if (!d->configured || d->phase == PHASE_STALLED) return USB_MSD_PACKET_STALL;
	if (d->phase == PHASE_CBW) {
		const size_t room = sizeof d->cbw - d->cbw_pos;
		const size_t n = len < room ? len : room;
		memcpy(d->cbw + d->cbw_pos, data, n); d->cbw_pos += (uint8_t)n; *actual = n;
		if (d->cbw_pos == sizeof d->cbw) { d->cbw_pos = 0; execute_cbw(d); }
		return USB_MSD_PACKET_ACK;
	}
	if (d->phase != PHASE_DATA_OUT) return USB_MSD_PACKET_STALL;
	size_t consumed = 0;
	while (consumed < len && d->blocks_left) {
		size_t n = USB_MSD_BLOCK_SIZE - d->block_pos;
		if (n > len - consumed) n = len - consumed;
		memcpy(d->block + d->block_pos, data + consumed, n);
		d->block_pos += (uint16_t)n; consumed += n; d->transferred += (uint32_t)n;
		if (d->block_pos == USB_MSD_BLOCK_SIZE) {
			if (d->backend.write_block(d->backend.opaque, d->lba, d->block) != 0) {
				d->backend_errors++; fail_command(d, SENSE_NOT_READY, 0x11); break;
			}
			d->blocks_written++; d->lba++; d->blocks_left--; d->block_pos = 0;
			if (!d->blocks_left) prepare_csw(d, 0);
		}
	}
	*actual = consumed; return USB_MSD_PACKET_ACK;
}

UsbMassStoragePacketResult UsbMassStorageBulkIn(UsbMassStorage *d,
	uint8_t *data, size_t len, size_t *actual)
{
	*actual = 0;
	if (!d->configured || d->phase == PHASE_STALLED) return USB_MSD_PACKET_STALL;
	if (d->phase == PHASE_CSW) {
		size_t n = sizeof d->csw - d->csw_pos; if (n > len) n = len;
		memcpy(data, d->csw + d->csw_pos, n); d->csw_pos += (uint8_t)n; *actual = n;
		if (d->csw_pos == sizeof d->csw) { d->csws++; d->phase = PHASE_CBW; }
		return USB_MSD_PACKET_ACK;
	}
	if (d->phase != PHASE_DATA_IN) return USB_MSD_PACKET_NAK;
	if (d->block_pos == d->block_valid && d->blocks_left) {
		if (d->backend.read_block(d->backend.opaque, d->lba, d->block) != 0) {
			d->backend_errors++; fail_command(d, SENSE_NOT_READY, 0x11);
			/* Complete the failed data request as a zero-byte short transfer. NAK
			 * would retain this TD; its retry would then receive the CSW intended
			 * for the following TD after fail_command changed phase. */
			return USB_MSD_PACKET_ACK;
		}
		d->block_pos = 0; d->block_valid = USB_MSD_BLOCK_SIZE;
		d->blocks_read++; d->lba++; d->blocks_left--;
	}
	size_t n = d->block_valid - d->block_pos; if (n > len) n = len;
	memcpy(data, d->block + d->block_pos, n); d->block_pos += (uint16_t)n;
	d->transferred += (uint32_t)n; *actual = n;
	if (d->block_pos == d->block_valid && !d->blocks_left) prepare_csw(d, 0);
	return USB_MSD_PACKET_ACK;
}

/* Keep host-file policy outside the USB/SCSI state machine. In particular, a
 * read-only attachment has no write callback at all, so the guest receives
 * honest DATA PROTECT sense instead of learning about host errno values. */
struct UsbMassStorageFileBackend { int fd; bool writable; };
static int file_read(void *opaque, uint64_t lba, uint8_t *buf)
{
	UsbMassStorageFileBackend *f = (UsbMassStorageFileBackend *)opaque;
	const off_t offset = (off_t)lba * USB_MSD_BLOCK_SIZE;
	return pread(f->fd, buf, USB_MSD_BLOCK_SIZE, offset) == USB_MSD_BLOCK_SIZE ? 0 : -1;
}
static int file_write(void *opaque, uint64_t lba, const uint8_t *buf)
{
	UsbMassStorageFileBackend *f = (UsbMassStorageFileBackend *)opaque;
	if (!f->writable) return -1;
	const off_t offset = (off_t)lba * USB_MSD_BLOCK_SIZE;
	return pwrite(f->fd, buf, USB_MSD_BLOCK_SIZE, offset) == USB_MSD_BLOCK_SIZE ? 0 : -1;
}
int UsbMassStorageBackendOpenFile(const char *path, bool writable,
	UsbMassStorageBackend *backend)
{
	if (!path || !*path || !backend) return -1;
	const int fd = open(path, writable ? O_RDWR : O_RDONLY);
	if (fd < 0) return -1;
	const off_t size = lseek(fd, 0, SEEK_END);
	/* Bulk-Only READ(10)/WRITE(10) expose 512-byte logical blocks. Reject a
	 * partial final block rather than silently truncating user media and later
	 * reporting a capacity that cannot describe every host byte. */
	if (size <= 0 || size % USB_MSD_BLOCK_SIZE != 0) { close(fd); return -1; }
	UsbMassStorageFileBackend *f =
	    (UsbMassStorageFileBackend *)malloc(sizeof(*f));
	if (!f) { close(fd); return -1; }
	f->fd = fd; f->writable = writable;
	memset(backend, 0, sizeof(*backend));
	backend->opaque = f; backend->read_block = file_read;
	backend->write_block = writable ? file_write : NULL;
	backend->total_blocks = (uint64_t)size / USB_MSD_BLOCK_SIZE;
	backend->writable = writable;
	return 0;
}
void UsbMassStorageBackendCloseFile(UsbMassStorageBackend *backend)
{
	if (!backend || !backend->opaque) return;
	UsbMassStorageFileBackend *f = (UsbMassStorageFileBackend *)backend->opaque;
	if (f->fd >= 0) close(f->fd);
	free(f); memset(backend, 0, sizeof(*backend));
}
/*
 * Clean-room storage flush durability (StopStorage -> FlushWritableStorage,
 * F_FULLFSYNC on macOS, ATA 0xE7/0xEA FLUSH CACHE) and preflight media bounds check.
 *
 * Behavioral/contract inspiration (Tier 2, zero code copied): Ptolemy v1.0-gold
 * (dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
 * src/block.c, src/ata.c, product/InstallCore.swift, GPL-2.0-or-later):
 *   - F_FULLFSYNC on explicit flush and teardown; ATA 0xE7/0xEA failing with
 *     device error rather than silent success when durability fails;
 *   - APM / HFS+ / bare-HFS volume bitmap extent check against logical st_size.
 * Implemented independently against SheepStation's NewWorldMachine, AtaDevice,
 * AtapiDevice, UsbMassStorage, and sheeplib/preflight.py contracts.
 */
static bool flush_fd_durable(int fd)
{
#ifdef F_FULLFSYNC
	if (fcntl(fd, F_FULLFSYNC) == 0)
		return true;
	if (errno == ENOTSUP || errno == ENOTTY)
		return fsync(fd) == 0;
	return false;
#else
	return fsync(fd) == 0;
#endif
}

bool UsbMassStorageBackendFlushFile(const UsbMassStorageBackend *backend)
{
	if (!backend || !backend->opaque || backend->read_block != file_read)
		return true;
	const UsbMassStorageFileBackend *f = (const UsbMassStorageFileBackend *)backend->opaque;
	if (!f->writable || f->fd < 0)
		return true;
	return flush_fd_durable(f->fd);
}
