#include <fcntl.h>
#include <unistd.h>
#include <string>

#include <errno.h>
#include <sys/wait.h>
#include "ata_image_open.h"
#include "newworld_machine.h"
#include "../../include/native_pointer_trace.h"
#include "event_sched.h"

static uint64_t fake_via_now(void *) { return 123; }
static uint32_t fake_cuda_now(void *) { return 456; }
static int fake_adb(void *, uint8_t, const uint8_t *, int, uint8_t *, int)
{
	return 0;
}
static void fake_system_control(void *, uint8_t) {}
static void fake_schedule(void *, uint64_t, void (*)(void *), void *) {}
static void fake_latch(void *, uint8_t) {}
static int fake_ier_ready(void *) { return 1; }
static void fake_pic_output(void *, bool) {}
static void fake_scc_output(void *, int, bool) {}
static void fake_via_output(void *, bool) {}
static void fake_ata_output(void *, bool) {}
static void fake_atapi_output(void *, bool) {}
static void fake_usb_output(void *, bool) {}
static void fake_display_output(void *, bool) {}
static uint64_t fake_usb_now(void *opaque)
{
	return *static_cast<uint64_t *>(opaque);
}
static int fake_usb_memory(void *, uint32_t, void *, size_t, int) { return 0; }
static uint64_t fake_macio_read(void *, uint32_t, unsigned) { return 0x5au; }
static void fake_macio_write(void *, uint32_t, unsigned, uint64_t) {}
static unsigned fake_pic_reads;
static unsigned fake_ata_writes;
static unsigned fake_dbdma_reads;
static unsigned fake_atapi_reads;
static uint64_t fake_pic_read(void *opaque, uint32_t addr, unsigned size)
{
	++fake_pic_reads;
	return OpenPICRead(opaque, addr, size);
}
static void fake_pic_write(void *opaque, uint32_t addr, unsigned size,
	                       uint64_t value)
{
	OpenPICWrite(opaque, addr, size, value);
}
static uint64_t fake_ata_read(void *opaque, uint32_t addr, unsigned size)
{
	return AtaRead(opaque, addr, size);
}
static void fake_ata_write(void *opaque, uint32_t addr, unsigned size,
	                       uint64_t value)
{
	++fake_ata_writes;
	AtaWrite(opaque, addr, size, value);
}
static uint64_t fake_dbdma_read(void *opaque, uint32_t addr, unsigned size)
{
	++fake_dbdma_reads;
	return DbdmaRead(opaque, addr, size);
}
static void fake_dbdma_write(void *opaque, uint32_t addr, unsigned size,
	                         uint64_t value)
{
	DbdmaWrite(opaque, addr, size, value);
}
static uint64_t fake_atapi_read(void *opaque, uint32_t addr, unsigned size)
{
	++fake_atapi_reads;
	return AtapiRead(opaque, addr, size);
}
static void fake_atapi_write(void *opaque, uint32_t addr, unsigned size,
	                         uint64_t value)
{
	AtapiWrite(opaque, addr, size, value);
}
static uint64_t fake_usb_read(void *opaque, uint32_t addr, unsigned size)
{
	return UsbOhciRead(opaque, addr, size);
}
static void fake_usb_write(void *opaque, uint32_t addr, unsigned size,
	                       uint64_t value)
{
	UsbOhciWrite(opaque, addr, size, value);
}
static int fake_dbdma_memory(void *, uint32_t, void *, size_t, int) { return 0; }
static int fake_dbdma_transfer(DbdmaChannel *, void *, int, uint32_t,
	                           uint32_t request, int, uint32_t *residual)
{
	*residual = request;
	return 0;
}
static bool fake_locked_call(uint32_t, void (*fn)(void *), void *opaque)
{
	fn(opaque);
	return true;
}

static uint64_t producer_now;
static unsigned producer_display_locks;
static unsigned producer_usb_locks;
static unsigned producer_before_frames;
static unsigned producer_after_frames;
static uint64_t producer_frames_seen_after;
static bool producer_stop_on_lock;
static NewWorldMachine *producer_stop_machine;

static unsigned ati_pm4_reset_calls = 0;
static unsigned ati_pm4_bind_calls = 0;
static void fake_ati_pm4_bind(AtiRage128ProbeDevice *, void *) { ++ati_pm4_bind_calls; }
static void fake_ati_pm4_host_reset(void *opaque)
{
	NewWorldMachine *machine = static_cast<NewWorldMachine *>(opaque);
	/* ATI reset belongs between native display and storage. */
	assert(machine->display().control == 0);
	assert(machine->ata().reads == 9);
	++ati_pm4_reset_calls;
}

static uint64_t fake_producer_now(void *) { return producer_now; }
static unsigned producer_ati_locks;
static bool fake_producer_locked_call(uint32_t addr, void (*fn)(void *),
	                                  void *opaque)
{
	if (addr == NS_DISPLAY_BAR1_BASE)
		++producer_display_locks;
	else if (addr == USB_OHCI_CORE99_BASE)
		++producer_usb_locks;
	else if (addr == ATI_RAGE128_BAR2_BASE)
		++producer_ati_locks;
	else if (addr != AWACS_CORE99_BASE)
		assert(false);
	/* Model the scheduler race precisely: a due callback has been copied and
	 * reaches its device lock only after Stop cancelled its queued timer ID. */
	if (producer_stop_on_lock) {
		producer_stop_on_lock = false;
		producer_stop_machine->StopProducers();
	}
	fn(opaque);
	return true;
}
static void fake_before_usb_frame(void *) { ++producer_before_frames; }
static void fake_after_usb_frame(void *opaque, bool)
{
	NewWorldMachine *machine = static_cast<NewWorldMachine *>(opaque);
	/* Preparation must finish before the authentic tick and completion hook;
	 * otherwise frontend input policy would observe the following frame. */
	assert(producer_before_frames == producer_after_frames + 1);
	++producer_after_frames;
	producer_frames_seen_after = UsbOhciFrameNumber(&machine->usb_ohci());
}

static NewWorldCoreConfig core_config(unsigned * /*hook_count*/ = NULL,
	                                  EventScheduler *scheduler = NULL,
	                                  NewWorldMachine *owner = NULL)
{
	NewWorldCoreConfig config = {};
	config.openpic_enabled = true;
	config.via_now_ticks = fake_via_now;
	config.cuda_now_mac = fake_cuda_now;
	config.scheduler = scheduler;
	config.locked_call = fake_locked_call;
	config.cuda_adb = fake_adb;
	config.cuda_adb_opaque = owner ? &owner->adb() : NULL;
	config.cuda_system_control = fake_system_control;
	config.cuda_timer_delivery_enabled = true;
	config.cuda_timer_delivery_passive = true;
	config.cuda_schedule = fake_schedule;
	config.cuda_schedule_opaque = scheduler;
	config.cuda_latch = fake_latch;
	config.cuda_latch_opaque = owner ? &owner->via() : NULL;
	config.cuda_ier_ready = fake_ier_ready;
	config.openpic_output = fake_pic_output;
	config.scc_irq_output = fake_scc_output;
	config.via_irq_output = fake_via_output;
	return config;
}

static void make_image(char path[], size_t bytes)
{
	int fd = mkstemp(path);
	assert(fd >= 0);
	assert(ftruncate(fd, (off_t)bytes) == 0);
	assert(close(fd) == 0);
}

static void test_storage_lifecycle()
{
	char ata_path[] = "/tmp/newsheep-machine-ata-XXXXXX";
	char slave_path[] = "/tmp/newsheep-machine-slave-XXXXXX";
	char shared_path[] = "/tmp/newsheep-machine-shared-XXXXXX";
	char standalone_path[] = "/tmp/newsheep-machine-standalone-XXXXXX";
	char replacement_path[] = "/tmp/newsheep-machine-replacement-XXXXXX";
	make_image(ata_path, ATA_SECTOR_SIZE * 2u);
	make_image(slave_path, ATA_SECTOR_SIZE);
	make_image(shared_path, ATAPI_BLOCK_SIZE * 2u);
	make_image(standalone_path, ATAPI_BLOCK_SIZE);
	make_image(replacement_path, ATAPI_BLOCK_SIZE * 3u);

	NewWorldMachine machine;
	assert(machine.OpenAtaBackend(ata_path));
	assert(machine.OpenAtaSlaveBackend(slave_path));
	assert(machine.OpenSharedAtapiBackend(shared_path));
	assert(machine.OpenStandaloneAtapiBackend(standalone_path));
	assert(machine.AtaBackendInfo().open);
	assert(machine.AtaBackendInfo().unit_count == 2u);
	assert(machine.AtaBackendInfo().unit_bytes == ATA_SECTOR_SIZE);
	assert(machine.AtaSlaveBackendInfo().open);
	assert(machine.SharedAtapiBackendInfo().open);
	assert(machine.StandaloneAtapiBackendInfo().open);
	uint8_t sector[ATA_SECTOR_SIZE];
	memset(sector, 0xff, sizeof(sector));
	assert(machine.ReadAtaBackendSector(0, sector));
	assert(sector[0] == 0);
	assert(!machine.ReadAtaBackendSector(2, sector));
	assert(!machine.ReadAtaBackendSector(0, NULL));
	/* An owner cannot silently replace a live handle. Runtime media changes use
	 * ExchangeSharedAtapiMedia so the displaced handle is returned explicitly. */
	assert(!machine.OpenAtaBackend(ata_path));

	NewWorldStorageConfig config = {};
	config.ata_enabled = true;
	config.shared_atapi_requested = true;
	config.shared_atapi_slave = true;
	config.standalone_atapi_enabled = true;
	config.standalone_atapi_base = 0x12345000u;
	config.dbdma_enabled = true;
	config.dbdma_bind_enabled = true;
	config.dbdma_memory = fake_dbdma_memory;
	config.dbdma_memory_opaque = &machine;
	config.dbdma_transfer = fake_dbdma_transfer;
	config.dbdma_transfer_opaque = &machine.ata();
	config.irq_enabled = true;
	config.ata_irq_output = fake_ata_output;
	config.atapi_irq_output = fake_atapi_output;
	assert(machine.ConfigureStorage(config));
	assert(!machine.ConfigureStorage(config));
	assert(machine.InitialSharedCdPresent(shared_path));
	assert(!machine.InitialSharedCdPresent(replacement_path));
	assert(!machine.InitialSharedCdPresent(NULL));

	assert(machine.ata().base == ATA_CORE99_BASE);
	assert(machine.ata().backend.opaque != NULL);
	assert(machine.ata().slave_present == 1);
	assert(machine.ata().slave_backend.opaque != NULL);
	assert(machine.ata().atapi_present == 1);
	assert(machine.ata().atapi_device == ATA_DEV_DRV);
	assert(machine.ata().atapi.backend.opaque != NULL);
	assert(machine.ata().irq_fn == fake_ata_output);
	assert(machine.atapi().base == config.standalone_atapi_base);
	assert(machine.atapi().backend.opaque != NULL);
	assert(machine.atapi().irq_fn == fake_atapi_output);
	assert(machine.ata_dbdma().base == DBDMA_ATA_CORE99_BASE);
	assert(machine.ata_dbdma().memory == fake_dbdma_memory);
	assert(machine.ata_dbdma().memory_opaque == &machine);
	assert(machine.ata_dbdma().transfer == fake_dbdma_transfer);
	assert(machine.ata_dbdma().transfer_opaque == &machine.ata());

	/* Restart clears live state but restores topology and every injected edge. */
	machine.ata().reads = 9;
	machine.atapi().reads = 7;
	machine.ata_dbdma().reads = 5;
	machine.ResetStorage();
	assert(machine.ata().reads == 0 && machine.atapi().reads == 0);
	assert(machine.InitialSharedCdPresent(shared_path));
	assert(machine.ata_dbdma().reads == 0);
	assert(machine.ata().slave_present == 1);
	assert(machine.ata().atapi_present == 1);
	assert(machine.ata().atapi_device == ATA_DEV_DRV);
	assert(machine.ata().irq_fn == fake_ata_output);
	assert(machine.atapi().irq_fn == fake_atapi_output);
	assert(machine.ata_dbdma().memory == fake_dbdma_memory);

	/* #3360: guest ATAPI START STOP UNIT eject must persist across ResetStorage()
	 * rather than silently re-inserting the ejected host backend on Restart. */
	{
		NewWorldStorageProfileSnapshot before_eject = {};
		machine.CaptureStorageProfile(&before_eject);
		const uint8_t eject_cdb[ATAPI_CDB_LEN] = {
			ATAPI_SCSI_START_STOP_UNIT, 0, 0, 0, 0x02u
		};
		assert(AtapiExecutePacket(&machine.ata().atapi, eject_cdb) == 0);
		assert(machine.ata().atapi.present == 0);
		assert(machine.ata().atapi.guest_ejects == 1);
		assert(!machine.InitialSharedCdPresent(shared_path));
		assert(AtapiExecutePacket(&machine.atapi(), eject_cdb) == 0);
		assert(machine.atapi().present == 0);
		assert(machine.atapi().guest_ejects == 1);

		machine.ResetStorage();
		assert(!machine.SharedAtapiBackendInfo().open);
		assert(machine.ata().atapi_present == 1);
		assert(machine.ata().atapi.present == 0);
		assert(machine.ata().atapi.backend.opaque == NULL);
		assert(!machine.StandaloneAtapiBackendInfo().open);
		assert(machine.atapi().present == 0);
		assert(machine.atapi().backend.opaque == NULL);
		NewWorldStorageProfileSnapshot after_eject = {};
		machine.CaptureStorageProfile(&after_eject);
		assert(after_eject.generations[2] > before_eject.generations[2]);
		assert(after_eject.generations[3] > before_eject.generations[3]);

		/* Re-inserting media via ExchangeSharedAtapiMedia() after a guest eject
		 * must succeed with require_empty=true and survive a subsequent Restart. */
		AtapiBackend reinserted = {};
		AtapiBackend retired_none = {};
		bool occ = true;
		uint64_t gen = 0;
		assert(AtapiBackendOpenFile(shared_path, &reinserted) == 0);
		assert(machine.ExchangeSharedAtapiMedia(
		    &reinserted, true, true, &retired_none, &occ, &gen));
		assert(!occ && reinserted.opaque == NULL && retired_none.opaque == NULL);
		assert(machine.SharedAtapiBackendInfo().open);
		assert(machine.ata().atapi.present == 1);

		/* Guest eject followed by host re-insert BEFORE Restart must keep the
		 * newly inserted disc present across ResetStorage(). Consume the
		 * post-insert UNIT ATTENTION first via TEST UNIT READY. */
		const uint8_t tur_cdb[ATAPI_CDB_LEN] = { ATAPI_SCSI_TEST_UNIT_READY };
		assert(AtapiExecutePacket(&machine.ata().atapi, tur_cdb) == -1);
		assert(AtapiExecutePacket(&machine.ata().atapi, eject_cdb) == 0);
		assert(machine.ata().atapi.present == 0);
		assert(machine.ata().atapi.guest_ejects == 1);
		AtapiBackend reinsert2 = {};
		AtapiBackend retired2 = {};
		assert(AtapiBackendOpenFile(shared_path, &reinsert2) == 0);
		assert(machine.ExchangeSharedAtapiMedia(
		    &reinsert2, true, true, &retired2, &occ, &gen));
		assert(!occ && reinsert2.opaque == NULL && retired2.opaque != NULL);
		AtapiBackendCloseFile(&retired2);
		assert(machine.ata().atapi.present == 1);
		machine.ResetStorage();
		assert(machine.SharedAtapiBackendInfo().open);
		assert(!machine.InitialSharedCdPresent(shared_path));
		assert(machine.ata().atapi.present == 1);
		assert(machine.ata().atapi.backend.opaque != NULL);
	}

	AtapiBackend incoming = {};
	AtapiBackend retired = {};
	bool occupied = false;
	uint64_t generation = 0;
	assert(AtapiBackendOpenFile(replacement_path, &incoming) == 0);
	assert(!machine.ExchangeSharedAtapiMedia(
	    &incoming, true, true, &retired, &occupied, &generation));
	assert(occupied && incoming.opaque != NULL && retired.opaque == NULL);
	assert(machine.ExchangeSharedAtapiMedia(
	    &incoming, true, false, &retired, &occupied, &generation));
	assert(incoming.opaque == NULL && retired.opaque != NULL);
	assert(machine.SharedAtapiBackendInfo().unit_count == 3u);
	assert(machine.SharedAtapiBackendInfo().unit_bytes == ATAPI_BLOCK_SIZE);
	assert(machine.ata().atapi.backend.opaque != NULL);
	assert(generation != 0);
	AtapiBackendCloseFile(&retired);
	const uint64_t insert_generation = generation;
	assert(machine.ExchangeSharedAtapiMedia(
	    NULL, false, false, &retired, &occupied, &generation));
	assert(retired.opaque != NULL);
	assert(!machine.SharedAtapiBackendInfo().open);
	assert(machine.ata().atapi.present == 0);
	assert(generation > insert_generation);
	AtapiBackendCloseFile(&retired);

	machine.StopStorage();
	assert(!machine.AtaBackendInfo().open);
	assert(!machine.AtaSlaveBackendInfo().open);
	assert(!machine.SharedAtapiBackendInfo().open);
	assert(!machine.StandaloneAtapiBackendInfo().open);
	assert(!machine.ReadAtaBackendSector(0, sector));
	assert(machine.AtaBackendInfo().unit_count == 0);
	assert(machine.SharedAtapiBackendInfo().unit_bytes == 0);
	machine.StopStorage();

	assert(unlink(ata_path) == 0);
	assert(unlink(slave_path) == 0);
	assert(unlink(shared_path) == 0);
	assert(unlink(standalone_path) == 0);
	assert(unlink(replacement_path) == 0);

	/* Empty media and disabled injections are still a complete topology: a
	 * discoverable master packet drive, standalone empty drive, and unbound DMA. */
	NewWorldMachine empty;
	NewWorldStorageConfig empty_config = {};
	empty_config.ata_enabled = true;
	empty_config.shared_atapi_requested = true;
	empty_config.shared_atapi_slave = false;
	empty_config.standalone_atapi_enabled = true;
	empty_config.standalone_atapi_base = ATAPI_CORE99_BASE;
	empty_config.dbdma_enabled = true;
	assert(empty.ConfigureStorage(empty_config));
	assert(empty.ata().backend.opaque == NULL);
	assert(empty.ata().slave_present == 0);
	assert(empty.ata().atapi_present == 1);
	assert(empty.ata().atapi_device == 0);
	assert(empty.ata().atapi.present == 0);
	assert(empty.atapi().present == 0);
	assert(empty.ata().irq_fn == NULL);
	assert(empty.atapi().irq_fn == NULL);
	assert(empty.ata_dbdma().memory == NULL);
	assert(empty.ata_dbdma().transfer == NULL);
	empty.StopStorage();

	/* #958: the machine owner preserves direct-access identity across Restart
	 * and refuses the CD tray's untyped runtime swap. A passing packet-core test
	 * alone would miss either composition regression. */
	char zip_path[] = "/tmp/newsheep-nw-zip-XXXXXX";
	int zip_fd = mkstemp(zip_path);
	assert(zip_fd >= 0);
	assert(ftruncate(zip_fd, 8 * ATAPI_ZIP_BLOCK_SIZE) == 0);
	close(zip_fd);
	NewWorldMachine zip;
	assert(zip.OpenSharedAtapiZipBackend(zip_path, true));
	NewWorldStorageConfig zip_config = {};
	zip_config.ata_enabled = true;
	zip_config.shared_atapi_requested = true;
	zip_config.shared_atapi_slave = true;
	zip_config.shared_atapi_zip = true;
	assert(zip.ConfigureStorage(zip_config));
	assert(zip.ata().atapi.peripheral_type == ATAPI_PERIPHERAL_DIRECT_ACCESS);
	assert(zip.ata().atapi.logical_block_size == ATAPI_ZIP_BLOCK_SIZE);
	assert(zip.SharedAtapiBackendInfo().unit_bytes == ATAPI_ZIP_BLOCK_SIZE);
	assert(!zip.SharedAtapiBackendInfo().read_only);
	AtapiBackend cd_swap = {};
	cd_swap.opaque = &zip;
	cd_swap.total_blocks = 1;
	cd_swap.block_size = ATAPI_BLOCK_SIZE;
	assert(!zip.ExchangeSharedAtapiMedia(
	    &cd_swap, true, false, NULL, NULL, NULL));
	assert(cd_swap.opaque == &zip);
	zip.ResetStorage();
	assert(zip.ata().atapi.peripheral_type == ATAPI_PERIPHERAL_DIRECT_ACCESS);
	zip.StopStorage();
	assert(unlink(zip_path) == 0);
}

struct CapturedRegion {
	uint32_t base;
	uint32_t size;
	MMIORegionKind kind;
	const MMIODevice *device;
};
static CapturedRegion captured_regions[8];
static unsigned captured_count;
static int capture_fail_at;

static bool capture_region(uint32_t base, uint32_t size, MMIORegionKind kind,
	                       const MMIODevice *device)
{
	assert(captured_count < sizeof(captured_regions) / sizeof(captured_regions[0]));
	captured_regions[captured_count] = { base, size, kind, device };
	const bool pass = (int)captured_count != capture_fail_at;
	++captured_count;
	return pass;
}

static void reset_capture(int fail_at = -1)
{
	memset(captured_regions, 0, sizeof(captured_regions));
	captured_count = 0;
	capture_fail_at = fail_at;
}

static void assert_captured(unsigned index, uint32_t base, uint32_t size,
	                        const char *name, void *opaque)
{
	assert(index < captured_count);
	const CapturedRegion &region = captured_regions[index];
	assert(region.base == base);
	assert(region.size == size);
	assert(region.kind == MMIO_TRAPPED);
	assert(strcmp(region.device->name, name) == 0);
	assert(region.device->opaque == opaque);
}

static int assert_region(uint32_t addr, uint32_t expected_base,
	                     uint32_t expected_size, const char *expected_name)
{
	const int index = MMIOBusLookup(addr);
	assert(index >= 0);
	char name[32] = {};
	uint32_t base = 0;
	uint32_t size = 0;
	MMIORegionStats stats = {};
	assert(MMIOBusGetStats(index, name, &base, &size, &stats));
	assert(strcmp(name, expected_name) == 0);
	assert(base == expected_base && size == expected_size);
	return index;
}

static NewWorldCoreMMIOConfig core_mmio_config(
	NewWorldMMIORegisterFn register_region)
{
	NewWorldCoreMMIOConfig core = {};
	core.register_region = register_region;
	core.macio_read = fake_macio_read;
	core.macio_write = fake_macio_write;
	core.openpic_read = fake_pic_read;
	core.openpic_write = fake_pic_write;
	return core;
}

static void configure_mmio_core(NewWorldMachine &machine, bool openpic_enabled)
{
	NewWorldCoreConfig config = core_config(NULL);
	config.openpic_enabled = openpic_enabled;
	assert(machine.ConfigureCore(config));
}

static NewWorldStorageMMIOConfig storage_mmio_config(
	NewWorldMMIORegisterFn register_region)
{
	NewWorldStorageMMIOConfig storage = {};
	storage.register_region = register_region;
	storage.ata_read = fake_ata_read;
	storage.ata_write = fake_ata_write;
	storage.dbdma_read = fake_dbdma_read;
	storage.dbdma_write = fake_dbdma_write;
	storage.atapi_read = fake_atapi_read;
	storage.atapi_write = fake_atapi_write;
	return storage;
}

static NewWorldStorageConfig full_storage_config()
{
	NewWorldStorageConfig storage = {};
	storage.ata_enabled = true;
	storage.standalone_atapi_enabled = true;
	storage.standalone_atapi_base = ATAPI_CORE99_BASE;
	storage.dbdma_enabled = true;
	return storage;
}

static void test_mmio_registration_contract()
{
	NewWorldMachine machine;
	reset_capture();
	assert(!machine.RegisterCoreMMIO(core_mmio_config(capture_region)));
	assert(captured_count == 0);
	configure_mmio_core(machine, true);
	assert(machine.RegisterCoreMMIO(core_mmio_config(capture_region)));
	assert(captured_count == 4);
	assert_captured(0, 0xF3000000u, 0x80000u, "macio-stub", NULL);
	assert_captured(1, 0xF3012000u, 0x1000u, "scc8530", &machine.scc());
	assert_captured(2, 0xF3016000u, 0x2000u, "via6522", &machine.via());
	assert_captured(3, OPENPIC_CORE99_BASE, OPENPIC_REGION_SPAN,
	                "openpic", &machine.openpic());
	assert(captured_regions[3].device->read == fake_pic_read);

	assert(machine.ConfigureStorage(full_storage_config()));
	reset_capture();
	assert(machine.RegisterStorageMMIO(storage_mmio_config(capture_region)));
	assert(captured_count == 3);
	assert_captured(0, ATA_CORE99_BASE, ATA_REGION_SPAN,
	                "dev-ata", &machine.ata());
	assert_captured(1, DBDMA_ATA_CORE99_BASE, DBDMA_ATA_REGION_SPAN,
	                "ata-dbdma", &machine.ata_dbdma());
	assert_captured(2, ATAPI_CORE99_BASE, ATAPI_REGION_SPAN,
	                "dev-atapi", &machine.atapi());
	assert(captured_regions[0].device->write == fake_ata_write);
	assert(captured_regions[1].device->read == fake_dbdma_read);
	assert(captured_regions[2].device->read == fake_atapi_read);

	/* The bus cannot roll back a successful prefix. A failed phase is therefore
	 * terminal and must not continue registering later devices or permit retry. */
	NewWorldMachine core_failure;
	configure_mmio_core(core_failure, true);
	reset_capture(2);
	assert(!core_failure.RegisterCoreMMIO(
	    core_mmio_config(capture_region)));
	assert(captured_count == 3);
	assert(strcmp(captured_regions[2].device->name, "via6522") == 0);
	assert(!core_failure.RegisterCoreMMIO(
	    core_mmio_config(capture_region)));
	assert(captured_count == 3);

	NewWorldMachine storage_failure;
	assert(storage_failure.ConfigureStorage(full_storage_config()));
	reset_capture(1);
	assert(!storage_failure.RegisterStorageMMIO(
	    storage_mmio_config(capture_region)));
	assert(captured_count == 2);
	assert(strcmp(captured_regions[1].device->name, "ata-dbdma") == 0);
	assert(!storage_failure.RegisterStorageMMIO(
	    storage_mmio_config(capture_region)));
	assert(captured_count == 2);

	NewWorldMachine disabled;
	configure_mmio_core(disabled, false);
	reset_capture();
	assert(disabled.RegisterCoreMMIO(core_mmio_config(capture_region)));
	assert(captured_count == 3);
	NewWorldStorageConfig no_storage = {};
	assert(disabled.ConfigureStorage(no_storage));
	reset_capture();
	assert(disabled.RegisterStorageMMIO(storage_mmio_config(capture_region)));
	assert(captured_count == 0);

	NewWorldMachine usb;
	uint64_t now_ns = 0;
	NewWorldUSBConfig usb_config = {};
	usb_config.enabled = true;
	usb_config.hid_mouse_enabled = true;
	usb_config.hid_attach_ticks = 3;
	usb_config.now_ns = fake_usb_now;
	usb_config.clock_opaque = &now_ns;
	usb_config.memory = fake_usb_memory;
	assert(usb.ConfigureUSB(usb_config));
	NewWorldUSBMMIOConfig usb_mmio = {};
	usb_mmio.register_region = capture_region;
	usb_mmio.read = fake_usb_read;
	usb_mmio.write = fake_usb_write;
	reset_capture();
	assert(usb.RegisterUSBMMIO(usb_mmio));
	assert(captured_count == 1);
	assert_captured(0, USB_OHCI_CORE99_BASE, USB_OHCI_REGION_SPAN,
	                "usb-ohci", &usb.usb_ohci());
	assert(!usb.RegisterUSBMMIO(usb_mmio));

	/* USB is its own registration phase, but it has the same terminal-failure
	 * rule as core/storage: the bus may have accepted the region before its
	 * callback reports failure and offers no removal primitive. */
	NewWorldMachine usb_failure;
	assert(usb_failure.ConfigureUSB(usb_config));
	reset_capture(0);
	assert(!usb_failure.RegisterUSBMMIO(usb_mmio));
	assert(captured_count == 1);
	assert(!usb_failure.RegisterUSBMMIO(usb_mmio));
	assert(captured_count == 1);

	NewWorldMachine no_usb;
	NewWorldUSBConfig disabled_usb = {};
	assert(no_usb.ConfigureUSB(disabled_usb));
	reset_capture();
	assert(no_usb.RegisterUSBMMIO(usb_mmio));
	assert(captured_count == 0);
}

static void test_usb_lifecycle()
{
	NewWorldMachine machine;
	char storage_path[] = "/tmp/newsheep-machine-usb-msd-XXXXXX";
	make_image(storage_path, USB_MSD_BLOCK_SIZE * 2u);
	uint64_t now_ns = 1000000;
	static NsPointerTrace pointer_trace = {};
	NewWorldUSBConfig config = {};
	config.pointer_trace = &pointer_trace;
	config.enabled = true;
	config.hid_mouse_enabled = true;
	config.mass_storage_enabled = true;
	config.mass_storage_attach_ticks = 1;
	config.producer_trace_enabled = true;
	config.hid_low_speed = true;
	config.hid_attach_ticks = 3;
	config.now_ns = fake_usb_now;
	config.clock_opaque = &now_ns;
	config.memory = fake_usb_memory;
	config.memory_opaque = &machine;
	assert(machine.ConfigureUSB(config));
	assert(machine.OpenUSBMassStorageBackend(storage_path));
	assert(machine.usb_ohci().mass_storage == &machine.usb_mass_storage());
	assert(machine.usb_mass_storage().backend.total_blocks == 2);
	assert(!machine.ConfigureUSB(config));
	machine.BindUSBIRQ(fake_usb_output, &machine);

	assert(machine.usb_ohci().base == USB_OHCI_CORE99_BASE);
	assert(machine.usb_ohci().memory == fake_usb_memory);
	assert(machine.usb_ohci().memory_opaque == &machine);
	assert(machine.usb_ohci().hid_mouse == &machine.usb_hid_mouse());
	assert(machine.usb_ohci().producer_trace_enabled);
	assert(machine.usb_ohci().irq_fn == fake_usb_output);
	assert(!machine.USBHotplugTick());
	machine.usb_ohci().control = OHCI_HCFS_OPERATIONAL;
	machine.usb_ohci().intenable = OHCI_INT_MIE | OHCI_INT_RHSC;
	assert(!machine.USBHotplugTick());
	assert(!machine.USBHotplugTick());
	/* Readiness must be consecutive. Counting wall time across a guest reset
	 * recreates the boot-present race this delayed attachment was built to avoid. */
	machine.usb_ohci().control = OHCI_HCFS_RESET;
	assert(!machine.USBHotplugTick());
	machine.usb_ohci().control = OHCI_HCFS_OPERATIONAL;
	assert(!machine.USBHotplugTick());
	assert(!machine.USBHotplugTick());
	assert(machine.USBHotplugTick());
	assert(machine.usb_ohci().portstatus[0] & OHCI_PORT_CCS);
	assert(machine.usb_ohci().portstatus[0] & OHCI_PORT_LSDA);

	now_ns += 1000000;
	assert(!machine.USBFrameTick());
	assert(UsbOhciFrameNumber(&machine.usb_ohci()) == 1);
	NsNativePointerToken token = { 1, 1000, 7, 9, true };
	ns_pointer_trace_target(&pointer_trace, &token, 45, 88, true, 1);
	assert(pointer_trace.active);
	machine.ResetUSB();
	assert(!pointer_trace.active && machine.usb_hid_mouse().pointer_trace == &pointer_trace);
	assert(pointer_trace.rows[pointer_trace.used - 1].reason == NS_PTR_RESET);
	assert(machine.usb_ohci().control == OHCI_HCFS_RESET);
	assert((machine.usb_ohci().portstatus[0] & OHCI_PORT_CCS) == 0);
	assert(machine.usb_ohci().memory == fake_usb_memory);
	assert(machine.usb_ohci().hid_mouse == &machine.usb_hid_mouse());
	assert(machine.usb_ohci().mass_storage == &machine.usb_mass_storage());
	assert(machine.usb_mass_storage().backend.total_blocks == 2);
	/* Reset intentionally withdraws IRQ like the other machine devices; the
	 * frontend rebinds after the shared PCI/OpenPIC wire has been reset. */
	assert(machine.usb_ohci().irq_fn == NULL);
	// Warm diagnostic reset uses the same injected region lock as RPC/input.
	NewWorldDisplayConfig no_display = {};
	assert(machine.ConfigureDisplay(no_display));
	EventScheduler scheduler;
	static unsigned warm_calls = 0;
	static bool warm_allow = true;
	NewWorldProducerConfig producers = {};
	producers.scheduler = &scheduler;
	producers.now_ns = fake_usb_now;
	producers.clock_opaque = &now_ns;
	producers.locked_call = [](uint32_t addr, void (*fn)(void *), void *opaque) -> bool {
		assert(addr == USB_OHCI_CORE99_BASE); ++warm_calls;
		if (!warm_allow) return false;
		fn(opaque); return true;
	};
	assert(machine.ConfigureProducers(producers));
	unsigned generation = pointer_trace.generation;
	token.sequence = 2;
	ns_pointer_trace_target(&pointer_trace, &token, 90, 100, true, 0);
	machine.usb_ohci().control = OHCI_HCFS_OPERATIONAL;
	machine.ResetUSB();
	assert(warm_calls == 1 && pointer_trace.generation == generation + 1);
	assert(!pointer_trace.active && !pointer_trace.unavailable);
	assert(machine.usb_hid_mouse().pointer_trace == &pointer_trace);
	// Refusal executes no callback, but required device reset still happens once.
	warm_allow = false; generation = pointer_trace.generation; token.sequence = 3;
	ns_pointer_trace_target(&pointer_trace, &token, 120, 130, true, 0);
	machine.usb_ohci().control = OHCI_HCFS_OPERATIONAL;
	machine.usb_hid_mouse().reports_sent = 99;
	machine.ResetUSB();
	assert(warm_calls == 2 && pointer_trace.generation == generation + 1);
	assert(pointer_trace.unavailable && !pointer_trace.active);
	assert(pointer_trace.rows[pointer_trace.used - 1].reason == NS_PTR_RESET_UNAVAILABLE);
	assert(machine.usb_ohci().control == OHCI_HCFS_RESET && machine.usb_hid_mouse().reports_sent == 0);
	token.sequence = 4;
	ns_pointer_trace_target(&pointer_trace, &token, 140, 150, true, 0);
	assert(!pointer_trace.active); // unavailable reset never becomes measured success
	machine.StopStorage();
	assert(machine.usb_ohci().mass_storage == NULL);
	assert(machine.usb_mass_storage().backend.opaque == NULL);
	assert(unlink(storage_path) == 0);
}

static void test_display_lifecycle()
{
	NewWorldMachine machine;
	NewWorldDisplayConfig config = {};
	config.enabled = true;
	assert(machine.ConfigureDisplay(config));
	assert(!machine.ConfigureDisplay(config));
	assert(machine.display().initialized);
	assert(machine.display().base == NS_DISPLAY_BAR1_BASE);
	machine.BindDisplayIRQ(fake_display_output, &machine);
	assert(machine.display().irq_fn == fake_display_output);
	assert(machine.display().irq_opaque == &machine);

	reset_capture();
	assert(machine.RegisterDisplayMMIO(capture_region));
	assert(captured_count == 1);
	assert(captured_regions[0].base == NS_DISPLAY_BAR1_BASE);
	assert(captured_regions[0].size == NS_DISPLAY_BAR1_SIZE);
	assert(captured_regions[0].kind == MMIO_TRAPPED_SPARSE);
	assert(strcmp(captured_regions[0].device->name, "newsheep-display") == 0);
	assert(captured_regions[0].device->opaque == &machine.display());
	assert(!machine.RegisterDisplayMMIO(capture_region));

	NewWorldMachine failure;
	assert(failure.ConfigureDisplay(config));
	reset_capture(0);
	assert(!failure.RegisterDisplayMMIO(capture_region));
	assert(captured_count == 1);
	assert(!failure.RegisterDisplayMMIO(capture_region));
	assert(captured_count == 1);

	machine.display().control = NS_DISPLAY_CONTROL_ENABLE;
	machine.display().irq_mask = NS_DISPLAY_IRQ_VBL;
	machine.DisplayVBLTick();
	assert(machine.display().irq_status == NS_DISPLAY_IRQ_VBL);
	assert(machine.display().irq_asserted);
	machine.ResetDisplay();
	assert(machine.display().control == 0);
	assert(machine.display().irq_status == 0);
	assert(machine.display().irq_fn == fake_display_output);
	machine.QuiesceDisplay();
	assert(machine.display().initialized);
	assert(machine.display().control == 0);
	assert(machine.display().irq_status == 0);
	assert(!machine.display().irq_asserted);
	assert(machine.display().irq_fn == fake_display_output);

	NewWorldMachine disabled;
	NewWorldDisplayConfig no_display = {};
	assert(disabled.ConfigureDisplay(no_display));
	reset_capture();
	assert(disabled.RegisterDisplayMMIO(capture_region));
	assert(captured_count == 0);
}

static void test_producer_lifecycle()
{
	NewWorldMachine machine;
	NewWorldDisplayConfig display = { true };
	assert(machine.ConfigureDisplay(display));
	NewWorldUSBConfig usb = {};
	usb.enabled = true;
	usb.hid_mouse_enabled = true;
	usb.now_ns = fake_producer_now;
	assert(machine.ConfigureUSB(usb));

	EventScheduler scheduler;
	producer_now = 0;
	producer_display_locks = producer_usb_locks = 0;
	producer_before_frames = producer_after_frames = 0;
	producer_frames_seen_after = 0;
	scheduler.set_clock_source([]() { return producer_now; });
	NewWorldProducerConfig config = {};
	config.scheduler = &scheduler;
	config.now_ns = fake_producer_now;
	config.locked_call = fake_producer_locked_call;
	config.before_usb_frame = fake_before_usb_frame;
	config.after_usb_frame = fake_after_usb_frame;
	config.after_usb_frame_opaque = &machine;
	assert(machine.ConfigureProducers(config));
	assert(!machine.ConfigureProducers(config));
	assert(machine.StartProducers());
	assert(!machine.StartProducers());

	producer_now = 1000000ull;
	scheduler.run_due_events();
	assert(producer_usb_locks == 1);
	assert(producer_before_frames == 1 && producer_after_frames == 1);
	assert(producer_frames_seen_after == 1);
	producer_now = 16625000ull;
	scheduler.run_due_events();
	assert(producer_display_locks == 1);
	assert(producer_usb_locks == 2);
	producer_now = 100000000ull;
	scheduler.run_due_events();
	/* The 100 ms boundary fires both USB producers under the OHCI lock. */
	assert(producer_usb_locks == 4);
	assert(producer_before_frames == 3 && producer_after_frames == 3);

	machine.StopProducers();
	const unsigned locks_after_stop =
		producer_display_locks + producer_usb_locks;
	producer_now += 1000000000ull;
	scheduler.run_due_events();
	assert(producer_display_locks + producer_usb_locks == locks_after_stop);
	machine.StopProducers();
	assert(machine.StartProducers());
	machine.StopProducers();
	const unsigned locks_before_disabled =
		producer_display_locks + producer_usb_locks;

	/* Disabled topology is still a valid configured lifecycle and schedules no
	 * callbacks; this keeps recovery gates from needing a parallel code path. */
	NewWorldMachine disabled;
	display.enabled = false;
	assert(disabled.ConfigureDisplay(display));
	usb.enabled = false;
	usb.hid_mouse_enabled = false;
	assert(disabled.ConfigureUSB(usb));
	NewWorldProducerConfig disabled_config = config;
	disabled_config.after_usb_frame_opaque = &disabled;
	assert(disabled.ConfigureProducers(disabled_config));
	assert(disabled.StartProducers());
	producer_now += 1000000000ull;
	scheduler.run_due_events();
	assert(producer_display_locks + producer_usb_locks == locks_before_disabled);
	disabled.StopProducers();

	NewWorldMachine raced;
	display.enabled = true;
	assert(raced.ConfigureDisplay(display));
	assert(raced.ConfigureUSB(usb)); /* usb remains disabled from above */
	EventScheduler raced_scheduler;
	producer_now = 0;
	raced_scheduler.set_clock_source([]() { return producer_now; });
	NewWorldProducerConfig raced_config = config;
	raced_config.scheduler = &raced_scheduler;
	raced_config.after_usb_frame_opaque = &raced;
	assert(raced.ConfigureProducers(raced_config));
	assert(raced.StartProducers());
	producer_stop_machine = &raced;
	producer_stop_on_lock = true;
	producer_now = 16625000ull;
	raced_scheduler.run_due_events();
	assert(raced.display().vbl_ticks == 0);
	raced.StopProducers();
}

static void test_runtime_lifecycle()
{
	NewWorldMachine machine;
	char ata_path[] = "/tmp/newsheep-runtime-ata-XXXXXX";
	make_image(ata_path, ATA_SECTOR_SIZE);
	assert(machine.OpenAtaBackend(ata_path));
	unsigned pic_reset_hooks = 0;
	EventScheduler scheduler;
	producer_now = 0;
	scheduler.set_clock_source([]() { return producer_now; });
	assert(machine.ConfigureCore(
	    core_config(&pic_reset_hooks, &scheduler, &machine)));
	assert(machine.ConfigureStorage(full_storage_config()));
	NewWorldDisplayConfig display = { true };
	assert(machine.ConfigureDisplay(display));
	NewWorldUSBConfig usb = {};
	usb.enabled = true;
	usb.hid_mouse_enabled = true;
	usb.now_ns = fake_producer_now;
	assert(machine.ConfigureUSB(usb));

	NewWorldAtiConfig ati = {};
	ati.enabled = true;
	ati.coherent_apertures = true;
	ati.agp_topology_enabled = true;
	ati.vblank_irq_enabled = true;
	ati.pm4_bind_callbacks = fake_ati_pm4_bind;
	ati.pm4_host_reset = fake_ati_pm4_host_reset;
	ati.pm4_host_reset_opaque = &machine;
	ati_pm4_bind_calls = 0;
	ati_pm4_reset_calls = 0;
	assert(machine.ConfigureAti(ati));
	assert(ati_pm4_bind_calls == 1);

	NewWorldGmacConfig gmac_cfg = {};
	gmac_cfg.enabled = true;
	const uint8_t mac[6] = GMAC_DEFAULT_MAC_INIT;
	memcpy(gmac_cfg.mac, mac, sizeof(mac));
	assert(machine.ConfigureGmac(gmac_cfg));

	NewWorldPciConfig pci_cfg = {};
	pci_cfg.scan_enabled = true;
	pci_cfg.usb_enabled = true;
	pci_cfg.gmac_enabled = true;
	pci_cfg.agp_topology_enabled = true;
	pci_cfg.display_ati_device_id = PCI_ATI_R100_DISPLAY_DEVICE_ID;
	assert(machine.ConfigurePci(pci_cfg));

	NewWorldRuntimeConfig runtime = {};
	runtime.display_irq = fake_display_output;
	runtime.usb_irq = fake_usb_output;
	assert(machine.ConfigureRuntime(runtime));
	assert(!machine.ConfigureRuntime(runtime));

	NewWorldProducerConfig producer = {};
	producer.scheduler = &scheduler;
	producer.now_ns = fake_producer_now;
	producer.locked_call = fake_producer_locked_call;
	assert(machine.ConfigureProducers(producer));
	machine.BindRuntime();
	assert(machine.display().irq_fn == fake_display_output);
	assert(machine.usb_ohci().irq_fn == fake_usb_output);
	assert(machine.ati_rage128_probe().irq_fn != NULL);
	assert(machine.gmac().irq_fn != NULL);
	assert(machine.StartRuntime());
	assert(!machine.StartRuntime());

	machine.display().control = NS_DISPLAY_CONTROL_ENABLE;
	machine.ata().reads = 9;
	machine.usb_ohci().reads = 7;
	machine.ati_rage128_probe().vblank_ticks = 4;
	machine.gmac().reads = 11;
	machine.pci_config().addr_reads = 5;
	machine.pci_agp_config().data_reads = 6;
	machine.SetDisplayIRQEdge(true);
	assert(machine.pci_shared_display_level());
	machine.StopRuntime();
	machine.StopRuntime();
	machine.ResetRuntimeForRestart();
	assert(ati_pm4_reset_calls == 1);
	assert(machine.ati_rage128_probe().vblank_ticks == 0);
	assert(machine.gmac().reads == 0);
	assert(machine.pci_config().addr_reads == 0);
	assert(machine.pci_agp_config().data_reads == 0);
	assert(!machine.pci_shared_display_level());
	assert(!machine.pci_shared_usb_level());
	/* Runtime reset never closes host media; final StopStorage alone owns that
	 * irreversible teardown boundary. This distinguishes a restartable device
	 * reset from a process teardown that would make the boot disk disappear. */
	assert(machine.AtaBackendInfo().open);
	machine.BindRuntime();
	assert(machine.display().irq_fn == fake_display_output);
	assert(machine.usb_ohci().irq_fn == fake_usb_output);
	assert(machine.StartRuntime());
	machine.StopRuntime();
	machine.StopStorage();
	assert(!machine.AtaBackendInfo().open);
	assert(unlink(ata_path) == 0);
}

static uint8_t gmac_restart_ram[0x20000];
static int gmac_restart_mem(void *, uint32_t pa, void *buf, size_t len, int write)
{
	if ((uint64_t)pa + len > sizeof(gmac_restart_ram))
		return -1;
	if (write)
		memcpy(&gmac_restart_ram[pa], buf, len);
	else
		memcpy(buf, &gmac_restart_ram[pa], len);
	return 0;
}
static unsigned gmac_restart_tx_count = 0;
static void gmac_restart_tx(void *, const uint8_t *, size_t) { ++gmac_restart_tx_count; }
static unsigned gmac_restart_pic_edges = 0;
static bool gmac_restart_pic_level = false;
static void gmac_restart_pic_output(void *, bool level)
{
	gmac_restart_pic_level = level;
	++gmac_restart_pic_edges;
}

static void gmac_put64(uint32_t pa, uint64_t v)
{
	for (int i = 0; i < 8; ++i)
		gmac_restart_ram[pa + i] = (uint8_t)(v >> (8 * i));
}

static void test_gmac_multicast_restart_isolation()
{
	MMIOBusReset();
	NewWorldMachine machine;
	EventScheduler scheduler;
	NewWorldCoreConfig core = core_config(NULL, &scheduler, &machine);
	core.openpic_output = gmac_restart_pic_output;
	assert(machine.ConfigureCore(core));
	NewWorldStorageConfig storage = {};
	assert(machine.ConfigureStorage(storage));
	NewWorldDisplayConfig display = { false };
	assert(machine.ConfigureDisplay(display));
	NewWorldUSBConfig usb = {};
	assert(machine.ConfigureUSB(usb));
	NewWorldAtiConfig ati = {};
	assert(machine.ConfigureAti(ati));

	NewWorldGmacConfig gmac_cfg = {};
	gmac_cfg.enabled = true;
	const uint8_t mac[6] = GMAC_DEFAULT_MAC_INIT;
	memcpy(gmac_cfg.mac, mac, sizeof(mac));
	gmac_cfg.memory = gmac_restart_mem;
	gmac_cfg.tx_fn = gmac_restart_tx;
	assert(machine.ConfigureGmac(gmac_cfg));

	NewWorldPciConfig pci = {};
	pci.scan_enabled = true;
	pci.gmac_enabled = true;
	assert(machine.ConfigurePci(pci));

	NewWorldRuntimeConfig runtime = {};
	assert(machine.ConfigureRuntime(runtime));
	NewWorldProducerConfig producer = {};
	producer.scheduler = &scheduler;
	producer.now_ns = fake_producer_now;
	producer.locked_call = fake_locked_call;
	assert(machine.ConfigureProducers(producer));

	gmac_restart_pic_edges = 0;
	gmac_restart_pic_level = false;
	gmac_restart_tx_count = 0;
	memset(gmac_restart_ram, 0, sizeof(gmac_restart_ram));
	machine.BindRuntime();
	assert(machine.StartRuntime());

	/* Unmask OPENPIC_IRQ_GMAC in OpenPIC (level-sensitive, priority 8, dest CPU 0). */
	const uint32_t pic_base = machine.openpic().base;
	OpenPICWrite(&machine.openpic(),
	             pic_base + 0x10000u + OPENPIC_IRQ_GMAC * 0x20u,
	             4, (8u << 16) | 0x40u);
	OpenPICWrite(&machine.openpic(),
	             pic_base + 0x10000u + OPENPIC_IRQ_GMAC * 0x20u + 0x10u,
	             4, 1u);
	OpenPICWrite(&machine.openpic(), pic_base + 0x20080u, 4, 0u); /* CTPR = 0 */

	const uint8_t m_g0[6] = { 0x01, 0x00, 0x5E, 0x00, 0x01, 0x4D };
	const uint8_t m_g1[6] = { 0x01, 0x00, 0x5E, 0x00, 0x01, 0x4E };
	const uint32_t h_g0 = GmacCrc32Le(m_g0, 6) >> 24;
	const uint32_t h_g1 = GmacCrc32Le(m_g1, 6) >> 24;
	assert(h_g0 != h_g1);

	auto wr = [&](uint32_t off, uint32_t v) {
		GmacWrite(&machine.gmac(), PCI_GMAC_BAR0_BASE + off, 4, v);
	};
	auto rd = [&](uint32_t off) -> uint32_t {
		return (uint32_t)GmacRead(&machine.gmac(), PCI_GMAC_BAR0_BASE + off, 4);
	};
	auto arm_rx = [&](uint32_t ring_pa, uint32_t buf_pa, uint32_t hash_idx) {
		wr(GMAC_RXDMA_BASE + RXDMA_DBLOW, ring_pa);
		wr(GMAC_RXDMA_BASE + RXDMA_DBHI, 0);
		wr(GMAC_RXDMA_BASE + RXDMA_CFG, RXDMA_CFG_ENABLE | (2u << 10));
		wr(GMAC_MAC_BASE + MAC_MAXFSZ, 0x5EE);
		wr(GMAC_MAC_BASE + MAC_HASH0 + ((hash_idx >> 2) & 0x3Cu),
		   1u << (15u - (hash_idx & 0xFu)));
		wr(GMAC_MAC_BASE + MAC_RXCFG, MAC_RXCFG_ENAB | MAC_RXCFG_SFCS | MAC_RXCFG_HFE);
		for (uint32_t i = 0; i < 32u; ++i)
			gmac_put64(ring_pa + i * 16u + 8u, buf_pa + i * 0x400u);
		wr(GMAC_RXDMA_BASE + RXDMA_KICK, 31);
		wr(GREG_IMASK, ~GREG_STAT_RXDONE);
	};

	uint8_t f0[64], f1[64];
	memset(f0, 0x11, sizeof(f0));
	memcpy(f0, m_g0, 6);
	memcpy(f0 + 6, mac, 6);
	memset(f1, 0x22, sizeof(f1));
	memcpy(f1, m_g1, 6);
	memcpy(f1 + 6, mac, 6);

	/* Gen 0: join m_g0, deliver frame, verify OpenPIC raises GMAC IRQ. */
	arm_rx(0x2000u, 0x4000u, h_g0);
	assert(GmacReceive(&machine.gmac(), f0, sizeof(f0)) == sizeof(f0));
	assert(machine.gmac().rx_frames == 1);
	assert(machine.gmac().irq_asserted);
	assert(machine.openpic().raises[OPENPIC_IRQ_GMAC] == 1);
	assert(gmac_restart_pic_level);

	/* Restart boundary: stop producers, reset runtime, wipe RAM to canary 0xA5, rebind. */
	machine.StopRuntime();
	machine.ResetRuntimeForRestart();
	memset(gmac_restart_ram, 0xA5u, sizeof(gmac_restart_ram));
	for (uint32_t i = 0; i < 16u; ++i)
		assert(rd(GMAC_MAC_BASE + MAC_HASH0 + i * 4u) == 0);
	assert(!GmacCanReceive(&machine.gmac()));
	assert(!machine.gmac().irq_asserted);
	assert(machine.openpic().raises[OPENPIC_IRQ_GMAC] == 0);

	machine.BindRuntime();
	assert(machine.StartRuntime());
	const unsigned edges_after_bind = gmac_restart_pic_edges;

	/* Frames arriving while Gen 1 has not enabled GMAC must produce zero DMA
	 * writes and zero stale OpenPIC IRQ raises. */
	assert(GmacReceive(&machine.gmac(), f0, sizeof(f0)) == 0);
	assert(GmacReceive(&machine.gmac(), f1, sizeof(f1)) == 0);
	assert(machine.gmac().rx_dropped_disabled == 2);
	assert(machine.openpic().raises[OPENPIC_IRQ_GMAC] == 0);
	assert(gmac_restart_pic_edges == edges_after_bind);
	for (uint32_t off = 0x4000u; off < 0x4400u; ++off)
		assert(gmac_restart_ram[off] == 0xA5u);

	/* Gen 1 re-arms OpenPIC + GMAC for m_g1 only: stale m_g0 drops, fresh m_g1
	 * delivers cleanly and raises OPENPIC_IRQ_GMAC exactly once. */
	OpenPICWrite(&machine.openpic(),
	             pic_base + 0x10000u + OPENPIC_IRQ_GMAC * 0x20u,
	             4, (8u << 16) | 0x41u);
	OpenPICWrite(&machine.openpic(),
	             pic_base + 0x10000u + OPENPIC_IRQ_GMAC * 0x20u + 0x10u,
	             4, 1u);
	OpenPICWrite(&machine.openpic(), pic_base + 0x20080u, 4, 0u);
	arm_rx(0x10000u, 0x12000u, h_g1);

	assert(GmacReceive(&machine.gmac(), f0, sizeof(f0)) == sizeof(f0));
	assert(machine.gmac().rx_frames == 0 && machine.gmac().rx_dropped_filter == 1);
	assert(machine.openpic().raises[OPENPIC_IRQ_GMAC] == 0);

	assert(GmacReceive(&machine.gmac(), f1, sizeof(f1)) == sizeof(f1));
	assert(machine.gmac().rx_frames == 1);
	assert(memcmp(&gmac_restart_ram[0x12000u + 2u], f1, sizeof(f1)) == 0);
	assert(machine.openpic().raises[OPENPIC_IRQ_GMAC] == 1);
	assert(gmac_restart_pic_level);
	for (uint32_t off = 0x4000u; off < 0x4400u; ++off)
		assert(gmac_restart_ram[off] == 0xA5u);

	machine.StopRuntime();
}

static void test_pci_shared_irq_wire_or_and_owned_bus_registration()
{
	MMIOBusReset();
	NewWorldMachine machine;
	EventScheduler scheduler;
	assert(machine.ConfigureCore(core_config(NULL, &scheduler, &machine)));
	assert(machine.ConfigureStorage(full_storage_config()));
	NewWorldDisplayConfig display = { true };
	assert(machine.ConfigureDisplay(display));
	NewWorldUSBConfig usb = {};
	usb.enabled = true;
	usb.now_ns = fake_producer_now;
	assert(machine.ConfigureUSB(usb));
	NewWorldAtiConfig ati = {};
	ati.enabled = true;
	ati.coherent_apertures = true;
	ati.agp_topology_enabled = false;
	ati.vblank_irq_enabled = true;
	assert(machine.ConfigureAti(ati));
	NewWorldGmacConfig gmac = {};
	gmac.enabled = true;
	const uint8_t mac[6] = GMAC_DEFAULT_MAC_INIT;
	memcpy(gmac.mac, mac, sizeof(mac));
	gmac.pci_io_abort_enabled = true;
	gmac.pci_io_abort_read = fake_macio_read;
	gmac.pci_io_abort_write = fake_macio_write;
	assert(machine.ConfigureGmac(gmac));
	NewWorldPciConfig pci = {};
	pci.scan_enabled = true;
	pci.main_display_enabled = true;
	pci.usb_enabled = true;
	pci.gmac_enabled = true;
	pci.agp_topology_enabled = true;
	assert(machine.ConfigurePci(pci));
	NewWorldRuntimeConfig runtime = {};
	assert(machine.ConfigureRuntime(runtime));

	assert(machine.RegisterCoreMMIO(core_mmio_config(MMIOBusRegister)));
	NewWorldAtiMMIOConfig ati_mmio = { MMIOBusRegister, AtiRage128ProbeRead, AtiRage128ProbeWrite };
	assert(machine.RegisterAtiMMIO(ati_mmio));
	assert(!machine.RegisterAtiMMIO(ati_mmio));
	NewWorldGmacMMIOConfig gmac_mmio = { MMIOBusRegister, GmacRead, GmacWrite };
	assert(machine.RegisterGmacMMIO(gmac_mmio));
	assert(!machine.RegisterGmacMMIO(gmac_mmio));
	NewWorldPciMMIOConfig pci_mmio = { MMIOBusRegister };
	assert(machine.RegisterPciMMIO(pci_mmio));
	assert(!machine.RegisterPciMMIO(pci_mmio));
	MMIOBusActivate();

	assert(MMIOBusLookup(ATI_RAGE128_BAR2_BASE) >= 0);
	assert(MMIOBusLookup(0xF2000000u + PCI_ATI_DISPLAY_BAR1_BASE) >= 0);
	assert(MMIOBusLookup(PCI_GMAC_BAR0_BASE) >= 0);
	assert(MMIOBusLookup(0xF2000000u) >= 0);
	assert(MMIOBusLookup(0xF2800000u) >= 0);
	assert(MMIOBusLookup(0xF2C00000u) >= 0);
	assert(MMIOBusLookup(0xF2E00000u) >= 0);
	assert(MMIOBusLookup(0xF0800000u) >= 0);
	assert(MMIOBusLookup(0xF0C00000u) >= 0);

	machine.BindRuntime();
	OpenPICWrite(&machine.openpic(),
	             OPENPIC_CORE99_BASE + 0x10000u + (OPENPIC_IRQ_DISPLAY << 5) + 0x10u,
	             4, 1u);
	OpenPICWrite(&machine.openpic(),
	             OPENPIC_CORE99_BASE + 0x10000u + (OPENPIC_IRQ_DISPLAY << 5),
	             4, OPENPIC_IVPR_SENSE | (8u << OPENPIC_IVPR_PRIO_SHIFT) | 0x3du);
	/* Wire-OR on source 0x1d: stays raised while either Display or USB asserts. */
	machine.SetDisplayIRQEdge(true);
	assert(machine.PciSharedInta2State() == 1u);
	assert(((machine.openpic().raised_bits >> OPENPIC_IRQ_DISPLAY) & 1u) == 1u);
	machine.SetUsbIRQEdge(true);
	assert(machine.PciSharedInta2State() == 3u);
	assert(((machine.openpic().raised_bits >> OPENPIC_IRQ_DISPLAY) & 1u) == 1u);
	machine.SetDisplayIRQEdge(false);
	assert(machine.PciSharedInta2State() == 2u);
	assert(((machine.openpic().raised_bits >> OPENPIC_IRQ_DISPLAY) & 1u) == 1u);
	machine.SetUsbIRQEdge(false);
	assert(machine.PciSharedInta2State() == 0u);
	assert(((machine.openpic().raised_bits >> OPENPIC_IRQ_DISPLAY) & 1u) == 0u);

	/* SyncPciSharedIRQLevels updates wire-OR without touching OpenPIC counters. */
	const uint64_t raises_before = machine.openpic().raises[OPENPIC_IRQ_DISPLAY];
	machine.SyncPciSharedIRQLevels(true, false);
	assert(machine.PciSharedInta2State() == 1u);
	assert(machine.openpic().raises[OPENPIC_IRQ_DISPLAY] == raises_before);
	machine.ResetPciSharedIRQs();
	assert(machine.PciSharedInta2State() == 0u);
	MMIOBusReset();
}

static bool fake_quiet_captured_flag = false;
static bool fake_quiet_captured(void *) { return fake_quiet_captured_flag; }

static void test_usb_quiet_batching_and_hid_retire()
{
	NewWorldMachine machine;
	NewWorldDisplayConfig display = {};
	display.enabled = false;
	assert(machine.ConfigureDisplay(display));
	NewWorldUSBConfig usb = {};
	usb.enabled = true;
	usb.hid_mouse_enabled = true;
	usb.hid_attach_ticks = 2;
	usb.now_ns = fake_producer_now;
	usb.quiet_enabled = true;
	usb.quiet_captured = fake_quiet_captured;
	assert(machine.ConfigureUSB(usb));

	EventScheduler scheduler;
	producer_now = 0;
	unsigned pump_kicks = 0;
	unsigned frames_run = 0;
	fake_quiet_captured_flag = false;
	scheduler.set_clock_source([]() { return producer_now; });
	scheduler.set_queue_changed_hook([&]() { pump_kicks++; });
	NewWorldProducerConfig config = {};
	config.scheduler = &scheduler;
	config.now_ns = fake_producer_now;
	config.locked_call = fake_locked_call;
	config.before_usb_frame = [](void *op) { (*static_cast<unsigned *>(op))++; };
	config.before_usb_frame_opaque = &frames_run;
	assert(machine.ConfigureProducers(config));
	assert(machine.StartProducers());

	/* Put OHCI in booted Mac OS 9.2.2 state: OPERATIONAL, PLE/CLE/BLE enabled,
	 * MIE+RHSC enabled, SF masked off. */
	UsbOhciWrite(&machine.usb_ohci(), USB_OHCI_CORE99_BASE + OHCI_CONTROL, 4,
	             OHCI_HCFS_OPERATIONAL | 0x3Cu);
	UsbOhciWrite(&machine.usb_ohci(), USB_OHCI_CORE99_BASE + OHCI_INTENABLE, 4,
	             OHCI_INT_MIE | OHCI_INT_RHSC);

	/* Run past the 20-frame active holdover at 1 ms cadence; at ms=20 quiet batching
	 * engages with next deadline at 20 + 16 = 36 ms. */
	for (unsigned ms = 1; ms <= 25; ms++) {
		producer_now = (uint64_t)ms * 1000000ull;
		scheduler.run_due_events();
	}
	assert(machine.usb_frame_period_ns() == 16000000ull);
	assert(machine.usb_frame_elapsed_ms() == 16u);
	assert(machine.usb_quiet_entries() >= 1);

	/* Verify batched ticks skip 1 ms beats and fire once at 20 + 16 = 36 ms. */
	const unsigned before_quiet = frames_run;
	for (unsigned ms = 26; ms <= 35; ms++) {
		producer_now = (uint64_t)ms * 1000000ull;
		scheduler.run_due_events();
	}
	assert(frames_run == before_quiet);
	producer_now = 36000000ull;
	scheduler.run_due_events();
	assert(frames_run == before_quiet + 1);
	producer_now = 40000000ull;
	scheduler.run_due_events();
	assert(frames_run == before_quiet + 1);

	/* Immediate wake on host mouse input kicks pump and runs a frame at current now. */
	const unsigned kicks_before_wake = pump_kicks;
	machine.WakeUSBFrameTimerLocked();
	assert(machine.usb_frame_period_ns() == 1000000ull);
	assert(pump_kicks == kicks_before_wake + 1);
	scheduler.run_due_events();
	assert(frames_run == before_quiet + 2);

	/* Switch to captured mode -> quiet cadence becomes 10 ms (~100 Hz cursor liveness). */
	fake_quiet_captured_flag = true;
	for (unsigned i = 1; i <= 25; i++) {
		producer_now += 1000000ull;
		scheduler.run_due_events();
	}
	assert(machine.usb_frame_period_ns() == 10000000ull);
	assert(machine.usb_frame_elapsed_ms() == 10u);

	/* Immediate wake on OHCI_CMDSTATUS CLF doorbell while quiet. */
	const unsigned kicks_before_clf = pump_kicks;
	UsbOhciWrite(&machine.usb_ohci(), USB_OHCI_CORE99_BASE + OHCI_CMDSTATUS, 4,
	             OHCI_CMDSTATUS_CLF);
	assert(machine.usb_frame_period_ns() == 1000000ull);
	assert(pump_kicks == kicks_before_clf + 1);

	/* Hotplug timer retires once all configured ports attach (after 2 x 100 ms ticks). */
	assert(!machine.usb_hid_timer_retired());
	producer_now = 100000000ull;
	scheduler.run_due_events();
	assert(!machine.usb_hid_timer_retired());
	producer_now = 200000000ull;
	scheduler.run_due_events();
	assert(machine.usb_hid_timer_retired());
	assert((machine.usb_ohci().portstatus[0] & OHCI_PORT_CCS) != 0);

	/* Restart re-arms producers cleanly (retired flag resets). */
	machine.StopProducers();
	machine.ResetUSB();
	assert(machine.StartProducers());
	assert(!machine.usb_hid_timer_retired());
	machine.StopProducers();
}

static void test_usb_gamepad_frame_tick_reports()
{
	static uint8_t dma_ram[4096];
	memset(dma_ram, 0, sizeof(dma_ram));
	const uint32_t dma_base = 0x00100000u;
	auto dma_mem = [](void *op, uint32_t addr, void *buf, size_t len, int write) -> int {
		uint8_t *ram = static_cast<uint8_t *>(op);
		if (addr < 0x00100000u || (uint64_t)addr + len > 0x00100000u + sizeof(dma_ram))
			return -1;
		if (write)
			memcpy(ram + (addr - 0x00100000u), buf, len);
		else
			memcpy(buf, ram + (addr - 0x00100000u), len);
		return 0;
	};
	auto wr32 = [&](uint32_t addr, uint32_t val) {
		const uint32_t off = addr - dma_base;
		dma_ram[off + 0] = (uint8_t)val;
		dma_ram[off + 1] = (uint8_t)(val >> 8);
		dma_ram[off + 2] = (uint8_t)(val >> 16);
		dma_ram[off + 3] = (uint8_t)(val >> 24);
	};

	NewWorldMachine machine;
	uint64_t now_ns = 0;
	NewWorldUSBConfig usb = {};
	usb.enabled = true;
	usb.hid_mouse_enabled = true;
	usb.hid_gamepad_enabled = true;
	usb.hid_gamepad_virtual_attach = true;
	usb.hid_attach_ticks = 1;
	usb.now_ns = fake_usb_now;
	usb.clock_opaque = &now_ns;
	usb.memory = dma_mem;
	usb.memory_opaque = dma_ram;
	assert(machine.ConfigureUSB(usb));
	machine.BindUSBIRQ(fake_usb_output, &machine);

	const uint32_t hcca = dma_base + 0x000u;
	const uint32_t ed   = dma_base + 0x100u;
	const uint32_t td   = dma_base + 0x200u;
	const uint32_t tail = dma_base + 0x220u;
	const uint32_t buf  = dma_base + 0x300u;

	UsbOhciWrite(&machine.usb_ohci(), USB_OHCI_CORE99_BASE + OHCI_HCCA, 4, hcca);
	UsbOhciWrite(&machine.usb_ohci(), USB_OHCI_CORE99_BASE + OHCI_INTENABLE, 4,
	             OHCI_INT_MIE | OHCI_INT_RHSC);
	UsbOhciWrite(&machine.usb_ohci(), USB_OHCI_CORE99_BASE + OHCI_CONTROL, 4,
	             OHCI_HCFS_OPERATIONAL | 0x04u /* PLE */);
	machine.usb_hid_mouse().address = 1;
	for (int i = 0; i < 10; ++i)
		(void)machine.USBHotplugTick();
	assert((machine.usb_ohci().portstatus[1] & OHCI_PORT_CCS) != 0);
	UsbOhciWrite(&machine.usb_ohci(), USB_OHCI_CORE99_BASE + OHCI_RHPORTSTATUS1 + 4u, 4, OHCI_PORT_PRS);
	for (int i = 0; i < 10; ++i)
		(void)machine.USBFrameTick();

	machine.usb_hid_gamepad().address = 40;
	machine.usb_hid_gamepad().configured = 1;
	const int8_t axes[4] = { 10, -20, 30, -40 };
	const uint8_t trigs[2] = { 0, 0 };
	machine.SetUSBGamepadStateLocked(axes, trigs, 8, 0x0001u);

	/* TD: IN PID (0x02 << 19), DI=3, CBP=buf, NextTD=tail, BE=buf+8 */
	wr32(td + 0u, 0x03100000u);
	wr32(td + 4u, buf);
	wr32(td + 8u, tail);
	wr32(td + 12u, buf + 8u);
	/* ED: FA=40, EN=1, DIR=IN(2), MPS=9 */
	wr32(ed + 0u, 40u | (1u << 7) | (2u << 11) | (9u << 16));
	wr32(ed + 4u, tail);
	wr32(ed + 8u, td);
	wr32(ed + 12u, 0u);
	for (uint32_t i = 0; i < 32u; ++i)
		wr32(hcca + i * 4u, ed);

	now_ns += 1000000ull;
	assert(machine.usb_hid_mouse().reports_sent == 0);
	assert(machine.USBFrameTick());
	assert(machine.usb_hid_gamepad().reports_sent == 1);
	assert(machine.usb_hid_mouse().reports_sent == 0);
}

static void test_mmio_registration(NewWorldMachine &machine)
{
	NewWorldCoreMMIOConfig core = core_mmio_config(MMIOBusRegister);
	assert(machine.RegisterCoreMMIO(core));
	assert(assert_region(0xF3000100u, 0xF3000000u, 0x80000u,
	                     "macio-stub") == 0);
	assert(assert_region(0xF3012000u, 0xF3012000u, 0x1000u,
	                     "scc8530") == 1);
	assert(assert_region(0xF3016000u, 0xF3016000u, 0x2000u,
	                     "via6522") == 2);
	assert(assert_region(OPENPIC_CORE99_BASE, OPENPIC_CORE99_BASE,
	                     OPENPIC_REGION_SPAN, "openpic") == 3);
	assert(!machine.RegisterCoreMMIO(core));

	assert(machine.ConfigureStorage(full_storage_config()));
	NewWorldStorageMMIOConfig storage_mmio =
	    storage_mmio_config(MMIOBusRegister);
	assert(machine.RegisterStorageMMIO(storage_mmio));
	assert(assert_region(ATA_CORE99_BASE, ATA_CORE99_BASE, ATA_REGION_SPAN,
	                     "dev-ata") == 4);
	assert(assert_region(DBDMA_ATA_CORE99_BASE, DBDMA_ATA_CORE99_BASE,
	                     DBDMA_ATA_REGION_SPAN, "ata-dbdma") == 5);
	assert(assert_region(ATAPI_CORE99_BASE, ATAPI_CORE99_BASE,
	                     ATAPI_REGION_SPAN, "dev-atapi") == 6);
	assert(!machine.RegisterStorageMMIO(storage_mmio));

	/* Registration owns the same instances reset by the lifecycle API. A copy
	 * here would pass address-map tests yet leave Restart resetting dead state. */
	MMIOBusWrite(ATA_CORE99_BASE + ATA_REG_DEVICE, 1, ATA_DEV_DRV);
	assert(machine.ata().device == ATA_DEV_DRV);
	assert(fake_ata_writes == 1);
	(void)MMIOBusRead(DBDMA_ATA_CORE99_BASE + DBDMA_REG_STATUS, 4);
	assert(fake_dbdma_reads == 1);
	(void)MMIOBusRead(ATAPI_CORE99_BASE + ATAPI_REG_STATUS, 1);
	assert(fake_atapi_reads == 1);
	(void)MMIOBusRead(OPENPIC_CORE99_BASE, 4);
	assert(fake_pic_reads == 1);
}

// --- AtaImageOpenOrQuit: the stop itself. Each open runs in a child process, so its exit code is
// the real one: the two functions below stand in for the engine's teardown and exit.
static int fatal_exit_code = 0;
extern "C" void NSSetFatalExitCode(int code) { fatal_exit_code = code; }
void QuitEmulator(void) { fflush(NULL); _exit(fatal_exit_code); }

static const int kOpened = 100, kNotOpened = 101;  // the function returned true / false

static int open_or_quit(const char *master, const char *slave, std::string *log)
{
	FILE *out = tmpfile();
	assert(out);
	fflush(NULL);
	const pid_t pid = fork();
	assert(pid >= 0);
	if (pid == 0) {
		dup2(fileno(out), STDERR_FILENO);
		NewWorldMachine machine;
		bool ok = !master || AtaImageOpenOrQuit(machine, ATA_DRIVE_MASTER, master);
		if (ok && slave) ok = AtaImageOpenOrQuit(machine, ATA_DRIVE_SLAVE, slave);
		_exit(ok ? kOpened : kNotOpened);
	}
	int status = 0;
	assert(waitpid(pid, &status, 0) == pid && WIFEXITED(status));
	rewind(out);
	char buf[2048];
	const size_t n = fread(buf, 1, sizeof(buf), out);
	fclose(out);
	log->assign(buf, n);
	return WEXITSTATUS(status);
}

// What each refusal must tell the user to do. The wrong advice is worse than none.
static const char *advice(const std::string &holder)
{
	if (holder == "mac") return "Shut that Mac down or wait for it to close, then";
	if (holder == "macos") return "Eject it in the Finder, or in Disk Utility if the Finder does not show it, then";
	if (holder == "self") return "Remove one of the two, then";
	return "another program is using it. Close that program, then";
}

static bool refused(const char *path, const char *holder)
{
	std::string log;
	for (int slave = 0; slave < 2; slave++) {
		if (open_or_quit(slave ? NULL : path, slave ? path : NULL, &log) != 70) return false;
		if (log.compare(0, 13, "[ATA] IN-USE:") != 0 || log.find('\n') != log.size() - 1 ||
		    log.find(std::string(" holder=") + holder + " ") == std::string::npos ||
		    log.find(advice(holder)) == std::string::npos ||
		    log.find(path) == std::string::npos)
			return false;
	}
	return true;
}

// Some other program (Perl) locks the image for writing until `*in` closes.
static pid_t lock_in_perl(const char *path, int *in)
{
	int to[2], from[2];
	assert(pipe(to) == 0 && pipe(from) == 0);
	const pid_t pid = fork();
	assert(pid >= 0);
	if (pid == 0) {
		dup2(to[0], 0); dup2(from[1], 1);
		close(to[0]); close(to[1]); close(from[0]); close(from[1]);
		execl("/usr/bin/perl", "perl", "-e",
		      "open(F,'+<',$ARGV[0]) or exit 1; flock(F,2) or exit 1; $|=1; print 'x'; <STDIN>;",
		      path, (char *)NULL);
		_exit(127);
	}
	close(to[0]); close(from[1]);
	char c = 0;
	const bool ready = read(from[0], &c, 1) == 1;
	close(from[0]);
	*in = to[1];
	return ready ? pid : -1;
}

static std::string first_device(const std::string &command)
{
	FILE *p = popen((command + " 2>/dev/null").c_str(), "r");
	assert(p);
	char line[512];
	std::string dev;
	while (fgets(line, sizeof(line), p))
		if (dev.empty() && !strncmp(line, "/dev/", 5)) dev.assign(line, strcspn(line, " \t\n"));
	pclose(p);
	return dev;
}

static void test_ata_image_open_or_quit()
{
	// A name as users write them. macOS reports it as a URL, with these characters encoded.
	char a[] = "/tmp/test_nwm_open_a My Mac 100% #\xC3\xA9_XXXXXX", b[] = "/tmp/test_nwm_open_b_XXXXXX";
	make_image(a, 1024 * 1024);
	make_image(b, 1024 * 1024);
	std::string log;
	assert(open_or_quit(a, b, &log) == kOpened && log.empty());
	// Only a busy image stops the engine. A missing one keeps today's warning in the caller.
	assert(open_or_quit("/nonexistent/disk.dsk", NULL, &log) == kNotOpened && log.empty());
	assert(open_or_quit(NULL, "/nonexistent/disk.dsk", &log) == kNotOpened && log.empty());

#ifdef __APPLE__
	const char *mac = "mac", *self = "self";
#else
	const char *mac = "unknown", *self = "unknown";  // there is no holder lookup off macOS
#endif
	{
		NewWorldMachine other_mac;  // this process: same program, another pid than the child
		assert(other_mac.OpenAtaBackend(a));
		assert(refused(a, mac));
		other_mac.StopStorage();
	}
	assert(open_or_quit(a, a, &log) == 70 && log.find(std::string("holder=") + self) != std::string::npos &&
	       log.find(advice(self)) != std::string::npos);

	int in = -1;
	const pid_t perl = lock_in_perl(a, &in);
	if (perl > 0) {
		assert(refused(a, "unknown"));
		// An engine that only reads the image is not what holds it, so it must not be blamed.
		const int reader = open(a, O_RDONLY);
		assert(reader >= 0 && refused(a, "unknown"));
		close(reader);
	} else {
		puts("test_newworld_machine: image held by another program UNMEASURED (no perl)");
	}
	close(in);
	while (waitpid(-1, NULL, 0) > 0) {}
	assert(open_or_quit(a, NULL, &log) == kOpened);

#ifdef __APPLE__
	// Both ways macOS attaches an image, read-only and without mounting a volume.
	const std::string attach[] = {
		std::string("/usr/bin/hdiutil attach -readonly -nomount -imagekey diskimage-class=CRawDiskImage '") + a + "'",
		std::string("/usr/sbin/diskutil image attach --readOnly --noMount '") + a + "'",
	};
	for (const std::string &command : attach) {
		const std::string dev = first_device(command);
		if (dev.empty()) {
			printf("test_newworld_machine: UNMEASURED, could not attach: %s\n", command.c_str());
			continue;
		}
		const bool ok = refused(a, "macos");
		first_device("/usr/bin/hdiutil detach " + dev);
		assert(ok);
	}
	assert(open_or_quit(a, NULL, &log) == kOpened);
#endif
	unlink(a);
	unlink(b);
}

int main()
{
	test_ata_image_open_or_quit();
	NewWorldMachine machine;
	unsigned hook_count = 0;
	EventScheduler scheduler;

	assert(machine.ConfigureCore(core_config(&hook_count, &scheduler, &machine)));
	assert(!machine.ConfigureCore(core_config(&hook_count, &scheduler, &machine)));
	assert(hook_count == 0);
	assert(machine.scc().base == 0xF3012000u);
	assert(machine.via().base == 0xF3016000u);
	assert(machine.openpic().base == OPENPIC_CORE99_BASE);
	assert(machine.via().now_ticks == fake_via_now);
	assert(machine.cuda().now_mac == fake_cuda_now);
	assert(machine.adb().kbd_addr == 2);
	assert(machine.adb().mouse_addr == 3);
	for (unsigned i = 0; i < CUDA_PRAM_SIZE; ++i)
		assert(machine.cuda().pram[i] == 0);
	machine.BindCore();

	assert(machine.via().cuda == &machine.cuda());
	assert(machine.via().sched == &scheduler);
	assert(machine.via().locked_call == fake_locked_call);
	assert(machine.cuda().adb_fn == fake_adb);
	assert(machine.cuda().adb_opaque == &machine.adb());
	assert(machine.cuda().system_control_fn == fake_system_control);
	assert(machine.cuda().sr_schedule == fake_schedule);
	assert(machine.cuda().sr_latch == fake_latch);
	assert(machine.cuda().sr_via_opaque == &machine.via());
	assert(machine.cuda().sr_ier_ready == fake_ier_ready);
	assert(machine.cuda().sr_timer_passive == 1);
	assert(machine.openpic().out_fn == fake_pic_output);
	assert(machine.scc().irq_fn == fake_scc_output);
	assert(machine.via().irq_fn == fake_via_output);

	/* Restart projects the stored topology, preserves PRAM, resets shared PCI
	 * wire-OR inputs, and withdraws callbacks until the argument-free bind. */
	memset(machine.cuda().pram, 0x5a, CUDA_PRAM_SIZE);
	machine.SetDisplayIRQEdge(true);
	assert(machine.pci_shared_display_level());
	machine.ResetCoreForRestart();
	assert(!machine.pci_shared_display_level());
	assert(machine.cuda().pram[0] == 0x5a);
	assert(machine.cuda().adb_fn == NULL);
	assert(machine.cuda().system_control_fn == NULL);
	assert(machine.cuda().sr_schedule == NULL);
	assert(machine.via().cuda == NULL);
	assert(machine.via().sched == NULL);
	assert(machine.openpic().out_fn == NULL);
	assert(machine.scc().irq_fn == NULL);
	assert(machine.via().irq_fn == NULL);
	machine.BindCore();
	assert(machine.cuda().adb_fn == fake_adb);
	assert(machine.cuda().adb_opaque == &machine.adb());
	assert(machine.cuda().sr_via_opaque == &machine.via());
	assert(machine.openpic().out_fn == fake_pic_output);

	test_storage_lifecycle();
	// #3242 Step 4: ResetStorage() and StopStorage() must flush any staged
	// multi-sector WRITE SECTORS batch before AtaReset / AtaBackendCloseFile.
	{
		NewWorldMachine bm;
		char ata_path[] = "/tmp/newsheep-batch-flush-XXXXXX";
		make_image(ata_path, 8 * ATA_SECTOR_SIZE);
		assert(bm.OpenAtaBackend(ata_path));
		NewWorldStorageConfig sc = {};
		sc.ata_enabled = true;
		assert(bm.ConfigureStorage(sc));
		const uint32_t base = bm.ata().base;

		// Stage 2 of 4 sectors at LBA 0, then ResetStorage() (same-PID restart).
		AtaWrite(&bm.ata(), base + ATA_REG_DEVICE, 1, ATA_DEV_LBA);
		AtaWrite(&bm.ata(), base + ATA_REG_SECCOUNT, 1, 4);
		AtaWrite(&bm.ata(), base + ATA_REG_LBA_LOW, 1, 0);
		AtaWrite(&bm.ata(), base + ATA_REG_LBA_MID, 1, 0);
		AtaWrite(&bm.ata(), base + ATA_REG_LBA_HIGH, 1, 0);
		AtaWrite(&bm.ata(), base + ATA_REG_COMMAND, 1, ATA_CMD_WRITE_SECTORS);
		for (unsigned s = 0; s < 2; s++) {
			uint16_t pat = (uint16_t)(0xAB00u | (s + 1u));
			for (unsigned i = 0; i < ATA_SECTOR_SIZE; i += 2)
				AtaWrite(&bm.ata(), base + ATA_REG_DATA, 2, pat);
		}
		assert(bm.ata().batch_is_write == 1 && bm.ata().batch_sector_idx == 2);
		bm.ResetStorage();
		assert(bm.ata().batch_count == 0);
		uint8_t sec[ATA_SECTOR_SIZE];
		assert(bm.ReadAtaBackendSector(0, sec) && sec[0] == 0x01u && sec[1] == 0xABu);
		assert(bm.ReadAtaBackendSector(1, sec) && sec[0] == 0x02u && sec[1] == 0xABu);

		// Stage 2 of 4 sectors at LBA 4, then StopStorage() (shutdown).
		AtaWrite(&bm.ata(), base + ATA_REG_DEVICE, 1, ATA_DEV_LBA);
		AtaWrite(&bm.ata(), base + ATA_REG_SECCOUNT, 1, 4);
		AtaWrite(&bm.ata(), base + ATA_REG_LBA_LOW, 1, 4);
		AtaWrite(&bm.ata(), base + ATA_REG_LBA_MID, 1, 0);
		AtaWrite(&bm.ata(), base + ATA_REG_LBA_HIGH, 1, 0);
		AtaWrite(&bm.ata(), base + ATA_REG_COMMAND, 1, ATA_CMD_WRITE_SECTORS);
		for (unsigned s = 0; s < 2; s++) {
			uint16_t pat = (uint16_t)(0xCD00u | (s + 1u));
			for (unsigned i = 0; i < ATA_SECTOR_SIZE; i += 2)
				AtaWrite(&bm.ata(), base + ATA_REG_DATA, 2, pat);
		}
		assert(bm.ata().batch_is_write == 1 && bm.ata().batch_sector_idx == 2);
		bm.StopStorage();
		assert(bm.OpenAtaBackend(ata_path));
		assert(bm.ReadAtaBackendSector(4, sec) && sec[0] == 0x01u && sec[1] == 0xCDu);
		assert(bm.ReadAtaBackendSector(5, sec) && sec[0] == 0x02u && sec[1] == 0xCDu);
		bm.StopStorage();
		unlink(ata_path);
	}
	// One writer per ATA image. The machine must say WHY an open failed, so boot can stop instead
	// of continuing with an empty drive. Guest Restart (ResetStorage) must keep the lock: there
	// is no moment in which another Mac could take the disk.
	{
		char pri[] = "/tmp/test_nwm_lock_pri_XXXXXX";
		char slv[] = "/tmp/test_nwm_lock_slv_XXXXXX";
		make_image(pri, 8 * ATA_SECTOR_SIZE);
		make_image(slv, 8 * ATA_SECTOR_SIZE);
		NewWorldMachine first, second;
		bool in_use = true;
		assert(first.OpenAtaBackend(pri, &in_use) && !in_use);
		assert(first.OpenAtaSlaveBackend(slv, &in_use) && !in_use);
		assert(!second.OpenAtaBackend(pri, &in_use) && in_use);
		assert(!second.OpenAtaSlaveBackend(slv, &in_use) && in_use);
		assert(!second.AtaBackendInfo().open && !second.AtaSlaveBackendInfo().open);
		assert(!second.OpenAtaBackend("/nonexistent/disk.dsk", &in_use) && !in_use);
		NewWorldStorageConfig sc = {};
		sc.ata_enabled = true;
		assert(first.ConfigureStorage(sc));
		first.ResetStorage();
		assert(!second.OpenAtaBackend(pri, &in_use) && in_use);
		// One Mac given the same file as both drives would write it through two drivers.
		first.StopStorage();
		assert(second.OpenAtaBackend(pri, &in_use) && !in_use);
		assert(!second.OpenAtaSlaveBackend(pri, &in_use) && in_use);
		second.StopStorage();
		unlink(pri);
		unlink(slv);
	}
	// #3360: ResetStorage() must flush per-generation [ATA] stats (including
	// removable slave eject receipts) before AtaReset() wipes ata_, stay silent
	// when no ATA activity occurred, and still re-attach the configured
	// removable slave for the next generation.
	{
		char pri_path[] = "/tmp/test_nwm_ata_pri_XXXXXX";
		char slv_path[] = "/tmp/test_nwm_ata_slv_XXXXXX";
		int pfd = mkstemp(pri_path);
		int sfd = mkstemp(slv_path);
		assert(pfd >= 0 && sfd >= 0);
		assert(ftruncate(pfd, 16 * ATA_SECTOR_SIZE) == 0);
		assert(ftruncate(sfd, 16 * ATA_SECTOR_SIZE) == 0);
		close(pfd);
		close(sfd);

		NewWorldMachine rm;
		assert(rm.OpenAtaBackend(pri_path));
		assert(rm.OpenAtaSlaveBackend(slv_path));
		NewWorldStorageConfig sc = {};
		sc.ata_enabled = true;
		sc.ata_slave_removable = true;

		struct StderrCap {
			int pipefd[2];
			int saved;
			void begin() {
				assert(pipe(pipefd) == 0);
				fflush(stderr);
				saved = dup(STDERR_FILENO);
				assert(saved >= 0);
				assert(dup2(pipefd[1], STDERR_FILENO) >= 0);
				close(pipefd[1]);
			}
			std::string end() {
				fflush(stderr);
				assert(dup2(saved, STDERR_FILENO) >= 0);
				close(saved);
				std::string out;
				char buf[512];
				ssize_t n;
				while ((n = read(pipefd[0], buf, sizeof(buf))) > 0)
					out.append(buf, static_cast<size_t>(n));
				close(pipefd[0]);
				return out;
			}
		} cap;

		// Cold ConfigureStorage() has zero ATA activity -> no [ATA] line.
		cap.begin();
		assert(rm.ConfigureStorage(sc));
		std::string cold_out = cap.end();
		assert(cold_out.find("[ATA] ") == std::string::npos);
		assert(rm.ata().slave_removable == 1 && rm.ata().slave_media_present == 1);

		// Guest issues removable-slave MEDIA EJECT (0xED) -> media=0, eject=1.
		const uint32_t base = rm.ata().base;
		AtaWrite(&rm.ata(), base + ATA_REG_DEVICE, 1, ATA_DEV_DRV);
		AtaWrite(&rm.ata(), base + ATA_REG_COMMAND, 1, ATA_CMD_MEDIA_EJECT);
		assert(rm.ata().removable_eject_ok == 1);
		assert(rm.ata().slave_media_present == 0);

		// Same-PID ResetStorage() must flush [ATA] ... removable=1 media=0 ... eject=1
		// BEFORE AtaReset() zeroes counters and re-attaches the configured slave.
		cap.begin();
		rm.ResetStorage();
		std::string reset_out = cap.end();
		assert(reset_out.find("[ATA] ") != std::string::npos);
		assert(reset_out.find("removable=1 ") != std::string::npos);
		assert(reset_out.find("media=0 ") != std::string::npos);
		assert(reset_out.find("eject=1 ") != std::string::npos);
		assert(rm.ata().slave_removable == 1 && rm.ata().slave_media_present == 1);
		assert(rm.ata().removable_eject_ok == 0);

		// Back-to-back ResetStorage() with zero Gen-2 activity stays silent.
		cap.begin();
		rm.ResetStorage();
		std::string idle_out = cap.end();
		assert(idle_out.find("[ATA] ") == std::string::npos);

		rm.StopStorage();
		unlink(pri_path);
		unlink(slv_path);
	}
	// WA-4: StopStorage() flushes writable storage before closing fds and stays idempotent.
	{
		char ata_path[] = "/tmp/test_nwm_flush_ata_XXXXXX";
		char usb_path[] = "/tmp/test_nwm_flush_usb_XXXXXX";
		make_image(ata_path, 8 * ATA_SECTOR_SIZE);
		make_image(usb_path, 8 * USB_MSD_BLOCK_SIZE);

		NewWorldMachine fm;
		assert(fm.OpenAtaBackend(ata_path));
		NewWorldStorageConfig sc = {};
		sc.ata_enabled = true;
		assert(fm.ConfigureStorage(sc));
		NewWorldUSBConfig uc = {};
		uc.enabled = true;
		uc.mass_storage_enabled = true;
		uc.mass_storage_writable = true;
		assert(fm.ConfigureUSB(uc));
		assert(fm.OpenUSBMassStorageBackend(usb_path));
		assert(fm.FlushWritableStorage());

		const uint32_t base = fm.ata().base;
		AtaWrite(&fm.ata(), base + ATA_REG_DEVICE, 1, ATA_DEV_LBA);
		AtaWrite(&fm.ata(), base + ATA_REG_SECCOUNT, 1, 1);
		AtaWrite(&fm.ata(), base + ATA_REG_LBA_LOW, 1, 2);
		AtaWrite(&fm.ata(), base + ATA_REG_LBA_MID, 1, 0);
		AtaWrite(&fm.ata(), base + ATA_REG_LBA_HIGH, 1, 0);
		AtaWrite(&fm.ata(), base + ATA_REG_COMMAND, 1, ATA_CMD_WRITE_SECTORS);
		for (unsigned i = 0; i < ATA_SECTOR_SIZE; i += 2)
			AtaWrite(&fm.ata(), base + ATA_REG_DATA, 2, 0xCAFEu);
		assert(fm.FlushWritableStorage());

		fm.StopStorage();
		fm.StopStorage(); // idempotent second call
		assert(!fm.AtaBackendInfo().open);
		assert(!fm.UsbMassStorageBackendInfo().open);
		assert(fm.FlushWritableStorage()); // nothing open -> returns true

		int verify_fd = open(ata_path, O_RDONLY);
		assert(verify_fd >= 0);
		uint8_t sec[ATA_SECTOR_SIZE] = {};
		assert(pread(verify_fd, sec, sizeof(sec), 2 * ATA_SECTOR_SIZE) == ATA_SECTOR_SIZE);
		assert(sec[0] == 0xFEu && sec[1] == 0xCAu);
		close(verify_fd);
		unlink(ata_path);
		unlink(usb_path);
	}
	test_usb_lifecycle();
	test_display_lifecycle();
	test_producer_lifecycle();
	test_usb_quiet_batching_and_hid_retire();
	test_usb_gamepad_frame_tick_reports();
	test_runtime_lifecycle();
	test_gmac_multicast_restart_isolation();
	test_pci_shared_irq_wire_or_and_owned_bus_registration();
	test_mmio_registration_contract();
	test_mmio_registration(machine);

	// #329: single-CPU Core99 G4 desktop UniNorth + KeyLargo GPIO registration.
	{
		// 1. Faithful + lab switch keeps UniNorth and desktop GPIO unmapped.
		setenv("NS_MACHINE", "newworld", 1);
		setenv("NS_MACHINE_CAPABILITY", "faithful", 1);
		setenv("NS_EXPERIMENTAL_CORE99_G4", "1", 1);
		MMIOBusReset();
		NewWorldMachine f_m;
		assert(f_m.ConfigureCore(core_config()));
		assert(f_m.RegisterCoreMMIO(core_mmio_config(MMIOBusRegister)));
		MMIOBusActivate();
		assert(MMIOBusLookup(0xF8000000u) < 0);
		assert(MMIOBusRead(KEYLARGO_GPIO_BASE + 0x0bu, 1) == 0x5au);

		// 2. Enhanced + lab switch registers UniNorth (sparse) and KeyLargo GPIO.
		setenv("NS_MACHINE_CAPABILITY", "enhanced", 1);
		MMIOBusReset();
		NewWorldMachine c99_m;
		assert(c99_m.ConfigureCore(core_config()));
		assert(c99_m.RegisterCoreMMIO(core_mmio_config(MMIOBusRegister)));
		MMIOBusActivate();

		assert(MMIOBusLookup(0xF8000000u) >= 0);
		assert(MMIOBusLookup(KEYLARGO_GPIO_BASE + 0x0bu) >= 0);
		assert(MMIOBusRead(0xF8000000u, 4) == 7u);       // UNI_N_VERSION
		MMIOBusWrite(0xF8000000u, 4, 0x12345678u);       // RO version ignored
		assert(MMIOBusRead(0xF8000000u, 4) == 7u);
		assert((MMIOBusRead(0xF8000020u, 4) & 2u) != 0); // UNI_N_CLOCK_CNTL_GMAC
		assert(MMIOBusRead(0xF8000050u, 4) == 0u);       // UNI_N_CPU_NUMBER = 0
		MMIOBusWrite(0xF8000050u, 4, 1u);
		assert(MMIOBusRead(0xF8000050u, 4) == 0u);       // RO CPU number stays 0
		assert(MMIOBusRead(0xF8000070u, 4) == 2u);       // UNI_N_HWINIT_STATE_RUNNING
		MMIOBusWrite(0xF8000040u, 4, 0x00180000u);       // UNI_N_ARB_CTRL RW
		assert(MMIOBusRead(0xF8000040u, 4) == 0x00180000u);

		// Sub-word (1/2-byte) BE lanes, unaligned cross-word rejection, and 8-byte rejection.
		assert(MMIOBusRead(0xF8000043u, 1) == 0x00u);
		assert(MMIOBusRead(0xF8000041u, 1) == 0x18u);
		assert(MMIOBusRead(0xF8000040u, 2) == 0x0018u);
		MMIOBusWrite(0xF8000042u, 2, 0xBEEFu);
		assert(MMIOBusRead(0xF8000040u, 4) == 0x0018BEEFu);
		MMIOBusWrite(0xF8000043u, 1, 0xAAu);
		assert(MMIOBusRead(0xF8000040u, 4) == 0x0018BEAAu);
		assert(MMIOBusRead(0xF8000043u, 2) == 0xFFFFFFFFu); // crosses 32-bit boundary
		MMIOBusWrite(0xF8000043u, 2, 0x1122u);
		assert(MMIOBusRead(0xF8000040u, 4) == 0x0018BEAAu);
		assert(MMIOBusRead(0xF8000040u, 8) == 0xFFFFFFFFu); // size=8 rejected
		MMIOBusWrite(0xF8000040u, 8, 0x0102030405060708ULL);
		assert(MMIOBusRead(0xF8000040u, 4) == 0x0018BEAAu);

		// KeyLargo CPU soft-reset (0x5b), timebase-enable (0x73), cpu-int-enable (0x74).
		MMIOBusWrite(0xF300005bu, 1, KEYLARGO_GPIO_OUT_ENABLE);
		assert((MMIOBusRead(0xF300005bu, 1) & KEYLARGO_GPIO_IN_DATA) == 0);
		MMIOBusWrite(0xF3000073u, 1, KEYLARGO_GPIO_OUT_ENABLE | KEYLARGO_GPIO_OUT_DATA);
		assert((MMIOBusRead(0xF3000073u, 1) & KEYLARGO_GPIO_IN_DATA) != 0);
		MMIOBusWrite(0xF3000074u, 1, KEYLARGO_GPIO_OUT_ENABLE);
		assert((MMIOBusRead(0xF3000074u, 1) & KEYLARGO_GPIO_IN_DATA) == 0);

		c99_m.ResetCoreCold();
		assert(MMIOBusRead(0xF8000040u, 4) == 0u);
		assert(MMIOBusRead(0xF8000070u, 4) == 2u);
		MMIOBusReset();

		// 3. Full sparse-slot composition with ATI BAR2 + ATI BAR1 IO + GMAC (3 slots):
		//    Core99 UniNorth fills the 4th slot so NVRAM MMIOBusReserveSparse fails;
		//    with NS_NVRAM_NATIVE_WIRE=1 Core99 is forced off and NVRAM reserve succeeds.
		MMIODevice sparse_stub = { "stub", NULL,
			[](void *, uint32_t, unsigned) -> uint64_t { return 0; },
			[](void *, uint32_t, unsigned, uint64_t) {}, NULL };
		{
			setenv("NS_MACHINE", "newworld", 1);
			setenv("NS_MACHINE_CAPABILITY", "enhanced", 1);
			setenv("NS_EXPERIMENTAL_CORE99_G4", "1", 1);
			unsetenv("NS_NVRAM_NATIVE_WIRE");
			MMIOBusReset();
			NewWorldMachine sp_m;
			assert(sp_m.ConfigureCore(core_config()));
			assert(sp_m.RegisterCoreMMIO(core_mmio_config(MMIOBusRegister)));
			assert(MMIOBusRegister(0x82000000u, 0x2000000u, MMIO_TRAPPED_SPARSE, &sparse_stub));
			assert(MMIOBusRegister(0x83000000u, 0x100u, MMIO_TRAPPED_SPARSE, &sparse_stub));
			assert(MMIOBusRegister(0x8A000000u, 0x200000u, MMIO_TRAPPED_SPARSE, &sparse_stub));
			assert(MMIOBusReserveSparse(0xff004000u, 0x4000u, &sparse_stub) < 0);
			MMIOBusReset();
		}
		{
			setenv("NS_NVRAM_NATIVE_WIRE", "1", 1);
			MMIOBusReset();
			NewWorldMachine nw_m;
			assert(nw_m.ConfigureCore(core_config()));
			assert(nw_m.RegisterCoreMMIO(core_mmio_config(MMIOBusRegister)));
			assert(MMIOBusLookup(0xF8000000u) < 0);
			assert(MMIOBusRegister(0x82000000u, 0x2000000u, MMIO_TRAPPED_SPARSE, &sparse_stub));
			assert(MMIOBusRegister(0x83000000u, 0x100u, MMIO_TRAPPED_SPARSE, &sparse_stub));
			assert(MMIOBusRegister(0x8A000000u, 0x200000u, MMIO_TRAPPED_SPARSE, &sparse_stub));
			assert(MMIOBusReserveSparse(0xff004000u, 0x4000u, &sparse_stub) >= 0);
			MMIOBusReset();
		}

		unsetenv("NS_NVRAM_NATIVE_WIRE");
		unsetenv("NS_MACHINE");
		unsetenv("NS_MACHINE_CAPABILITY");
		unsetenv("NS_EXPERIMENTAL_CORE99_G4");
	}

	return 0;
}
