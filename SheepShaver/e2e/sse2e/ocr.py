"""The one place e2e code runs OCR, and the rule for what an OCR reading may decide.

RULE: OCR may CONFIRM, never REFUTE. A matching reading can be one witness toward a PASS that
the runner already requires, or steer a wait (keep polling while a banner is on screen). A
reading that does not match, or OCR that cannot run, is UNMEASURED: raise ``OcrUnmeasured``,
which runners score INCONCLUSIVE, never FAIL.

WHY (technical): tesseract on a 640x480 classic Mac frame is lossy in ways that look exactly
like guest defects. In 2026-10 full-frame OCR dropped the ':' of a URL's port, so the net
lane refused to submit a correct URL, and it read a rendered "FrogFind!" title as
"Frogtina!", so a page that visibly loaded scored FAIL. A mismatch says only that OCR and
the frame disagree, not which one is wrong.

WHY (plain): a test must not report "the Mac is broken" because a text recogniser misread
a word. It should say "could not tell".

What this does NOT do: make OCR trustworthy. A PASS still needs whatever the runner already
requires, including the OCR match where one is required; this only changes what a mismatch
means. Prefer a structural witness (UIDUMP item text, a host-side log) whenever one exists.
``tests/test_ocr_policy.py`` fails any e2e module that runs tesseract itself.
"""
from __future__ import annotations

import inspect
import shutil
import subprocess
import tempfile
import time
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Callable, Sequence

from PIL import Image, ImageChops, ImageOps, ImageStat

from . import waits


class OcrUnmeasured(RuntimeError):
    """OCR could not run, or its reading could not decide the check: score UNMEASURED."""


class OcrUnavailable(OcrUnmeasured):
    """The tesseract binary is not installed; no reading was attempted."""


@dataclass(frozen=True)
class RegionOcrResult:
    """Structured OCR reading of a single cropped framebuffer region.

    ``region`` uses ``(left, top, right, bottom)`` coordinates in the source
    image's pixel space (matching ``PIL.Image.crop``, ``uidump.Rect``, and
    ``sse2e.waits.wait_for_region_settle``).
    """

    text: str
    region: tuple[int, int, int, int]
    raw_result: str
    psm: int | None = None
    scale: int = 1


@dataclass(frozen=True)
class RegionConfirmResult:
    """Confirm-never-refute result for region OCR checks.

    ``confirmed=True`` means OCR positively matched ``expected`` / ``predicate``.
    ``confirmed=False`` means OCR ran cleanly and did not observe the match;
    under ``sse2e.ocr``'s confirm-never-refute rule, ``confirmed=False`` never
    establishes a guest failure. Missing or failing OCR raises
    ``OcrUnavailable`` / ``OcrUnmeasured``.
    """

    confirmed: bool
    expected: str | None
    result: RegionOcrResult
    reason: str = ""

    def __bool__(self) -> bool:
        return self.confirmed


def read(path: str | Path, *, psm: int | None = None, timeout: float = 60.0) -> str:
    """Return tesseract's text for ``path``; raise ``OcrUnmeasured`` if it cannot be read."""
    if shutil.which("tesseract") is None:
        raise OcrUnavailable("tesseract is not installed; the OCR witness is unmeasured")
    # Resolve symlinks (notably macOS /tmp -> /private/tmp) so Leptonica's
    # fopenReadStream can open temporary region crops reliably, and decode
    # output with errors="replace" so non-UTF-8 error diagnostics surface as
    # OcrUnmeasured rather than UnicodeDecodeError.
    resolved_path = Path(path).resolve()
    argv = ["tesseract", str(resolved_path), "stdout"]
    if psm is not None:
        argv += ["--psm", str(psm)]
    try:
        run = subprocess.run(
            argv,
            capture_output=True,
            text=True,
            errors="replace",
            timeout=timeout,
        )
    except subprocess.TimeoutExpired as exc:
        raise OcrUnmeasured(f"tesseract timed out after {timeout:.0f}s on {path}") from exc
    except OSError as exc:
        raise OcrUnmeasured(f"tesseract failed to launch on {path}: {exc}") from exc
    if run.returncode != 0:
        raise OcrUnmeasured(f"tesseract could not read {path}: {run.stderr.strip()}")
    return run.stdout


def _normalize_region(region: Any) -> tuple[int, int, int, int]:
    """Validate and normalize a ``(left, top, right, bottom)`` box or Rect."""
    if hasattr(region, "left") and hasattr(region, "top") and hasattr(region, "right") and hasattr(region, "bottom"):
        coords = (region.left, region.top, region.right, region.bottom)
    elif isinstance(region, Sequence) and not isinstance(region, (str, bytes)):
        if len(region) != 4:
            raise ValueError(f"region must have 4 elements (left, top, right, bottom), got {region!r}")
        coords = tuple(region)
    else:
        raise TypeError(f"region must be a 4-tuple (left, top, right, bottom) or Rect, got {type(region)!r}")
    if any(type(v) is not int for v in coords):
        raise ValueError(f"region coordinates must be ints, got {coords!r}")
    left, top, right, bottom = coords
    if right <= left or bottom <= top:
        raise ValueError(f"region box must be non-empty (left < right, top < bottom), got {coords!r}")
    return (left, top, right, bottom)


def _open_rgb_image(source: str | Path | Image.Image) -> Image.Image:
    if isinstance(source, Image.Image):
        return source.convert("RGB")
    try:
        with Image.open(source) as opened:
            return opened.convert("RGB")
    except OSError as exc:
        raise OcrUnmeasured(f"cannot open image for OCR: {source} ({exc})") from exc


def _preprocess_crop(
    crop: Image.Image,
    *,
    scale: int = 4,
    grayscale: bool = False,
    threshold: int | None = None,
    invert: bool = False,
) -> Image.Image:
    """Upscale and preprocess a cropped classic-Mac bitmap-font region for OCR."""
    if type(scale) is not int or scale < 1:
        raise ValueError(f"scale must be an integer >= 1 (got {scale!r})")
    if threshold is not None and (type(threshold) is not int or not (0 <= threshold <= 255)):
        raise ValueError(f"threshold must be None or an integer in 0..255 (got {threshold!r})")

    processed = crop
    if scale > 1:
        # Nearest-neighbor preserves crisp 1-bit / bitmap font glyph edges
        # (Chicago, Geneva, Charcoal) without bicubic/bilinear halo blurring.
        processed = processed.resize(
            (processed.width * scale, processed.height * scale),
            Image.Resampling.NEAREST,
        )
    if grayscale or threshold is not None:
        processed = processed.convert("L")
    if threshold is not None:
        processed = processed.point(lambda p: 255 if p >= threshold else 0, mode="L")
    if invert:
        processed = ImageOps.invert(processed)
    return processed


def read_region(
    source: str | Path | Image.Image,
    region: tuple[int, int, int, int] | Any,
    *,
    scale: int = 4,
    grayscale: bool = False,
    threshold: int | None = None,
    invert: bool = False,
    psm: int | None = None,
    timeout: float = 60.0,
    save_crop_path: str | Path | None = None,
) -> RegionOcrResult:
    """Crop ``region`` ``(left, top, right, bottom)`` from ``source`` and run OCR.

    Coordinates are ``(left, top, right, bottom)`` in ``source`` pixel space
    (matching ``PIL.Image.crop`` and ``uidump.Rect``). By default ``scale=4``
    applies integer nearest-neighbor upscaling so small classic Mac bitmap fonts
    remain legible to tesseract; pass ``scale=1`` to disable upscaling.

    Raises ``OcrUnavailable`` when tesseract is not installed and ``OcrUnmeasured``
    when the image/region cannot be read or tesseract fails.
    """
    box = _normalize_region(region)
    img = _open_rgb_image(source)
    width, height = img.size
    left = max(0, box[0])
    top = max(0, box[1])
    right = min(width, box[2])
    bottom = min(height, box[3])
    if left >= right or top >= bottom:
        raise OcrUnmeasured(
            f"OCR region {box} does not overlap image size {(width, height)}"
        )

    effective_box = (left, top, right, bottom)
    crop = img.crop(effective_box)
    processed = _preprocess_crop(
        crop,
        scale=scale,
        grayscale=grayscale,
        threshold=threshold,
        invert=invert,
    )

    if save_crop_path is not None:
        out_path = Path(save_crop_path)
        out_path.parent.mkdir(parents=True, exist_ok=True)
        processed.save(out_path, format="PNG")
        raw_result = read(out_path, psm=psm, timeout=timeout)
    else:
        with tempfile.TemporaryDirectory(prefix="sse2e-ocr-region-") as tmp_dir:
            crop_path = Path(tmp_dir) / "region.png"
            processed.save(crop_path, format="PNG")
            raw_result = read(crop_path, psm=psm, timeout=timeout)

    return RegionOcrResult(
        text=raw_result.strip(),
        region=effective_box,
        raw_result=raw_result,
        psm=psm,
        scale=scale,
    )


def confirm_region_text(
    source: str | Path | Image.Image,
    region: tuple[int, int, int, int] | Any,
    expected: str | None = None,
    *,
    predicate: Callable[[str], bool] | None = None,
    case_sensitive: bool = False,
    scale: int = 4,
    grayscale: bool = False,
    threshold: int | None = None,
    invert: bool = False,
    psm: int | None = None,
    timeout: float = 60.0,
    save_crop_path: str | Path | None = None,
) -> RegionConfirmResult:
    """Confirm ``expected`` substring and/or ``predicate(text)`` in ``region``.

    Confirm-never-refute contract:
      - Returns ``RegionConfirmResult(confirmed=True, ...)`` on match.
      - Returns ``RegionConfirmResult(confirmed=False, ...)`` when OCR ran but
        did not match (never claims guest failure).
      - Propagates ``OcrUnavailable`` / ``OcrUnmeasured`` when OCR cannot run.
    """
    if expected is None and predicate is None:
        raise ValueError("confirm_region_text requires expected substring or predicate")

    result = read_region(
        source,
        region,
        scale=scale,
        grayscale=grayscale,
        threshold=threshold,
        invert=invert,
        psm=psm,
        timeout=timeout,
        save_crop_path=save_crop_path,
    )

    sub_ok = True
    if expected is not None:
        if case_sensitive:
            sub_ok = expected in result.text
        else:
            sub_ok = expected.lower() in result.text.lower()

    pred_ok = bool(predicate(result.text)) if predicate is not None else True
    confirmed = sub_ok and pred_ok

    if confirmed:
        reason = f"OCR confirmed {expected!r}" if expected is not None else "OCR predicate confirmed"
    else:
        target = repr(expected) if expected is not None else "predicate"
        reason = (
            f"OCR read {result.text!r} in {result.region}, did not confirm {target} "
            "(unconfirmed, not a guest failure)"
        )
    return RegionConfirmResult(
        confirmed=confirmed,
        expected=expected,
        result=result,
        reason=reason,
    )


def _accepts_positional_arg(fn: Callable[..., Any]) -> bool:
    try:
        sig = inspect.signature(fn)
    except (TypeError, ValueError):
        return False
    for param in sig.parameters.values():
        if param.kind in (
            inspect.Parameter.POSITIONAL_ONLY,
            inspect.Parameter.POSITIONAL_OR_KEYWORD,
            inspect.Parameter.VAR_POSITIONAL,
        ):
            return True
    return False


def _capture_frame(capture_fn: Callable[..., Any], frame_path: Path, takes_path: bool) -> Path | Image.Image:
    if takes_path:
        capture_fn(str(frame_path))
        return frame_path
    captured = capture_fn()
    if isinstance(captured, (str, Path)):
        return Path(captured)
    if isinstance(captured, Image.Image):
        return captured
    raise TypeError(f"unsupported capture return value: {type(captured)!r}")


def wait_for_region_ocr(
    capture_fn: Callable[..., Any],
    region: tuple[int, int, int, int] | Any,
    expected: str | None = None,
    *,
    predicate: Callable[[str], bool] | None = None,
    case_sensitive: bool = False,
    settle_first: bool = True,
    settle_consecutive: int = 2,
    settle_timeout: float | None = None,
    rms_threshold: float = 0.0,
    scale: int = 4,
    grayscale: bool = False,
    threshold: int | None = None,
    invert: bool = False,
    psm: int | None = None,
    step: str = "wait_for_region_ocr",
    timeout: float = 15.0,
    poll: float = 0.25,
    ocr_timeout: float = 10.0,
    guards_pipeline: Any = None,
    guard_ctx_factory: Any = None,
    session: Any = None,
    lease: Any = None,
    alive: Callable[[], bool] | None = None,
    log_fn: Callable[[], str] | None = None,
    artifacts_dir: Path | str | None = None,
    capture_bundle_on_failure: bool = True,
    clock: Callable[[], float] | None = None,
    sleep: Callable[[float], None] | None = None,
) -> RegionConfirmResult:
    """Poll ``capture_fn`` within one outer ``sse2e.waits`` deadline until OCR confirms.

    When ``settle_first=True`` (default), waits for ``region`` to visually
    settle via ``sse2e.waits.wait_for_region_settle`` inside the same outer
    deadline budget before running OCR (useful for Carbon/rendering transitions).

    Confirm-never-refute contract:
      - Missing tesseract (``OcrUnavailable``) propagates immediately.
      - Lease refusals, guest exits, and fatal ``guards`` findings propagate
        immediately via ``sse2e.waits``.
      - Visual instability before settle raises ``waits.WaitTimeoutError``.
      - If OCR runs cleanly or returns transient ``OcrUnmeasured`` without
        confirming before the deadline, raises ``OcrUnmeasured`` so callers
        score ``INCONCLUSIVE``, never ``FAIL``.
    """
    clock = time.monotonic if clock is None else clock
    if expected is None and predicate is None:
        raise ValueError("wait_for_region_ocr requires expected substring or predicate")
    if timeout < 0:
        raise ValueError(f"timeout must be >= 0 (got {timeout})")
    if poll < 0:
        raise ValueError(f"poll must be >= 0 (got {poll})")
    box = _normalize_region(region)

    started = clock()
    deadline = started + timeout

    if settle_first and settle_consecutive >= 2 and timeout > 0:
        rem_settle = max(0.0, deadline - clock())
        if settle_timeout is not None:
            rem_settle = min(rem_settle, max(0.0, settle_timeout))
        if rem_settle > 0:
            waits.wait_for_region_settle(
                capture_fn,
                box,
                consecutive=settle_consecutive,
                rms_threshold=rms_threshold,
                step=f"{step}.settle",
                timeout=rem_settle,
                poll=poll,
                guards_pipeline=guards_pipeline,
                guard_ctx_factory=guard_ctx_factory,
                session=session,
                lease=lease,
                alive=alive,
                log_fn=log_fn,
                artifacts_dir=artifacts_dir,
                capture_bundle_on_failure=capture_bundle_on_failure,
                clock=clock,
                sleep=sleep,
            )

    takes_path = _accepts_positional_arg(capture_fn)
    attempt = 0
    last_result: RegionConfirmResult | None = None
    last_ocr_error: str | None = None

    with tempfile.TemporaryDirectory(prefix="sse2e-wait-ocr-") as tmp_dir:
        tmp_root = Path(tmp_dir)

        def _probe(remaining: float) -> RegionConfirmResult | None:
            nonlocal attempt, last_result, last_ocr_error
            attempt += 1
            frame_source = _capture_frame(
                capture_fn, tmp_root / f"frame-{attempt:04d}.png", takes_path
            )
            try:
                res = confirm_region_text(
                    frame_source,
                    box,
                    expected,
                    predicate=predicate,
                    case_sensitive=case_sensitive,
                    scale=scale,
                    grayscale=grayscale,
                    threshold=threshold,
                    invert=invert,
                    psm=psm,
                    timeout=min(ocr_timeout, max(0.1, remaining)),
                )
            except OcrUnavailable:
                raise
            except OcrUnmeasured as exc:
                last_ocr_error = str(exc)
                return None

            last_result = res
            return res if res.confirmed else None

        remaining_after_settle = max(0.0, deadline - clock())
        try:
            return waits.wait_until(
                _probe,
                step=step,
                timeout=remaining_after_settle,
                poll=poll,
                guards_pipeline=guards_pipeline,
                guard_ctx_factory=guard_ctx_factory,
                session=session,
                lease=lease,
                alive=alive,
                log_fn=log_fn,
                artifacts_dir=artifacts_dir,
                capture_bundle_on_failure=capture_bundle_on_failure,
                clock=clock,
                sleep=sleep,
            )
        except waits.WaitTimeoutError as exc:
            target = repr(expected) if expected is not None else "predicate"
            detail = (
                f"last={last_result.result.text!r}"
                if last_result is not None
                else (last_ocr_error or "no OCR reading obtained")
            )
            raise OcrUnmeasured(
                f"OCR did not confirm {target} in region {box} within {timeout:.2f}s ({detail})"
            ) from exc


def wait_for_region_change_ocr(
    capture_fn: Callable[..., Any],
    region: tuple[int, int, int, int] | Any,
    baseline: str | Path | Image.Image,
    expected: str | None = None,
    *,
    predicate: Callable[[str], bool] | None = None,
    min_change_rms: float = 1.0,
    case_sensitive: bool = False,
    settle_first: bool = True,
    settle_consecutive: int = 2,
    settle_timeout: float | None = None,
    rms_threshold: float = 0.0,
    scale: int = 4,
    grayscale: bool = False,
    threshold: int | None = None,
    invert: bool = False,
    psm: int | None = None,
    step: str = "wait_for_region_change_ocr",
    timeout: float = 15.0,
    poll: float = 0.25,
    ocr_timeout: float = 10.0,
    guards_pipeline: Any = None,
    guard_ctx_factory: Any = None,
    session: Any = None,
    lease: Any = None,
    alive: Callable[[], bool] | None = None,
    log_fn: Callable[[], str] | None = None,
    artifacts_dir: Path | str | None = None,
    capture_bundle_on_failure: bool = True,
    clock: Callable[[], float] | None = None,
    sleep: Callable[[float], None] | None = None,
) -> RegionConfirmResult:
    """Wait for ``region`` to change from ``baseline``, settle, and confirm via OCR.

    Shares one single outer deadline budget across change detection, visual
    settle, and OCR confirmation, honoring ``sse2e.waits`` refusal/guard rules
    and ``sse2e.ocr``'s confirm-never-refute contract.
    """
    clock = time.monotonic if clock is None else clock
    if expected is None and predicate is None:
        raise ValueError("wait_for_region_change_ocr requires expected substring or predicate")
    if timeout < 0:
        raise ValueError(f"timeout must be >= 0 (got {timeout})")
    if poll < 0:
        raise ValueError(f"poll must be >= 0 (got {poll})")
    box = _normalize_region(region)
    baseline_crop = _open_rgb_image(baseline).crop(box)

    started = clock()
    deadline = started + timeout
    takes_path = _accepts_positional_arg(capture_fn)
    change_attempt = 0

    with tempfile.TemporaryDirectory(prefix="sse2e-wait-change-ocr-") as tmp_dir:
        tmp_root = Path(tmp_dir)

        def _changed() -> bool:
            nonlocal change_attempt
            change_attempt += 1
            frame_source = _capture_frame(
                capture_fn, tmp_root / f"change-{change_attempt:04d}.png", takes_path
            )
            cur_crop = _open_rgb_image(frame_source).crop(box)
            if cur_crop.size != baseline_crop.size:
                return True
            diff = ImageChops.difference(baseline_crop, cur_crop)
            mean_rms = sum(ImageStat.Stat(diff).rms) / 3.0
            return mean_rms > 0.0 if min_change_rms <= 0.0 else mean_rms >= min_change_rms

        waits.wait_until(
            _changed,
            step=f"{step}.change",
            timeout=max(0.0, deadline - clock()),
            poll=poll,
            guards_pipeline=guards_pipeline,
            guard_ctx_factory=guard_ctx_factory,
            session=session,
            lease=lease,
            alive=alive,
            log_fn=log_fn,
            artifacts_dir=artifacts_dir,
            capture_bundle_on_failure=capture_bundle_on_failure,
            clock=clock,
            sleep=sleep,
        )

    return wait_for_region_ocr(
        capture_fn,
        box,
        expected,
        predicate=predicate,
        case_sensitive=case_sensitive,
        settle_first=settle_first,
        settle_consecutive=settle_consecutive,
        settle_timeout=settle_timeout,
        rms_threshold=rms_threshold,
        scale=scale,
        grayscale=grayscale,
        threshold=threshold,
        invert=invert,
        psm=psm,
        step=step,
        timeout=max(0.0, deadline - clock()),
        poll=poll,
        ocr_timeout=ocr_timeout,
        guards_pipeline=guards_pipeline,
        guard_ctx_factory=guard_ctx_factory,
        session=session,
        lease=lease,
        alive=alive,
        log_fn=log_fn,
        artifacts_dir=artifacts_dir,
        capture_bundle_on_failure=capture_bundle_on_failure,
        clock=clock,
        sleep=sleep,
    )
