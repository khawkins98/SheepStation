"""Authentic producer schema controls; fake CPU return is not native acceptance."""
from copy import deepcopy
import json
from pathlib import Path
from types import SimpleNamespace
import pytest
from sse2e import uidump
from sse2e.process_census import CensusUnmeasured
import run_photoshop_smoke as smoke
from test_uidump_foreground import reply
FIXTURES=json.loads((Path(__file__).parent/'fixtures/ui-dialog-text-schema.json').read_text())
PRODUCED=FIXTURES['single']

def question_receipt(text, nonce='owned', window='0x00004000'):
    """A parameterized fake-API return, kept byte-consistent with its raw export.

    The checked fixture is byte-equal to the actual production adapter output;
    changing the literal stands for the fake GetIText copying another question.
    This is host contract coverage, never a claim that a native trap returned.
    """
    r=deepcopy(PRODUCED);r.update(nonce=nonce,windowPtr=window)
    raw=text.encode('mac_roman');item=r['items'][0]
    item.update(textHex=raw.hex(),length=len(raw),extent=len(raw))
    for index,call in enumerate(r['apiCalls']):
        if index>=5:
            data=bytearray.fromhex(call['ownedBufferHex']);data[256:512]=bytes([len(raw)])+raw+bytes([0xa5])*(255-len(raw));call['ownedBufferHex']=data.hex()
    for index in (4,7):r['apiCalls'][index]['rawD0Hex']=f'{len(raw):08x}'
    return r

def snapshot():
    raw=reply('test-nonce')
    process=raw['uiOwnership']['process']
    name='Adobe Photoshop 7.0'
    process.update(name=name,nameHex=name.encode().hex())
    process['appSpec'].update(name=name,nameHex=name.encode().hex())
    raw.update(screen={'width':640,'height':480},modalActive=True,frontWindowIsDialogRecord=True,frontWindowIndex=0,dialogText=deepcopy(PRODUCED))
    rect={'left':90,'top':110,'right':280,'bottom':130}
    items=[{'index':5,'type':'staticText','rect':rect,'text':'^0','liveState':'unavailable','textSource':'DITL'}]
    for index,label in enumerate(("Don't Save",'Cancel','Save'),1):
        r={'left':100+index*100,'top':250,'right':180+index*100,'bottom':280}
        items.append({'index':index,'type':'button','text':label,'rect':r,'enabled':True,'hidden':False,'onScreen':True,'actionable':True,'liveState':'live','rectSource':'ControlRecord','textSource':'ControlRecord','live':{'source':'ControlRecord','rect':r,'visible':True,'hilite':0,'title':label}})
    raw['windows']=[{'index':0,'ptr':'0x00004000','title':'Adobe Photoshop','windowClass':'dialog','isDialog':True,'visible':True,'active':True,'contentBounds':{'left':80,'top':100,'right':560,'bottom':340},'structBounds':{'left':74,'top':74,'right':566,'bottom':346},'items':items}]
    snap=uidump.Snapshot(raw);snap.foreground_process=uidump.validate_foreground(raw,'test-nonce');return snap

def test_real_producer_schema_authorizes_exact_question_without_synthetic_live_static():
    snap=snapshot();dialog=snap.front_dialog()
    assert uidump.qualified_dialog_text(snap,dialog)==['Save changes to "NewSheep Filter Bench.tif" before closing?']
    assert smoke._private_discard_button(snap,dialog).text=="Don't Save"
    assert dialog.items[0].live_state=='unavailable' and dialog.items[0].text_source=='DITL'

@pytest.mark.parametrize('field,value',[('nonce','old'),('source','TERecord'),('schemaVersion',True),('status','UNAVAILABLE'),('complete',False),('windowPtr','0x00004010'),('frontAfter',[0,101])])
def test_receipt_identity_refusal(field,value):
    snap=snapshot();snap.raw['dialogText'][field]=value
    with pytest.raises(CensusUnmeasured):uidump.qualified_dialog_text(snap,snap.front_dialog())

@pytest.mark.parametrize('field,value',[('size',256),('guardsValid',False),('disposalReturned',False),('disposalErr',-110),('queryCalls',8),('exportChunks',216),('dserrAfter',2),('ptrHex','fffffff0')])
def test_buffer_refusal(field,value):
    snap=snapshot();snap.raw['dialogText']['guestBuffer'][field]=value
    with pytest.raises(CensusUnmeasured):uidump.qualified_dialog_text(snap,snap.front_dialog())

@pytest.mark.parametrize('field,value',[('type',0),('type',True),('index',1),('complete',False),('length',255),('extent',255),('handlePtr','0x00005001'),('rectLocal',[0,0,0,1]),('textHex','zz'),('textHex','5e30'),('textHex','0a')])
def test_item_refusal(field,value):
    snap=snapshot();snap.raw['dialogText']['items'][0][field]=value
    with pytest.raises(CensusUnmeasured):uidump.qualified_dialog_text(snap,snap.front_dialog())

@pytest.mark.parametrize('text',['Save changes to "Other NewSheep Filter Bench.tif" before closing?','Save changes to "NewSheep Filter Bench.tif copy" before closing?','Save changes to "NewSheep Filter Bench.tif" and "Other" before closing?','Delete "NewSheep Filter Bench.tif"?'])
def test_other_question_never_authorizes_no(text):
    snap=snapshot();snap.raw['dialogText']=question_receipt(text,nonce='test-nonce')
    assert smoke._private_discard_button(snap,snap.front_dialog()) is None

def test_old_impossible_live_te_static_does_not_authorize():
    snap=snapshot();snap.raw.pop('dialogText');item=snap.front_dialog().items[0];item.live_state='live';item.text_source='TERecord';item.text='Save changes to "NewSheep Filter Bench.tif" before closing?'
    with pytest.raises(CensusUnmeasured):smoke._private_discard_button(snap,snap.front_dialog())

def test_optional_scope_requires_foreground_and_resets():
    assert not uidump._dialog_text_requests.get()
    with pytest.raises(ValueError):
        with uidump.dialog_text_snapshots():pass
    with uidump.foreground_snapshots():
        with uidump.dialog_text_snapshots():assert uidump._dialog_text_requests.get()
        assert not uidump._dialog_text_requests.get()
    assert not uidump._foreground_requests.get()

def test_transport_explicit_request_only(monkeypatch,tmp_path):
    observed=[]
    def replace(src,dst):
        Path(src).rename(dst)
        if Path(dst).name=='ns_ui.req':
            req=json.loads(Path(dst).read_text());observed.append(req)
            data=reply(req['nonce']);(tmp_path/'ns_ui.A.json').write_text(json.dumps(data));(tmp_path/'ns_ui.done').write_text(json.dumps({'nonce':req['nonce']}))
    monkeypatch.setattr(uidump.os,'replace',replace)
    uidump.snapshot(tmp_path)
    with uidump.foreground_snapshots():
        uidump.snapshot(tmp_path)
        with uidump.dialog_text_snapshots():uidump.snapshot(tmp_path)
    assert 'ownership' not in observed[0] and 'dialogText' not in observed[0]
    assert observed[1]['ownership']=='foreground-v1' and 'dialogText' not in observed[1]
    assert observed[2]['dialogText']=='static-v1'

def split_snapshot(variant=None):
    # Actual retained prompt: live-endpoint-validation-1/10-filter-discard.json.
    # Only CPU-test pointer/PSN are remapped; measured items6/7 and bounds stay.
    produced=deepcopy(FIXTURES['variants'][variant] if variant else FIXTURES['split'])
    snap=snapshot();raw=snap.raw;raw['dialogText']=produced
    first={'left':128,'top':93,'right':437,'bottom':109}
    second={'left':128,'top':109,'right':404,'bottom':125}
    items=[]
    for index,label,rect in [(1,'Save',{'left':383,'top':144,'right':462,'bottom':164}),
                            (2,'Cancel',{'left':292,'top':144,'right':371,'bottom':164}),
                            (4,'Don’t Save',{'left':130,'top':144,'right':212,'bottom':164})]:
        items.append({'index':index,'type':'button','text':label,'rect':rect,'enabled':True,
                      'hidden':False,'onScreen':True,'actionable':True,'liveState':'live',
                      'rectSource':'ControlRecord','textSource':'ControlRecord',
                      'live':{'source':'ControlRecord','rect':rect,'visible':True,'hilite':0,'title':label}})
    for index,text,rect in [(6,'Save changes to the Adobe Photoshop document',first),
                            (7,'“NewSheep Filter Bench.tif” before closing?',second)]:
        items.append({'index':index,'type':'staticText','text':text,'rect':rect,'enabled':False,
                      'hidden':False,'onScreen':True,'liveState':'unavailable','textSource':'DITL'})
    # Alternate fixture records are emitted by the real C++ producer's fake
    # API, with all owned-buffer/extent slots checked for exact parity by owner.
    for item, observed in zip(items[-2:], produced['items']):
        top,left,bottom,right=observed['rectLocal']
        item['rect']={'left':71+left,'top':84+top,'right':71+right,'bottom':84+bottom}
    raw['windows']=[{'index':0,'ptr':produced['windowPtr'],'title':'Adobe Photoshop','windowClass':'dialog',
        'isDialog':True,'visible':True,'active':True,'contentBounds':{'left':71,'top':84,'right':472,'bottom':175},
        'structBounds':{'left':68,'top':60,'right':476,'bottom':179},'items':items}]
    result=uidump.Snapshot(raw);result.foreground_process=snap.foreground_process;return result

def test_actual_split_prompt_producer_to_consumer_contract():
    snap=split_snapshot();texts=uidump.qualified_dialog_text(snap,snap.front_dialog())
    assert texts==['Save changes to the Adobe Photoshop document','“NewSheep Filter Bench.tif” before closing?']
    assert [i['rawType'] for i in snap.raw['dialogText']['items']]==[136,136]
    assert smoke._private_discard_button(snap,snap.front_dialog()).text=='Don’t Save'

@pytest.mark.parametrize('variant',['wrongfilename','whitespace','mixedquote','unmatchedquote','prefix'])
def test_byte_consistent_wrong_split_question_reaches_and_fails_question_predicate(variant):
    snap=split_snapshot(variant)
    assert len(uidump.qualified_dialog_text(snap,snap.front_dialog())) == 2
    assert smoke._private_discard_button(snap,snap.front_dialog()) is None

@pytest.mark.parametrize('variant',['gap','overlap','reversed'])
def test_byte_consistent_layout_reaches_and_fails_private_join_predicate(variant):
    snap=split_snapshot(variant)
    assert len(uidump.qualified_dialog_text(snap,snap.front_dialog())) == 2
    assert smoke._private_discard_button(snap,snap.front_dialog()) is None

@pytest.mark.parametrize('change', ['hidden','extra','partial','wrongwindow','crossnonce'])
def test_split_layout_and_inventory_refusals(change):
    snap=split_snapshot();r=snap.raw['dialogText'];items=r['items']
    if change=='hidden':items[1]['rectLocal'][1]+=16384;items[1]['rectLocal'][3]+=16384
    elif change=='extra':snap.front_dialog().items.append(deepcopy(snap.front_dialog().items[-2]));snap.front_dialog().items[-1].index=8
    elif change=='partial':items[1]['complete']=False
    elif change=='wrongwindow':r['windowPtr']='0x00004010'
    else:r['nonce']='old'
    try:button=smoke._private_discard_button(snap,snap.front_dialog())
    except CensusUnmeasured:return
    assert button is None

@pytest.mark.parametrize('field,value',[('returned',False),('memoryErr',-109),('dserrAfter',2),('exported',False),('exportChunks',23),('sameDialogAfter',False),('ownedBufferHex','00')])
def test_api_return_receipt_refuses(field,value):
    snap=snapshot();snap.raw['dialogText']['apiCalls'][4][field]=value
    with pytest.raises(CensusUnmeasured):uidump.qualified_dialog_text(snap,snap.front_dialog())

@pytest.fixture
def close_driver(monkeypatch,tmp_path):
    state=SimpleNamespace(now=0.0,queries=0,captures=[],actions=[],value=split_snapshot(),failure=None,post_failure=None)
    monkeypatch.setattr(smoke.time,'monotonic',lambda:state.now)
    monkeypatch.setattr(smoke.time,'sleep',lambda seconds:setattr(state,'now',state.now+seconds))
    def query(_dump,*,timeout):
        assert uidump._foreground_requests.get() and uidump._dialog_text_requests.get()
        assert 0<timeout<=20-state.now
        state.queries+=1
        if state.failure:raise state.failure
        return state.value
    monkeypatch.setattr(uidump,'snapshot',query)
    def action(callback):
        state.actions.append('before');result=callback();state.actions.append('after')
        if state.post_failure:raise state.post_failure
        return result
    state.client=SimpleNamespace(timeout=1.5)
    def capture(path):
        state.captures.append(state.client.timeout)
        Path(path).write_bytes(b'PNG test capture')
    state.runner=SimpleNamespace(dump_dir=tmp_path,is_running=lambda:True,action=action)
    state.vnc=SimpleNamespace(_client=state.client,capture=capture)
    state.run=lambda:smoke._discard_private_filter_document(state.runner,state.vnc,tmp_path,20.0)
    state.record=lambda:json.loads((tmp_path/'10-filter-discard.json').read_text())
    return state

def test_completed_missing_text_is_readiness_after_postlease_and_bounded_png(close_driver):
    close_driver.value.raw['dialogText']['complete']=False
    with pytest.raises(smoke.ReadinessUnmeasured,match='save-prompt text unavailable') as caught:close_driver.run()
    assert isinstance(caught.value.__cause__,CensusUnmeasured)
    assert close_driver.queries==1 and close_driver.actions==['before','after','before','after']
    assert close_driver.captures==[1.5] and close_driver.client.timeout==1.5
    assert close_driver.record()['status']=='UNMEASURED'
    assert close_driver.record()['prompt_capture']['status']=='RETAINED'

@pytest.mark.parametrize('timeout',[None,False,0,-1,float('inf'),float('nan')])
def test_invalid_existing_vnc_bound_never_guesses_capture(close_driver,timeout):
    close_driver.client.timeout=timeout;close_driver.value.raw['dialogText']['complete']=False
    with pytest.raises(smoke.ReadinessUnmeasured):close_driver.run()
    assert close_driver.captures==[] and close_driver.queries==1
    assert close_driver.record()['prompt_capture']['status']=='CAPTURE_UNAVAILABLE'

def test_unknown_pending_uidump_never_captures_or_replaces(close_driver):
    close_driver.failure=TimeoutError('guest request completion unknown')
    with pytest.raises(smoke.ReadinessUnmeasured,match='completion is unknown'):close_driver.run()
    assert close_driver.queries==1 and close_driver.captures==[]

def test_postlease_failure_outweighs_missing_text_and_does_not_capture(close_driver):
    close_driver.value.raw['dialogText']['complete']=False
    close_driver.post_failure=smoke.LifecycleLeaseError('exact lease moved')
    with pytest.raises(smoke.LifecycleLeaseError,match='exact lease moved'):close_driver.run()
    assert close_driver.queries==1 and close_driver.captures==[]

def test_png_failure_keeps_original_prompt_cause_and_stops(close_driver):
    close_driver.value.raw['dialogText']['complete']=False
    def pending(_):raise TimeoutError('RFB request incomplete')
    close_driver.vnc.capture=pending
    with pytest.raises(smoke.ReadinessUnmeasured,match='save-prompt text unavailable') as caught:close_driver.run()
    assert isinstance(caught.value.__cause__,CensusUnmeasured)
    assert close_driver.queries==1 and close_driver.record()['prompt_capture']['status']=='CAPTURE_UNAVAILABLE'


@pytest.mark.parametrize('position',[1,2,8,9])
def test_named_psn_must_equal_its_actual_owned_api_output(position):
    snap=snapshot();call=snap.raw['dialogText']['apiCalls'][position]
    raw=bytearray.fromhex(call['ownedBufferHex']);raw[20:24]=(101).to_bytes(4,'big');call['ownedBufferHex']=raw.hex()
    with pytest.raises(CensusUnmeasured,match='named PSN'):uidump.qualified_dialog_text(snap,snap.front_dialog())

@pytest.mark.parametrize('offset',[0,24,92,128,214,240,255,512,527,530,531,544,575])
def test_true_guard_flag_does_not_rescue_corrupted_exported_canary(offset):
    snap=snapshot();call=snap.raw['dialogText']['apiCalls'][5]
    raw=bytearray.fromhex(call['ownedBufferHex']);raw[offset]=0;call['ownedBufferHex']=raw.hex()
    with pytest.raises(CensusUnmeasured,match='outside guard'):uidump.qualified_dialog_text(snap,snap.front_dialog())


@pytest.mark.parametrize('position',[1,2,8,9])
def test_valid_exported_psn_does_not_override_process_manager_error(position):
    snap=snapshot();snap.raw['dialogText']['apiCalls'][position]['rawD0Hex']='0000ffce'
    with pytest.raises(CensusUnmeasured,match='API returned an error'):
        uidump.qualified_dialog_text(snap,snap.front_dialog())

def test_process_manager_status_is_low_word_not_unrelated_upper_register_bits():
    snap=snapshot()
    for position in (1,2,8,9):snap.raw['dialogText']['apiCalls'][position]['rawD0Hex']='12340000'
    assert uidump.qualified_dialog_text(snap,snap.front_dialog())
