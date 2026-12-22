#!/usr/bin/env python3
"""Strict offline validator for the versioned NanoKernel/DR seam catalogue.

An exact artifact/world/PC/opcode tuple names only a semantic event.  It never
selects an address realm or route; those require an independent runtime witness
in the later integration boundary.
"""

import argparse
import json
from pathlib import Path
import re


HERE = Path(__file__).resolve().parents[1]
DEFAULT_MANIFEST = HERE / "nk-dr-seams" / "v1" / "v02.27.json"
DEFAULT_ORACLE = HERE / "nk-dr-seams" / "v1" / "v02.27-oracle.json"

ID_RE = re.compile(r"[a-z0-9]+(?:[._-][a-z0-9]+)*\Z")
PC_RE = re.compile(r"0x[0-9a-f]{8}\Z")
OPCODE_RE = re.compile(r"[0-9a-f]+\Z")
HASH_RE = {
    "md5": re.compile(r"[0-9a-f]{32}\Z"),
    "sha256": re.compile(r"[0-9a-f]{64}\Z"),
    "fnv1a64": re.compile(r"[0-9a-f]{16}\Z"),
}
BANNED_AUTHORITY_KEYS = {
    "realm", "route", "domain", "backing", "physical", "effective",
    "host_pointer", "hostpointer",
}
RUN_LOCAL_ORACLE_KEYS = {
    "ea", "pa", "gpa", "address", "stack_address", "heap_address",
    "page_array_address", "host_pointer",
}
REQUIRED_REJECT_FAMILIES = {
    "rtd-rtr",
    "context-save-restore",
    "fe01-native-return",
    "fc10-fc11-restore",
    "other-pc-replacement",
}
ROOT_TRANSACTION = "root-0"
# Keep each asserted fact attached to the class of evidence that can support it;
# otherwise deleting a QEMU source could leave portable translation claims intact.
ATTRIBUTE_EVIDENCE_SCOPE = {
    "source_signature_be": "static-hashed",
    "word_be": "qemu-portable",
    "access_semantics": "qemu-portable",
    "translation_identity": "qemu-portable",
    "resolved_offset": "qemu-portable",
    "translation_delta": "qemu-portable",
}
DYNAMIC_EVIDENCE_SCOPES = {"newsheep-captured", "qemu-portable"}


class ManifestError(ValueError):
    pass


def _pairs(pairs):
    obj = {}
    for key, value in pairs:
        if key in obj:
            raise ManifestError(f"duplicate JSON key: {key}")
        obj[key] = value
    return obj


def load_json_strict(path):
    try:
        doc = json.loads(Path(path).read_text(), object_pairs_hook=_pairs)
    except (OSError, json.JSONDecodeError) as exc:
        raise ManifestError(f"cannot read {path}: {exc}") from exc
    if not isinstance(doc, dict):
        raise ManifestError(f"{path}: top level must be an object")
    return doc


def _obj(value, where):
    if not isinstance(value, dict):
        raise ManifestError(f"{where}: expected object")
    return value


def _list(value, where):
    if not isinstance(value, list):
        raise ManifestError(f"{where}: expected list")
    return value


def _string(value, where):
    if not isinstance(value, str) or not value:
        raise ManifestError(f"{where}: expected non-empty string")
    return value


def _integer(value, where, *, positive=False, nonnegative=False):
    if type(value) is not int:
        raise ManifestError(f"{where}: expected integer")
    if positive and value <= 0:
        raise ManifestError(f"{where}: expected positive integer")
    if nonnegative and value < 0:
        raise ManifestError(f"{where}: expected nonnegative integer")
    return value


def _keys(obj, expected, where):
    expected = set(expected)
    actual = set(obj)
    missing = sorted(expected - actual)
    unknown = sorted(actual - expected)
    if missing or unknown:
        raise ManifestError(f"{where}: missing={missing} unknown={unknown}")


def _identifier(value, where):
    value = _string(value, where)
    if not ID_RE.fullmatch(value):
        raise ManifestError(f"{where}: non-canonical id {value!r}")
    return value


def _hash(value, kind, where):
    value = _string(value, where)
    if not HASH_RE[kind].fullmatch(value):
        raise ManifestError(f"{where}: expected full lowercase {kind}")
    return value


def _pc(value, where):
    value = _string(value, where)
    if not PC_RE.fullmatch(value):
        raise ManifestError(f"{where}: expected canonical 32-bit PC")
    return value


def _opcode(value, where):
    value = _string(value, where)
    if (not OPCODE_RE.fullmatch(value) or len(value) % 2 or
            len(value) < 4 or len(value) > 16):
        raise ManifestError(f"{where}: expected 2..8 exact big-endian bytes")
    return value


def _ban_authority_fields(value, where):
    if isinstance(value, dict):
        for key, child in value.items():
            normalized = key.lower().replace("-", "_")
            if normalized in BANNED_AUTHORITY_KEYS:
                raise ManifestError(
                    f"{where}: field {key!r} would make an adapter realm authority")
            _ban_authority_fields(child, f"{where}.{key}")
    elif isinstance(value, list):
        for index, child in enumerate(value):
            _ban_authority_fields(child, f"{where}[{index}]")


def _adapter(value, where):
    value = _obj(value, where)
    _keys(value, {"execution_world", "code_space", "pc", "opcode_be"}, where)
    world = _string(value["execution_world"], f"{where}.execution_world")
    if world not in {"ppc", "m68k"}:
        raise ManifestError(f"{where}.execution_world: unsupported {world!r}")
    expected_space = "dr-relocated" if world == "ppc" else "newsheep-rom-runtime"
    if value["code_space"] != expected_space:
        raise ManifestError(f"{where}.code_space: expected {expected_space!r}")
    pc = _pc(value["pc"], f"{where}.pc")
    opcode = _opcode(value["opcode_be"], f"{where}.opcode_be")
    if world == "ppc" and len(opcode) != 8:
        raise ManifestError(f"{where}.opcode_be: PPC instructions require 4 bytes")
    return world, pc, opcode


def _runtime_identity(value, where):
    value = _obj(value, where)
    _keys(value, {
        "rom_family", "source_container_md5", "decoded_rom_sha256",
        "decoded_header_checksum", "trampoline_size_bytes",
        "trampoline_fnv1a64", "post_plan_mirror_fnv1a64",
    }, where)
    if value["rom_family"] != "v02.27":
        raise ManifestError(f"{where}.rom_family: only v02.27 is admitted")
    _hash(value["source_container_md5"], "md5", f"{where}.source_container_md5")
    _hash(value["decoded_rom_sha256"], "sha256", f"{where}.decoded_rom_sha256")
    _pc(value["decoded_header_checksum"], f"{where}.decoded_header_checksum")
    _integer(value["trampoline_size_bytes"],
             f"{where}.trampoline_size_bytes", positive=True)
    _hash(value["trampoline_fnv1a64"], "fnv1a64", f"{where}.trampoline_fnv1a64")
    _hash(value["post_plan_mirror_fnv1a64"], "fnv1a64",
          f"{where}.post_plan_mirror_fnv1a64")
    return value


def validate_manifest(doc):
    _ban_authority_fields(doc, "manifest")
    _keys(doc, {
        "schema_version", "manifest_kind", "manifest_id", "adapter_version",
        "runtime_admission", "adapter_layout", "evidence_artifact",
        "evidence_sources",
        "events", "families", "explicit_rejects", "default_policy",
        "claim_limits",
    }, "manifest")
    _integer(doc["schema_version"], "manifest.schema_version")
    _integer(doc["adapter_version"], "manifest.adapter_version")
    if doc["schema_version"] != 1 or doc["adapter_version"] != 1:
        raise ManifestError("manifest: schema_version and adapter_version must be 1")
    if doc["manifest_kind"] != "nk-dr-seam-adapters":
        raise ManifestError("manifest.manifest_kind: unexpected kind")
    manifest_id = _identifier(doc["manifest_id"], "manifest.manifest_id")
    _runtime_identity(doc["runtime_admission"], "manifest.runtime_admission")
    layout = _obj(doc["adapter_layout"], "manifest.adapter_layout")
    _keys(layout, {"dr_relocation_delta"}, "manifest.adapter_layout")
    if layout["dr_relocation_delta"] != "0x17d00000":
        raise ManifestError(
            "manifest.adapter_layout.dr_relocation_delta: expected 0x17d00000")

    artifact = _obj(doc["evidence_artifact"], "manifest.evidence_artifact")
    _keys(artifact, {"kind", "md5", "sha256", "authority"},
          "manifest.evidence_artifact")
    _string(artifact["kind"], "manifest.evidence_artifact.kind")
    _hash(artifact["md5"], "md5", "manifest.evidence_artifact.md5")
    _hash(artifact["sha256"], "sha256", "manifest.evidence_artifact.sha256")
    if artifact["authority"] != "disassembly-evidence-only":
        raise ManifestError("manifest.evidence_artifact: must remain evidence-only")

    source_ids, source_scopes = set(), {}
    for index, raw in enumerate(_list(doc["evidence_sources"], "manifest.evidence_sources")):
        where = f"manifest.evidence_sources[{index}]"
        source = _obj(raw, where)
        _keys(source, {"id", "scope", "reference", "sha256", "limit"}, where)
        source_id = _identifier(source["id"], f"{where}.id")
        if source_id in source_ids:
            raise ManifestError(f"{where}.id: duplicate {source_id}")
        source_ids.add(source_id)
        if source["scope"] not in {
                "static-hashed", "newsheep-captured", "qemu-portable",
                "architecture-rfc"}:
            raise ManifestError(f"{where}.scope: unsupported")
        source_scopes[source_id] = source["scope"]
        _string(source["reference"], f"{where}.reference")
        if source["sha256"] is not None:
            _hash(source["sha256"], "sha256", f"{where}.sha256")
        _string(source["limit"], f"{where}.limit")
    if not any(
            source["scope"] == "static-hashed" and
            source["sha256"] == artifact["sha256"]
            for source in doc["evidence_sources"]):
        raise ManifestError(
            "manifest.evidence_artifact: no static source carries its digest")

    event_ids, adapter_tuples = set(), set()
    for index, raw in enumerate(_list(doc["events"], "manifest.events")):
        where = f"manifest.events[{index}]"
        event = _obj(raw, where)
        _keys(event, {
            "id", "adapter_key", "semantic_role", "mnemonic", "evidence",
            "evidence_refs",
        }, where)
        event_id = _identifier(event["id"], f"{where}.id")
        if event_id in event_ids:
            raise ManifestError(f"{where}.id: duplicate {event_id}")
        event_ids.add(event_id)
        adapter = _adapter(event["adapter_key"], f"{where}.adapter_key")
        if adapter in adapter_tuples:
            raise ManifestError(f"{where}.adapter_key: duplicate exact tuple")
        adapter_tuples.add(adapter)
        _identifier(event["semantic_role"], f"{where}.semantic_role")
        _string(event["mnemonic"], f"{where}.mnemonic")
        evidence = _obj(event["evidence"], f"{where}.evidence")
        _keys(evidence, {"static", "live_join", "portable_oracle"},
              f"{where}.evidence")
        if evidence["static"] != "verified" or evidence["live_join"] != "verified":
            raise ManifestError(f"{where}.evidence: admitted events need static/live proof")
        if evidence["portable_oracle"] not in {"verified", "unavailable"}:
            raise ManifestError(f"{where}.evidence.portable_oracle: invalid")
        refs = _list(event["evidence_refs"], f"{where}.evidence_refs")
        if not refs:
            raise ManifestError(f"{where}.evidence_refs: empty")
        if any(ref not in source_ids for ref in refs):
            raise ManifestError(f"{where}.evidence_refs: unknown evidence source")
        ref_scopes = {source_scopes[ref] for ref in refs}
        if "static-hashed" not in ref_scopes:
            raise ManifestError(
                f"{where}.evidence: static verification requires a hashed source")
        if "newsheep-captured" not in ref_scopes:
            raise ManifestError(
                f"{where}.evidence: live verification requires a NewSheep source")
        has_qemu = "qemu-portable" in ref_scopes
        if evidence["portable_oracle"] == "verified" and not has_qemu:
            raise ManifestError(
                f"{where}.evidence: portable verification requires a QEMU source")
    if not event_ids:
        raise ManifestError("manifest.events: empty")

    family_ids, family_events = set(), set()
    for index, raw in enumerate(_list(doc["families"], "manifest.families")):
        where = f"manifest.families[{index}]"
        family = _obj(raw, where)
        _keys(family, {
            "id", "status", "event_ids", "context_requirements", "claim_limit",
        }, where)
        family_id = _identifier(family["id"], f"{where}.id")
        if family_id in family_ids:
            raise ManifestError(f"{where}.id: duplicate {family_id}")
        family_ids.add(family_id)
        if family["status"] != "conditional-admit":
            raise ManifestError(f"{where}.status: must remain conditional-admit")
        ids = _list(family["event_ids"], f"{where}.event_ids")
        requirements = _list(family["context_requirements"],
                             f"{where}.context_requirements")
        if not ids or any(event_id not in event_ids for event_id in ids):
            raise ManifestError(f"{where}.event_ids: empty or unknown event")
        if not requirements or not all(isinstance(item, str) and item
                                       for item in requirements):
            raise ManifestError(f"{where}.context_requirements: empty")
        family_events.update(ids)
        _string(family["claim_limit"], f"{where}.claim_limit")
    if family_events != event_ids:
        raise ManifestError(
            f"manifest.families: unowned events {sorted(event_ids - family_events)}")

    reject_ids, reject_tuples, reject_families = set(), set(), set()
    for index, raw in enumerate(_list(doc["explicit_rejects"],
                                     "manifest.explicit_rejects")):
        where = f"manifest.explicit_rejects[{index}]"
        reject = _obj(raw, where)
        _keys(reject, {"id", "family", "known_adapters", "reason", "missing_proof"},
              where)
        reject_id = _identifier(reject["id"], f"{where}.id")
        family = _identifier(reject["family"], f"{where}.family")
        if reject_id in reject_ids:
            raise ManifestError(f"{where}.id: duplicate {reject_id}")
        reject_ids.add(reject_id)
        reject_families.add(family)
        adapters = _list(reject["known_adapters"], f"{where}.known_adapters")
        if not adapters:
            raise ManifestError(f"{where}.known_adapters: empty")
        for adapter_index, raw_adapter in enumerate(adapters):
            adapter_where = f"{where}.known_adapters[{adapter_index}]"
            entry = _obj(raw_adapter, adapter_where)
            _keys(entry, {"adapter_key", "mnemonic"}, adapter_where)
            adapter = _adapter(entry["adapter_key"], f"{adapter_where}.adapter_key")
            if adapter in adapter_tuples or adapter in reject_tuples:
                raise ManifestError(f"{adapter_where}: duplicate adapter tuple")
            reject_tuples.add(adapter)
            _string(entry["mnemonic"], f"{adapter_where}.mnemonic")
        _string(reject["reason"], f"{where}.reason")
        _string(reject["missing_proof"], f"{where}.missing_proof")
    missing_rejects = REQUIRED_REJECT_FAMILIES - reject_families
    if missing_rejects:
        raise ManifestError(
            f"manifest.explicit_rejects: missing {sorted(missing_rejects)}")

    policy = _obj(doc["default_policy"], "manifest.default_policy")
    _keys(policy, {"unmatched_adapter", "context_mismatch", "result"},
          "manifest.default_policy")
    if policy != {
            "unmatched_adapter": "reject",
            "context_mismatch": "reject",
            "result": "semantic-event-only"}:
        raise ManifestError("manifest.default_policy: must remain closed")
    limits = _list(doc["claim_limits"], "manifest.claim_limits")
    if not limits or not all(isinstance(item, str) and item for item in limits):
        raise ManifestError("manifest.claim_limits: empty")
    return {
        "manifest_id": manifest_id,
        "event_ids": event_ids,
        "evidence_scopes": source_scopes,
        "event_evidence_refs": {
            event["id"]: set(event["evidence_refs"]) for event in doc["events"]
        },
        "portable_event_ids": {
            event["id"] for event in doc["events"]
            if event["evidence"]["portable_oracle"] == "verified"
        },
        "adapter_count": len(adapter_tuples),
        "family_count": len(family_ids),
        "reject_family_count": len(reject_families),
    }


def _fixture_attributes(value, where):
    value = _obj(value, where)
    allowed = {
        "object_ref", "continuation_ref", "stored_ref", "word_offset",
        "word_be", "access_semantics", "translation_identity",
        "parent_transaction", "source_signature_be", "operand_offset",
        "resolved_offset", "translation_delta",
    }
    unknown = set(value) - allowed
    if unknown:
        raise ManifestError(f"{where}: unknown or run-local fields {sorted(unknown)}")
    for key in value:
        normalized = key.lower().replace("-", "_")
        if normalized in RUN_LOCAL_ORACLE_KEYS or normalized.endswith("_address"):
            raise ManifestError(f"{where}: run-local field {key!r} is forbidden")
    for key in ("object_ref", "continuation_ref", "stored_ref",
                "parent_transaction"):
        if key in value:
            _identifier(value[key], f"{where}.{key}")
    for key in ("word_offset", "operand_offset", "resolved_offset",
                "translation_delta"):
        if key in value:
            _integer(value[key], f"{where}.{key}")
    if "word_be" in value:
        word = _string(value["word_be"], f"{where}.word_be")
        if len(word) != 4 or not OPCODE_RE.fullmatch(word):
            raise ManifestError(f"{where}.word_be: expected one big-endian word")
    if "source_signature_be" in value:
        signature = _string(
            value["source_signature_be"], f"{where}.source_signature_be")
        if len(signature) < 4 or len(signature) % 2 or not OPCODE_RE.fullmatch(signature):
            raise ManifestError(
                f"{where}.source_signature_be: expected exact byte string")
    if ("access_semantics" in value and
            value["access_semantics"] != "translated-effective"):
        raise ManifestError(
            f"{where}.access_semantics: unsupported portable semantic")
    if ("translation_identity" in value and
            not isinstance(value["translation_identity"], bool)):
        raise ManifestError(f"{where}.translation_identity: expected boolean")
    return value


def _relationship_aliases(relation, where):
    kind = relation.get("kind")
    if kind in {"ordered", "same_transaction"}:
        _keys(relation, {"kind", "events"}, where)
        events = _list(relation["events"], f"{where}.events")
        if len(events) < 2 or len(set(events)) != len(events):
            raise ManifestError(
                f"{where}.events: need at least two distinct events")
        return events
    if kind == "attribute_equal":
        _keys(relation, {"kind", "left", "right"}, where)
        aliases = []
        for side in ("left", "right"):
            endpoint = _obj(relation[side], f"{where}.{side}")
            _keys(endpoint, {"event", "attribute"}, f"{where}.{side}")
            aliases.append(_string(endpoint["event"], f"{where}.{side}.event"))
            _string(endpoint["attribute"], f"{where}.{side}.attribute")
        if len(set(aliases)) != 2:
            raise ManifestError(f"{where}: self-equality is not a relationship")
        return aliases
    if kind == "attribute_equals":
        _keys(relation, {"kind", "event", "attribute", "value"}, where)
        _string(relation["attribute"], f"{where}.attribute")
        if isinstance(relation["value"], (dict, list)):
            raise ManifestError(f"{where}.value: expected scalar")
        return [_string(relation["event"], f"{where}.event")]
    if kind == "integer_delta":
        _keys(relation, {"kind", "base", "next", "attribute", "delta"}, where)
        _string(relation["attribute"], f"{where}.attribute")
        _integer(relation["delta"], f"{where}.delta")
        aliases = [
            _string(relation["base"], f"{where}.base"),
            _string(relation["next"], f"{where}.next"),
        ]
        if len(set(aliases)) != 2:
            raise ManifestError(f"{where}: delta requires distinct events")
        return aliases
    raise ManifestError(f"{where}.kind: unsupported relationship {kind!r}")


def validate_oracle_fixture(doc, manifest):
    summary = validate_manifest(manifest)
    _keys(doc, {
        "schema_version", "manifest_kind", "fixture_id", "manifest_id",
        "scenarios", "claim_limits",
    }, "oracle")
    _integer(doc["schema_version"], "oracle.schema_version")
    if doc["schema_version"] != 1 or doc["manifest_kind"] != "nk-dr-oracle-fixture":
        raise ManifestError("oracle: unsupported schema or kind")
    _identifier(doc["fixture_id"], "oracle.fixture_id")
    if doc["manifest_id"] != summary["manifest_id"]:
        raise ManifestError("oracle.manifest_id: mismatch")
    limits = _list(doc["claim_limits"], "oracle.claim_limits")
    if not limits or not all(isinstance(item, str) and item for item in limits):
        raise ManifestError("oracle.claim_limits: empty")

    scenario_ids, fixture_events, related_events = set(), set(), set()
    evaluated = 0
    scenarios = _list(doc["scenarios"], "oracle.scenarios")
    if not scenarios:
        raise ManifestError("oracle.scenarios: empty")
    for scenario_index, raw in enumerate(scenarios):
        where = f"oracle.scenarios[{scenario_index}]"
        scenario = _obj(raw, where)
        _keys(scenario, {
            "id", "evidence_refs", "external_parent_transactions", "events",
            "relationships", "claim_limit",
        }, where)
        scenario_id = _identifier(scenario["id"], f"{where}.id")
        if scenario_id in scenario_ids:
            raise ManifestError(f"{where}.id: duplicate {scenario_id}")
        scenario_ids.add(scenario_id)
        evidence_refs = _list(
            scenario["evidence_refs"], f"{where}.evidence_refs")
        if not evidence_refs:
            raise ManifestError(f"{where}.evidence_refs: empty")
        for evidence_ref in evidence_refs:
            _identifier(evidence_ref, f"{where}.evidence_refs")
            if evidence_ref not in summary["evidence_scopes"]:
                raise ManifestError(
                    f"{where}.evidence_refs: unknown {evidence_ref}")
        external_parents = _list(
            scenario["external_parent_transactions"],
            f"{where}.external_parent_transactions")
        for parent in external_parents:
            _identifier(parent, f"{where}.external_parent_transactions")
        if len(set(external_parents)) != len(external_parents):
            raise ManifestError(
                f"{where}.external_parent_transactions: duplicates")
        _string(scenario["claim_limit"], f"{where}.claim_limit")

        aliases = {}
        for event_index, raw_event in enumerate(_list(scenario["events"],
                                                       f"{where}.events")):
            event_where = f"{where}.events[{event_index}]"
            event = _obj(raw_event, event_where)
            _keys(event, {
                "alias", "event_id", "transaction", "ordinal", "attributes",
            }, event_where)
            alias = _identifier(event["alias"], f"{event_where}.alias")
            event_id = _identifier(event["event_id"], f"{event_where}.event_id")
            if alias in aliases:
                raise ManifestError(f"{event_where}.alias: duplicate {alias}")
            if event_id not in summary["event_ids"]:
                raise ManifestError(f"{event_where}.event_id: unknown {event_id}")
            if not (set(evidence_refs) &
                    summary["event_evidence_refs"][event_id]):
                raise ManifestError(
                    f"{event_where}.event_id: scenario evidence does not support event")
            _identifier(event["transaction"], f"{event_where}.transaction")
            _integer(event["ordinal"], f"{event_where}.ordinal",
                     nonnegative=True)
            event["attributes"] = _fixture_attributes(
                event["attributes"], f"{event_where}.attributes")
            shared_refs = (set(evidence_refs) &
                           summary["event_evidence_refs"][event_id])
            shared_scopes = {
                summary["evidence_scopes"][ref] for ref in shared_refs
            }
            for attribute in event["attributes"]:
                required_scope = ATTRIBUTE_EVIDENCE_SCOPE.get(attribute)
                if required_scope and required_scope not in shared_scopes:
                    raise ManifestError(
                        f"{event_where}.attributes.{attribute}: requires "
                        f"shared {required_scope} evidence")
            aliases[alias] = event
            fixture_events.add(event_id)
        transaction_ids = {event["transaction"] for event in aliases.values()}
        transaction_events = {
            transaction: [event for event in aliases.values()
                          if event["transaction"] == transaction]
            for transaction in transaction_ids
        }
        transaction_parents = {}
        for transaction, events in transaction_events.items():
            declared = [
                event["attributes"]["parent_transaction"]
                for event in events
                if "parent_transaction" in event["attributes"]
            ]
            if declared and len(declared) != len(events):
                raise ManifestError(
                    f"{where}.events: transaction {transaction} has an "
                    "incomplete parent declaration")
            if len(set(declared)) > 1:
                raise ManifestError(
                    f"{where}.events: transaction {transaction} has mixed parents")
            if declared:
                parent = declared[0]
                if parent == transaction:
                    raise ManifestError(
                        f"{where}.events: transaction {transaction} is self-parented")
                transaction_parents[transaction] = parent
        for alias, event in aliases.items():
            parent = event["attributes"].get("parent_transaction")
            if (parent is not None and parent != ROOT_TRANSACTION and
                    parent not in transaction_ids and
                    parent not in external_parents):
                raise ManifestError(
                    f"{where}.events: {alias} has unknown parent transaction {parent}")
        for transaction in transaction_parents:
            seen, cursor = set(), transaction
            while cursor in transaction_parents:
                if cursor in seen:
                    raise ManifestError(
                        f"{where}.events: cyclic transaction parent graph")
                seen.add(cursor)
                cursor = transaction_parents[cursor]

        relationships = _list(scenario["relationships"],
                              f"{where}.relationships")
        if not relationships:
            raise ManifestError(f"{where}.relationships: zero evaluated")
        ordered_coverage, transaction_coverage = set(), set()
        attribute_coverage = {alias: set() for alias in aliases}
        for relation_index, raw_relation in enumerate(relationships):
            relation_where = f"{where}.relationships[{relation_index}]"
            relation = _obj(raw_relation, relation_where)
            relation_aliases = _relationship_aliases(relation, relation_where)
            for alias in relation_aliases:
                if alias not in aliases:
                    raise ManifestError(f"{relation_where}: unknown alias {alias!r}")
                related_events.add(aliases[alias]["event_id"])
            kind = relation["kind"]
            # Static bytes can identify an adapter, but they cannot prove that
            # two runtime events shared order, ownership, or a transaction.
            requires_dynamic = (
                kind in {"ordered", "same_transaction", "attribute_equal",
                         "integer_delta"} or
                (kind == "attribute_equals" and
                 relation["attribute"] not in ATTRIBUTE_EVIDENCE_SCOPE)
            )
            if requires_dynamic:
                for alias in relation_aliases:
                    event_id = aliases[alias]["event_id"]
                    supported = (
                        set(evidence_refs) &
                        summary["event_evidence_refs"][event_id]
                    )
                    if not any(
                            summary["evidence_scopes"][ref] in
                            DYNAMIC_EVIDENCE_SCOPES for ref in supported):
                        raise ManifestError(
                            f"{relation_where}: {alias} requires dynamic evidence")
            if kind == "ordered":
                ordered_coverage.update(relation_aliases)
                ordinals = [aliases[alias]["ordinal"]
                            for alias in relation["events"]]
                if any(left >= right for left, right
                       in zip(ordinals, ordinals[1:])):
                    raise ManifestError(
                        f"{relation_where}: consumer-before-producer")
            elif kind == "same_transaction":
                transaction_coverage.update(relation_aliases)
                transactions = {
                    aliases[alias]["transaction"] for alias in relation["events"]}
                if len(transactions) != 1:
                    raise ManifestError(f"{relation_where}: transaction mismatch")
            elif kind == "attribute_equal":
                left, right = relation["left"], relation["right"]
                attribute_coverage[left["event"]].add(left["attribute"])
                attribute_coverage[right["event"]].add(right["attribute"])
                try:
                    left_value = aliases[left["event"]]["attributes"][left["attribute"]]
                    right_value = aliases[right["event"]]["attributes"][right["attribute"]]
                except KeyError as exc:
                    raise ManifestError(
                        f"{relation_where}: missing attribute {exc}") from exc
                if (type(left_value) is not type(right_value) or
                        left_value != right_value):
                    raise ManifestError(f"{relation_where}: attribute mismatch")
            elif kind == "attribute_equals":
                attribute_coverage[relation["event"]].add(
                    relation["attribute"])
                try:
                    actual = aliases[relation["event"]]["attributes"][
                        relation["attribute"]]
                except KeyError as exc:
                    raise ManifestError(
                        f"{relation_where}: missing attribute {exc}") from exc
                if (type(actual) is not type(relation["value"]) or
                        actual != relation["value"]):
                    raise ManifestError(f"{relation_where}: asserted value mismatch")
            elif kind == "integer_delta":
                attribute = relation["attribute"]
                attribute_coverage[relation["base"]].add(attribute)
                attribute_coverage[relation["next"]].add(attribute)
                try:
                    base = aliases[relation["base"]]["attributes"][attribute]
                    next_value = aliases[relation["next"]]["attributes"][attribute]
                except KeyError as exc:
                    raise ManifestError(
                        f"{relation_where}: missing attribute {exc}") from exc
                if (not isinstance(base, int) or not isinstance(next_value, int) or
                        next_value - base != relation["delta"]):
                    raise ManifestError(f"{relation_where}: integer delta mismatch")
            evaluated += 1
        all_aliases = set(aliases)
        if ordered_coverage != all_aliases:
            raise ManifestError(
                f"{where}.relationships: chronology does not cover every event")
        if transaction_coverage != all_aliases:
            raise ManifestError(
                f"{where}.relationships: transaction checks do not cover every event")
        for alias, event in aliases.items():
            uncovered = set(event["attributes"]) - attribute_coverage[alias]
            if uncovered:
                raise ManifestError(
                    f"{where}.relationships: unchecked attributes for {alias}: "
                    f"{sorted(uncovered)}")

    # An explicit unavailable verdict is a closed-world fact, not an
    # invitation to invent a portable event just to satisfy catalogue
    # coverage.  Only events carrying portable proof are mandatory here.
    missing = summary["portable_event_ids"] - fixture_events
    unrelated = summary["portable_event_ids"] - related_events
    if missing:
        raise ManifestError(f"oracle: admitted events absent {sorted(missing)}")
    if unrelated:
        raise ManifestError(
            f"oracle: admitted events not relationship-checked {sorted(unrelated)}")
    if evaluated == 0:
        raise ManifestError("oracle: zero evaluated relationships")
    return {
        "scenarios": len(scenarios),
        "relationships": evaluated,
        "events": len(fixture_events),
    }


def match_adapter(manifest, runtime_identity, execution_world, pc, opcode_be):
    """Resolve an exact adapter to a semantic event ID, never a realm/route."""
    validate_manifest(manifest)
    if runtime_identity != manifest["runtime_admission"]:
        return None
    lookup = (execution_world, pc, opcode_be)
    for event in manifest["events"]:
        key = event["adapter_key"]
        if (key["execution_world"], key["pc"], key["opcode_be"]) == lookup:
            return event["id"]
    return None


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest", type=Path, default=DEFAULT_MANIFEST)
    parser.add_argument("--oracle", type=Path, default=DEFAULT_ORACLE)
    args = parser.parse_args(argv)
    try:
        manifest = load_json_strict(args.manifest)
        summary = validate_manifest(manifest)
        oracle = load_json_strict(args.oracle)
        oracle_summary = validate_oracle_fixture(oracle, manifest)
    except ManifestError as exc:
        print(f"FAIL nk-dr-seam-manifest: {exc}")
        return 3
    print(
        "PASS nk-dr-seam-manifest "
        f"adapters={summary['adapter_count']} "
        f"families={summary['family_count']} "
        f"rejectFamilies={summary['reject_family_count']} "
        f"scenarios={oracle_summary['scenarios']} "
        f"relationships={oracle_summary['relationships']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
