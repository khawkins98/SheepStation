import contextlib, importlib.util, io, json, subprocess, tempfile, unittest
from pathlib import Path
HERE=Path(__file__).resolve().parent
spec=importlib.util.spec_from_file_location("checker", HERE/"check_claim_references.py")
checker=importlib.util.module_from_spec(spec); spec.loader.exec_module(checker)
CID="1300-WALK-FINISHES-WHERE-THE-ORACLE-TURNS-AROUND"
TABLE_CID="1695-GREP-R-DOES-NOT-FOLLOW-SYMLINKS"
TAG="CLAIM"+"-REF:"
class ClaimReferenceTests(unittest.TestCase):
 def fixture(self):
  root=Path(tempfile.mkdtemp(prefix="claim-refs-")); (root/"docs").mkdir(); (root/"tools").mkdir()
  (root/"docs/FALSIFICATION-LEDGER.md").write_text(f"### `{CID}` — ⛔ PARTLY WITHDRAWN 2026-09-13\n")
  (root/"docs/owner.md").write_text(f"<!-- {TAG} {CID} status=PARTLY_WITHDRAWN -->\ncorrected\n")
  cfg={"scope":"tagged_references_only","untagged_prose":"UNMEASURED","ledger":"docs/FALSIFICATION-LEDGER.md","claims":{CID:{"status":"PARTLY_WITHDRAWN","required_references":["docs/owner.md"]}}}
  reg=root/"tools/claim-reference-registry.json"; reg.write_text(json.dumps(cfg))
  subprocess.run(["git","init","-q",str(root)],check=True, timeout=60); subprocess.run(["git","-C",str(root),"add","."],check=True, timeout=60)
  return root,reg
 def invoke(self,root,reg):
  out=io.StringIO(); err=io.StringIO()
  with contextlib.redirect_stdout(out),contextlib.redirect_stderr(err): rc=checker.main(root,reg)
  return rc,out.getvalue(),err.getvalue()
 def test_corrected_tagged_reference_and_scope_receipt(self):
  r,c=self.fixture(); rc,out,_=self.invoke(r,c); self.assertEqual(rc,0); self.assertIn("tagged_references=1",out); self.assertIn("untagged_prose=UNMEASURED",out)
 def test_missing_or_all_references_absent_fails(self):
  r,c=self.fixture(); (r/"docs/owner.md").write_text("correction without marker\n"); self.assertNotEqual(self.invoke(r,c)[0],0)
 def test_stale_status_fails(self):
  r,c=self.fixture(); p=r/"docs/owner.md"; p.write_text(p.read_text().replace("PARTLY_WITHDRAWN","SUPPORTED")); self.assertNotEqual(self.invoke(r,c)[0],0)
 def test_unknown_duplicate_and_malformed_ids_fail(self):
  for text in (f"<!-- {TAG} UNKNOWN-ID status=PARTLY_WITHDRAWN -->\n", f"<!-- {TAG} {CID} status=PARTLY_WITHDRAWN -->\n"*2, f"<!-- {TAG} bad/id status=PARTLY_WITHDRAWN -->\n"):
   r,c=self.fixture(); (r/"docs/owner.md").write_text(text); self.assertNotEqual(self.invoke(r,c)[0],0)
 def test_duplicate_ledger_id_fails(self):
  r,c=self.fixture(); p=r/"docs/FALSIFICATION-LEDGER.md"; p.write_text(p.read_text()*2); self.assertNotEqual(self.invoke(r,c)[0],0)
 def test_registry_cannot_expand_its_claimed_scope(self):
  r,c=self.fixture(); cfg=json.loads(c.read_text()); cfg["untagged_prose"]="MEASURED"; c.write_text(json.dumps(cfg)); self.assertNotEqual(self.invoke(r,c)[0],0)
 def test_unreadable_or_missing_required_file_fails(self):
  r,c=self.fixture(); (r/"docs/owner.md").unlink(); self.assertNotEqual(self.invoke(r,c)[0],0)
 def test_untagged_stale_prose_does_not_change_bounded_receipt(self):
  r,c=self.fixture(); before=self.invoke(r,c); (r/"docs/untagged.md").write_text("both engines reach the same decision point\n"); subprocess.run(["git","-C",str(r),"add","."],check=True, timeout=60); after=self.invoke(r,c); self.assertEqual(before[:2],after[:2]); self.assertIn("untagged_prose=UNMEASURED",after[1])
 def test_table_row_withdrawal_is_canonical_and_required_markers_restore(self):
  r,c=self.fixture(); ledger=r/"docs/FALSIFICATION-LEDGER.md"
  ledger.write_text(f"<!-- {TAG} {TABLE_CID} status=WITHDRAWN -->\n| `{TABLE_CID}` | retained history | **WITHDRAWN (the count); the method limit is CONFIRMED** | source |\n")
  owner=r/"docs/owner.md"; owner.write_text(f"<!-- {TAG} {TABLE_CID} status=WITHDRAWN -->\ncorrected\n")
  cfg=json.loads(c.read_text()); cfg["claims"]={TABLE_CID:{"status":"WITHDRAWN","required_references":["docs/FALSIFICATION-LEDGER.md","docs/owner.md"]}}; c.write_text(json.dumps(cfg))
  subprocess.run(["git","-C",str(r),"add","."],check=True, timeout=60)
  self.assertEqual(self.invoke(r,c)[0],0)
  owner.write_text(owner.read_text().replace("status=WITHDRAWN", "status=SUPPORTED")); self.assertNotEqual(self.invoke(r,c)[0],0)
  owner.write_text(owner.read_text().replace("status=SUPPORTED", "status=WITHDRAWN")); self.assertEqual(self.invoke(r,c)[0],0)
  owner.write_text("corrected without marker\n"); self.assertNotEqual(self.invoke(r,c)[0],0)
  owner.write_text(f"<!-- {TAG} {TABLE_CID} status=WITHDRAWN -->\ncorrected\n"); self.assertEqual(self.invoke(r,c)[0],0)
 def test_registered_table_row_requires_the_exact_canonical_status(self):
  r,c=self.fixture(); ledger=r/"docs/FALSIFICATION-LEDGER.md"
  ledger.write_text(f"<!-- {TAG} {TABLE_CID} status=WITHDRAWN -->\n| `{TABLE_CID}` | retained history | **WITHDRAWN (the counts); the method limit is CONFIRMED** | source |\n")
  (r/"docs/owner.md").write_text(f"<!-- {TAG} {TABLE_CID} status=WITHDRAWN -->\ncorrected\n")
  cfg=json.loads(c.read_text()); cfg["claims"]={TABLE_CID:{"status":"WITHDRAWN","required_references":["docs/FALSIFICATION-LEDGER.md","docs/owner.md"]}}; c.write_text(json.dumps(cfg))
  subprocess.run(["git","-C",str(r),"add","."],check=True, timeout=60)
  rc,_,err=self.invoke(r,c); self.assertNotEqual(rc,0); self.assertIn("malformed canonical table-row authority",err)
 def index_fixture(self, heading, verdict, pointer="Structured record below."):
  r,c=self.fixture(); ledger=r/"docs/FALSIFICATION-LEDGER.md"
  ledger.write_text(f"| `{CID}` | retained history | {verdict} | {pointer} |\n\n### `{CID}` — {heading}\n")
  subprocess.run(["git","-C",str(r),"add","."],check=True, timeout=60)
  return r,c
 def test_index_row_that_agrees_with_its_heading_is_a_summary(self):
  r,c=self.index_fixture("⛔ PARTLY WITHDRAWN 2026-09-13", "CLOSED / PARTLY WITHDRAWN")
  rc,out,_=self.invoke(r,c); self.assertEqual(rc,0); self.assertIn("tagged_references=1",out)
 def test_index_row_that_disagrees_with_its_heading_fails(self):
  for verdict in ("SUPPORTED", "CLOSED / WITHDRAWN", "CLOSED"):
   r,c=self.index_fixture("⛔ PARTLY WITHDRAWN 2026-09-13", verdict)
   rc,_,err=self.invoke(r,c); self.assertNotEqual(rc,0,verdict); self.assertIn("malformed canonical table-row authority",err)
 def test_index_row_without_the_pointer_cell_is_not_a_summary(self):
  r,c=self.index_fixture("⛔ PARTLY WITHDRAWN 2026-09-13", "PARTLY WITHDRAWN", pointer="see HANDOFF")
  rc,_,err=self.invoke(r,c); self.assertNotEqual(rc,0); self.assertIn("malformed canonical table-row authority",err)
 def test_index_row_cannot_stand_in_for_a_missing_heading(self):
  r,c=self.fixture(); (r/"docs/FALSIFICATION-LEDGER.md").write_text(f"| `{CID}` | retained history | PARTLY WITHDRAWN | Structured record below. |\n")
  rc,_,err=self.invoke(r,c); self.assertNotEqual(rc,0); self.assertIn("malformed canonical table-row authority",err)
 def ratchet_fixture(self, status="⛔ WITHDRAWN 2026-09-29"):
  # #1572 ratchet: the fixture's registered claim plus one NEW ledger withdrawal nobody registered.
  r,c=self.fixture(); ledger=r/"docs/FALSIFICATION-LEDGER.md"
  ledger.write_text(ledger.read_text()+f"\n### `NEW-UNREGISTERED-CLAIM` — {status}\n")
  subprocess.run(["git","-C",str(r),"add","."],check=True, timeout=60); return r,c
 def test_ratchet_fails_on_unregistered_withdrawal(self):
  r,c=self.ratchet_fixture(); rc,_,err=self.invoke(r,c); self.assertNotEqual(rc,0); self.assertIn("NEW-UNREGISTERED-CLAIM",err); self.assertIn("#1572 ratchet",err)
 def test_ratchet_fails_on_unregistered_partial_withdrawal(self):
  r,c=self.ratchet_fixture("⛔ PARTLY WITHDRAWN 2026-09-29"); self.assertNotEqual(self.invoke(r,c)[0],0)
 def test_ratchet_accepts_a_reasoned_exemption(self):
  r,c=self.ratchet_fixture(); cfg=json.loads(c.read_text()); cfg["exempt_withdrawn"]={"NEW-UNREGISTERED-CLAIM":"never restated outside the ledger"}; c.write_text(json.dumps(cfg))
  self.assertEqual(self.invoke(r,c)[0],0)
 def test_ratchet_rejects_blank_unknown_or_double_exemptions(self):
  for ex in ({"NEW-UNREGISTERED-CLAIM":"  "}, {"NOT-IN-LEDGER":"reason"}, {CID:"reason"}):
   r,c=self.ratchet_fixture(); cfg=json.loads(c.read_text()); cfg["exempt_withdrawn"]={"NEW-UNREGISTERED-CLAIM":"ok", **ex} if "NEW-UNREGISTERED-CLAIM" not in ex else ex; c.write_text(json.dumps(cfg))
   self.assertNotEqual(self.invoke(r,c)[0],0,ex)
 def test_ratchet_ignores_refuted_headings(self):
  r,c=self.ratchet_fixture("⛔ REFUTED 2026-09-29"); self.assertEqual(self.invoke(r,c)[0],0)
if __name__=="__main__": unittest.main()
