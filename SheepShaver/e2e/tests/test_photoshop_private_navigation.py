"""Retained Photoshop VM-off blank/restored Finder states, without guest images."""
import copy
from types import SimpleNamespace

import pytest
from PIL import Image

import run_photoshop_smoke as smoke
from sse2e.uidump import Snapshot


def snapshot(title='Desktop', nonce='n', ticks=1, active=True, width=640, opened=False, finder=True,
             qualified=True, owner='Finder', signature='4d414353'):
    # Minimal shape of final2 ready (blank Desktop) / post-open (saved folders).
    raw={'schemaVersion':1,'backend':'A','sysVersion':'9.2.2','modalActive':False,
        'frontWindowIsDialogRecord':False,'nonce':nonce,'ticks':ticks,
        'screen':{'width':width,'height':480},
        'dserrCode':{'status':'readable','valueHex':'0000','source':'typed guest READ2',
                     'view':'guest-low-memory','address':'0x00000af0'},
        'menuBar':{'menus':([{'title':'Special','items':[]}] if finder else []) +
            [{'title':'File','items':[{'index':2,'text':'Open','enabled':opened},
                                     {'index':5,'text':'Close Window','enabled':title!='Desktop'}]}]},
        'frontWindowIndex':0,'windows':[{'index':0,'ptr':{'Desktop':'0xaff8c0','AppleWorks 6':'0xf583d0','System Folder':'0xf585f0','Unix':'0xf59900'}.get(title,'0xeca8470'),
            'title':title,'active':active,'visible':True,'windowClass':'document',
            'contentBounds':{'left':0,'top':20,'right':width,'bottom':480},
            'structBounds':{'left':0,'top':20,'right':width,'bottom':480}}]}
    if qualified:
        raw['uiOwnership']=ownership(nonce,ticks,owner=owner,signature=signature)
    result=Snapshot(raw)
    if qualified:
        result.foreground_process=smoke.uidump.validate_foreground(raw,nonce)
    return result



def ownership(nonce,ticks,*,owner='Finder',signature='4d414353'):
    """Complete synthetic host control, not a guest receipt or return-safety claim."""
    name_hex=owner.encode('mac_roman').hex()
    process={'psn':[0,100],'name':owner,'nameHex':name_hex,'typeHex':'464e4452',
             'signatureHex':signature,'launchDate':10,
             'appSpec':{'vRefNum':-1,'parID':30,'name':owner,'nameHex':name_hex}}
    return {'schemaVersion':1,'source':'ProcessManager','nonce':nonce,'status':'QUALIFIED',
            'reason':'stable-foreground','ticksBegin':ticks,'ticksEnd':ticks,'infoErr':0,
            'process':process,**{key:{'psn':[0,100],'err':0} for key in
                ('currentBefore','frontBefore','frontAfter','currentAfter')},
            'guestBuffer':{'mode':'guest-owned-full','ptrHex':'00060000','size':240,
                'allocationReturned':True,'allocationErr':0,'spanValid':True,
                'queryCalls':5,'exportChunks':50,'guardsValid':True,
                'disposalAttempted':True,'disposalReturned':True,'disposalErr':0,
                'dserrBefore':0,'dserrAfter':0}}


def rig(tmp_path,monkeypatch,*,case='restoration'):
    state={'now':0.,'samples':0,'stage':'blank' if case=='restoration' else 'desktop','events':[],'timeouts':[]}
    def log():
        if case=='mount-unobserved': return '[READY]\n'
        history='' if state['stage']=='blank' or case=='no-restoration' else "[APP] frontApp='Finder' modal=0 win=0xf583d0 title='AppleWorks 6' ticks=1670\n"
        return '[READY]\n[EXTFS-NEWWORLD] install mounted\n'+history
    def snap(*_args,**_kwargs):
        state['timeouts'].append(_kwargs.get('timeout'))
        state['samples']+=1;state['now']+=.2
        if case=='restoration' and state['samples']==3: state['stage']='AppleWorks 6'
        stage=state['stage'];title=stage if stage in ('AppleWorks 6','System Folder','Unix') else 'Desktop'
        if state.get('post_render_blank'):title=''
        return snapshot(title,nonce='same' if case=='no-progress' or (case=='stale-selection' and stage=='selected') else str(state['samples']),
            ticks=1627 if case=='no-progress' else 1627+state['samples'],
            active=case!='wrong-active',width=800 if case=='wrong-size' else 640,
            opened=stage=='selected' and case!='selection-no-open',finder=case!='wrong-app' and not state.get('post_render_blank'),
            qualified=case!='ordinary',owner='SimpleText' if case=='wrong-owner' else 'Finder',
            signature='54455854' if case=='wrong-creator' else '4d414353')
    def key(value):
        state['events'].append(('key',value,state['stage']))
        if value=='super-w' and case!='close-no-ack':
            state['stage']='System Folder' if state['stage']=='AppleWorks 6' else 'desktop'
        if value=='super-o': state['stage']='Unix'
    def typed(value,**_kwargs):
        state['events'].append(('type',value,state['stage']))
        state['stage']='System Folder' if case=='late-folder' else 'selected'
    def capture(path):
        state['events'].append(('capture',path,state['stage']))
        Image.new('RGB',(640,480),'white').save(path)
        if case=='post-render-blank':state['post_render_blank']=True
        if case=='late-selected-frame' and state['stage']=='selected': state['stage']='System Folder'
    monkeypatch.setattr(smoke.time,'monotonic',lambda:state['now'])
    monkeypatch.setattr(smoke.time,'sleep',lambda n:state.update(now=state['now']+n))
    monkeypatch.setattr(smoke.uidump,'snapshot',snap)
    monkeypatch.setattr(smoke.ocr,'read',lambda *_args,**_kw:'' if case=='blank-rendered' else 'Unix')
    runner=SimpleNamespace(dump_dir=tmp_path,log_text=log,verify=lambda **_:None,action=lambda f:f())
    vnc=SimpleNamespace(key=key,type_text=typed,capture=capture)
    vnc.guarded_keyboard = lambda guard: smoke.LeaseBoundClient(guard, vnc)
    if case=='close-no-ack': state['stage']='AppleWorks 6'
    return state,runner,vnc


def test_private_unix_waits_through_blank_and_acknowledges_restored_windows(tmp_path,monkeypatch):
    state,runner,vnc=rig(tmp_path,monkeypatch)
    smoke._open_finder_path(runner,vnc,tmp_path,('Unix',),private_unix=True)
    inputs=[x[:2] for x in state['events'] if x[0]!='capture']
    assert inputs==[('key','super-w'),('key','super-w'),('type','Unix'),('key','super-o')]
    assert state['stage']=='Unix' and state['now']<60
    assert all(p.read_text()=='Unix' for p in tmp_path.glob('private-unix-desktop-*-label.txt'))
    assert list(tmp_path.glob('private-unix-desktop-*-label.txt'))
    assert all(p.read_text()=='Unix' for p in tmp_path.glob('private-unix-selected-*-label.txt'))
    assert list(tmp_path.glob('private-unix-selected-*-label.txt'))
    import json
    receipts=[json.loads(line) for line in (tmp_path/'private-unix-actions.jsonl').read_text().splitlines()]
    assert [r['action'] for r in receipts]==['close','close','select-Unix','open']
    assert len({r['before_nonce'] for r in receipts})==4


@pytest.mark.parametrize('case',['blank-rendered','no-progress','wrong-active','wrong-app','no-restoration'])
def test_private_unix_rejects_early_or_inactionable_desktop_without_input(tmp_path,monkeypatch,case):
    state,runner,vnc=rig(tmp_path,monkeypatch,case=case)
    with pytest.raises(RuntimeError,match='within 60s'):
        smoke._open_finder_path(runner,vnc,tmp_path,('Unix',),private_unix=True)
    assert not [x for x in state['events'] if x[0] in ('key','type')]
    assert state['now']<61


def test_private_unix_late_parent_change_never_sends_open(tmp_path,monkeypatch):
    state,runner,vnc=rig(tmp_path,monkeypatch,case='late-folder')
    with pytest.raises(RuntimeError,match='left Desktop'):
        smoke._open_finder_path(runner,vnc,tmp_path,('Unix',),private_unix=True)
    assert [x[:2] for x in state['events'] if x[0]!='capture']==[('type','Unix')]


def test_private_unix_never_requeues_an_unacknowledged_close(tmp_path,monkeypatch):
    state,runner,vnc=rig(tmp_path,monkeypatch,case='close-no-ack')
    with pytest.raises(RuntimeError,match='within 60s'):
        smoke._open_finder_path(runner,vnc,tmp_path,('Unix',),private_unix=True)
    assert [x[:2] for x in state['events'] if x[0]!='capture']==[('key','super-w')]


@pytest.mark.parametrize('case,reason',[('mount-unobserved','mount witness'),('wrong-size','dimensions')])
def test_private_unix_missing_mount_or_unmeasured_size_sends_no_input(tmp_path,monkeypatch,case,reason):
    state,runner,vnc=rig(tmp_path,monkeypatch,case=case)
    with pytest.raises(RuntimeError,match=reason):
        smoke._open_finder_path(runner,vnc,tmp_path,('Unix',),private_unix=True)
    assert not [x for x in state['events'] if x[0] in ('key','type')]


def test_private_unix_dispatch_cannot_widen_to_vmon_or_other_paths(tmp_path,monkeypatch):
    state,runner,vnc=rig(tmp_path,monkeypatch)
    for args in [(('Unix',),True),(('Unix','file'),False)]:
        with pytest.raises(RuntimeError,match='only the VM-off'):
            smoke._open_finder_path(runner,vnc,tmp_path,args[0],vm_on=args[1],private_unix=True)
    assert state['events']==[]


def test_private_unix_witness_uses_new_navigation_boundary(tmp_path,monkeypatch):
    state,runner,vnc=rig(tmp_path,monkeypatch,case='desktop')
    calls=[]
    monkeypatch.setattr(smoke,'_open_private_unix',lambda *args:calls.append(args))
    monkeypatch.setattr(smoke.uidump,'snapshot',lambda *a,**k:snapshot('Unix'))
    record={'status':'LAUNCH_BOUND'}
    smoke._witness_private_tiff_unix(runner,vnc,tmp_path,record)
    assert len(calls)==1 and record['status']=='UNIX_OBSERVED'


@pytest.mark.parametrize('case',['selection-no-open','stale-selection','late-selected-frame'])
def test_private_unix_selection_needs_fresh_frame_menu_and_context(tmp_path,monkeypatch,case):
    state,runner,vnc=rig(tmp_path,monkeypatch,case=case)
    with pytest.raises(RuntimeError):
        smoke._open_finder_path(runner,vnc,tmp_path,('Unix',),private_unix=True)
    assert [x[:2] for x in state['events'] if x[0]!='capture']==[('type','Unix')]


@pytest.mark.parametrize('vm_on',[False,True])
def test_private_unix_guard_does_not_replace_legacy_or_vmon_route(tmp_path,monkeypatch,vm_on):
    state,runner,vnc=rig(tmp_path,monkeypatch,case='desktop')
    monkeypatch.setattr(smoke,'_open_private_unix',lambda *_:pytest.fail('private branch widened'))
    monkeypatch.setattr(smoke,'_vmon_wait_actionable_desktop',lambda *_:snapshot())
    smoke._open_finder_path(runner,vnc,tmp_path,(),vm_on=vm_on)
    assert state['events']==[]


@pytest.mark.parametrize('case',['ordinary','wrong-owner','wrong-creator','post-render-blank'])
def test_qualification_never_waives_navigation_guards(tmp_path,monkeypatch,case):
    state,runner,vnc=rig(tmp_path,monkeypatch,case=case)
    with pytest.raises(RuntimeError,match='within 60s'):
        smoke._open_finder_path(runner,vnc,tmp_path,('Unix',),private_unix=True)
    assert not [event for event in state['events'] if event[0] in ('key','type')]
    assert state['now']<61
    assert state['timeouts'] and all(0<value<=3 for value in state['timeouts'])


@pytest.mark.parametrize('bad',['nonce','psn','allocation','guards','exports','disposal','af0'])
def test_bad_full_query_receipt_refuses_before_private_input(tmp_path,monkeypatch,bad):
    from sse2e.process_census import CensusUnmeasured
    state,runner,vnc=rig(tmp_path,monkeypatch,case='desktop')
    read=smoke.uidump.snapshot
    def corrupted(*args,**kwargs):
        data=copy.deepcopy(read(*args,**kwargs).raw)
        owner=data['uiOwnership']
        if bad=='nonce':owner['nonce']='foreign'
        elif bad=='psn':owner['frontAfter']['psn']=[0,200]
        elif bad=='allocation':owner['guestBuffer']['allocationReturned']=False
        elif bad=='guards':owner['guestBuffer']['guardsValid']=False
        elif bad=='exports':owner['guestBuffer']['exportChunks']=49
        elif bad=='disposal':owner['guestBuffer']['disposalReturned']=False
        elif bad=='af0':data['dserrCode']['valueHex']='000a'
        result=Snapshot(data)
        result.foreground_process=smoke.uidump.validate_foreground(data,data['nonce'])
        return result
    monkeypatch.setattr(smoke.uidump,'snapshot',corrupted)
    with pytest.raises(CensusUnmeasured):
        smoke._open_finder_path(runner,vnc,tmp_path,('Unix',),private_unix=True)
    assert not state['events']


def test_disabling_owner_predicate_kills_the_negative_control(tmp_path,monkeypatch):
    state,runner,vnc=rig(tmp_path,monkeypatch,case='wrong-owner')
    with pytest.raises(RuntimeError,match='within 60s'):
        smoke._open_finder_path(runner,vnc,tmp_path,('Unix',),private_unix=True)
    assert not [event for event in state['events'] if event[0] in ('key','type')]
    other=tmp_path/'mutant';other.mkdir()
    state,runner,vnc=rig(other,monkeypatch,case='wrong-owner')
    monkeypatch.setattr(smoke.uidump,'qualified_finder_owner',lambda _:True)
    smoke._open_finder_path(runner,vnc,other,('Unix',),private_unix=True)
    assert [event[:2] for event in state['events'] if event[0] in ('key','type')]==[
        ('type','Unix'),('key','super-o')]


def _private_query_scope():
    """Execute the actual small with-block, without invoking any launch path."""
    import ast
    import inspect
    tree=ast.parse(inspect.getsource(smoke._run_smoke))
    blocks=[node for node in ast.walk(tree) if isinstance(node,ast.With) and any(
        isinstance(item.context_expr,ast.Call) and isinstance(item.context_expr.func,ast.Attribute)
        and item.context_expr.func.attr=='foreground_snapshots' for item in node.items)]
    assert len(blocks)==1
    return blocks[0]


@pytest.mark.parametrize('raises',[False,True])
def test_actual_private_scope_requests_qualification_and_restores_on_exit(tmp_path,monkeypatch,raises):
    import ast
    import json
    from contextlib import nullcontext
    requests=[]
    def service(_):
        request=json.loads((tmp_path/'ns_ui.req').read_text());requests.append(request)
        raw=snapshot(nonce=request['nonce'],ticks=11,
                     qualified=request.get('ownership')=='foreground-v1').raw
        (tmp_path/'ns_ui.A.json').write_text(json.dumps(raw))
        (tmp_path/'ns_ui.done').write_text(json.dumps({'nonce':request['nonce']}))
    monkeypatch.setattr(smoke.uidump.time,'sleep',service)
    class WitnessFailure(Exception):pass
    def witness(*_):
        reply=smoke.uidump.snapshot(tmp_path,timeout=3)
        assert smoke.uidump.qualified_finder_owner(reply)
        if raises:raise WitnessFailure
    env={'uidump':smoke.uidump,'_witness_private_tiff_unix':witness,
         'runner':None,'vnc':None,'artifacts':tmp_path,'private_tiff':{}}
    block=_private_query_scope()
    code=compile(ast.fix_missing_locations(ast.Module(body=[block],type_ignores=[])),
                 '<actual-private-scope>','exec')
    if raises:
        with pytest.raises(WitnessFailure):exec(code,env)
    else:exec(code,env)
    assert requests[-1]['ownership']=='foreground-v1'
    assert smoke.uidump.snapshot(tmp_path,timeout=3).foreground_process is None
    assert 'ownership' not in requests[-1]
    # The same positive control fails if the source scope is disabled.
    mutant=copy.deepcopy(block)
    mutant.items[0].context_expr=ast.Call(func=ast.Name(id='nullcontext',ctx=ast.Load()),args=[],keywords=[])
    env['nullcontext']=nullcontext
    with pytest.raises(AssertionError):
        exec(compile(ast.fix_missing_locations(ast.Module(body=[mutant],type_ignores=[])),
                     '<disabled-scope-mutant>','exec'),env)
    assert 'ownership' not in requests[-1]


def test_query_timeout_keeps_original_bound_without_ordinary_fallback(tmp_path,monkeypatch):
    state,runner,vnc=rig(tmp_path,monkeypatch,case='desktop')
    attempts=[]
    def timeout(*_,timeout):
        attempts.append(timeout);state['now']+=timeout
        raise TimeoutError('qualified request budget')
    monkeypatch.setattr(smoke.uidump,'snapshot',timeout)
    with smoke.uidump.foreground_snapshots():
        with pytest.raises(TimeoutError,match='qualified request budget'):
            smoke._open_finder_path(runner,vnc,tmp_path,('Unix',),private_unix=True)
    assert attempts == [3.0]
    assert state['now']<=60 and not state['events']


@pytest.mark.parametrize('qualified,owner',[(False,'Finder'),(True,'SimpleText')])
def test_terminal_unix_witness_requires_qualified_finder(tmp_path,monkeypatch,qualified,owner):
    state,runner,vnc=rig(tmp_path,monkeypatch,case='desktop')
    monkeypatch.setattr(smoke,'_open_private_unix',lambda *_:None)
    timeouts=[]
    def read(*_,timeout):
        timeouts.append(timeout)
        return snapshot('Unix',qualified=qualified,owner=owner)
    monkeypatch.setattr(smoke.uidump,'snapshot',read)
    record={'status':'LAUNCH_BOUND'}
    with pytest.raises(RuntimeError,match='not actually observed'):
        smoke._witness_private_tiff_unix(runner,vnc,tmp_path,record)
    assert record['status']=='LAUNCH_BOUND' and timeouts==[3.0]
