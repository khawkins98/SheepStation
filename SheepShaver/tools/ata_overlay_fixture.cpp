// Exercise the actual internal PIO/DMA batch callbacks without exporting a test API.
#include "../src/machine/dev_ata.cpp"
#include <cassert>

int main(int argc, char **argv)
{
	assert(argc == 4);
	AtaBackend be = {};
	assert(!AtaBackendOpenFile(argv[1], &be));
	const bool active = atoi(argv[3]);
	assert(used_overlay(be) == active);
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
		DeviceStateWriter w;
		assert(!d.SaveState(w));
		memset(actual, 42, sizeof(actual));
		assert(!be.write_sector(be.opaque, 128, actual));
		assert(used_overlay(be));
		assert(!file_write_sectors(be.opaque, 63, 2, actual));
		assert(!d.SaveState(w)); // invalidation cannot change the driver in RAM
		assert(!be.read_sector(be.opaque, 64, actual + 512));
		assert(!memcmp(actual, actual + 512, 512));
		assert(!be.read_sector(be.opaque, 0, actual));
		assert(memcmp(actual, expected, 512)); // original shorter ddSize
	}
	AtaBackendCloseFile(&be);
}
