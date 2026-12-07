"""#3654: virtual_time keeps the test thread virtual and lets worker threads see time move."""
import threading
import time as real_time
from types import SimpleNamespace


def test_test_thread_clock_moves_only_on_virtual_sleep(virtual_time):
    module = SimpleNamespace(time=real_time)
    state = virtual_time(module)
    first = module.time.monotonic()
    real_time.sleep(0.05)
    assert module.time.monotonic() == first == 0.0
    module.time.sleep(30)
    assert module.time.monotonic() == state.now == 30 and state.sleeps == [30]


def test_worker_thread_sees_a_positive_interval_across_a_real_wait(virtual_time):
    module = SimpleNamespace(time=real_time)
    virtual_time(module)
    readings = []
    stop = threading.Event()

    def worker():
        # Paced on REAL time, like the lease monitor's Event.wait(1.0).
        readings.append(module.time.monotonic())
        stop.wait(0.2)
        readings.append(module.time.monotonic())

    thread = threading.Thread(target=worker)
    thread.start()
    thread.join(timeout=10)
    assert not thread.is_alive()
    assert len(readings) == 2 and readings[1] - readings[0] >= 0.15
    # The test thread's own clock is still the pure virtual one.
    assert module.time.monotonic() == 0.0
