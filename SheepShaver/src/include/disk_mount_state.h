#ifndef DISK_MOUNT_STATE_H
#define DISK_MOUNT_STATE_H

#include <stdint.h>
#include <string>

// CPU-thread-owned across warm Restarts. The setup launcher stages one
// private path per process. Retiring only that path leaves ordinary .Disk
// startup media and the next setup launch independent.
class NsOs93SetupMedia {
public:
	// Zero denotes a request outside a settled Finder desktop. Generation 1
	// is the cold installer boot. An early Restart back to CD need not
	// prevent cleanup after a later, independently verified target Restart.
	static bool same_desktop(uint32_t submitted, uint32_t current)
	{
		return submitted >= 2 && submitted == current;
	}

	bool can_detach(const char *path, bool installed, int16_t drive,
	                uint32_t submitted, uint32_t current) const
	{
		// During the startup delay a retained backend has no registered
		// drive yet. Detaching then would let the pending install reopen it.
		return installed && drive > 0 && !retired(path) && same_desktop(submitted, current);
	}

	void retire(const char *path) { retired_path_ = path; }
	bool retired(const char *path) const
	{
		return path && !retired_path_.empty() && retired_path_ == path;
	}

private:
	std::string retired_path_;
};

struct NsM18DiskMountKey {
	int16_t drive;
	int16_t refnum;
};

class NsM18DiskMountRetryState {
public:
	enum {
		kCapacity = 128,
		kMaxAttempts = 3,
		kRetryDelayTicks = 300
	};

	NsM18DiskMountRetryState()
	{
		reset();
	}

	void reset()
	{
		count_ = 0;
	}

	void forget(const NsM18DiskMountKey &key)
	{
		unsigned out = 0;
		for (unsigned i = 0; i < count_; ++i) {
			if (equal(entries_[i].key, key))
				continue;
			entries_[out++] = entries_[i];
		}
		count_ = out;
	}

	// The authentic re-present diskEvt is the first announcement in the new
	// episode. Counting it here prevents the poller from adding three more.
	void begin_presentation(const NsM18DiskMountKey &key, uint32_t ticks)
	{
		forget(key);
		record_attempt(key, ticks);
	}

	void prune(const NsM18DiskMountKey *mounted, unsigned mounted_count,
	           const NsM18DiskMountKey *discovered, unsigned discovered_count)
	{
		unsigned out = 0;
		for (unsigned i = 0; i < count_; ++i) {
			if (contains(mounted, mounted_count, entries_[i].key)
			 || !contains(discovered, discovered_count, entries_[i].key))
				continue;
			entries_[out++] = entries_[i];
		}
		count_ = out;
	}

	bool should_attempt(const NsM18DiskMountKey &key, uint32_t ticks,
	                    bool medium_in_place = true,
	                    bool host_write_window = false) const
	{
		// No guest announcement is valid while the host owns the bytes. A
		// diskEvt in that interval makes the guest issue block requests that
		// must be refused and can remain queued after the medium is detached.
		if (!medium_in_place || host_write_window)
			return false;
		const Entry *entry = find(key);
		if (entry == 0)
			return true;
		if (entry->attempts >= kMaxAttempts)
			return false;
		return uint32_t(ticks - entry->last_attempt) >= kRetryDelayTicks;
	}

	void record_attempt(const NsM18DiskMountKey &key, uint32_t ticks)
	{
		Entry *entry = find(key);
		if (entry == 0) {
			if (count_ >= kCapacity)
				return;
			entry = &entries_[count_++];
			entry->key = key;
			entry->attempts = 0;
		}
		entry->last_attempt = ticks;
		if (entry->attempts < kMaxAttempts)
			++entry->attempts;
	}

	unsigned attempts(const NsM18DiskMountKey &key) const
	{
		const Entry *entry = find(key);
		return entry == 0 ? 0 : entry->attempts;
	}

	unsigned size() const
	{
		return count_;
	}

private:
	struct Entry {
		NsM18DiskMountKey key;
		uint32_t last_attempt;
		unsigned attempts;
	};

	static bool equal(const NsM18DiskMountKey &a, const NsM18DiskMountKey &b)
	{
		return a.drive == b.drive && a.refnum == b.refnum;
	}

	static bool contains(const NsM18DiskMountKey *keys, unsigned count,
	                     const NsM18DiskMountKey &key)
	{
		for (unsigned i = 0; i < count; ++i) {
			if (equal(keys[i], key))
				return true;
		}
		return false;
	}

	Entry *find(const NsM18DiskMountKey &key)
	{
		for (unsigned i = 0; i < count_; ++i) {
			if (equal(entries_[i].key, key))
				return &entries_[i];
		}
		return 0;
	}

	const Entry *find(const NsM18DiskMountKey &key) const
	{
		for (unsigned i = 0; i < count_; ++i) {
			if (equal(entries_[i].key, key))
				return &entries_[i];
		}
		return 0;
	}

	Entry entries_[kCapacity];
	unsigned count_;
};

#endif
