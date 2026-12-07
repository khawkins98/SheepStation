/* Bounded reader/writer exclusion for opt-in exit observers.
 *
 * A process exit can run a report on a drain thread while the emulation CPU is
 * still writing the observer.  A sequence check alone is not sufficient: a
 * reader can see the same even value before a writer claims it.  This lock
 * makes a successful reader copy mutually exclusive with every writer.
 *
 * Writers serialize complete observer transactions.  The reader is bounded so
 * a diagnostic cannot make teardown wait for a busy CPU; failure is an
 * explicit non-measurement.  Use only after an opt-in gate has armed the
 * observer: the default-off path must not pay its exchange operations.
 */
#ifndef NS_OBSERVER_SNAPSHOT_LOCK_H
#define NS_OBSERVER_SNAPSHOT_LOCK_H

struct NsObserverSnapshotLock {
	bool held;

	void writer_lock(void)
	{
		while (__atomic_exchange_n(&held, true, __ATOMIC_ACQUIRE)) { }
	}

	bool reader_lock_bounded(unsigned attempts)
	{
		while (attempts-- != 0)
			if (!__atomic_exchange_n(&held, true, __ATOMIC_ACQUIRE))
				return true;
		return false;
	}

	void unlock(void)
	{
		__atomic_store_n(&held, false, __ATOMIC_RELEASE);
	}
};

#endif /* NS_OBSERVER_SNAPSHOT_LOCK_H */
