"""One Classic event loop can stall both apps during native menu tracking."""

import threading


class MenuClock:
    def __init__(self):
        self.lock = threading.Lock()
        # Separate relays can observe an end after the next begin. Keep
        # only one deadline per slot incarnation and never extend it in place.
        self.until = {}
        self.finished = 0

    def begin(self, who, now):
        with self.lock:
            self.until.setdefault(who, now + 120)

    def finish(self, who, now):
        with self.lock:
            deadline = self.until.pop(who, None)
            if deadline is not None:
                self.finished = max(self.finished, min(now, deadline))

    def expired(self, last, now):
        with self.lock:
            # Sibling menus must never confer unlimited life on a dead app.
            if now - last > 165:
                return True
            if any(now <= end for end in self.until.values()):
                return False
            return now - max(self.finished, last) > 45
