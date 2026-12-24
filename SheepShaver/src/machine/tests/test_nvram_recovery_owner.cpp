// Reuse the actual synthetic producer/Store fixture, not a second store model.
#include <algorithm>
#define main parent_owner_test_main
#include "test_nvram_launch_owner.cpp"
#undef main
#include "nvram_recovery_owner.h"
#include "nvram_firmware_format.h"
static const RecoveryFileFact &fact(const RecoveryInspection &i,const std::string &name) {
    auto it=std::find_if(i.files.begin(),i.files.end(),[&](const RecoveryFileFact &f){return f.name==name;});CHECK(it!=i.files.end());return *it;
}
static int inherited(Fixture &f){int fd=fcntl(f.lease,F_DUPFD_CLOEXEC,64);CHECK(fd>=64);return fd;}
static void make_existing(Fixture &f,bool later=false) {
    LaunchOwner owner;CHECK(owner.open(f.options())==Error::ok);
    if(later){auto flash=owner.borrow();DurableFlash::FirmwareTicket t;
        CHECK(flash->prepare_firmware_write(100,Bytes{0x42,0},t)==Error::ok&&t);
        auto r=flash->persist_firmware(t);CHECK(r.error()==Error::ok);CHECK(flash->finish_firmware(r)==Error::ok);
        CHECK(flash->acknowledge_firmware(t,true)==Error::ok);}
}
static void hash_anchor_and_readonly() {
    Bytes banks;CHECK(ns_nvram_firmware::format_new_device(ns_nvram_firmware::CreationContext::new_device,1,Bytes(parameter_bytes,0xff),banks)==ns_nvram_firmware::FormatResult::ok);
    Bytes bound(launch_context_digest,launch_context_digest+64);bound.insert(bound.end(),banks.begin(),banks.end());
    CHECK(launch_sha256(bound)==recovery_factory_payload_sha256);
    Fixture f;make_existing(f,true);const auto current=file(f.dir+"/state.v1"),previous=file(f.dir+"/previous.v1"),receipt=file(f.dir+"/creation-committed.json");
    put(f.dir+"/.pending-interrupted","opaque interrupted data");
    ColdRecoveryOwner cold;CHECK(cold.open(f.bundle,inherited(f))==Error::ok);
    std::shared_ptr<const RecoveryInspection> out;CHECK(cold.inspect(out)==Error::ok);
    CHECK(out->current.codec_error==Error::ok&&out->current.decoded->generation==2);
    CHECK(out->previous.codec_error==Error::ok&&out->previous.decoded->generation==1);
    CHECK(out->current.bank_result==ns_nvram_firmware_txn::Result::ok);
    CHECK(out->current.decoded->payload[context_digest_bytes+out->current.selected.bank*0x2000+101]==0);
    CHECK(out->current.identity_matches_intent&&out->current.context_matches_intent);
    CHECK(out->identity_view_matches&&out->creation_view_matches&&out->receipt_matches_policy&&!out->generation_one_checked);
    CHECK(!out->marker_present&&out->marker_error==Error::missing);
    CHECK(fact(*out,".pending-interrupted").sha256==launch_sha256(Bytes{'o','p','a','q','u','e',' ','i','n','t','e','r','r','u','p','t','e','d',' ','d','a','t','a'}));
    const auto epoch=out->owner_epoch;CHECK(epoch.size()==32);
    Store contender;CHECK(contender.open_owned_layout(f.dir,f.intent.id,Layout::core99_parameter_banks)==Error::busy);
    pid_t child=fork();CHECK(child>=0);
    if(!child){Store other;_exit(other.open_owned_layout(f.dir,f.intent.id,Layout::core99_parameter_banks)==Error::busy?0:8);}
    int status;CHECK(waitpid(child,&status,0)==child&&WIFEXITED(status)&&WEXITSTATUS(status)==0);
    CHECK(file(f.dir+"/state.v1")==current&&file(f.dir+"/previous.v1")==previous&&file(f.dir+"/creation-committed.json")==receipt);
    cold.close();CHECK(cold.open(f.bundle,inherited(f))==Error::ok);CHECK(cold.inspect(out)==Error::ok);CHECK(out->owner_epoch!=epoch);
}
static void corrupt_current_still_owned_and_facts_independent() {
    Fixture f;make_existing(f,true);put(f.dir+"/state.v1","corrupt current");
    ColdRecoveryOwner cold;CHECK(cold.open(f.bundle,inherited(f))==Error::ok);
    std::shared_ptr<const RecoveryInspection> out;CHECK(cold.inspect(out)==Error::ok);
    CHECK(out->current.codec_error==Error::invalid&&!out->current.decoded);
    CHECK(out->previous.codec_error==Error::ok&&out->previous.decoded);
    Store contender;CHECK(contender.open_owned_layout(f.dir,f.intent.id,Layout::core99_parameter_banks)==Error::busy);
    CHECK(file(f.dir+"/state.v1")==Bytes({'c','o','r','r','u','p','t',' ','c','u','r','r','e','n','t'}));
    cold.close();CHECK(contender.open_owned_layout(f.dir,f.intent.id,Layout::core99_parameter_banks)==Error::invalid);
    // Host envelope can be valid while client banks are invalid. No defaults.
    Fixture invalid_banks;make_existing(invalid_banks);Bytes raw;
    Bytes payload(launch_context_digest,launch_context_digest+64);payload.resize(parameter_payload_bytes,0);
    CHECK(encode_for_layout(Snapshot{invalid_banks.intent.id,2,payload},Layout::core99_parameter_banks,raw)==Error::ok);put(invalid_banks.dir+"/state.v1",raw);
    CHECK(cold.open(invalid_banks.bundle,inherited(invalid_banks))==Error::ok);CHECK(cold.inspect(out)==Error::ok);
    CHECK(out->current.codec_error==Error::ok&&out->current.banks_checked&&out->current.bank_result==ns_nvram_firmware_txn::Result::invalid_bank);
    CHECK(out->receipt_matches_policy&&out->current.identity_matches_intent);Bytes denied;CHECK(cold.prepare_keep_current(denied)==Error::conflict);CHECK(file(invalid_banks.dir+"/state.v1")==raw);
    cold.close();
    // Valid banks/envelope do not establish genesis lineage at host generation1.
    Fixture lineage;make_existing(lineage,true);Snapshot decoded;
    CHECK(decode_for_layout(file(lineage.dir+"/state.v1"),lineage.intent.id,Layout::core99_parameter_banks,decoded)==Error::ok);
    decoded.generation=1;CHECK(encode_for_layout(decoded,Layout::core99_parameter_banks,raw)==Error::ok);put(lineage.dir+"/state.v1",raw);
    CHECK(cold.open(lineage.bundle,inherited(lineage))==Error::ok);CHECK(cold.inspect(out)==Error::ok);
    CHECK(out->current.codec_error==Error::ok&&out->current.bank_result==ns_nvram_firmware_txn::Result::ok);
    CHECK(out->receipt_matches_policy&&out->generation_one_checked&&!out->generation_one_matches_genesis);CHECK(cold.prepare_keep_current(denied)==Error::conflict);
}
static void substitution_and_unsafe_names() {
    Fixture f;make_existing(f);const auto state=file(f.dir+"/state.v1");
    put(f.bundle+"/victim","victim untouched");CHECK(!symlink((f.bundle+"/victim").c_str(),(f.dir+"/.pending-symlink").c_str()));
    CHECK(!mkfifo((f.dir+"/.pending-fifo").c_str(),0600));
    CHECK(!link((f.bundle+"/victim").c_str(),(f.dir+"/.pending-hardlink").c_str()));
    ColdRecoveryOwner cold;CHECK(cold.open(f.bundle,inherited(f))==Error::ok);
    std::shared_ptr<const RecoveryInspection> out;CHECK(cold.inspect(out)==Error::ok);
    CHECK(fact(*out,".pending-symlink").kind==RecoveryFileKind::symlink&&fact(*out,".pending-symlink").sha256.empty());
    CHECK(fact(*out,".pending-fifo").kind==RecoveryFileKind::other&&fact(*out,".pending-fifo").sha256.empty());
    CHECK(fact(*out,".pending-hardlink").links==2&&fact(*out,".pending-hardlink").read_error==Error::invalid);
    CHECK(file(f.dir+"/state.v1")==state);
    auto sentinel=out;CHECK(!rename((f.dir+"/owner.lock").c_str(),(f.dir+"/old-owner.lock").c_str()));put(f.dir+"/owner.lock","");
    CHECK(cold.inspect(out)==Error::conflict&&out==sentinel);CHECK(cold.inspect(out)==Error::indeterminate);
    CHECK(file(f.bundle+"/victim")==Bytes({'v','i','c','t','i','m',' ','u','n','t','o','u','c','h','e','d'}));
    cold.close();
    Fixture dir;make_existing(dir);CHECK(cold.open(dir.bundle,inherited(dir))==Error::ok);CHECK(cold.inspect(out)==Error::ok);sentinel=out;
    CHECK(!rename(dir.dir.c_str(),(dir.bundle+"/original-state").c_str()));CHECK(!mkdir(dir.dir.c_str(),0700));
    CHECK(cold.inspect(out)==Error::conflict&&out==sentinel);
}
static void missing_metadata_marker_and_limits() {
    Fixture f;ColdRecoveryOwner cold;CHECK(cold.open(f.bundle,inherited(f))==Error::ok);
    std::shared_ptr<const RecoveryInspection> out;CHECK(cold.inspect(out)==Error::ok);CHECK(out->current.codec_error==Error::missing);
    CHECK(file(f.dir+"/state.v1").empty());cold.close();make_existing(f);
    put(f.dir+"/creation.intent.v1","unknown");put(f.bundle+"/"+recovery_marker_name,"partial journal");
    CHECK(cold.open(f.bundle,inherited(f))==Error::ok);CHECK(cold.inspect(out)==Error::ok);
    CHECK(out->intent_error!=Error::ok&&out->current.codec_error==Error::ok&&!out->current.identity_matches_intent);
    CHECK(out->marker_present&&out->marker_error==Error::ok);
    put(f.dir+"/raw-\"\n-name","opaque");CHECK(cold.inspect(out)==Error::ok);const auto json=recovery_inspection_json(*out);
    CHECK(json.find("\"schema\":1")!=std::string::npos&&json.find("7261772d220a2d6e616d65")!=std::string::npos&&json.find("opaque")==std::string::npos);
    int fd=::open((f.dir+"/.pending-oversized").c_str(),O_WRONLY|O_CREAT|O_EXCL,0600);CHECK(fd>=0);
    CHECK(!ftruncate(fd,128+max_payload+1));::close(fd);CHECK(cold.inspect(out)==Error::ok);
    CHECK(!out->within_limits&&!fact(*out,".pending-oversized").within_read_bound);
}

static void archive_roundtrip_and_history() {
    Fixture f;make_existing(f,true);put(f.dir+"/.pending-a",Bytes{0,0x23,0xff,0,0x91});put(f.dir+"/.pending-z","");
    const auto current=file(f.dir+"/state.v1"),previous=file(f.dir+"/previous.v1");
    ColdRecoveryOwner cold;CHECK(cold.open(f.bundle,inherited(f))==Error::ok);Bytes plan;CHECK(cold.prepare_keep_current(plan)==Error::ok);
    RecoveryPlanRecord decoded;CHECK(decode_recovery_plan(plan,decoded)==Error::ok);CHECK(decoded.artifacts.size()==2&&decoded.operation==1);
    CHECK(cold.execute(plan)==Error::ok);CHECK(cold.execute(plan)==Error::conflict);
    CHECK(file(f.dir+"/state.v1")==current&&file(f.dir+"/previous.v1")==previous);
    CHECK(access((f.dir+"/.pending-a").c_str(),F_OK));CHECK(access((f.bundle+"/"+recovery_marker_name).c_str(),F_OK));
    auto root=f.bundle+"/recovery-artifacts/"+decoded.nonce;
    CHECK(file(root+"/objects/0.bytes")==Bytes({0,0x23,0xff,0,0x91}));CHECK(file(root+"/originals/0.bytes")==file(root+"/objects/0.bytes"));
    struct stat original{};CHECK(!stat((root+"/originals/0.bytes").c_str(),&original));CHECK(uint64_t(original.st_ino)==decoded.artifacts[0].inode&&original.st_nlink==1);
    RecoveryHistory h;CHECK(cold.inspect_history(decoded.nonce,h)==Error::ok&&h.archive_valid&&h.completion_valid&&h.current_matches_baseline&&!h.pending_marker&&!h.identity_marker);
    cold.close();CHECK(cold.open(f.bundle,inherited(f))==Error::ok);Bytes resume;CHECK(cold.prepare_resume(decoded.nonce,resume)==Error::ok);CHECK(cold.execute(resume)==Error::ok);cold.close();
    // Real later Store write changes history's current correspondence, never
    // grants rollback or invalidates the already complete immutable archive.
    LaunchOwner owner;CHECK(owner.open(f.options(false))==Error::ok);auto flash=owner.borrow();DurableFlash::FirmwareTicket ticket;
    CHECK(flash->prepare_firmware_write(103,Bytes{0x76},ticket)==Error::ok&&ticket);auto r=flash->persist_firmware(ticket);CHECK(r.error()==Error::ok);CHECK(flash->finish_firmware(r)==Error::ok);CHECK(flash->acknowledge_firmware(ticket,true)==Error::ok);owner.close();
    CHECK(cold.open(f.bundle,inherited(f))==Error::ok);CHECK(cold.inspect_history(decoded.nonce,h)==Error::ok&&h.archive_valid&&h.completion_valid&&!h.current_matches_baseline);
    CHECK(cold.prepare_resume(decoded.nonce,resume)==Error::conflict);
}
static void stale_plans_and_codec() {
    Fixture f;make_existing(f);put(f.dir+"/.pending-a","interrupted");ColdRecoveryOwner cold;CHECK(cold.open(f.bundle,inherited(f))==Error::ok);Bytes wire;CHECK(cold.prepare_keep_current(wire)==Error::ok);
    RecoveryPlanRecord p;CHECK(decode_recovery_plan(wire,p)==Error::ok);Bytes canonical;CHECK(encode_recovery_plan(p,canonical)==Error::ok&&canonical==wire);
    for(size_t i=0;i<wire.size();++i){Bytes bad=wire;bad[i]^=0x80;RecoveryPlanRecord out;CHECK(decode_recovery_plan(bad,out)==Error::invalid);}
    for(size_t i=0;i<wire.size();++i){Bytes short_wire(wire.begin(),wire.begin()+i);RecoveryPlanRecord out;CHECK(decode_recovery_plan(short_wire,out)==Error::invalid);}
    put(f.dir+"/.pending-a","changed");CHECK(cold.execute(wire)==Error::conflict);CHECK(file(f.dir+"/.pending-a")==Bytes({'c','h','a','n','g','e','d'}));
    // Replacing a same-byte canonical inode after prepare still refuses.
    CHECK(cold.prepare_keep_current(wire)==Error::ok);auto identity=file(f.dir+"/identity.json");CHECK(!rename((f.dir+"/identity.json").c_str(),(f.bundle+"/retained-identity.json").c_str()));put(f.dir+"/identity.json",identity);CHECK(cold.execute(wire)==Error::conflict);
    CHECK(cold.prepare_keep_current(wire)==Error::ok);cold.close();CHECK(cold.open(f.bundle,inherited(f))==Error::ok);CHECK(cold.execute(wire)==Error::conflict);
    put(f.dir+"/unknown","opaque");CHECK(cold.prepare_keep_current(wire)==Error::conflict);
}
struct RecoveryFault {
    std::string target;bool crash=false,hit=false;std::vector<std::string> stages;
    static int call(const char *stage,void *arg){auto &f=*static_cast<RecoveryFault*>(arg);std::string name=stage;
        if(name.compare(0,9,"recovery_")==0&&std::find(f.stages.begin(),f.stages.end(),name)==f.stages.end())f.stages.push_back(name);
        if(name!=f.target||f.hit)return 0;f.hit=true;if(f.crash)_exit(97);return 1;}
};
static bool present(const std::string &p){struct stat s{};return !lstat(p.c_str(),&s);}
static void boundary_matrix() {
    std::vector<std::string> stages;
    {Fixture f;make_existing(f,true);put(f.dir+"/.pending-a",Bytes{0,1,0x91,0xff});RecoveryFault fault;
        ColdRecoveryOwner cold;CHECK(cold.open(f.bundle,inherited(f),RecoveryFault::call,&fault)==Error::ok);Bytes plan;CHECK(cold.prepare_keep_current(plan)==Error::ok);CHECK(cold.execute(plan)==Error::ok);stages=fault.stages;}
    unsigned supported=0,unsupported=0;
    for(bool crash:{false,true})for(const auto &stage:stages){
        if(stage=="recovery_verify_baseline")continue;
        Fixture f;make_existing(f,true);const Bytes artifact{0,1,0x91,0xff};put(f.dir+"/.pending-a",artifact);auto current=file(f.dir+"/state.v1"),previous=file(f.dir+"/previous.v1");RecoveryFault fault;fault.target=stage;fault.crash=crash;
        ColdRecoveryOwner cold;CHECK(cold.open(f.bundle,inherited(f),RecoveryFault::call,&fault)==Error::ok);Bytes plan;CHECK(cold.prepare_keep_current(plan)==Error::ok);RecoveryPlanRecord p;CHECK(decode_recovery_plan(plan,p)==Error::ok);
        if(crash){pid_t pid=fork();CHECK(pid>=0);if(!pid){cold.execute(plan);_exit(96);}int status;CHECK(waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&WEXITSTATUS(status)==97);}
        else {CHECK(cold.execute(plan)!=Error::ok&&fault.hit);}
        cold.close();CHECK(file(f.dir+"/state.v1")==current&&file(f.dir+"/previous.v1")==previous);
        const auto root=f.bundle+"/recovery-artifacts/"+p.nonce;
        CHECK((present(f.dir+"/.pending-a")&&file(f.dir+"/.pending-a")==artifact)||(present(root+"/originals/0.bytes")&&file(root+"/originals/0.bytes")==artifact));
        if(present(f.bundle+"/"+recovery_marker_name)||present(f.bundle+"/.nvram-recovery.archive-id")){LaunchOwner owner;CHECK(owner.open(f.options(false))==Error::conflict&&!owner.borrow());}
        CHECK(cold.open(f.bundle,inherited(f))==Error::ok);Bytes resume;Error ready=cold.prepare_resume(p.nonce,resume);
        if(ready==Error::ok){Error result=cold.execute(resume);if(result!=Error::ok)fprintf(stderr,"resume execute failed at %s crash%d\n",stage.c_str(),crash);CHECK(result==Error::ok);++supported;}
        else {++unsupported;}
        CHECK(file(f.dir+"/state.v1")==current&&file(f.dir+"/previous.v1")==previous);
        printf("boundary %s %s: preserved; resume %s\n",crash?"crash":"error",stage.c_str(),ready==Error::ok?"complete":"unsupported preserved");
    }
    CHECK(supported>30&&unsupported>0);printf("Recovery boundaries: %zu stages, %u resumed, %u unsupported preserved\n",stages.size(),supported,unsupported);
}

struct SubstitutionFault {
    Fixture *fixture=nullptr;std::string stage,nonce;bool archive=false,hit=false;
    static int call(const char *name,void *arg){auto &f=*static_cast<SubstitutionFault*>(arg);if(f.hit||f.stage!=name)return 0;f.hit=true;
        if(f.archive){auto root=f.fixture->bundle+"/recovery-artifacts/"+f.nonce;CHECK(!rename(root.c_str(),(root+"-preserved").c_str()));CHECK(!mkdir(root.c_str(),0700));}
        else {auto path=f.fixture->dir+"/.pending-a";auto bytes=file(path);CHECK(!rename(path.c_str(),(f.fixture->bundle+"/substituted-original").c_str()));put(path,bytes);}
        return 0;}
};
static void substitutions_and_complete_inventory() {
    for(bool archive:{false,true}){Fixture f;make_existing(f,true);put(f.dir+"/.pending-a",Bytes{0,0x42,0xff});SubstitutionFault fault;fault.fixture=&f;fault.archive=archive;fault.stage=archive?"recovery_copy_open":"recovery_active_unlink";
        ColdRecoveryOwner cold;CHECK(cold.open(f.bundle,inherited(f),SubstitutionFault::call,&fault)==Error::ok);Bytes wire;CHECK(cold.prepare_keep_current(wire)==Error::ok);RecoveryPlanRecord p;CHECK(decode_recovery_plan(wire,p)==Error::ok);fault.nonce=p.nonce;const auto current=file(f.dir+"/state.v1");
        CHECK(cold.execute(wire)==Error::indeterminate&&fault.hit);CHECK(file(f.dir+"/.pending-a")==Bytes({0,0x42,0xff}));CHECK(file(f.dir+"/state.v1")==current);cold.close();
        CHECK(cold.open(f.bundle,inherited(f))==Error::ok);CHECK(cold.prepare_resume(p.nonce,wire)!=Error::ok);
    }
    Fixture f;make_existing(f,true);put(f.dir+"/.pending-a","interrupted");ColdRecoveryOwner cold;CHECK(cold.open(f.bundle,inherited(f))==Error::ok);Bytes wire;CHECK(cold.prepare_keep_current(wire)==Error::ok);RecoveryPlanRecord p;CHECK(decode_recovery_plan(wire,p)==Error::ok);CHECK(cold.execute(wire)==Error::ok);cold.close();
    auto root=f.bundle+"/recovery-artifacts/"+p.nonce;
    for(const auto &sub:{std::string(""),std::string("objects/"),std::string("originals/")}){
        auto path=root+"/"+sub+"unknown";put(path,"preserve unknown");CHECK(cold.open(f.bundle,inherited(f))==Error::ok);RecoveryHistory h;CHECK(cold.inspect_history(p.nonce,h)==Error::conflict);CHECK(cold.prepare_resume(p.nonce,wire)==Error::conflict);CHECK(file(path)==Bytes({'p','r','e','s','e','r','v','e',' ','u','n','k','n','o','w','n'}));cold.close();CHECK(!unlink(path.c_str()));
    }
    // Archive directory substitution after successful settlement also refuses,
    // even if every copied file byte matches. Its immutable identity binds inodes.
    CHECK(!rename(root.c_str(),(root+"-retained").c_str()));CHECK(!mkdir(root.c_str(),0700));
    CHECK(cold.open(f.bundle,inherited(f))==Error::ok);CHECK(cold.prepare_resume(p.nonce,wire)!=Error::ok);
}
struct ShortRecoveryFault {
    std::string target;unsigned calls=0;
    static int call(const char *name,void *arg){auto &f=*static_cast<ShortRecoveryFault*>(arg);if(f.target!=name)return 0;return ++f.calls==1?-1:1;}
};
static void partial_copy_and_marker_shapes() {
    Fixture f;make_existing(f,true);put(f.dir+"/.pending-a",Bytes{0,0x21,0xff,0,0x42,0x91});ShortRecoveryFault fault;fault.target="recovery_copy_write";
    ColdRecoveryOwner cold;CHECK(cold.open(f.bundle,inherited(f),ShortRecoveryFault::call,&fault)==Error::ok);Bytes wire;CHECK(cold.prepare_keep_current(wire)==Error::ok);RecoveryPlanRecord p;CHECK(decode_recovery_plan(wire,p)==Error::ok);CHECK(cold.execute(wire)==Error::indeterminate);cold.close();
    const auto objects=f.bundle+"/recovery-artifacts/"+p.nonce+"/objects";std::string partial;DIR *dir=opendir(objects.c_str());CHECK(dir);while(auto ent=readdir(dir)){std::string name=ent->d_name;if(name.compare(0,6,".copy-")==0)partial=objects+"/"+name;}closedir(dir);CHECK(!partial.empty()&&file(partial)==Bytes({0,0x21,0xff}));
    CHECK(cold.open(f.bundle,inherited(f))==Error::ok);CHECK(cold.prepare_resume(p.nonce,wire)==Error::ok);CHECK(cold.execute(wire)==Error::ok);CHECK(file(partial)==Bytes({0,0x21,0xff}));cold.close();
    for(const char *marker:{".nvram-recovery.pending",".nvram-recovery.archive-id"})for(bool symlinked:{false,true}){
        Fixture blocked;make_existing(blocked);const auto path=blocked.bundle+"/"+marker;const auto state=file(blocked.dir+"/state.v1");if(symlinked)CHECK(!symlink("missing-target",path.c_str()));else put(path,"partial");
        LaunchOwner owner;CHECK(owner.open(blocked.options(false))==Error::conflict&&!owner.borrow());CHECK(file(blocked.dir+"/state.v1")==state);
    }
}
static void independent_plan_golden() {
    Bytes bytes=file("../../../docs/newworld-boot/fixtures/nvram-recovery-plan-v1.bin");CHECK(bytes.size()==1120);RecoveryPlanRecord p;CHECK(decode_recovery_plan(bytes,p)==Error::ok);
    CHECK(p.nonce==std::string(32,'1')&&p.owner_epoch==std::string(32,'2')&&p.id==std::string(32,'a')&&p.generation==0x0102030405060708ULL);
    CHECK(p.artifacts[0].name==".pending-asymmetric"&&p.artifacts[0].bytes==7&&p.artifacts[0].device==0x1122334455667788ULL&&p.artifacts[0].inode==0x8877665544332211ULL);
    Bytes encoded;CHECK(encode_recovery_plan(p,encoded)==Error::ok&&encoded==bytes);
    Bytes resumed=file("../../../docs/newworld-boot/fixtures/nvram-recovery-resume-v1.bin");CHECK(decode_recovery_plan(resumed,p)==Error::ok&&p.operation==2&&p.original_plan_sha256==launch_sha256(bytes));CHECK(encode_recovery_plan(p,encoded)==Error::ok&&encoded==resumed);
    Fixture f;make_existing(f);ColdRecoveryOwner cold;CHECK(cold.open(f.bundle,inherited(f))==Error::ok);CHECK(cold.execute(bytes)==Error::conflict&&cold.execute(resumed)==Error::conflict);
}

static void library_barrier_refuses_effects_but_allows_cold_facts(){
    for(unsigned barrier:{0u,1u,2u})for(bool dangling:{false,true}){
        char pattern[]="/tmp/ns-library-barrier-XXXXXX";CHECK(mkdtemp(pattern));std::string library=pattern;
        {Fixture f;const auto moved=library+"/fixture.sheepvm";CHECK(!rename(f.bundle.c_str(),moved.c_str()));f.bundle=moved;f.dir=moved+"/nvram-state";make_existing(f,true);put(f.dir+"/.pending-a",Bytes{0,0x42,0xff});const auto current=file(f.dir+"/state.v1");
            ColdRecoveryOwner cold;CHECK(cold.open(f.bundle,inherited(f))==Error::ok);Bytes wire;CHECK(cold.prepare_keep_current(wire)==Error::ok);
            const auto marker=barrier==0?library+"/.library-commit.pending":f.bundle+(barrier==1?"/.profile-migration.pending":"/.storage-transition.pending");if(dangling)CHECK(!symlink("missing-target",marker.c_str()));else put(marker,"partial library transition");
            LaunchOwner owner;CHECK(owner.open(f.options(false))==Error::conflict&&!owner.borrow());std::shared_ptr<const RecoveryInspection> facts;CHECK(cold.inspect(facts)==Error::ok&&facts->current.codec_error==Error::ok);
            CHECK(cold.prepare_keep_current(wire)==Error::conflict);CHECK(cold.execute(wire)==Error::conflict);CHECK(file(f.dir+"/state.v1")==current&&file(f.dir+"/.pending-a")==Bytes({0,0x42,0xff}));CHECK(!unlink(marker.c_str()));
            CHECK(cold.prepare_keep_current(wire)==Error::ok);CHECK(cold.execute(wire)==Error::ok);CHECK(file(f.dir+"/state.v1")==current);
        }CHECK(!rmdir(library.c_str()));
    }
}
int main(int argc,char **argv){
    if(argc==2&&std::string(argv[1])=="--facts-json"){
        Fixture f;make_existing(f);put(f.dir+"/raw-\"\n-name","opaque");ColdRecoveryOwner cold;CHECK(cold.open(f.bundle,inherited(f))==Error::ok);std::shared_ptr<const RecoveryInspection> out;CHECK(cold.inspect(out)==Error::ok);printf("%s\n",recovery_inspection_json(*out).c_str());return 0;
    }
    library_barrier_refuses_effects_but_allows_cold_facts();hash_anchor_and_readonly();corrupt_current_still_owned_and_facts_independent();substitution_and_unsafe_names();missing_metadata_marker_and_limits();archive_roundtrip_and_history();stale_plans_and_codec();substitutions_and_complete_inventory();partial_copy_and_marker_shapes();independent_plan_golden();
    if(argc==1||std::string(argv[1])!="--focused")boundary_matrix();printf("NVRAM cold recovery: ALL PASS (%u checks)\n",checks);return 0;
}
