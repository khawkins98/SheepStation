import base64
import hashlib
import struct
import time
import zlib

import numpy as np

from records import record as print


class Colour:
    previous = None
    revision = 0

    def apply(self, record):
        tag, seq, body = record.split(b" ", 2)
        if not (
            tag == b"UR"
            and 0 < len(seq) <= 10
            and seq.isdigit()
            and int(seq) == self.revision + 1 <= 0xFFFFFFFF
        ):
            raise ValueError("invalid RGB sequence")
        z = zlib.decompressobj()
        try:
            data = z.decompress(base64.b64decode(body, validate=True), 589825)
        except zlib.error as exc:
            # Treat a corrupt peer like any invalid record. Propagating
            # a codec-specific exception can unwind a supervisor's Mac lease.
            raise ValueError("invalid RGB compression") from exc
        if not z.eof or len(data) != 589824 or z.unused_data:
            raise ValueError("invalid RGB extent")
        rgb = np.frombuffer(data, dtype=np.uint8).reshape(-1, 3)
        pix = (
            rgb[:, 0].astype(np.uint32) * 65536
            + rgb[:, 1].astype(np.uint32) * 256
            + rgb[:, 2].astype(np.uint32)
        )
        dirty = (
            np.ones(len(pix), dtype=bool)
            if self.previous is None
            else self.previous != pix
        )
        # Include every colour transition and dirty boundary. The 255-pixel
        # periodic break bounds each encoded run even for flat backgrounds.
        edge = np.empty(len(pix), dtype=bool)
        edge[1:] = (pix[1:] != pix[:-1]) | (dirty[1:] != dirty[:-1])
        edge[::255] = True
        starts = np.flatnonzero(edge)
        lengths = np.diff(starts, append=len(pix))
        mask = dirty[starts]
        packet = np.empty((int(mask.sum()), 2), dtype=">u4")
        packet[:, 0] = starts[mask]
        packet[:, 1] = lengths[mask] * 16777216 + pix[starts[mask]]
        self.revision += 1
        self.previous = pix
        print(
            "COLOUR",
            self.slot,
            self.attempt,
            self.revision,
            len(record) + 1,
            8 + packet.nbytes,
            hashlib.sha256(data).hexdigest(),
            time.monotonic(),
            hashlib.sha256(
                rgb.reshape(384, 512, 3)[128:272, 16:272].tobytes()
            ).hexdigest(),
            flush=True,
        )
        return struct.pack(">II", self.revision, len(packet)) + packet.tobytes()
