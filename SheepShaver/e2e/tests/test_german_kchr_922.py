"""Offline pytest contracts and negative-control mutant kills for run_german_kchr_922
(Issue #205 Section 3, closing #207's live German QWERTZ KCHR gap)."""
from __future__ import annotations

import pytest

import run_german_kchr_922 as runner


def _clean_journal_and_files(
    *,
    mechanism: str = "set_smKCHRCache",
) -> tuple[str, dict[str, bytes]]:
    us_hex = runner.EXPECTED_US_HEX
    de_hex = runner.EXPECTED_DE_HEX
    vkeys = runner.EXPECTED_VKEYS
    lines = [
        "KCHR_INVENTORY orig_id=0 total=1 sys_count=1 has_sys_de3=0 ids=0 cache_ptr=0x00123400 cache_size=1024",
        "KEYTRANSLATE_US vk10=0x79 vk06=0x7a sh1a=0x26 sh1c=0x2a vk27=0x27 vk29=0x3b vk21=0x5b vk1b=0x2d",
        "READY mode=german-kchr-207 nonce=abc123 kchr_id=0",
        (
            f"PASS LIVE_BURST idx=0 layout=us mechanism=us_default kchr_id=0 "
            f"len=11 hex={us_hex} vkeys={vkeys} last_vk=0x00 last_byte=0x61 "
            f"last_mod=0x0000 stuck_mods=0 keys_down=0 saved=1 file=kchr_burst_0.bin"
        ),
        "KEYTRANSLATE_CLEANROOM_DE vk10=0x7a vk06=0x79 sh1a=0x2f sh1c=0x28 vk27=0x8a vk29=0x9a vk21=0x9f vk1b=0xa7",
        f"PASS ACTIVATE_DE mechanism={mechanism} kchr_id=0 kt_vk10=0x7a kt_vk06=0x79 sh1a=0x2f sh1c=0x28",
        (
            f"PASS LIVE_BURST idx=1 layout=de mechanism={mechanism} kchr_id=0 "
            f"len=11 hex={de_hex} vkeys={vkeys} last_vk=0x00 last_byte=0x61 "
            f"last_mod=0x0000 stuck_mods=0 keys_down=0 saved=1 file=kchr_burst_1.bin"
        ),
        (
            f"PASS LIVE_BURST idx=2 layout=de mechanism={mechanism} kchr_id=0 "
            f"len=11 hex={de_hex} vkeys={vkeys} last_vk=0x00 last_byte=0x61 "
            f"last_mod=0x0000 stuck_mods=0 keys_down=0 saved=1 file=kchr_burst_2.bin"
        ),
        (
            f"PASS LIVE_BURST idx=3 layout=de mechanism={mechanism} kchr_id=0 "
            f"len=11 hex={de_hex} vkeys={vkeys} last_vk=0x00 last_byte=0x61 "
            f"last_mod=0x0000 stuck_mods=0 keys_down=0 saved=1 file=kchr_burst_3.bin"
        ),
        f"PASS RESTORE_US mechanism={mechanism} kchr_id=0 kt_vk10=0x79 kt_vk06=0x7a",
        (
            f"PASS LIVE_BURST idx=4 layout=us mechanism=us_restored kchr_id=0 "
            f"len=11 hex={us_hex} vkeys={vkeys} last_vk=0x00 last_byte=0x61 "
            f"last_mod=0x0000 stuck_mods=0 keys_down=0 saved=1 file=kchr_burst_4.bin"
        ),
        "SUMMARY mode=german-kchr-207 bursts=5 done=1",
    ]
    files = {
        "kchr_burst_0.bin": runner.EXPECTED_US_BYTES,
        "kchr_burst_1.bin": runner.EXPECTED_DE_BYTES,
        "kchr_burst_2.bin": runner.EXPECTED_DE_BYTES,
        "kchr_burst_3.bin": runner.EXPECTED_DE_BYTES,
        "kchr_burst_4.bin": runner.EXPECTED_US_BYTES,
    }
    return "\n".join(lines) + "\n", files


class TestGermanKchr922Contract:
    def test_expected_macroman_tables_differ_on_yz_and_german_keys(self):
        assert runner.EXPECTED_US_BYTES.decode("mac_roman") == "yzYZ&*';[-a"
        assert runner.EXPECTED_DE_BYTES.decode("mac_roman") == "zyZY/(äöüßa"
        # Explicit negative-control invariant: Y/Z and shifted/umlaut bytes differ,
        # while the trailing unmodified 'a' matches in both layouts.
        assert runner.EXPECTED_US_BYTES[:4] != runner.EXPECTED_DE_BYTES[:4]
        assert runner.EXPECTED_US_BYTES[4:10] != runner.EXPECTED_DE_BYTES[4:10]
        assert runner.EXPECTED_US_BYTES[10] == runner.EXPECTED_DE_BYTES[10] == ord("a")

    def test_clean_journal_and_saved_bytes_pass(self):
        for mech in ("system_kchr_3", "set_smKCHRCache", "smKCHRCache_inplace"):
            journal, files = _clean_journal_and_files(mechanism=mech)
            scored = runner.score_german_kchr_results(journal, files)
            assert scored["us_vs_de_diverged"] is True
            assert scored["de_durations_ms_verified"] == [5, 15, 30]
            assert scored["activation"]["mechanism"] == mech
            assert len(scored["bursts"]) == 5

    def test_mutant_dropped_key_on_5ms_tap_fails_loudly(self):
        """Negative control: dropping a key during a 5 ms tap fails vkeys/bytes check."""
        journal, files = _clean_journal_and_files(mechanism="system_kchr_3")
        short_bytes = runner.EXPECTED_DE_BYTES[:-1]
        short_vkeys = ",".join(runner.EXPECTED_VKEYS.split(",")[:-1])
        bad_journal = journal.replace(
            f"idx=1 layout=de mechanism=system_kchr_3 kchr_id=0 len=11 "
            f"hex={runner.EXPECTED_DE_HEX} vkeys={runner.EXPECTED_VKEYS}",
            f"idx=1 layout=de mechanism=system_kchr_3 kchr_id=0 len=10 "
            f"hex={short_bytes.hex()} vkeys={short_vkeys}",
        )
        bad_files = dict(files, **{"kchr_burst_1.bin": short_bytes})
        with pytest.raises(RuntimeError, match="virtual keycodes mismatch"):
            runner.score_german_kchr_results(bad_journal, bad_files)

    def test_mutant_us_kchr_never_switched_to_german_fails_loudly(self):
        """Negative control: if German bursts still emit US bytes (Y/Z unswapped), fail."""
        journal, files = _clean_journal_and_files()
        bad_journal = journal.replace(runner.EXPECTED_DE_HEX, runner.EXPECTED_US_HEX)
        bad_files = dict(files)
        for i in (1, 2, 3):
            bad_files[f"kchr_burst_{i}.bin"] = runner.EXPECTED_US_BYTES
        with pytest.raises(RuntimeError, match="saved bytes mismatch"):
            runner.score_german_kchr_results(bad_journal, bad_files)

    def test_mutant_wrong_single_german_byte_at_5ms_fails_loudly(self):
        """Negative control: corrupting a single German byte at 5 ms fails loudly."""
        journal, files = _clean_journal_and_files()
        corrupted = bytearray(runner.EXPECTED_DE_BYTES)
        corrupted[4] = ord("&")  # US Shift+7 instead of German '/'
        corrupted_bytes = bytes(corrupted)
        bad_journal = journal.replace(
            f"idx=1 layout=de mechanism=set_smKCHRCache kchr_id=0 len=11 hex={runner.EXPECTED_DE_HEX}",
            f"idx=1 layout=de mechanism=set_smKCHRCache kchr_id=0 len=11 hex={corrupted_bytes.hex()}",
        )
        bad_files = dict(files, **{"kchr_burst_1.bin": corrupted_bytes})
        with pytest.raises(RuntimeError, match="de_hold_5ms.*saved bytes mismatch"):
            runner.score_german_kchr_results(bad_journal, bad_files)

    def test_mutant_saved_file_diverges_from_journal_hex_fails(self):
        journal, files = _clean_journal_and_files()
        bad_files = dict(files, **{"kchr_burst_2.bin": runner.EXPECTED_US_BYTES})
        with pytest.raises(RuntimeError, match="saved file bytes .* != journal hex"):
            runner.score_german_kchr_results(journal, bad_files)

    def test_mutant_stuck_modifier_on_trailing_a_fails_loudly(self):
        """Negative control: stuck Shift on trailing 'a' (last_mod != 0x0000 or 'A') fails."""
        journal, files = _clean_journal_and_files()
        bad_journal = journal.replace(
            "idx=1 layout=de mechanism=set_smKCHRCache kchr_id=0 "
            f"len=11 hex={runner.EXPECTED_DE_HEX} vkeys={runner.EXPECTED_VKEYS} "
            "last_vk=0x00 last_byte=0x61 last_mod=0x0000",
            "idx=1 layout=de mechanism=set_smKCHRCache kchr_id=0 "
            f"len=11 hex={runner.EXPECTED_DE_HEX} vkeys={runner.EXPECTED_VKEYS} "
            "last_vk=0x00 last_byte=0x61 last_mod=0x0200",
        )
        with pytest.raises(RuntimeError, match="stuck modifier on trailing unmodified 'a'"):
            runner.score_german_kchr_results(bad_journal, files)

    def test_mutant_stuck_keymap_modifier_after_burst_fails_loudly(self):
        journal, files = _clean_journal_and_files()
        bad_journal = journal.replace(
            "stuck_mods=0 keys_down=0 saved=1 file=kchr_burst_3.bin",
            "stuck_mods=1 keys_down=1 saved=1 file=kchr_burst_3.bin",
        )
        with pytest.raises(RuntimeError, match="stuck modifier or key in GetKeys"):
            runner.score_german_kchr_results(bad_journal, files)

    def test_mutant_missing_hold_duration_fails_loudly(self):
        """Negative control: dropping 5 ms hold duration from schedule fails loudly."""
        short_schedule = (
            (0, "us_baseline_15ms", "us", 15),
            (1, "de_hold_15ms", "de", 15),
            (2, "de_hold_30ms", "de", 30),
            (3, "us_restored_15ms", "us", 15),
        )
        journal, files = _clean_journal_and_files()
        trimmed_lines = [
            ln
            for ln in journal.splitlines()
            if "idx=3 " not in ln and not ln.startswith("SUMMARY ")
        ]
        trimmed_lines = [
            ln.replace("idx=4 ", "idx=3 ").replace("kchr_burst_4.bin", "kchr_burst_3.bin")
            for ln in trimmed_lines
        ]
        trimmed_lines.append("SUMMARY mode=german-kchr-207 bursts=4 done=1")
        short_files = {
            "kchr_burst_0.bin": runner.EXPECTED_US_BYTES,
            "kchr_burst_1.bin": runner.EXPECTED_DE_BYTES,
            "kchr_burst_2.bin": runner.EXPECTED_DE_BYTES,
            "kchr_burst_3.bin": runner.EXPECTED_US_BYTES,
        }
        with pytest.raises(RuntimeError, match="missing required German KCHR hold durations.*5"):
            runner.score_german_kchr_results(
                "\n".join(trimmed_lines) + "\n",
                short_files,
                burst_schedule=short_schedule,
            )

    def test_mutant_german_activation_failure_fails_loudly(self):
        journal, files = _clean_journal_and_files()
        bad_journal = journal.replace(
            "PASS ACTIVATE_DE mechanism=set_smKCHRCache kchr_id=0 kt_vk10=0x7a kt_vk06=0x79 sh1a=0x2f sh1c=0x28",
            "PASS ACTIVATE_DE mechanism=set_smKCHRCache kchr_id=0 kt_vk10=0x79 kt_vk06=0x7a sh1a=0x26 sh1c=0x2a",
        )
        with pytest.raises(RuntimeError, match="German KCHR KeyTranslate check failed"):
            runner.score_german_kchr_results(bad_journal, files)

    def test_mutant_us_restore_failure_fails_loudly(self):
        journal, files = _clean_journal_and_files()
        bad_journal = journal.replace(
            "PASS RESTORE_US mechanism=set_smKCHRCache kchr_id=0 kt_vk10=0x79 kt_vk06=0x7a",
            "PASS RESTORE_US mechanism=set_smKCHRCache kchr_id=0 kt_vk10=0x7a kt_vk06=0x79",
        )
        with pytest.raises(RuntimeError, match="US KCHR restore KeyTranslate check failed"):
            runner.score_german_kchr_results(bad_journal, files)
