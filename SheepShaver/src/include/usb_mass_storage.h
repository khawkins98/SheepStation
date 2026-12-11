/*
 * usb_mass_storage.h - bounded USB Mass Storage Bulk-Only device (#456).
 *
 * This is the device side of a period-appropriate external removable disk. It
 * deliberately owns neither OHCI DMA nor a host file: the controller supplies
 * USB packets and an injected block backend supplies 512-byte media. Keeping
 * those seams separate prevents a convenient host mount from masquerading as
 * guest-driven USB storage.
 *
 * Scope is the transparent-SCSI Bulk-Only subset used by classic disk drivers:
 * descriptors, GET_MAX_LUN/BULK_RESET, CBW/CSW, inquiry/sense/capacity,
 * READ(10), WRITE(10), and MODE SENSE(6). Unsupported media-change commands
 * fail with sense rather than claiming an eject/prevent state that is absent. Transfers
 * and command lengths are bounded; malformed wrappers stall instead of being
 * accepted. No guest-visible success is synthesized when media or a backend
 * operation is absent.
 */
#ifndef USB_MASS_STORAGE_H
#define USB_MASS_STORAGE_H

#include <stddef.h>
#include <stdint.h>

#define USB_MSD_BLOCK_SIZE 512u
#define USB_MSD_EP0_MAX_PACKET 8u
#define USB_MSD_BULK_MAX_PACKET 64u
#define USB_MSD_EP_OUT 0x01u
#define USB_MSD_EP_IN 0x82u

typedef int (*UsbMassStorageReadBlockFn)(void *, uint64_t, uint8_t *);
typedef int (*UsbMassStorageWriteBlockFn)(void *, uint64_t, const uint8_t *);

struct UsbMassStorageBackend {
	void *opaque;
	UsbMassStorageReadBlockFn read_block;
	UsbMassStorageWriteBlockFn write_block;
	uint64_t total_blocks;
	bool writable;
};

enum UsbMassStoragePacketResult {
	USB_MSD_PACKET_ACK = 0,
	USB_MSD_PACKET_NAK,
	USB_MSD_PACKET_STALL
};

struct UsbMassStorage {
	UsbMassStorageBackend backend;
	uint8_t address;
	uint8_t configured;
	uint8_t phase;
	uint8_t sense_key, sense_asc, sense_ascq;
	uint8_t cbw[31];
	uint8_t cbw_pos;
	uint8_t cdb_len;
	uint8_t command_status;
	uint32_t tag;
	uint32_t host_transfer_len;
	uint32_t transferred;
	uint64_t lba;
	uint32_t blocks_left;
	uint8_t block[USB_MSD_BLOCK_SIZE];
	uint16_t block_pos;
	uint16_t block_valid;
	uint8_t csw[13];
	uint8_t csw_pos;
	uint64_t cbws, csws, blocks_read, blocks_written;
	uint64_t malformed_cbws, command_failures, backend_errors;
};

void UsbMassStorageReset(UsbMassStorage *, const UsbMassStorageBackend *);
int UsbMassStorageControl(UsbMassStorage *, const uint8_t setup[8],
	uint8_t *reply, size_t reply_capacity);
UsbMassStoragePacketResult UsbMassStorageBulkOut(UsbMassStorage *,
	const uint8_t *data, size_t len, size_t *actual);
UsbMassStoragePacketResult UsbMassStorageBulkIn(UsbMassStorage *,
	uint8_t *data, size_t len, size_t *actual);
int UsbMassStorageBackendOpenFile(const char *path, bool writable,
	UsbMassStorageBackend *backend);
void UsbMassStorageBackendCloseFile(UsbMassStorageBackend *backend);
bool UsbMassStorageBackendFlushFile(const UsbMassStorageBackend *backend);

#endif
