#include "nvram_launch_owner.h"
#include <cassert>
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <dirent.h>
#include <csignal>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
using namespace ns_nvram;
static unsigned checks;
#define CHECK(x) do { ++checks; assert(x); } while (0)
static Bytes file(const std::string &p) {
    std::ifstream in(p, std::ios::binary); return Bytes(std::istreambuf_iterator<char>(in), {});
}
static void put(const std::string &p, const Bytes &b) {
    std::ofstream out(p, std::ios::binary); out.write(reinterpret_cast<const char *>(b.data()), b.size()); CHECK(bool(out));
}
static void put(const std::string &p, const std::string &s) { put(p, Bytes(s.begin(), s.end())); }
static void remove_owned_tree(const std::string &p) {
    DIR *d = opendir(p.c_str()); if (!d) return;
    while (auto e = readdir(d)) {
        if (!strcmp(e->d_name,".") || !strcmp(e->d_name,"..")) continue;
        std::string child = p+"/"+e->d_name; struct stat st{};
        if (!lstat(child.c_str(),&st) && S_ISDIR(st.st_mode)) remove_owned_tree(child);
        else unlink(child.c_str());
    }
    closedir(d); rmdir(p.c_str());
}
struct Fixture {
    std::string bundle, dir;
    CreationIntent intent{"0123456789abcdef0123456789abcdef", "fedcba9876543210fedcba9876543210", launch_context_digest};
    int lease;
    Fixture() {
        char name[]="/tmp/ns-launch-owner-XXXXXX"; CHECK(mkdtemp(name)); bundle=name; dir=bundle+"/nvram-state";
        CHECK(!mkdir(dir.c_str(),0700));
        lease=::open((bundle+"/.storage.lock").c_str(),O_RDWR|O_CREAT|O_CLOEXEC,0600); CHECK(lease>=0);
        CHECK(!flock(lease,LOCK_EX|LOCK_NB));
        Bytes raw; CHECK(encode_creation_intent(intent,raw)==Error::ok); put(dir+"/creation.intent.v1",raw);
        put(dir+"/identity.json",creation_identity_json(intent)); put(dir+"/creation.json",creation_journal_json(intent));
    }
    LaunchOptions options(bool create=true) {
        LaunchOptions o; o.directory=dir; o.id=intent.id; o.context_sha256=intent.context_sha256;
        if (create) o.create_transaction=intent.transaction;
        o.transition_fd=fcntl(lease,F_DUPFD_CLOEXEC,64); CHECK(o.transition_fd>=64); return o;
    }
    bool busy() {
        int fd=::open((bundle+"/.storage.lock").c_str(),O_RDWR); CHECK(fd>=0);
        bool locked=flock(fd,LOCK_EX|LOCK_NB)!=0; ::close(fd); return locked;
    }
    ~Fixture() { ::close(lease); remove_owned_tree(bundle); }
};
struct Failure { std::string stage; bool crash=false; int result=EIO; };
static int fail(const char *stage, void *p) {
    auto &f=*static_cast<Failure *>(p);
    if(f.stage!=stage) return 0;
    if(f.crash) _exit(77);
    return f.result;
}
static void codec() {
    Fixture f; Bytes raw; CHECK(encode_creation_intent(f.intent,raw)==Error::ok);
    CHECK(raw==file("../../../docs/newworld-boot/fixtures/nvram-creation-intent-v1.bin"));
    // Compare independently retained synthetic JSON with a single read each.
    auto identity=file("../../../docs/newworld-boot/fixtures/nvram-identity-v1.json");
    auto journal=file("../../../docs/newworld-boot/fixtures/nvram-creation-v1.json");
    auto canonical_identity=creation_identity_json(f.intent);
    CHECK(Bytes(canonical_identity.begin(),canonical_identity.end())==identity);
    auto canonical_journal=creation_journal_json(f.intent);
    CHECK(Bytes(canonical_journal.begin(),canonical_journal.end())==journal);
    CreationIntent out{"sentinel","sentinel","sentinel"};
    for(size_t i=0;i<raw.size();++i) { auto bad=raw;bad[i]^=0x80;CHECK(decode_creation_intent(bad,out)!=Error::ok);CHECK(out.id=="sentinel"); }
    for(size_t size=0;size<raw.size();++size) { auto short_record=raw;short_record.resize(size);CHECK(decode_creation_intent(short_record,out)!=Error::ok); }
    auto long_record=raw;long_record.push_back(0);CHECK(decode_creation_intent(long_record,out)!=Error::ok);
    CHECK(decode_creation_intent(raw,out)==Error::ok && out.id==f.intent.id && out.transaction==f.intent.transaction);
    auto context=launch_context(); for(size_t i=0x4000;i<0x8000;++i) context[i]=0;
    CHECK(launch_sha256(context)==launch_context_digest);
}

static void erased_lifecycle() {
    Fixture f; LaunchOwner owner; auto o=f.options();o.erased_genesis=true;
    CHECK(owner.open(o)==Error::ok);CHECK(owner.borrow()->erased_diagnostic());
    CHECK(std::all_of(owner.snapshot()->payload.begin()+context_digest_bytes,
                      owner.snapshot()->payload.end(),[](uint8_t b){return b==0xff;}));
    Bytes view;CHECK(owner.borrow()->firmware_snapshot(view)==Error::ok);
    CHECK(view==Bytes(8192,0xff));auto state=file(f.dir+"/state.v1");owner.close();
    // Reopen preserves erased bytes and policy. Default mode must not adopt it.
    CHECK(owner.open(f.options(false))!=Error::ok);
    o=f.options(false);o.erased_genesis=true;CHECK(owner.open(o)==Error::ok);
    CHECK(owner.borrow()->firmware_snapshot(view)==Error::ok&&view==Bytes(8192,0xff));
    CHECK(file(f.dir+"/state.v1")==state);
    DurableFlash::FirmwareTicket ticket;
    CHECK(owner.borrow()->prepare_firmware_write(0,Bytes{0x42},ticket)==Error::invalid);
    CHECK(!ticket&&owner.borrow()->seal_firmware()!=Error::ok);owner.close();
    CHECK(file(f.dir+"/state.v1")==state); // No invented first OF transaction.
    Fixture formatted;CHECK(owner.open(formatted.options())==Error::ok);owner.close();
    o=formatted.options(false);o.erased_genesis=true;CHECK(owner.open(o)!=Error::ok);
}
static void scalar_parser() {
    std::vector<std::string> valid{"--config","fixture","--nvram-id",std::string(32,'a'),
        "--nvram-context-sha256",launch_context_digest,"--nvram-store-dir","/tmp/fixture/nvram-state",
        "--nvram-transition-fd","64"};
    LaunchOptions o;std::vector<std::string> rest;
    CHECK(parse_launch_options(valid,o,rest)==Error::ok);CHECK(o.create_transaction.empty());
    CHECK(rest==std::vector<std::string>({"--config","fixture"}));
    for(auto badfd:{"3","063","064","+64","-64","2147483648","999999999999999999999"}) {
        auto bad=valid;bad.back()=badfd;CHECK(parse_launch_options(bad,o,rest)!=Error::ok);CHECK(o.transition_fd==64);
    }
    auto duplicate=valid;duplicate.insert(duplicate.end(),{"--nvram-id",std::string(32,'b')});CHECK(parse_launch_options(duplicate,o,rest)!=Error::ok);
    auto unknown=valid;unknown.insert(unknown.end(),{"--nvram-unknown","value"});CHECK(parse_launch_options(unknown,o,rest)!=Error::ok);
    valid.insert(valid.end(),{"--nvram-create-transaction",std::string(32,'b')});
    CHECK(parse_launch_options(valid,o,rest)==Error::ok && o.create_transaction==std::string(32,'b'));
    CHECK(parse_launch_options({"--config","fixture"},o,rest)==Error::missing);
    CHECK(parse_launch_options({"--nvram-id"},o,rest)==Error::invalid);
}
static void lifecycle() {
    Fixture f; LaunchOwner owner;
    CHECK(owner.open(f.options())==Error::ok); CHECK(owner.borrow()); CHECK(owner.snapshot()->generation==1);
    const Bytes genesis=file(f.dir+"/state.v1"), receipt=file(f.dir+"/creation-committed.json");
    Store competing; CHECK(competing.open_owned_layout(f.dir,f.intent.id,Layout::core99_parameter_banks)==Error::busy);
    CHECK(f.busy()); owner.close(); CHECK(f.busy());
    CHECK(owner.open(f.options(false))==Error::ok); CHECK(file(f.dir+"/creation-committed.json")==receipt);
    // A later generation is actual Store data, not the genesis receipt's hash.
    auto flash=owner.borrow(); DurableFlash::FirmwareTicket ticket;
    CHECK(flash->prepare_firmware_write(100,Bytes{0x42},ticket)==Error::ok && ticket);
    auto saved=flash->persist_firmware(ticket); CHECK(saved.error()==Error::ok);
    CHECK(flash->finish_firmware(saved)==Error::ok); CHECK(flash->acknowledge_firmware(ticket,true)==Error::ok);
    owner.close(); CHECK(owner.open(f.options(false))==Error::ok); CHECK(owner.snapshot()->generation==2);
    CHECK(file(f.dir+"/creation-committed.json")==receipt);
    const auto current_snapshot=owner.snapshot();owner.close();
    const auto later=file(f.dir+"/state.v1"); CHECK(later!=genesis);
    // Real valid envelope and firmware banks, but an impossible genesis lineage:
    // its host generation is one while payload is from the later committed write.
    Bytes divergent;
    CHECK(encode_for_layout(Snapshot{f.intent.id,1,current_snapshot->payload},Layout::core99_parameter_banks,divergent)==Error::ok);
    put(f.dir+"/state.v1",divergent);
    CHECK(owner.open(f.options(false))==Error::identity);CHECK(!owner.borrow());
    CHECK(file(f.dir+"/state.v1")==divergent);
    CHECK(file(f.dir+"/creation-committed.json")==receipt);
    put(f.dir+"/state.v1",later);
    CHECK(!unlink((f.dir+"/creation-committed.json").c_str()));
    CHECK(owner.open(f.options())==Error::conflict); CHECK(file(f.dir+"/state.v1")==later); CHECK(!owner.borrow());
    put(f.dir+"/creation-committed.json",receipt); CHECK(!unlink((f.dir+"/state.v1").c_str()));
    CHECK(!unlink((f.dir+"/previous.v1").c_str()));
    CHECK(owner.open(f.options())==Error::conflict); CHECK(file(f.dir+"/state.v1").empty());
}
static void refusals() {
    // A reset barrier blocks the engine even when a caller bypasses app admission.
    // Partial files and dangling links both denote unsettled ownership, not absence.
    for(bool dangling:{false,true}) {
        Fixture f; auto before=file(f.dir+"/creation.intent.v1");
        auto marker=f.bundle+"/.nvram-reset.pending";
        if(dangling) CHECK(!symlink("missing",marker.c_str()));
        else put(marker,"partial reset plan");
        LaunchOwner owner;CHECK(owner.open(f.options())==Error::conflict);
        CHECK(!owner.borrow());CHECK(file(f.dir+"/state.v1").empty());
        CHECK(file(f.dir+"/creation.intent.v1")==before);
    }

    for(auto artifact:{".pending-orphan","unknown",".creation-committed.pending","previous.v1"}) {
        Fixture f;put(f.dir+"/"+artifact,"preserved");LaunchOwner owner;
        CHECK(owner.open(f.options())!=Error::ok);CHECK(file(f.dir+"/"+artifact)==Bytes({'p','r','e','s','e','r','v','e','d'}));
        CHECK(file(f.dir+"/state.v1").empty());CHECK(!owner.borrow());
    }
    Fixture f;LaunchOwner owner;
    auto o=f.options();o.id=std::string(32,'a');CHECK(owner.open(o)==Error::identity);
    o=f.options();o.create_transaction=std::string(32,'a');CHECK(owner.open(o)==Error::identity);
    o=f.options();o.context_sha256=std::string(64,'a');CHECK(owner.open(o)==Error::identity);
    auto view=file(f.dir+"/identity.json");put(f.dir+"/identity.json","{}");CHECK(owner.open(f.options())==Error::identity);put(f.dir+"/identity.json",view);
    CHECK(owner.open(f.options(false))==Error::conflict);CHECK(file(f.dir+"/state.v1").empty());
    CHECK(owner.open(f.options())==Error::ok);owner.close();
    auto good=file(f.dir+"/state.v1");put(f.dir+"/state.v1","corrupt");CHECK(owner.open(f.options())!=Error::ok);
    CHECK(file(f.dir+"/state.v1")==Bytes({'c','o','r','r','u','p','t'}));put(f.dir+"/state.v1",good);
    auto receipt=file(f.dir+"/creation-committed.json");put(f.dir+"/creation-committed.json","{}");CHECK(owner.open(f.options())==Error::identity);
    CHECK(file(f.dir+"/state.v1")==good);put(f.dir+"/creation-committed.json",receipt);
    // Unlocked same inode is not an inherited lock authority.
    Fixture unlocked;::close(unlocked.lease);unlocked.lease=::open((unlocked.bundle+"/.storage.lock").c_str(),O_RDWR|O_CLOEXEC);
    CHECK(owner.open(unlocked.options())==Error::busy);CHECK(file(unlocked.dir+"/state.v1").empty());
    Fixture wrong;auto wrong_fd=wrong.options();wrong_fd.directory=f.dir;CHECK(owner.open(wrong_fd)==Error::identity);
    CHECK(owner.refused_check()&&!strcmp(owner.refused_check(),"transition-fd-not-storage-lock"));
}
// #81: the inherited transition descriptor is the admission authority, and each refusal names
// its check. Positive control: the handoff the creator and `sheep boot` relay (a dedicated
// FD >= 64 that IS the bundle's held .storage.lock) is admitted with no refused check.
// Negative controls: the shapes a broken launcher relay produces are refused, each by name: a
// number that was closed on the way (`make e2e` before #81: ns_flock spawned close_fds=True), an
// open FD naming another file, and a number below the dedicated range.
static void transition_handoff() {
    {
        Fixture f;LaunchOwner owner;
        CHECK(owner.open(f.options())==Error::ok);CHECK(owner.borrow());CHECK(!owner.refused_check());
    }
    {
        Fixture f;LaunchOwner owner;auto o=f.options();::close(o.transition_fd); // relay dropped it
        CHECK(owner.open(o)==Error::identity);CHECK(!owner.borrow());
        CHECK(owner.refused_check()&&!strcmp(owner.refused_check(),"transition-fd-not-open"));
        CHECK(file(f.dir+"/state.v1").empty()); // refusal formats nothing
        CHECK(f.busy()); // the caller's own lease is untouched
    }
    {
        // A regular single-link file, so the refusal comes from the dev/inode comparison
        // itself, not from the S_ISREG or link-count guards.
        Fixture f;LaunchOwner owner;auto o=f.options();::close(o.transition_fd);
        const std::string other_path=f.bundle+"/not-the-lock";put(other_path,"x");
        int other=::open(other_path.c_str(),O_RDWR|O_CLOEXEC);CHECK(other>=0);
        struct stat st{};CHECK(!fstat(other,&st)&&S_ISREG(st.st_mode)&&st.st_nlink==1);
        o.transition_fd=fcntl(other,F_DUPFD_CLOEXEC,64);::close(other);CHECK(o.transition_fd>=64);
        CHECK(owner.open(o)==Error::identity);
        CHECK(owner.refused_check()&&!strcmp(owner.refused_check(),"transition-fd-not-storage-lock"));
    }
    {
        // Precondition, not a skip: the fixture's own lease is a low descriptor, so it must
        // be refused by range before any lock check runs.
        Fixture f;LaunchOwner owner;auto o=f.options();::close(o.transition_fd);o.transition_fd=f.lease;
        CHECK(f.lease>=0&&f.lease<64);
        CHECK(owner.open(o)==Error::invalid);
        CHECK(owner.refused_check()&&!strcmp(owner.refused_check(),"transition-fd-range"));
        // A later admitted open clears the previous refusal name.
        CHECK(owner.open(f.options())==Error::ok);CHECK(!owner.refused_check());
    }
    CHECK(!strcmp(launch_error_name(Error::identity),"identity"));
}
static void failures_and_crashes() {
    for(auto stage:{"owner_receipt_open","owner_receipt_write","owner_receipt_sync","owner_receipt_link",
                   "owner_receipt_directory_sync","owner_receipt_unlink","owner_receipt_cleanup_sync"}) {
        for(bool crash:{false,true}) {
            Fixture f;Failure failure;failure.stage=stage;failure.crash=crash;
            if(crash) {
                pid_t child=fork();CHECK(child>=0);
                if(!child) { LaunchOwner owner;owner.open(f.options(),fail,&failure);_exit(99); }
                int status;CHECK(waitpid(child,&status,0)==child);CHECK(WIFEXITED(status)&&WEXITSTATUS(status)==77);
            } else { LaunchOwner owner;CHECK(owner.open(f.options(),fail,&failure)!=Error::ok);CHECK(!owner.borrow()); }
            auto committed=file(f.dir+"/state.v1");CHECK(!committed.empty());
            const bool pending=access((f.dir+"/.creation-committed.pending").c_str(),F_OK)==0;
            LaunchOwner retry;
            if(pending) CHECK(retry.open(f.options())!=Error::ok);
            else CHECK(retry.open(f.options())==Error::ok); // exact genesis recovery, or durable final link + completed cleanup
            CHECK(file(f.dir+"/state.v1")==committed);
        }
    }

    for(auto stage:{"write","file-sync","rename","directory-sync","read"}) {
        for(bool crash:{false,true}) {
            Fixture f;Failure failure;failure.stage=stage;failure.crash=crash;
            if(crash) {
                pid_t child=fork();CHECK(child>=0);
                if(!child) {LaunchOwner owner;owner.open(f.options(),fail,&failure);_exit(99);}
                int status;CHECK(waitpid(child,&status,0)==child);CHECK(WIFEXITED(status)&&WEXITSTATUS(status)==77);
            } else {LaunchOwner owner;CHECK(owner.open(f.options(),fail,&failure)!=Error::ok);CHECK(!owner.borrow());}
            CHECK(file(f.dir+"/creation-committed.json").empty());
            const auto before=file(f.dir+"/state.v1");
            bool pending=false;DIR *dir=opendir(f.dir.c_str());CHECK(dir);
            while(auto entry=readdir(dir)) if(!strncmp(entry->d_name,".pending-",9)) pending=true;
            closedir(dir);LaunchOwner retry;const auto result=retry.open(f.options());
            if(pending) CHECK(result!=Error::ok);else CHECK(result==Error::ok);
            if(!before.empty()) CHECK(file(f.dir+"/state.v1")==before);
        }
    }
    Fixture f;Failure short_io;short_io.stage="owner_receipt_write";short_io.result=-1;LaunchOwner owner;
    CHECK(owner.open(f.options(),fail,&short_io)==Error::ok);owner.close();
    short_io.stage="owner_read";CHECK(owner.open(f.options(false),fail,&short_io)==Error::ok);
}

static volatile sig_atomic_t helper_stop;
static void stop_helper(int) { helper_stop=1; }
static int helper(int argc,char **argv) {
    std::vector<std::string> args;
    for(int i=1;i<argc;++i) if(strcmp(argv[i],"--launch-owner-helper")) args.push_back(argv[i]);
    LaunchOptions options;std::vector<std::string> rest;
    if(parse_launch_options(args,options,rest)!=Error::ok) return 81;
    LaunchOwner owner;if(owner.open(options)!=Error::ok) return 82;
    const char *control=getenv("NS_NVRAM_TEST_CONTROL_DIR");if(!control) return 83;
    const std::string dir(control);
    signal(SIGTERM,stop_helper);signal(SIGINT,stop_helper);
    int count=1;
    if(access((dir+"/ready1.pid").c_str(),F_OK)==0) count=2;
    put(dir+"/ready"+std::to_string(count)+".pid",std::to_string(getpid()));
    puts("PowerPC CPU emulator by standalone-launch-owner-fixture");fflush(stdout);
    if(getenv("NS_NVRAM_TEST_RESTART_ONCE") && count==1) return 75;
    while(!helper_stop && access((dir+"/release").c_str(),F_OK)!=0) usleep(10000);
    return 0;
}
int main(int argc,char **argv) {
    for(int i=1;i<argc;++i) if(!strcmp(argv[i],"--launch-owner-helper")) return helper(argc,argv);
    codec();scalar_parser();erased_lifecycle();lifecycle();refusals();transition_handoff();failures_and_crashes();printf("NVRAM launch owner: ALL PASS (%u checks)\n",checks);
    return 0;
}
