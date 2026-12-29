"""Shared failure type for packaged acceptance guards and their callers."""


class AcceptanceError(RuntimeError):
    """The packaged acceptance contract could not be satisfied."""
