# SPDX-License-Identifier: MIT
"""Check API observations against ordinary PPC fixture semantics, never DEC policy."""
import hashlib,json
NAMES=[f'r{i}' for i in range(32)]+['pc','msr','lr','ctr','cr','xer','srr0','srr1','sprg0','sprg1','sprg2','sprg3']
def need(c,m):
    if not c: raise ValueError(m)
def object_pairs(pairs):
    d={}
    for k,v in pairs:
        need(k not in d,'duplicate JSON key');d[k]=v
    return d

def check(text,layout,run):
    need(text.endswith('\n'),'truncated line')
    lines=text.splitlines(keepends=True)
    need(len(lines)<=512 and len(text.encode())<=1048576,'output cap')
    rows=[json.loads(x,object_pairs_hook=object_pairs) for x in lines]
    need(all(r.get('schema')==2 and r.get('seq')==i+1 and r.get('run')==run for i,r in enumerate(rows)),'identity/sequence')
    need(rows[-1]['kind']=='end' and rows[-1]['terminal'] is True and rows[-1]['sink_closed'] is False,'complete footer')
    need(rows[-1]['prior_rows']==len(rows)-1 and rows[-1]['sha256_prior']==hashlib.sha256(''.join(lines[:-1]).encode()).hexdigest(),'footer checksum/count')
    cursor=0
    def take(kind):
        nonlocal cursor
        need(cursor<len(rows) and rows[cursor]['kind']==kind,f'expected {kind} at {cursor}')
        row=rows[cursor];cursor+=1;return row
    installed=take('installed');need(installed['api']>=6,'API')
    inventory=[]
    while cursor<len(rows) and rows[cursor]['kind']=='inventory':
        r=take('inventory');need(r['ordinal']==len(inventory),'inventory ordinal')
        need(isinstance(r['name'],str) and 0<len(r['name'])<=127,'inventory name')
        need(r['feature'] is None or isinstance(r['feature'],str) and len(r['feature'])<=127,'inventory feature')
        need(isinstance(r['handle'],str) and len(r['handle'])==16 and int(r['handle'],16)>=0,'inventory handle')
        need(type(r['readonly']) is bool,'inventory readonly');inventory.append(r)
    need(len(inventory)<=256,'inventory cap')
    descriptors={}
    for name in NAMES:
        r=take('descriptor');need(r['name']==name,'descriptor order/name');descriptors[name]=r
        found=[i for i,d in enumerate(inventory) if d['name']==name]
        need(r['bound']==bool(found) and r['selected_ordinal']==(found[-1] if found else -1),'selected descriptor custody')
        need(r['null_handle']==(not found or int(inventory[found[-1]]['handle'],16)==0),'selected handle custody')
    armed=take('armed');need(armed['requested_registers']==44 and armed['inventory_count']==len(inventory),'armed bank/inventory')
    sites=layout['sites'];words={int(k):v for k,v in layout['words'].items()}
    pcs=sorted(pc for pc in words if pc>=0xfff00180)
    regs={f'r{i}':0x100+i for i in range(32)}
    unavailable=set();raw_different=[];ramfacts=[];bankfacts={};mem_index=0;source_rfi=None
    rams={layout['ram']:0,layout['ram']+4:0}
    spr_values={1:0,8:0,9:0};alias_facts={name:[] for name in ['lr','ctr','xer']}
    mem_specs={sites['store']:(True,layout['ram'],0x12345678),sites['load']:(False,layout['ram'],0x12345678),sites['store2']:(True,layout['ram']+4,0x12345679),sites['load2']:(False,layout['ram']+4,0x12345679)}
    for idx,pc in enumerate(pcs):
        a=take('order');need(a['cpu']==0 and a['pc']==f'{pc:08x}' and a['slot']==0 and a['ordinal_before']==idx,'first callback order')
        p=take('pre');need(p['cpu']==0 and p['ordinal']==idx+1 and p['callback_pc']==f'{pc:08x}' and p['word']==f'{words[pc]:08x}','actual instruction source/order')
        bank=p['bank'];need(set(bank)==set(NAMES),'complete bank keys')
        def raw_shape(r,available):
            need(isinstance(r['raw_be'],str) and len(r['raw_be'])==2*min(max(r['len'],0),16),'raw bytes/width')
            bytes.fromhex(r['raw_be'])
            need(r['raw_truncated']==(r['len']>16),'raw truncation flag')
            if available:need(r['value']==r['raw_be'] and r['len']==4,'BE bytes/value')
            else:need(r['value'] is None,'unavailable value')

        def value(name,required=False):
            r=bank[name];need(r['bound']==descriptors[name]['bound'],'descriptor/read join')
            need(r['ok']==(r['bound'] and r['returned'] and r['len']==4),'read width/status')
            raw_shape(r,r['ok'])
            if not r['ok']:
                need(r['value'] is None and not required,'missing actual operand');unavailable.add(name);return None
            need(isinstance(r['value'],str) and len(r['value'])==8,'register shape')
            return int(r['value'],16)
        for name in NAMES:value(name)
        need(set(p['aliases'])=={'lr','ctr','xer'},'alias groups')
        for name in ['lr','ctr','xer']:
            group=p['aliases'][name];expected=[i for i,d in enumerate(inventory) if d['name']==name]
            need(group['count']==len(expected)<=8 and len(group['all'])==len(expected),'all matching aliases required')
            for read,index in zip(group['all'],expected):
                need(read['descriptor']==index and read['feature']==inventory[index]['feature'],'alias descriptor/feature custody')
                need(read['ok']==(read['returned'] and read['len']==4),'alias return/width')
                raw_shape(read,read['ok'])
            if expected:
                need(group['first']==group['all'][0] and group['last']==group['all'][-1],'explicit first/last reads')
                need(bank[name]['value']==group['last']['value'],'selected/all read consistency')
            else:need(group['first'] is None and group['last'] is None,'absent alias explicit')
            if pc in [sites['readback'],sites['chained'],sites['rfi']]:
                expected_value={'lr':0x10c,'ctr':0x10d,'xer':0xe0000000}[name]
                alias_facts[name].append({'pc':f'{pc:08x}','expected_guest_value':f'{expected_value:08x}','all':group['all'],'matching':[r['descriptor'] for r in group['all'] if r['ok'] and r['value']==f'{expected_value:08x}']})
        # Independently interpret the fixture's integer instructions. This tests
        # values produced by guest execution, rather than printer consistency.
        for name,expected in regs.items():
            observed=value(name,True);need(observed==expected,f'guest integer update {name} before {pc:08x}: {observed:x}!={expected:x}')
        raw=value('pc',True)
        if raw!=pc:raw_different.append({'pc':f'{pc:08x}','raw_nip':f'{raw:08x}'})
        bankfacts[f'{pc:08x}']=bank
        ramfacts.append({'callback':'pre','pc':f'{pc:08x}','status':p['ram_status'],'bytes':p['ram_bytes']})
        if pc==sites['resume']:
            r=take('rfi-next');need(r=={'schema':2,'seq':r['seq'],'run':run,'kind':'rfi-next','source_ordinal':source_rfi,'next_ordinal':idx+1,'callback_pc':f'{pc:08x}'},'one-use actual RFI next boundary')
        if pc==sites['rfi']:
            source_rfi=idx+1
            need(value('srr0',True)==sites['resume'],'actual SRR0 written by guest')
            need(value('srr1',True)==value('msr',True),'fixture guest-saved MSR')
        need(p['older_rfi_token']==(source_rfi if pc==sites['resume'] else 0),'pre-only/self-consumed RFI token')
        if pc==sites['park']:
            r=take('first-park');need(r['ordinal']==idx+1 and r['mem_count']==4 and r['discontinuities']==0,'terminal quota/custody')
        else:
            b=take('order');need(b['cpu']==0 and b['pc']==f'{pc:08x}' and b['slot']==1 and b['ordinal_before']==idx+1,'second callback order')
        if pc in mem_specs:
            m=take('memory');store,addr,expected=mem_specs[pc];mem_index+=1
            need(m['cpu']==0 and m['ordinal']==idx+1 and m['pc']==f'{pc:08x}' and m['word']==f'{words[pc]:08x}' and m['latch_pc']==f'{pc:08x}','pre-to-memory token')
            need(m['latch_r1']==f'{regs["r1"]:08x}' and m['latch_r4']==f'{regs["r4"]:08x}','actual latched operand bank')
            need(m['hw'] is True and m['io'] is False and int(m['pa'],16)==addr and int(m['va'],16)==addr and m['size_shift']==2,'RAM/width/EA/PA')
            need(m['store'] is store and m['big_endian'] is True and m['value_type']==2 and m['u32']==expected,'actual serving value/endian/direction')
            ramfacts.append({'callback':'memory','pc':f'{pc:08x}','status':m['ram_status'],'bytes':m['ram_bytes']})
            if store:rams[addr]=expected
        word=words[pc];op=word>>26;rt=(word>>21)&31;ra=(word>>16)&31;imm=word&0xffff;imm=imm-65536 if imm&0x8000 else imm
        if op==15:regs[f'r{rt}']=(((regs[f'r{ra}'] if ra else 0)+imm)<<16)&0xffffffff
        elif op==14:regs[f'r{rt}']=((regs[f'r{ra}'] if ra else 0)+imm)&0xffffffff
        elif op==24:regs[f'r{ra}']=regs[f'r{rt}']|(word&0xffff)
        elif op==32:regs[f'r{rt}']=rams[regs[f'r{ra}']+imm]
        elif word==0x7d2000a6:regs['r9']=value('msr',True)
        elif op==31 and ((word>>1)&1023) in [339,467]:
            number=((word>>16)&31)|(((word>>11)&31)<<5)
            if ((word>>1)&1023)==467 and number in spr_values:spr_values[number]=regs[f'r{rt}']
            elif ((word>>1)&1023)==339 and number in spr_values:regs[f'r{rt}']=spr_values[number]

    take('end');need(cursor==len(rows),'trailing data')
    need(mem_index==4 and source_rfi is not None,'actual RAM and RFI coverage')
    # A genuine guest readback is mandatory before classifying an API alias.
    # Enumeration/length alone, including a successful read of a shadow SPR,
    # cannot establish fidelity. None or several matches remain explicit.
    readback=bankfacts[f"{sites['readback']:08x}"]
    for reg,expected in [('r20',0x10c),('r21',0x10d),('r22',0xe0000000)]:
        need(readback[reg]['ok'] and readback[reg]['value']==f'{expected:08x}','genuine guest SPR readback required')
    fidelity={name:{'observations':facts,'matching_at_all_three':sorted(set.intersection(*(set(x['matching']) for x in facts))) if facts else [],'claim_scope':'guest readback/chained/RFI-pre fixture boundaries only'} for name,facts in alias_facts.items()}
    # Rereads are recorded independently, not used to replace a serving value.
    # Agreement in this one fixture is not a no-flush guarantee for live guests.
    return {'scope':'asset-free API shape only','inventory':inventory,'alias_fidelity':fidelity,'genuine_guest_readback':True,'pre_boundaries':len(pcs),'memory_callbacks':mem_index,'callback_order':'first/pre/second observed at each nonterminal instruction','rfi_next_boundary':'observed','unavailable_registers':sorted(unavailable),'raw_nip_disagreements':raw_different,'physical_read_samples':ramfacts,'no_flush_guarantee':False,'guest_reset_notification':'unmeasured; no public callback','register_banks':bankfacts}
