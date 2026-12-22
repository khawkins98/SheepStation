"""Static independent ROM/PB oracles and wiring controls; guest lane UNMEASURED."""
import hashlib
import os
from pathlib import Path
import re
import struct
import unittest
ROOT=Path(__file__).resolve().parents[2]
CPU=ROOT/'src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp'
JIT=ROOT/'src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp'
JIT_CANON=ROOT/'src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit-canonical.cpp'
BODY=ROOT/'src/kpx_cpu/src/cpu/ppc/ppc-loader-read-observer.inc'

class LoaderReadObserverTest(unittest.TestCase):
 def test_production_wiring_and_reuse_exclusion(self):
  s=JIT.read_text()+'\n'+JIT_CANON.read_text();c=CPU.read_text()
  self.assertEqual(s.count('emit_loader_read_instruction(jit, cur_pc,op);'),2)
  helper=s.split('void emit_loader_read_instruction(',1)[1].split('void emit_copy_call_instruction(',1)[0]
  self.assertLess(helper.index('if (!enabled) return;'),helper.index('lazy_flush_cr0(jit);'))
  self.assertLess(helper.index('ra_flush_all(jit);'),helper.index('a64_blr(jit.emit, 16);'))
  self.assertIn('ra_reset(); ra_fp_reset(jit);',helper)
  self.assertEqual(s.count('if (!strcmp(name,"NS_LOADER_READ_OBSERVE"))'),2)
  self.assertIn('"NS_COPY_CALL_OBSERVE", "NS_LOADER_READ_OBSERVE"',s)
  self.assertEqual(c.count('ns_loader_read_instruction(regs_ptr(),ipc,bi->di[k].opcode,1);')
                   + c.count('ns_loader_read_instruction(regs_ptr(),ipc,block_di[k].opcode,1);'),3)
  self.assertEqual(c.count('ns_loader_read_instruction(regs_ptr(),block_pc+uint32(di-'),4)
  self.assertIn('ns_loader_read_instruction(regs_ptr(),pc(),opcode,2);',c)
  bridge=c.split('void powerpc_cpu::jit_interp_one(',1)[1].split('void powerpc_cpu::jit_set_active',1)[0]
  self.assertNotIn('ns_loader_read_instruction',bridge) # native pre-hook already owns this call
  self.assertIn('ns_loader_read_invalidate("execute-scope-exit"',c)

 def test_independent_pb_layout_and_unknown_contract(self):
  header=(ROOT/'src/include/macos_util.h').read_text(encoding='latin-1')
  expected={'ioResult':16,'ioRefNum':24,'ioBuffer':32,'ioReqCount':36,'ioActCount':40,'ioPosMode':44,'ioPosOffset':46,'SIZEOF_IOParam':50}
  for name,value in expected.items():self.assertRegex(header,rf'\b{name}\s*=\s*{value}\b')
  s=BODY.read_text()
  self.assertIn('request_continuity=UNKNOWN',s)
  self.assertIn('lifetime=UNKNOWN',s)
  self.assertNotIn('"READ-COMPLETE"',s)
  self.assertIn('request==58192u?1u:0u',s)

 @unittest.skipUnless(os.environ.get('NS_LOADER_READ_ROM'),'retained decoded v02.28 ROM not supplied')
 def test_independent_rom_bytes_and_prefetch_boundaries(self):
  rom=Path(os.environ['NS_LOADER_READ_ROM']).read_bytes()
  self.assertEqual(hashlib.sha256(rom).hexdigest(),'7d40a03654aadaec731e98ae797b219f613284cb54ac7722b6c03aaa3f9f6fb7')
  body=BODY.read_text()
  for name,offset in [('builder',0x66770),('traps',0x667a2)]:
   text=re.search(r'const uint16_t '+name+r'\[\]=\{([^}]+)\}',body).group(1)
   words=[int(x,16) for x in re.findall(r'0x([0-9a-f]+)',text)]
   self.assertEqual(b''.join(struct.pack('>H',w) for w in words),rom[offset:offset+2*len(words)])
  pairs=re.search(r'const uint32_t engine\[\]\[2\]=\{(.*?)\};',body,re.S).group(1)
  for address,word in re.findall(r'\{0x([0-9a-f]+),0x([0-9a-f]+)\}',pairs):
   off=0x360000+int(address,16)-0x68060000
   self.assertEqual(struct.unpack_from('>I',rom,off)[0],int(word,16))
  # Distinguish original Read/Write and the earliest Read return; b2 is shared.
  self.assertEqual(rom[0x667a6:0x667aa],bytes.fromhex('a0026008'))
  self.assertEqual(rom[0x667b0:0x667b6],bytes.fromhex('a00331c00a60'))
  for opcode,expected in [(0xa002,'807f07204bf9964c'),(0xa003,'807f07204bf99644'),(0x6008,'af7800084bfb7e7c')]:
   off=0x380000+opcode*8
   self.assertEqual(rom[off:off+8],bytes.fromhex(expected))
  # Derive PB offsets from original builder cursor A6-28 and PB=A6-52.
  self.assertEqual(rom[0x66770:0x66788],bytes.fromhex('41eeffe430c65c4820c120c0584830fc000120c241eeffcc'))
  cursor=-28;pb=-52;offsets=[cursor-pb];cursor+=2+6
  offsets.append(cursor-pb);cursor+=4;offsets.append(cursor-pb);cursor+=4+4
  offsets.append(cursor-pb);cursor+=2;offsets.append(cursor-pb)
  self.assertEqual(offsets,[24,32,36,44,46])


# Kept outside the static guards above: compile and call original production
# dispatch statements plus the actual production observer body. Handlers are
# synthetic sentinels, so this certifies callback placement, not PPC semantics.
class LoaderReadDispatchPlacementTest(unittest.TestCase):
 def test_extracted_cached_duff_and_raw_calls(self):
  import subprocess
  import tempfile
  source=CPU.read_text()
  lines=[]
  for line in source.splitlines():
   if 'ns_loader_read_instruction(regs_ptr(),' not in line:continue
   if 'bi->di[k].opcode,1);' in line:
    lines.append(line.strip()+' bi->di[k].execute(this,bi->di[k].opcode);')
   elif 'block_di[k].opcode,1);' in line:
    lines.append(line.strip()+' block_di[k].execute(this,block_di[k].opcode);')
   elif 'block_pc+uint32(di-' in line:
    lines.append(line.strip().removeprefix('case 3: ').removeprefix('case 2: ').removeprefix('case 1: '))
   elif 'pc(),opcode,2);' in line:
    lines.append(line.strip()+' ii->execute(this,opcode);')
  self.assertEqual(len(lines),8)
  original=(ROOT/'src/machine/tests/test_ns_loader_read_observer.cpp').read_text()
  include=str(BODY)
  original=original.replace('"../../kpx_cpu/src/cpu/ppc/ppc-loader-read-observer.inc"','"'+include+'"').replace('int main(','int body_controls_main(',1)
  prefix='''
using uint32=uint32_t;
class PlacementCpu;
static unsigned handler_calls;
static void original_handler(PlacementCpu *,uint32_t) {
 assert(s_loader_read.pending && s_loader_read.issued==1); ++handler_calls;
}
struct PlacementInsn { uint32_t opcode; void (*execute)(PlacementCpu *,uint32_t); };
struct PlacementBlock { uint32_t pc; PlacementInsn *di; };
class PlacementCpu { public:
 powerpc_registers r;
 powerpc_registers *regs_ptr(){return &r;}
 uint32_t pc(){return 0x680d0010u;}
'''
  methods=''
  for index,code in enumerate(lines):
   # The unchanged Duff source indexes the just-advanced instruction pointer.
   match=re.search(r'di-(\d)-(?:bi->di|block_di)',code)
   advance=int(match.group(1)) if match else 1
   methods+=f'''void run{index}() {{
 PlacementInsn storage[4];for(auto &x:storage)x={{0x807f0720u,&original_handler}};
 PlacementInsn *di=storage+{advance},*ii=storage;
 PlacementBlock block={{0x680d0010u,storage}},*bi=&block;
 const uint32_t block_pc=bi->pc;PlacementInsn *const block_di=bi->di;
 uint32_t ipc=0x680d0010u,opcode=0x807f0720u;int k=0;
 {code}
 }}\n'''
  suffix='};\nint main(){unsetenv("NS_LOADER_READ_OBSERVE");unsetenv("NS_JIT_VERIFY");ns_loader_read_init();test_output=tmpfile();assert(test_output);PlacementCpu cpu;\n'
  for i in range(len(lines)):
   suffix+=f'cpu.r=fixture();handler_calls=0;cpu.run{i}();assert(handler_calls==1);conserved();\n'
  suffix+='fclose(test_output);puts("HOST-ONLY eight actual cached/Duff/raw callback placements PASS");}\n'
  with tempfile.TemporaryDirectory(prefix='loader-read-dispatch-') as temp:
   temp=Path(temp);cpp=temp/'placement.cpp';binary=temp/'placement'
   cpp.write_text(original+prefix+methods+suffix)
   subprocess.run(['c++','-std=c++11','-I'+str(ROOT/'src/include'),str(cpp),'-o',str(binary)],check=True,capture_output=True,text=True, timeout=120)
   done=subprocess.run([str(binary)],check=True,capture_output=True,text=True, timeout=30)
   self.assertIn('eight actual cached/Duff/raw',done.stdout)


class LoaderReadProductionAdapterTest(unittest.TestCase):
 def test_actual_namespace_context_and_checked_reads(self):
  import subprocess
  import tempfile
  source=CPU.read_text().split('static bool ns_loader_read_family()',1)[1]
  source='static bool ns_loader_read_family()'+source.split('#include "ppc-loader-read-observer.inc"',1)[0]
  prefix=r'''
#include <stdint.h>
#include <stddef.h>
#include <assert.h>
#include <map>
struct powerpc_registers {};
struct powerpc_cpu { unsigned depth=1;unsigned current_execute_depth(){return depth;} };
struct Tls {powerpc_registers *registers;uintptr_t owner_cookie;uint64_t scope_serial;};
static Tls s_guest_data_mmu_cpu_tls={};
static bool allowed=true,broken=false,mmio=false;
static std::map<uint64_t,uint16_t> memory;
static unsigned reads=0,ireads=0,dreads=0;
static const uint64_t NATMEM_OFFSET=0x400000000000ull;
static uint64_t ns_m18_natmem_emu_base=0x440000000000ull;
static const uint32_t RAMBase=0,RAMSize=0x100000,ROMBase=0x50000000,ROM_SIZE=0x400000;
static bool MachineProfileIsNewWorld(){return allowed;}
static bool PagedMmuEnabled(){return allowed;}
static bool RomCompatIsV0228(){return allowed;}
static bool guest_range_ok(uint32_t ea,uint32_t base,uint32_t size){return uint64_t(ea)>=base&&uint64_t(ea)<uint64_t(base)+size;}
static bool vm_is_mmio(uint32_t){return mmio;}
static bool ns_m18_host_read16(uint64_t h,uint16_t *out){++reads;if(!memory.count(h))return false;*out=memory[h];return true;}
static uint64_t ns_loader_read_host_addr(uint32_t ea){return ns_m18_natmem_emu_base+ea;}
static bool pml_live_translate_arch_data(uint32_t ea,uint32_t *pa){++dreads;*pa=ea+0x2000+(broken&&(ea&1)?2:0);return allowed;}
static bool pml_live_translate_arch_instruction(uint32_t ea,uint32_t *pa){++ireads;*pa=ea+0x1000+(broken&&(ea&1)?2:0);return allowed;}
static uint64_t pml_live_get_mutation_generation(){return 17;}
'''
  main=r'''
int main(){
 powerpc_registers r;powerpc_cpu cpu;uintptr_t owner=0;uint64_t scope=0;unsigned depth=0;
 assert(!ns_loader_read_context(&r,&owner,&scope,&depth));
 s_guest_data_mmu_cpu_tls={&r,reinterpret_cast<uintptr_t>(&cpu),23};
 assert(ns_loader_read_context(&r,&owner,&scope,&depth)&&depth==1&&scope==23);
 cpu.depth=0;assert(!ns_loader_read_context(&r,&owner,&scope,&depth));cpu.depth=1;
 assert(ns_loader_read_family());allowed=false;assert(!ns_loader_read_family());allowed=true;
 uint16_t half=0;uint32_t word=0;
 memory[NATMEM_OFFSET+0x3000]=0x1234;memory[ns_m18_natmem_emu_base+0x1000]=0x1234;
 assert(ns_loader_read_data16(0x1000,&half)&&half==0x1234&&dreads==2&&ireads==0);
 memory[ns_m18_natmem_emu_base+0x1000]=0x5678;
 assert(!ns_loader_read_data16(0x1000,&half));
 memory[NATMEM_OFFSET+0x2000]=0x807f;memory[NATMEM_OFFSET+0x2002]=0x0720;
 assert(ns_loader_read_ifetch32(0x1000,&word)&&word==0x807f0720&&ireads==2);
 broken=true;assert(!ns_loader_read_ifetch32(0x1000,&word));broken=false;
 mmio=true;unsigned before=reads;assert(!ns_loader_read_host16(0x2000,&half)&&reads==before);mmio=false;
 before=reads;assert(!ns_loader_read_host16(0xffffffff,&half)&&reads==before);
 assert(!ns_loader_read_data16(0xffffffff,&half));assert(!ns_loader_read_ifetch32(0xffffffff,&word));
 allowed=false;assert(!ns_loader_read_data16(0x1000,&half));
}
'''
  with tempfile.TemporaryDirectory(prefix='loader-read-adapter-') as temp:
   temp=Path(temp);cpp=temp/'adapter.cpp';binary=temp/'adapter';cpp.write_text(prefix+source+main)
   subprocess.run(['c++','-std=c++11',str(cpp),'-o',str(binary)],check=True,capture_output=True,text=True, timeout=120)
   subprocess.run([str(binary)],check=True,capture_output=True,text=True, timeout=30)

class LoaderReadLaunchLatchTest(unittest.TestCase):
 def test_actual_execute_initializer_looks_up_setting_once(self):
  import subprocess
  import tempfile
  source=CPU.read_text()
  match=re.search(r'(static const char \* const ns_loader_read_setting=getenv\("NS_LOADER_READ_OBSERVE"\);\s*ns_loader_read_init\(ns_loader_read_setting\?ns_loader_read_setting:""\);)',source)
  self.assertIsNotNone(match)
  original=(ROOT/'src/machine/tests/test_ns_loader_read_observer.cpp').read_text()
  original=original.replace('"../../kpx_cpu/src/cpu/ppc/ppc-loader-read-observer.inc"','"'+str(BODY)+'"').replace('int main(','int body_controls_main(',1)
  mock=r'''
static const char *launch_setting;
static unsigned launch_lookups;
static char *counted_getenv(const char *name) {
 if(!strcmp(name,"NS_LOADER_READ_OBSERVE")) { ++launch_lookups;return const_cast<char *>(launch_setting); }
 return nullptr;
}
#define getenv counted_getenv
'''
  original=original.replace('#undef stderr\n#define stderr test_output',mock+'\n#undef stderr\n#define stderr test_output',1)
  suffix='\nstatic void actual_execute_entry(){'+match.group(1)+'}\n'
  suffix+=r'''
int main(int argc,char **argv){
 assert(argc==2);test_output=tmpfile();assert(test_output);
 launch_setting=strcmp(argv[1],"unset")?argv[1]:nullptr;
 const bool enabled=launch_setting&&!strcmp(launch_setting,"1");
 ns_loader_read_on=0;actual_execute_entry();
 assert(launch_lookups==1&&bool(ns_loader_read_on)==enabled);
 launch_setting=enabled?"0":"1";
 for(unsigned n=0;n<100;++n)actual_execute_entry();
 assert(launch_lookups==1&&bool(ns_loader_read_on)==enabled);
 puts("HOST-ONLY actual execute initializer: 101 entries, one launch lookup PASS");
}
'''
  with tempfile.TemporaryDirectory(prefix='loader-read-latch-') as temp:
   temp=Path(temp);cpp=temp/'latch.cpp';binary=temp/'latch';cpp.write_text(original+suffix)
   subprocess.run(['c++','-std=c++11','-I'+str(ROOT/'src/include'),str(cpp),'-o',str(binary)],check=True,capture_output=True,text=True, timeout=120)
   for setting in ('unset','0','typo','2','1'):
    with self.subTest(setting=setting):
     done=subprocess.run([str(binary),setting],check=True,capture_output=True,text=True, timeout=30)
     self.assertIn('101 entries, one launch lookup PASS',done.stdout)


if __name__=='__main__':unittest.main()
