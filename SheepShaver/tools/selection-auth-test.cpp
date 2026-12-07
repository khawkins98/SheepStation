static void selection_reset() {
    reset();memset(&s_selection,0,sizeof(s_selection));memset(&s_selection_snapshot,0,sizeof(s_selection_snapshot));
    s_selection_state=-1;s_selection_owner_ready=0;s_vm_cont={};s_vm_cont_state=1;
    memcpy(selection_rom,ns_selection_pin,256);memcpy(selection_emu,ns_selection_pin,256);
    setenv("NS_UI_SELECTION","1",1);ns_selection_arm(getenv("NS_UI_SELECTION"));assert(s_selection_state==1);
}
static void selection_controls() {
    selection_reset();powerpc_registers r={};r.gpr[24]=0x500049e0;r.gpr[1]=0x2000;
    ns_selection_census();uint64_t t=ns_selection_before(&r,0x68001000,0xb01d0af0,1);
    assert(t && s_selection.events[0].admitted);ram[0xaf1]=10;
    ns_selection_after(t,&r,0x68001004,1);
    assert(s_selection.events[0].pairs[0].state==1 && s_selection.events[0].has_change);
    assert(s_selection.events[0].pairs[0].before.af0.value==0 && s_selection.events[0].pairs[0].after.af0.value==10);
    assert(s_selection.events[0].changed.saved.status==NS_UI_OK);
    r.gpr[24]=0x50004b00;
    for(unsigned i=0;i<32;++i){t=ns_selection_before(&r,0x68001000,0x60000000,1);ns_selection_after(t,&r,0x68001004,1);}
    assert(!s_selection.active && s_selection.events[0].end==1 && s_selection.events[0].n==33);
    selection_reset();selection_emu[4]^=1;r.gpr[24]=0x500049e0;
    assert(!ns_selection_before(&r,0x68001000,0x60000000,1));assert(s_selection.rejected==1 && !s_selection.active);
    selection_reset();t=ns_selection_before(&r,0x68001000,0x60000000,1);
    uint64_t nested=ns_selection_before(&r,0x68001010,0x60000000,2);
    ns_selection_after(nested,&r,0x68001014,2);ns_selection_after(t,&r,0x68001004,1);
    assert(s_selection.invalid_pairs==2 && s_selection.events[0].pairs[0].state==2);
    selection_reset();t=ns_selection_before(&r,0x68001000,0x60000000,1);copy_bad=1;
    ns_selection_after(t,&r,0x68001004,1);assert(s_selection.events[0].pairs[0].after.af0.status==NS_UI_READ_FAILED && !s_selection.events[0].has_change);copy_bad=0;
    selection_reset();r.gpr[24]=0x50010000;ns_selection_before(&r,0x68001000,0x60000000,1);
    assert(s_selection.exact[0]==1 && !s_selection.n);
    selection_reset();r.gpr[24]=0x500049e0;
    for(unsigned i=0;i<NS_SELECTION_STEPS;++i){t=ns_selection_before(&r,0x68001000,0x60000000,1);if(i==1)ram[0xaf1]=10;ns_selection_after(t,&r,0x68001004,1);}
    assert(!s_selection.active && s_selection.events[0].end==2 && s_selection.events[0].first_change==1);
    // Fill the real formatter to its fixed capacity; no 216-byte timeout report is a bound.
    for(unsigned i=1;i<NS_SELECTION_EVENTS;++i)s_selection.events[i]=s_selection.events[0];
    s_selection.n=NS_SELECTION_EVENTS;
    for(unsigned i=0;i<NS_SELECTION_EVENTS;++i) {
        NsSelectionEvent &e=s_selection.events[i];e.ordinal=e.ns=e.anchors=e.cont_witness=e.cont_losses=UINT64_MAX;e.previous_n=64;
        for(unsigned j=0;j<64;++j)memset(&e.previous[j],255,sizeof(e.previous[j]));
        for(unsigned j=0;j<e.n;++j){NsSelectionPair &p=e.pairs[j];p.token=p.owner=UINT64_MAX;p.route=UINT32_MAX;
            memset(&p.before,255,sizeof(p.before));memset(&p.after,255,sizeof(p.after));p.state=1;}
    }
    s_selection.marks_n=8;memset(s_selection.marks,255,sizeof(s_selection.marks));
    output.clear();ns_selection_report(&s_selection);
    assert(sizeof(s_selection)<3*1024*1024 && output.size()<12*1024*1024);
    printf("selection bounds state=%zu output=%zu\n",sizeof(s_selection),output.size());
    selection_reset();t=ns_selection_before(&r,0x68001000,0x60000000,1);
    s_selection_snapshot.state=1;ns_selection_snapshot_poll();assert(s_selection_snapshot.value.events[0].pairs[0].state==0);
    s_selection.events[0].pairs[0].state=2;output.clear();ns_selection_summary();
    assert(output.find("state=0 state_codes")!=std::string::npos && output.find("[SELECTION] END")!=std::string::npos);
    selection_reset();wait_real=1;output.clear();std::thread reporter([]{ns_selection_summary();});reporter.join();
    assert(output.find("UNAVAILABLE")!=std::string::npos && output.find("[SELECTION] BEGIN")==std::string::npos);
    // A late CPU copy cannot retroactively turn the refused report into evidence.
    ns_selection_snapshot_poll();assert(s_selection_snapshot.state==2);
    selection_reset();clock_bad=1;s_selection_snapshot.state=1;ns_selection_snapshot_poll();
    assert(s_selection_snapshot.state==3 && !s_selection_snapshot.value.snapshot_ns);
    output.clear();ns_selection_summary();assert(output.find("UNAVAILABLE")!=std::string::npos);clock_bad=0;
    selection_reset();clock_bad=1;t=ns_selection_before(&r,0x68001000,0x60000000,1);
    assert(!t && s_selection.events[0].end==5 && !s_selection.events[0].clock_ok);clock_bad=0;
    selection_reset();t=ns_selection_before(&r,0x68001000,0x60000000,1,0);
    ns_selection_after(t,&r,0x68001004,1,1);
    assert(s_selection.events[0].pairs[0].state==3 && s_selection.events[0].invalid_pairs==1);
    selection_reset();t=ns_selection_before(&r,0x68001000,0x60000000,1);
    powerpc_registers other=r;ns_selection_after(t,&other,0x68001004,1);
    assert(s_selection.events[0].pairs[0].state==3 && s_selection.events[0].invalid_pairs==1);
    selection_reset();for(unsigned i=0;i<65;++i){r.gpr[24]=0x50010000+i*2;ns_selection_before(&r,0x68001000,0x60000000,1);}
    assert(s_selection.ring_overwrites==1);
    selection_reset();s_selection_state=-1;setenv("NS_UI_SELECTION","0",1);unsigned old_reads=reads;ns_selection_arm(getenv("NS_UI_SELECTION"));
    assert(!ns_selection_before(&r,0x68001000,0x60000000,1) && reads==old_reads);
    selection_reset();s_selection_state=-1;s_ui_auth_state=0;output.clear();ns_selection_arm("1");
    assert(s_selection_state==0 && output.find("UNARMABLE")!=std::string::npos);
    selection_reset();s_selection_state=-1;s_vm_cont_state=0;output.clear();ns_selection_arm("1");
    assert(s_selection_state==0 && output.find("UNARMABLE")!=std::string::npos);
    puts("selection-auth: PASS");
}
