#ifndef NS_LODR_VALUE_JOURNAL_H
#define NS_LODR_VALUE_JOURNAL_H
#include "vm_shadow_map.h"
#include <string.h>

/* CheckLoad reports a patch VIEW, never a Resource Manager return, logical
 * extent or lifetime. Epoch below identifies this observation only. Keep the
 * original successful return/copy and pointer identities: reading backing
 * again could substitute a later value for the value the guest consumed. */
struct NsLodrValueContext {
 uintptr_t cpu;
 uint64_t sequence;
 uint32_t depth, pc, opcode, ea, msr, width, ra, rb, rd;
 // rb is the raw opcode bit-field index, and old_rb its GPR snapshot.
 // D-form uses an immediate instead: neither field claims operand_D's value.
 uint32_t old_ra, old_rb, old_rd, raw[6]; // r3/r4/r16/r24/r27/r29
 bool signed_half, update, reversed;
};
struct NsLodrValueRow {
 NsLodrValueContext context;
 uint64_t value;
 uint32_t ea, width, relative, kind, rd_after, ra_after;
 bool copied, rd_committed, committed;
 uint8_t bytes[8];
 uintptr_t pointers[8];
 NsVmArenaShadowByteRoute routes[8];
};
struct NsLodrValueEvent { const char *name; NsLodrValueContext context; };
struct NsLodrValueJournal {
 enum { Buffers=32, Contexts=16, Controls=4, ViewCap=4096 };
 bool enabled, candidate, frozen, context_live, triggered;
 uint32_t base, extent, handle, boundary, generation, view_epoch;
 uintptr_t payload, owner_cpu, sequence_cpu;
 uint32_t owner_depth, used, controls_used, tails, bodies, events_used;
 uint64_t sequence, pending_sequence;
 int pending;
 const char *reason;
 NsVmShadowActiveGeometry geometry;
 NsLodrValueContext current;
 NsLodrValueRow rows[Buffers], controls[Controls];
 NsLodrValueEvent events[Contexts];
 NsLodrValueJournal() : enabled(false), candidate(false), frozen(false),
 context_live(false), triggered(false), base(0), extent(0), handle(0), boundary(0),
 generation(0), view_epoch(0), payload(0), owner_cpu(0), sequence_cpu(0), owner_depth(0), used(0),
 controls_used(0), tails(0), bodies(0), events_used(0), sequence(0),
 pending_sequence(0), pending(-1), reason("none"), geometry{}, current{}, rows{}, controls{}, events{} {}
 void event(const char *s) {
  if (events_used < Contexts) events[events_used++]={s,context_live ? current : NsLodrValueContext{}};
  else { frozen=true; reason="context-cap"; }
 }
 void refuse(const char *s) { if (!frozen) { frozen=true; reason=s; event(s); } }
 void view(uint32_t type, int id, uint32_t h, uint32_t p, uint32_t size,
           const void *host, uint32_t source, bool checked) {
  if (!enabled || type!=0x6c6f6472u || id!=-16385 || frozen) return;
  if (candidate) { refuse("second-candidate-boundary-or-changed-view"); return; }
  if (!checked || (source!=1 && source!=2) || !h || !p || !host || !size || size>ViewCap ||
      uint64_t(p)+size>UINT64_C(0x100000000)) { refuse("candidate-view-unavailable"); return; }
  candidate=true; base=p; extent=size; handle=h; payload=(uintptr_t)host;
  boundary=source; view_epoch=1; event("first-checkload-view");
 }
 bool publication(uint32_t active, uint32_t gen, const NsVmShadowActiveGeometry &g) {
  if (!candidate || frozen) return false;
  if (generation && (!active || !gen)) { refuse("publication-inactive"); return false; }
  if (!active || !gen) return false;
  if (g.mode!=NS_VM_SHADOW_ACTIVE_SUBPAGE || !g.tail_host_base ||
      uint64_t(g.ea)+g.size>=g.union_end) { refuse("unsupported-publication-geometry"); return false; }
  if (!generation) { generation=gen; geometry=g; }
  if (generation!=gen || geometry.ea!=g.ea || geometry.pa!=g.pa ||
      geometry.size!=g.size || geometry.union_end!=g.union_end ||
      geometry.mode!=g.mode || geometry.tail_host_base!=g.tail_host_base) {
   refuse("publication-or-geometry-changed"); return false;
  }
  return true;
 }
 uint64_t begin(NsLodrValueContext c) {
  if (!enabled || frozen || !candidate) return 0;
  if (context_live) { refuse("recursive-context-replacement"); return 0; }
  if (sequence_cpu && sequence_cpu!=c.cpu) { refuse("access-sequence-cpu-changed"); return 0; }
  if (!c.cpu) { refuse("missing-cpu-identity"); return 0; }
  sequence_cpu=c.cpu; c.sequence=++sequence; current=c; context_live=true; pending=-1;
  return c.sequence;
 }
 static bool overlaps(uint32_t ea, uint32_t width, uint64_t lo, uint64_t hi) {
  return uint64_t(ea)<hi && uint64_t(ea)+width>lo;
 }
 void returned(uint32_t active, uint32_t gen, const NsVmShadowActiveGeometry &g,
               uint32_t pc, uint32_t msr, uint32_t ea, uint32_t width,
               bool reversed, uint64_t value, const uint8_t *copied,
               uint8_t *const *pointers, const NsVmArenaShadowByteRoute *route) {
  if (!enabled || !publication(active,gen,g)) return;
  if (!width || width>8 || uint64_t(ea)+width>UINT64_C(0x100000000)) { refuse("invalid-access"); return; }
  const bool in_view=ea>=base && uint64_t(ea)+width<=uint64_t(base)+extent;
  const bool call=in_view && overlaps(ea,width,uint64_t(base)+0x7a8,uint64_t(base)+0x7b4);
  const bool sibling=in_view && (overlaps(ea,width,uint64_t(base)+0x6ba,uint64_t(base)+0x6c0) ||
                                overlaps(ea,width,uint64_t(base)+0x83a,uint64_t(base)+0x84a));
  const bool tail=copied && overlaps(ea,width,uint64_t(g.ea)+g.size,g.union_end);
  const bool body=copied && ea>=g.ea && uint64_t(ea)+width<=uint64_t(g.ea)+g.size;
  if (!call && !sibling && !(triggered && (tail || body))) return;
  if (!context_live || current.pc!=pc || current.msr!=msr || current.ea!=ea ||
      current.width!=width || current.reversed!=reversed || pending!=-1) {
   refuse("missing-or-mismatched-context-or-split-lane"); return;
  }
  if (reversed) { refuse("reverse-endian-contract-uncovered"); return; }
  if (triggered && (owner_cpu!=current.cpu || owner_depth!=current.depth)) {
   refuse("cpu-or-depth-changed"); return;
  }
  if ((tail || body) && (!current.signed_half || width!=2)) return;
  if (tail && tails==3) return;
  if (body && bodies==2) return;
  if (!pointers) { refuse("missing-selected-pointer"); return; }
  for (uint32_t i=0;i<width;++i) if (!pointers[i]) { refuse("missing-selected-pointer"); return; }
  bool control=sibling || body;
  if ((control && controls_used==Controls) || (!control && used==Buffers)) { refuse("buffer-cap"); return; }
  if ((call || sibling) && !triggered) {
   triggered=true; owner_cpu=current.cpu; owner_depth=current.depth; event("first-filtered-candidate-return");
  }
  // The first selected call OR sibling starts this observation window.
  // Discarding an earlier sibling would silently redefine first-tail order.
  NsLodrValueRow row={}; row.context=current; row.value=value; row.ea=ea; row.width=width;
  row.relative=in_view ? ea-base : 0xffffffffu; row.copied=copied!=0;
  row.kind=call ? 1 : sibling ? 2 : tail ? 3 : 4;
  for(uint32_t i=0;i<width;++i) {
   row.bytes[i]=copied ? copied[i] : uint8_t(value >> ((width-1-i)*8));
   row.pointers[i]=(uintptr_t)pointers[i]; if(route) row.routes[i]=route[i];
  }
  if(control) { pending=Buffers+controls_used; controls[controls_used++]=row; }
  else { pending=used; rows[used++]=row; }
  pending_sequence=current.sequence;
  if(tail) { ++tails; event("first-current-tail-halfword-return"); }
  if(body) ++bodies;
 }
 NsLodrValueRow *pending_row(uint64_t seq) {
  if (!seq || seq!=pending_sequence || pending<0) return 0;
  return pending<Buffers ? &rows[pending] : &controls[pending-Buffers];
 }
 void rd_commit(uint64_t seq, uint32_t rd) {
  NsLodrValueRow *r=pending_row(seq); if(r) { r->rd_after=rd; r->rd_committed=true; }
 }
 void finish(uint64_t seq, uint32_t ra) {
  if (!seq || !context_live || current.sequence!=seq) return;
  NsLodrValueRow *r=pending_row(seq);
  if(r && r->rd_committed) { r->ra_after=ra; r->committed=true; }
  context_live=false; pending=-1;
 }
 void abandon(uint64_t seq) {
  if(seq && context_live && current.sequence==seq) {
   if(pending>=0) refuse("read-without-instruction-commit");
   context_live=false; pending=-1;
  }
 }
};
// Existing resolved boundary supplies all inputs; this hook never resolves again.
extern void ns_lodr_candidate_view(uint32_t, int, uint32_t, uint32_t, uint32_t,
                                   const void *, uint32_t, bool);
#endif
