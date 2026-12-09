// Asset-dependent regression for the real production acceptance chain. Every
// named container must have an exact existing identity, a complete plan, the
// independent postimage manifest match, and a committed private transaction.
// Synthetic planner fixtures cannot catch a stale real-ROM postimage pin.
#include "rom_decode.hpp"
#include "rom_compat_plan.hpp"
#include "newworld_nk_layout.h"
#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>

static bool check(const std::vector<uint8_t> &rom, const std::vector<uint8_t> &container,
                  const TrampRomIdentity *identity, const RomCompatProfile &profile,
                  const char *arm)
{
 const RomCompatibilityPlan plan = rom_compat_build_stage2_slice6(
  rom.data(), rom.size(), container.data(), container.size(), profile);
 const bool manifest = rom_compat_cutover_mirror_manifest_matches(plan, identity);
 const RomCompatPrivateImageResult applied = rom_compat_apply_private_image(
  plan, rom.data(), rom.size(), container.data(), container.size(), profile);
 std::printf("%s %s mirror=%016llx sites=%zu/%zu writes=%zu manifest=%s private=%s\n",
  identity->family, arm, (unsigned long long)plan.expected_high_memory_mirror_fnv1a64(),
  plan.sites().size(), plan.required_site_count(), applied.applied_write_count(), manifest?"MATCH":"REFUSED",
  applied.committed()?"COMMITTED":"REFUSED");
 if(!plan.complete() || !manifest || !applied.committed()) return false;
 // A stale manifest and a corrupted full mirror must still fail closed.
 TrampRomIdentity stale=*identity;
 if(profile.experimental_128m_pmdt) stale.experimental_128m_pmdt_mirror_fnv1a64 ^= 1;
 else stale.post_plan_mirror_fnv1a64 ^= 1;
 if(!profile.coherent_guest_pagemap &&
    rom_compat_cutover_mirror_manifest_matches(plan,&stale)) return false;
 const RomCompatibilityPlan bad_hash = rom_compat_test_forge_plan_with_expected_mirror_hash(
  plan, plan.expected_high_memory_mirror_fnv1a64() ^ 1);
 if(rom_compat_cutover_mirror_manifest_matches(bad_hash,identity)) return false;
 if(rom_compat_apply_private_image(bad_hash,rom.data(),rom.size(),
      container.data(),container.size(),profile).committed()) return false;
 std::vector<uint8_t> corrupt=rom;corrupt[0x3fffff] ^= 1;
 if(tramp_rom_identity_lookup_exact(corrupt.data(),corrupt.size(),
      container.data(),container.size()) != NULL) return false;
 std::vector<uint8_t> wrong_container=container;wrong_container.back() ^= 1;
 if(tramp_rom_identity_lookup_exact(rom.data(),rom.size(),
      wrong_container.data(),wrong_container.size()) != NULL) return false;
 if(rom_compat_apply_private_image(plan,corrupt.data(),corrupt.size(),
      container.data(),container.size(),profile).committed()) return false;
 return true;
}
int main(int argc,char **argv)
{
 if(argc<2){std::fprintf(stderr,"usage: %s <owned-rom-container> [...]\n",argv[0]);return 2;}
 bool ok=true;
 for(int i=1;i<argc;++i){
  std::ifstream input(argv[i],std::ios::binary);
  std::vector<uint8_t> container((std::istreambuf_iterator<char>(input)),std::istreambuf_iterator<char>());
  std::vector<uint8_t> rom(ROM_DECODE_SIZE);
  if(container.empty() || !decode_rom_image(container.data(),container.size(),rom.data(),rom.size(),NULL)){
   std::fprintf(stderr,"cannot decode owned container: %s\n",argv[i]);ok=false;continue;
  }
  const TrampRomIdentity *identity=tramp_rom_identity_lookup_exact(rom.data(),rom.size(),container.data(),container.size());
  if(!identity){std::fprintf(stderr,"no exact admitted identity: %s\n",argv[i]);ok=false;continue;}
  RomCompatProfile default_profile;
  default_profile.newworld_nk_reserve_bytes=default_profile.ram_size-
   NewWorldV0228QualifiedKernelLayoutFor(default_profile.ram_size).usable_bytes;
  ok=check(rom,container,identity,default_profile,"default-256M")&&ok;
  if(identity->rom_checksum==TRAMP_ROM_CHECKSUM_V0227){
   RomCompatProfile p;p.ram_size=0x08000000;p.experimental_128m_pmdt=true;
   ok=check(rom,container,identity,p,"experimental-128M")&&ok;
  }
  if(identity->rom_checksum==TRAMP_ROM_CHECKSUM_V0228 ||
     identity->rom_checksum==TRAMP_ROM_CHECKSUM_V0228_1021){
   const uint32_t capacities[]={0x04000000,0x08000000,0x20000000};
   for(uint32_t capacity:capacities){
    RomCompatProfile p;p.ram_size=capacity;p.coherent_guest_pagemap=true;
    p.trampoline_loader_gate=true;p.nk_supervisor_gate=true;
    p.newworld_nk_reserve_bytes=capacity-NewWorldV0228QualifiedKernelLayoutFor(capacity).usable_bytes;
    char arm[64];std::snprintf(arm,sizeof arm,"coherent-%uM",capacity>>20);
    ok=check(rom,container,identity,p,arm)&&ok;
   }
  }
 }
 return ok?0:1;
}
