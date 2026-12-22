// Exercise the actual internal PIO/DMA batch callbacks without exporting a test API.
#include "../../src/machine/dev_ata.cpp"
#include <cassert>

int main(int argc, char **argv)
{
	assert(argc == 4);
	AtaBackend be = {};
	assert(!AtaBackendOpenFile(argv[1], &be));
	const bool active = atoi(argv[3]);
	AtaFileBackend *file = (AtaFileBackend *)be.opaque;
	assert((file->overlay_end != 0) == active);
	uint8_t expected[129 * 512], actual[sizeof(expected)];
	int fd = open(argv[2], O_RDONLY);
	assert(fd >= 0 && read(fd, expected, sizeof(expected)) == sizeof(expected));
	close(fd);
	assert(!file_read_sectors(be.opaque, 0, 129, actual));
	assert(!memcmp(expected, actual, sizeof(actual)));
	for (unsigned i = 0; i < 129; ++i) {
		assert(!be.read_sector(be.opaque, i, actual));
		assert(!memcmp(expected + i * 512, actual, 512));
	}
	if (active) {
		AtaDevice d = {};
		d.slave_backend = be;
		DeviceStateWriter w, raw;
		AtaDevice plain = {};
		assert(plain.SaveState(raw) && raw.Bytes()[4] == 1);
		assert(d.SaveState(w) && w.Bytes()[4] == 2);
		auto restore = [](AtaDevice &device, const DeviceStateWriter &saved) {
			DeviceStateReader r(saved.Data());
			return device.LoadState(r) && r.ExpectEOF();
		};
		assert(restore(plain, raw) && restore(d, w));
		assert(!restore(plain, w));
		// Restoring a v1 snapshot (captured without an overlay) onto an overlay-armed
		// backend must succeed and disarm the overlay so reads match on-disk bytes.
		assert(restore(d, raw) && !file->overlay && !file->overlay_end);
		AtaBackendCloseFile(&be);
		d.slave_backend = {};
		assert(!AtaBackendOpenFile(argv[1], &be));
		file = (AtaFileBackend *)be.opaque;
		assert(file->overlay_end != 0);
		d.slave_backend = be;
		assert(restore(d, w));
		AtaDevice swapped = {};
		swapped.backend = be;
		assert(!restore(swapped, w));
		file->overlay[64 * 512] ^= 1;
		assert(!restore(d, w));
		file->overlay[64 * 512] ^= 1;
		memset(actual, 42, sizeof(actual));
		assert(!be.write_sector(be.opaque, 128, actual));
		assert(restore(d, w));
		// Pause after the first acknowledged sector of a two-sector PIO
		// write, before the second sector invalidates the driver view.
		d.batch_is_write = d.batch_dev = 1;
		d.batch_count = 2;
		d.batch_start_lba = d.cur_lba = 63;
		d.sectors_left = 1;
		memset(d.buf, 42, sizeof(d.buf));
		flush_write_sector(&d);
		DeviceStateWriter pending;
		assert(d.batch_sector_idx == 1 && file->overlay_end);
		assert(!d.SaveState(pending) && !pending.Bytes());
		flush_write_sector(&d);
		assert(!d.batch_is_write && !file->overlay_end);
		assert(!restore(d, w) && !d.SaveState(w)); // invalidation cannot change the driver in RAM
		assert(!be.read_sector(be.opaque, 64, actual + 512));
		assert(!memcmp(actual, actual + 512, 512));
		assert(!be.read_sector(be.opaque, 0, actual));
		assert(memcmp(actual, expected, 512)); // original shorter ddSize
	}
	AtaBackendCloseFile(&be);
}
