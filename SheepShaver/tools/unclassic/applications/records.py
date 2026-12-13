import builtins
import threading

lock = threading.Lock()


def record(*args, **kwargs):
    with lock:
        builtins.print(*args, **kwargs)
