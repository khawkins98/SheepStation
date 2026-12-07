#include "nvram_recovery_owner.h"
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sstream>
#include <locale>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
namespace ns_nvram {
const char recovery_marker_name[] = ".nvram-recovery.pending";
// Hash-only policy anchor, not default bytes. Independent tests bind it to the
// actual version-one producer; recovery NEVER calls the formatter or repairs data.
const char recovery_factory_payload_sha256[] = "8f3967939fbfc336f8c687b66af458fb3f6bf2dc7039369eadc3b0e227a711f3";
static bool regular_one(const struct stat &s) { return S_ISREG(s.st_mode) && s.st_nlink == 1; }
static bool same(const struct stat &a, const struct stat &b) {
    return a.st_dev == b.st_dev && a.st_ino == b.st_ino && a.st_size == b.st_size && a.st_nlink == b.st_nlink;
}
static bool same_modified(const struct stat &a, const struct stat &b) {
#ifdef __APPLE__
    return a.st_mtimespec.tv_sec==b.st_mtimespec.tv_sec && a.st_mtimespec.tv_nsec==b.st_mtimespec.tv_nsec;
#else
    return a.st_mtim.tv_sec==b.st_mtim.tv_sec && a.st_mtim.tv_nsec==b.st_mtim.tv_nsec;
#endif
}
static Error random_hex(std::string &out) {
    int fd=::open("/dev/urandom",O_RDONLY|O_CLOEXEC);if(fd<0)return Error::io;
    uint8_t bytes[16];size_t pos=0;
    while(pos<sizeof(bytes)) {ssize_t n=::read(fd,bytes+pos,sizeof(bytes)-pos);if(n<0&&errno==EINTR)continue;
        if(n<=0){::close(fd);return Error::io;}pos+=size_t(n);}
    ::close(fd);static const char hex[]="0123456789abcdef";std::string value;
    for(auto byte:bytes){value+=hex[byte>>4];value+=hex[byte&15];}out.swap(value);return Error::ok;
}
void ColdRecoveryOwner::close() {
    healthy_=false;epoch_.clear();issued_.clear();
    for(int fd:{lock_,directory_,bundle_,transition_}) if(fd>=0)::close(fd);
    lock_=directory_=bundle_=transition_=-1; // Never LOCK_UN on a shared description.
}
Error ColdRecoveryOwner::validate_library_settled() const {
    for (const char *name : {".nvram-reset.pending", ".profile-migration.pending", ".storage-transition.pending"}) {
        struct stat marker{};
        if (!fstatat(bundle_, name, &marker, AT_SYMLINK_NOFOLLOW)) return Error::conflict;
        if (errno != ENOENT) return Error::io;
    }
    int library=openat(bundle_,"..",O_RDONLY|O_DIRECTORY|O_CLOEXEC);if(library<0)return Error::io;
    struct stat marker{};const bool present=!fstatat(library,".library-commit.pending",&marker,AT_SYMLINK_NOFOLLOW);
    const int saved=errno;::close(library);if(present)return Error::conflict;return saved==ENOENT?Error::ok:Error::io;
}
Error ColdRecoveryOwner::validate_ownership() {
    if(!healthy_)return Error::indeterminate;
    struct stat held{},named{};
    bool good=!fstat(transition_,&held)&&regular_one(held)&&held.st_dev==transition_device_&&held.st_ino==transition_inode_ &&
        !fstatat(bundle_,".storage.lock",&named,AT_SYMLINK_NOFOLLOW)&&regular_one(named)&&same(held,named);
    good=good&&!fstat(directory_,&held)&&S_ISDIR(held.st_mode)&&held.st_dev==directory_device_&&held.st_ino==directory_inode_ &&
        !fstatat(bundle_,"nvram-state",&named,AT_SYMLINK_NOFOLLOW)&&S_ISDIR(named.st_mode)&&held.st_dev==named.st_dev&&held.st_ino==named.st_ino;
    good=good&&!fstat(lock_,&held)&&regular_one(held)&&held.st_dev==lock_device_&&held.st_ino==lock_inode_ &&
        !fstatat(directory_,"owner.lock",&named,AT_SYMLINK_NOFOLLOW)&&regular_one(named)&&same(held,named);
    if(!good){healthy_=false;return Error::conflict;}return Error::ok;
}
Error ColdRecoveryOwner::open(const std::string &path,int fd,Fault f,void *arg) {
    close();fault_=f;arg_=arg;
    if(fd<64)return Error::invalid;transition_=fd;
    auto refuse=[this](Error e){close();return e;};
    if(path.empty()||path[0]!='/'||path.find('\0')!=std::string::npos)return refuse(Error::invalid);
    bundle_=::open(path.c_str(),O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
    if(bundle_<0)return refuse(Error::io);
    int probe=openat(bundle_,".storage.lock",O_RDWR|O_NOFOLLOW|O_CLOEXEC);
    struct stat held{},named{};
    bool matches=probe>=0&&!fstat(probe,&named)&&!fstat(fd,&held)&&regular_one(named)&&regular_one(held)&&same(held,named);
    if(!matches){if(probe>=0)::close(probe);return refuse(Error::identity);}
    bool busy=flock(probe,LOCK_EX|LOCK_NB)!=0&&(errno==EWOULDBLOCK||errno==EAGAIN);::close(probe);
    if(!busy||flock(fd,LOCK_EX|LOCK_NB))return refuse(Error::busy);
    transition_device_=held.st_dev;transition_inode_=held.st_ino;
    int flags=fcntl(fd,F_GETFD);if(flags<0||fcntl(fd,F_SETFD,flags|FD_CLOEXEC)<0)return refuse(Error::io);
    directory_=openat(bundle_,"nvram-state",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
    if(directory_<0)return refuse(errno==ENOENT?Error::missing:Error::io);
    if(fstat(directory_,&held)||!S_ISDIR(held.st_mode))return refuse(Error::invalid);
    directory_device_=held.st_dev;directory_inode_=held.st_ino;
    lock_=openat(directory_,"owner.lock",O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC,0600);
    if(lock_<0||fstat(lock_,&held)||!regular_one(held))return refuse(Error::invalid);
    if(flock(lock_,LOCK_EX|LOCK_NB))return refuse(Error::busy);
    lock_device_=held.st_dev;lock_inode_=held.st_ino;
    Error e=random_hex(epoch_);if(e!=Error::ok)return refuse(e);
    healthy_=true;e=validate_ownership();if(e!=Error::ok)return refuse(e);return Error::ok;
}
RecoveryFileFact ColdRecoveryOwner::read_file(const std::string &name,size_t limit,Bytes &out,size_t &budget) const {
    RecoveryFileFact fact;fact.name=name;struct stat named{},held{},end{},again{};
    if(fstatat(directory_,name.c_str(),&named,AT_SYMLINK_NOFOLLOW)) {fact.read_error=errno==ENOENT?Error::missing:Error::io;return fact;}
    fact.device=named.st_dev;fact.inode=named.st_ino;fact.links=named.st_nlink;fact.bytes=named.st_size<0?0:uint64_t(named.st_size);
    if(S_ISLNK(named.st_mode))fact.kind=RecoveryFileKind::symlink;
    else if(S_ISDIR(named.st_mode))fact.kind=RecoveryFileKind::directory;
    else if(S_ISREG(named.st_mode))fact.kind=RecoveryFileKind::regular;
    else fact.kind=RecoveryFileKind::other;
    if(named.st_size<0||uint64_t(named.st_size)>limit||uint64_t(named.st_size)>budget){fact.within_read_bound=false;fact.read_error=Error::invalid;return fact;}
    if(!regular_one(named)){fact.read_error=Error::invalid;return fact;}
    int fd=openat(directory_,name.c_str(),O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC);
    if(fd<0){fact.read_error=Error::io;return fact;}
    if(fstat(fd,&held)||!regular_one(held)||!same(named,held)||!same_modified(named,held)){::close(fd);fact.read_error=Error::conflict;return fact;}
    Bytes data(size_t(held.st_size));size_t pos=0;
    while(pos<data.size()){
        int f=fault("cold_read");ssize_t n=f>0?-1:(f==-2 ? 0 : ::read(fd,data.data()+pos,f==-1?std::min(size_t(3),data.size()-pos):data.size()-pos));
        if(n<0&&f==0&&errno==EINTR)continue;
        if(n<=0){::close(fd);fact.read_error=Error::io;return fact;}pos+=size_t(n);
    }
    uint8_t extra;ssize_t n;do{n=::read(fd,&extra,1);}while(n<0&&errno==EINTR);
    const int seam=fault("cold_read_complete");
    bool stable=n==0&&seam==0&&!fstat(fd,&end)&&same(held,end)&&same_modified(held,end)&&
        !fstatat(directory_,name.c_str(),&again,AT_SYMLINK_NOFOLLOW)&&same(held,again)&&same_modified(held,again);
    ::close(fd);if(!stable){fact.read_error=Error::conflict;return fact;}
    fact.sha256=launch_sha256(data);fact.read_error=Error::ok;budget-=data.size();out.swap(data);return fact;
}
static RecoverySnapshotFact snapshot_fact(const Bytes &bytes,const CreationIntent *intent) {
    RecoverySnapshotFact fact;
    if(bytes.size()<64){fact.codec_error=Error::invalid;return fact;}
    // Self-declared identity is ONLY decoder input. Full codec verifies padding,
    // version/layout/digest; authority still requires independent intent matching.
    auto end=std::find(bytes.begin()+32,bytes.begin()+64,0);
    const std::string declared(bytes.begin()+32,end);Snapshot snapshot;
    fact.codec_error=decode_for_layout(bytes,declared,Layout::core99_parameter_banks,snapshot);
    if(fact.codec_error!=Error::ok)return fact;
    fact.decoded=std::make_shared<const Snapshot>(std::move(snapshot));
    if(intent){fact.identity_matches_intent=fact.decoded->identity==intent->id;
        fact.context_matches_intent=std::equal(intent->context_sha256.begin(),intent->context_sha256.end(),fact.decoded->payload.begin());}
    Bytes banks(fact.decoded->payload.begin()+context_digest_bytes,fact.decoded->payload.end());
    fact.banks_checked=true;fact.bank_result=ns_nvram_firmware_txn::select(banks,fact.selected);return fact;
}
Error ColdRecoveryOwner::inspect(std::shared_ptr<const RecoveryInspection> &out) {
    Error e=validate_ownership();if(e!=Error::ok)return e;
    int stream=openat(directory_,".",O_RDONLY|O_DIRECTORY|O_CLOEXEC);if(stream<0)return Error::io;
    DIR *dir=fdopendir(stream);if(!dir){::close(stream);return Error::io;}
    std::vector<std::string> names;errno=0;
    while(auto entry=readdir(dir)) {std::string name(entry->d_name);if(name=="."||name=="..")continue;
        names.push_back(name);if(names.size()>80){closedir(dir);return Error::invalid;}}
    const int enumeration_errno=errno;closedir(dir);if(enumeration_errno)return Error::io;
    std::sort(names.begin(),names.end());
    auto result=std::make_shared<RecoveryInspection>();result->owner_epoch=epoch_;
    struct stat marker{};
    if(!fstatat(bundle_,recovery_marker_name,&marker,AT_SYMLINK_NOFOLLOW)){result->marker_present=true;result->marker_error=Error::ok;}
    else result->marker_error=errno==ENOENT?Error::missing:Error::io;
    if(!fstatat(bundle_,".nvram-recovery.archive-id",&marker,AT_SYMLINK_NOFOLLOW))result->identity_marker_present=true;
    else if(errno!=ENOENT)return Error::io;
    std::map<std::string,Bytes> contents;size_t budget=64*1024*1024;
    // Metadata/current first so an oversized orphan cannot hide canonical facts.
    const std::vector<std::string> canonical{"creation.intent.v1","identity.json","creation.json","creation-committed.json","state.v1","previous.v1","owner.lock"};
    std::vector<std::string> ordered=canonical;
    size_t artifacts=0;for(const auto &name:names)if(std::find(canonical.begin(),canonical.end(),name)==canonical.end()){ordered.push_back(name);++artifacts;}
    if(artifacts>64)result->within_limits=false;
    for(const auto &name:ordered){Bytes data;const bool store=name=="state.v1"||name=="previous.v1";
        const bool meta=std::find(canonical.begin(),canonical.end(),name)!=canonical.end();
        auto fact=read_file(name,store?128+max_payload:(meta?16384:128+max_payload),data,budget);
        if(fact.read_error==Error::ok)contents.emplace(name,std::move(data));
        if(!fact.within_read_bound)result->within_limits=false;
        result->files.push_back(std::move(fact));}
    auto intent_it=contents.find("creation.intent.v1");
    if(intent_it!=contents.end())result->intent_error=decode_creation_intent(intent_it->second,result->intent);
    const CreationIntent *intent=result->intent_error==Error::ok?&result->intent:nullptr;
    for(const auto &name:{"state.v1","previous.v1"}){
        auto &fact=strcmp(name,"state.v1")==0?result->current:result->previous;
        auto it=contents.find(name);if(it!=contents.end())fact=snapshot_fact(it->second,intent);
        else {auto file=std::find_if(result->files.begin(),result->files.end(),[name](const RecoveryFileFact &f){return f.name==name;});fact.codec_error=file->read_error;}
    }
    if(intent){
        auto equals=[&](const char *name,const std::string &expected){auto it=contents.find(name);return it!=contents.end()&&it->second==Bytes(expected.begin(),expected.end());};
        result->identity_view_matches=equals("identity.json",creation_identity_json(*intent));
        result->creation_view_matches=equals("creation.json",creation_journal_json(*intent));
        const std::string expected="{\"schema\":1,\"id\":\""+intent->id+"\",\"transaction\":\""+intent->transaction+
            "\",\"machine_contract\":\""+launch_machine_contract+"\",\"format_version\":1,\"context_sha256\":\""+intent->context_sha256+
            "\",\"store_generation\":1,\"store_payload_sha256\":\""+recovery_factory_payload_sha256+"\"}\n";
        result->receipt_matches_policy=equals("creation-committed.json",expected);
        if(result->current.decoded && result->current.decoded->generation==1){
            result->generation_one_checked=true;
            result->generation_one_matches_genesis=launch_sha256(result->current.decoded->payload)==recovery_factory_payload_sha256;
        }
    }
    e=validate_ownership();if(e!=Error::ok)return e;
    std::sort(result->files.begin(),result->files.end(),[](const RecoveryFileFact &a,const RecoveryFileFact &b){return a.name<b.name;});
    out=std::move(result);return Error::ok;
}
} // namespace ns_nvram

namespace ns_nvram {
namespace {
bool hex_string(const std::string &s,size_t n){return s.size()==n&&std::all_of(s.begin(),s.end(),[](char c){return(c>='0'&&c<='9')||(c>='a'&&c<='f');});}
bool artifact_name(const std::string &s){
    if(s.empty()||s.size()>255||!std::all_of(s.begin(),s.end(),[](char c){return(c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='.'||c=='-'||c=='_';}))return false;
    return (s.compare(0,9,".pending-")==0&&s.size()>9)||s==".creation-committed.pending";
}
void recovery_put(Bytes &b,size_t p,uint64_t n,unsigned width){for(unsigned i=0;i<width;++i)b[p+i]=uint8_t(n>>(8*i));}
uint64_t recovery_get(const Bytes &b,size_t p,unsigned width){uint64_t n=0;for(unsigned i=0;i<width;++i)n|=uint64_t(b[p+i])<<(8*i);return n;}
void text_put(Bytes &b,size_t p,const std::string &s){std::copy(s.begin(),s.end(),b.begin()+p);}
std::string text_get(const Bytes &b,size_t p,size_t n){return std::string(b.begin()+p,b.begin()+p+n);}
unsigned unhex(char c){return c<='9'?unsigned(c-'0'):unsigned(c-'a'+10);}
}
Error encode_recovery_plan(const RecoveryPlanRecord &p,Bytes &out){
    if((p.operation!=1&&p.operation!=2)||p.artifacts.empty()||p.artifacts.size()>64||!hex_string(p.nonce,32)||!hex_string(p.owner_epoch,32)||!hex_string(p.id,32)||p.context_sha256!=launch_context_digest)return Error::invalid;
    for(const auto &s:{p.current_sha256,p.identity_sha256,p.creation_sha256,p.intent_sha256,p.receipt_sha256})if(!hex_string(s,64))return Error::invalid;
    if(!p.current_bytes||!p.generation||(p.previous_present?(!p.previous_bytes||!hex_string(p.previous_sha256,64)):(p.previous_bytes||!p.previous_sha256.empty())))return Error::invalid;
    if(p.operation==1?!p.original_plan_sha256.empty():!hex_string(p.original_plan_sha256,64))return Error::invalid;
    Bytes b(768+352*p.artifacts.size(),0);text_put(b,0,"NSNVRC01");recovery_put(b,8,1,4);recovery_put(b,12,b.size(),4);recovery_put(b,16,p.operation,4);recovery_put(b,20,p.artifacts.size(),4);
    text_put(b,32,p.nonce);text_put(b,64,p.owner_epoch);text_put(b,96,p.id);text_put(b,128,p.context_sha256);text_put(b,192,p.current_sha256);text_put(b,256,p.identity_sha256);text_put(b,320,p.creation_sha256);text_put(b,384,p.intent_sha256);text_put(b,448,p.receipt_sha256);
    if(p.previous_present)text_put(b,512,p.previous_sha256);recovery_put(b,576,p.previous_bytes,8);recovery_put(b,584,p.previous_present?1:0,4);
    recovery_put(b,592,p.current_bytes,8);recovery_put(b,600,p.generation,8);recovery_put(b,608,p.current_device,8);recovery_put(b,616,p.current_inode,8);recovery_put(b,624,p.directory_device,8);recovery_put(b,632,p.directory_inode,8);recovery_put(b,640,p.owner_device,8);recovery_put(b,648,p.owner_inode,8);recovery_put(b,656,p.transition_device,8);recovery_put(b,664,p.transition_inode,8);
    if(p.operation==2)for(size_t i=0;i<32;++i)b[672+i]=uint8_t(unhex(p.original_plan_sha256[2*i])*16+unhex(p.original_plan_sha256[2*i+1]));
    std::string previous;
    for(size_t i=0;i<p.artifacts.size();++i){const auto &a=p.artifacts[i];if(!artifact_name(a.name)||(!previous.empty()&&a.name<=previous)||!hex_string(a.sha256,64)||a.bytes>128+max_payload)return Error::invalid;previous=a.name;
        const size_t at=704+352*i;text_put(b,at,a.name);recovery_put(b,at+256,a.bytes,8);recovery_put(b,at+264,a.device,8);recovery_put(b,at+272,a.inode,8);text_put(b,at+280,a.sha256);}
    Bytes body(b.begin(),b.end()-64);text_put(b,b.size()-64,launch_sha256(body));out.swap(b);return Error::ok;
}
Error decode_recovery_plan(const Bytes &b,RecoveryPlanRecord &out){
    if(b.size()<1120||b.size()>768+352*64)return Error::invalid;
    const auto count=recovery_get(b,20,4);if(!count||count>64||b.size()!=768+352*count)return Error::invalid;
    RecoveryPlanRecord p;p.operation=uint32_t(recovery_get(b,16,4));p.nonce=text_get(b,32,32);p.owner_epoch=text_get(b,64,32);p.id=text_get(b,96,32);p.context_sha256=text_get(b,128,64);p.current_sha256=text_get(b,192,64);p.identity_sha256=text_get(b,256,64);p.creation_sha256=text_get(b,320,64);p.intent_sha256=text_get(b,384,64);p.receipt_sha256=text_get(b,448,64);
    p.previous_present=recovery_get(b,584,4)==1;if(p.previous_present)p.previous_sha256=text_get(b,512,64);p.previous_bytes=recovery_get(b,576,8);p.current_bytes=recovery_get(b,592,8);p.generation=recovery_get(b,600,8);p.current_device=recovery_get(b,608,8);p.current_inode=recovery_get(b,616,8);p.directory_device=recovery_get(b,624,8);p.directory_inode=recovery_get(b,632,8);p.owner_device=recovery_get(b,640,8);p.owner_inode=recovery_get(b,648,8);p.transition_device=recovery_get(b,656,8);p.transition_inode=recovery_get(b,664,8);
    if(p.operation==2){static const char hex[]="0123456789abcdef";for(size_t i=672;i<704;++i){p.original_plan_sha256+=hex[b[i]>>4];p.original_plan_sha256+=hex[b[i]&15];}}
    for(size_t i=0;i<count;++i){size_t at=704+352*i;auto stop=std::find(b.begin()+at,b.begin()+at+256,0);RecoveryArtifactRecord a;a.name=std::string(b.begin()+at,stop);a.bytes=recovery_get(b,at+256,8);a.device=recovery_get(b,at+264,8);a.inode=recovery_get(b,at+272,8);a.sha256=text_get(b,at+280,64);p.artifacts.push_back(std::move(a));}
    Bytes canonical;Error e=encode_recovery_plan(p,canonical);if(e!=Error::ok||canonical!=b)return Error::invalid;out=std::move(p);return Error::ok;
}
struct ColdRecoveryOwner::Issued {
    RecoveryPlanRecord plan;
    Bytes original;
    std::map<std::string,RecoveryFileFact> source;
    bool used=false;
};
}


namespace ns_nvram {
namespace {
const char archive_id_marker[]=".nvram-recovery.archive-id";
const char *baseline_names[]={"state.v1","identity.json","creation.json","creation.intent.v1","creation-committed.json","previous.v1"};
Error names_at(int fd,std::vector<std::string> &out){
    int copy=openat(fd,".",O_RDONLY|O_DIRECTORY|O_CLOEXEC);if(copy<0)return Error::io;
    DIR *dir=fdopendir(copy);if(!dir){::close(copy);return Error::io;}
    std::vector<std::string> names;errno=0;
    while(auto ent=readdir(dir)){std::string n=ent->d_name;if(n=="."||n=="..")continue;names.push_back(n);if(names.size()>256){closedir(dir);return Error::invalid;}}
    int saved=errno;closedir(dir);if(saved)return Error::io;std::sort(names.begin(),names.end());out.swap(names);return Error::ok;
}
// Recovery alone admits nlink2, and ONLY when both names are subsequently proven
// to be the planned original inode. General Store/launch admission stays nlink1.
Error read_at(int dir,const std::string &name,Bytes &out,struct stat *shape=nullptr,unsigned maxlinks=1,size_t limit=128+max_payload){
    struct stat named{},held{},end{},again{};
    if(fstatat(dir,name.c_str(),&named,AT_SYMLINK_NOFOLLOW))return errno==ENOENT?Error::missing:Error::io;
    if(!S_ISREG(named.st_mode)||named.st_nlink<1||named.st_nlink>maxlinks||named.st_size<0||uint64_t(named.st_size)>limit)return Error::invalid;
    int fd=openat(dir,name.c_str(),O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC);if(fd<0)return Error::io;
    if(fstat(fd,&held)||!same(named,held)||!same_modified(named,held)){::close(fd);return Error::conflict;}
    Bytes data(size_t(held.st_size));size_t pos=0;
    while(pos<data.size()){ssize_t n=::read(fd,data.data()+pos,data.size()-pos);if(n<0&&errno==EINTR)continue;if(n<=0){::close(fd);return Error::io;}pos+=size_t(n);}
    uint8_t extra;ssize_t n;do{n=::read(fd,&extra,1);}while(n<0&&errno==EINTR);
    bool stable=n==0&&!fstat(fd,&end)&&same(held,end)&&same_modified(held,end)&&!fstatat(dir,name.c_str(),&again,AT_SYMLINK_NOFOLLOW)&&same(held,again)&&same_modified(held,again);
    ::close(fd);if(!stable)return Error::conflict;if(shape)*shape=held;out.swap(data);return Error::ok;
}
bool exists_at(int fd,const char *name){struct stat s{};return !fstatat(fd,name,&s,AT_SYMLINK_NOFOLLOW)||errno!=ENOENT;}
std::string plan_hash(const Bytes &b){return launch_sha256(b);}
Bytes completion_bytes(const RecoveryPlanRecord &p,const Bytes &original,const Bytes &identity){
    Bytes b(320,0);text_put(b,0,"NSNVRCM1");recovery_put(b,8,1,4);recovery_put(b,12,320,4);text_put(b,16,p.nonce);text_put(b,48,plan_hash(original));text_put(b,112,p.current_sha256);text_put(b,176,launch_sha256(identity));
    Bytes prefix(b.begin(),b.begin()+256);text_put(b,256,launch_sha256(prefix));return b;
}
bool baseline_good(const RecoveryInspection &i){return i.within_limits&&i.intent_error==Error::ok&&i.current.codec_error==Error::ok&&i.current.identity_matches_intent&&i.current.context_matches_intent&&i.current.bank_result==ns_nvram_firmware_txn::Result::ok&&i.identity_view_matches&&i.creation_view_matches&&i.receipt_matches_policy&&(!i.generation_one_checked||i.generation_one_matches_genesis);}
}
class RecoveryExecution {
    ColdRecoveryOwner &o;
    RecoveryPlanRecord p;
    Bytes original,id;
    int parent=-1,archive=-1,objects=-1,originals=-1;
    struct stat ps{},as{},os{},rs{};
    bool bound=false;
    Error checkpoint(const std::string &stage){
        if(o.fault(stage.c_str()))return Error::io;
        Error e=o.validate_ownership();if(e!=Error::ok)return e;
        if((e=o.validate_library_settled())!=Error::ok)return e;
        if(!bound)return Error::ok;
        struct stat s{};
        for(auto item:{std::make_pair(o.bundle_,std::make_pair("recovery-artifacts",ps)),std::make_pair(parent,std::make_pair(p.nonce.c_str(),as)),std::make_pair(archive,std::make_pair("objects",os)),std::make_pair(archive,std::make_pair("originals",rs))}){
            if(fstatat(item.first,item.second.first,&s,AT_SYMLINK_NOFOLLOW)||!S_ISDIR(s.st_mode)||s.st_dev!=item.second.second.st_dev||s.st_ino!=item.second.second.st_ino)return Error::conflict;
        }return Error::ok;
    }
    Error sync(int fd,const std::string &stage){Error e=checkpoint(stage);if(e!=Error::ok)return e;if(fsync(fd))return Error::io;return checkpoint(stage+"_done");}
    Error write_new(int dir,const std::string &name,const Bytes &data,const std::string &stage){
        Error e=checkpoint(stage+"_open");if(e!=Error::ok)return e;
        int fd=openat(dir,name.c_str(),O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);if(fd<0)return Error::io;
        e=checkpoint(stage+"_open_done");size_t pos=0;
        while(e==Error::ok&&pos<data.size()){
            int f=o.fault((stage+"_write").c_str());ssize_t n=f>0?-1:(f==-2 ? 0 : ::write(fd,data.data()+pos,f==-1?std::min(size_t(3),data.size()-pos):data.size()-pos));
            if(n<0&&f==0&&errno==EINTR)continue;if(n<=0){e=Error::io;break;}pos+=size_t(n);
            e=checkpoint(stage+"_write_done");
        }
        if(e==Error::ok)e=sync(fd,stage+"_file_sync");::close(fd);return e;
    }
    Error unlink_name(int dir,const std::string &name,const std::string &stage){Error e=checkpoint(stage);if(e!=Error::ok)return e;if(unlinkat(dir,name.c_str(),0))return Error::io;return checkpoint(stage+"_done");}
    Error link_name(int from,const std::string &src,int to,const std::string &dst,const std::string &stage){Error e=checkpoint(stage);if(e!=Error::ok)return e;if(linkat(from,src.c_str(),to,dst.c_str(),0))return Error::io;return checkpoint(stage+"_done");}
    Error open_dir(int at,const char *name,int &fd,struct stat &s){fd=openat(at,name,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);if(fd<0)return Error::io;if(fstat(fd,&s)||!S_ISDIR(s.st_mode))return Error::invalid;return Error::ok;}
    Error mkdir_dir(int at,const char *name,int &fd,struct stat &s,const char *stage){Error e=checkpoint(stage);if(e!=Error::ok)return e;if(mkdirat(at,name,0700))return Error::io;if((e=checkpoint(std::string(stage)+"_done"))!=Error::ok)return e;return open_dir(at,name,fd,s);}
    Bytes identity_bytes(){
        Bytes b(256,0);text_put(b,0,"NSNVRAI1");recovery_put(b,8,1,4);recovery_put(b,12,256,4);text_put(b,16,p.nonce);text_put(b,48,plan_hash(original));
        size_t pos=112;for(auto s:{as,os,rs,ps}){recovery_put(b,pos,s.st_dev,8);recovery_put(b,pos+8,s.st_ino,8);pos+=16;}
        Bytes prefix(b.begin(),b.begin()+192);text_put(b,192,launch_sha256(prefix));return b;
    }
    Error expected_file(int at,const std::string &name,const Bytes &want,unsigned links=1){Bytes got;Error e=read_at(at,name,got,nullptr,links);return e==Error::ok?(got==want?Error::ok:Error::conflict):e;}
    Error canonical_control(const std::string &name,const Bytes &data,const std::string &stage){
        // A partial canonical control is preserved and unsupported, never rewritten.
        // Explicit resume advances completed controls, not guessed torn metadata.
        if(exists_at(archive,name.c_str()))return expected_file(archive,name,data);
        Error e=write_new(archive,name,data,stage);if(e!=Error::ok)return e;return sync(archive,stage+"_directory_sync");
    }
    std::string object_name(size_t i){return std::to_string(i)+".bytes";}
    bool planned(const Bytes &b,const RecoveryArtifactRecord &a){return b.size()==a.bytes&&launch_sha256(b)==a.sha256;}
    Error originals_state(size_t i,Bytes &bytes,bool &active,bool &saved){
        const auto &a=p.artifacts[i];Bytes live,old;struct stat ls{},ss{};
        Error le=read_at(o.directory_,a.name,live,&ls,2),se=read_at(originals,object_name(i),old,&ss,2);
        active=le==Error::ok;saved=se==Error::ok;
        if((le!=Error::ok&&le!=Error::missing)||(se!=Error::ok&&se!=Error::missing)||(!active&&!saved))return Error::conflict;
        auto shape=[&](const struct stat &s){return uint64_t(s.st_dev)==a.device&&uint64_t(s.st_ino)==a.inode;};
        if(active&&(!shape(ls)||!planned(live,a)))return Error::conflict;
        if(saved&&(!shape(ss)||!planned(old,a)))return Error::conflict;
        if(active&&saved){if(!same(ls,ss)||ls.st_nlink!=2)return Error::conflict;}
        else if((active?ls:ss).st_nlink!=1)return Error::conflict;
        bytes=active?std::move(live):std::move(old);return Error::ok;
    }
public:
    RecoveryExecution(ColdRecoveryOwner &owner,RecoveryPlanRecord plan,Bytes orig):o(owner),p(std::move(plan)),original(std::move(orig)){}
    ~RecoveryExecution(){for(int fd:{originals,objects,archive,parent})if(fd>=0)::close(fd);}
    Error baseline(const std::map<std::string,RecoveryFileFact> *captured=nullptr){
        Error e=checkpoint("recovery_verify_baseline");if(e!=Error::ok)return e;
        const std::vector<std::string> hashes{p.current_sha256,p.identity_sha256,p.creation_sha256,p.intent_sha256,p.receipt_sha256,p.previous_sha256};
        for(size_t i=0;i<6;++i){Bytes data;struct stat s{};e=read_at(o.directory_,baseline_names[i],data,&s);
            if(i==5&&!p.previous_present){if(e!=Error::missing)return Error::conflict;continue;}
            if(e!=Error::ok||launch_sha256(data)!=hashes[i])return Error::conflict;
            if(i==0&&(uint64_t(s.st_dev)!=p.current_device||uint64_t(s.st_ino)!=p.current_inode||uint64_t(s.st_size)!=p.current_bytes))return Error::conflict;
            if(i==5&&data.size()!=p.previous_bytes)return Error::conflict;
            if(captured){auto f=captured->find(baseline_names[i]);if(f==captured->end()||f->second.device!=uint64_t(s.st_dev)||f->second.inode!=uint64_t(s.st_ino))return Error::conflict;}
        }
        std::vector<std::string> names;e=names_at(o.directory_,names);if(e!=Error::ok)return e;
        for(const auto &name:names){if(name=="owner.lock"||std::find(std::begin(baseline_names),std::end(baseline_names),name)!=std::end(baseline_names))continue;
            if(std::none_of(p.artifacts.begin(),p.artifacts.end(),[&](const RecoveryArtifactRecord &a){return a.name==name;}))return Error::conflict;}
        return Error::ok;
    }
    Error initial_sources(){
        for(const auto &a:p.artifacts){Bytes b;struct stat s{};Error e=read_at(o.directory_,a.name,b,&s);
            if(e!=Error::ok||uint64_t(s.st_dev)!=a.device||uint64_t(s.st_ino)!=a.inode||!planned(b,a))return Error::conflict;}
        return Error::ok;
    }
    Error reserve(){
        Error e=write_new(o.bundle_,recovery_marker_name,original,"recovery_marker");if(e!=Error::ok)return e;
        if((e=sync(o.bundle_,"recovery_marker_directory_sync"))!=Error::ok)return e;
        if(exists_at(o.bundle_,"recovery-artifacts")){if((e=open_dir(o.bundle_,"recovery-artifacts",parent,ps))!=Error::ok)return e;}
        else {if((e=mkdir_dir(o.bundle_,"recovery-artifacts",parent,ps,"recovery_parent_mkdir"))!=Error::ok)return e;if((e=sync(o.bundle_,"recovery_parent_sync"))!=Error::ok)return e;}
        if((e=mkdir_dir(parent,p.nonce.c_str(),archive,as,"recovery_archive_mkdir"))!=Error::ok)return e;
        if((e=sync(parent,"recovery_archive_parent_sync"))!=Error::ok)return e;
        if((e=mkdir_dir(archive,"objects",objects,os,"recovery_objects_mkdir"))!=Error::ok)return e;
        if((e=mkdir_dir(archive,"originals",originals,rs,"recovery_originals_mkdir"))!=Error::ok)return e;
        if((e=sync(archive,"recovery_archive_children_sync"))!=Error::ok)return e;
        bound=true;id=identity_bytes();
        if((e=write_new(o.bundle_,archive_id_marker,id,"recovery_identity_marker"))!=Error::ok)return e;
        if((e=sync(o.bundle_,"recovery_identity_marker_directory_sync"))!=Error::ok)return e;
        return canonical_control("archive.identity.v1",id,"recovery_identity");
    }
    Error load_archive(){
        Error e=checkpoint("recovery_load_archive");if(e!=Error::ok)return e;
        if((e=open_dir(o.bundle_,"recovery-artifacts",parent,ps))!=Error::ok)return e;
        if((e=open_dir(parent,p.nonce.c_str(),archive,as))!=Error::ok)return e;
        if((e=open_dir(archive,"objects",objects,os))!=Error::ok)return e;
        if((e=open_dir(archive,"originals",originals,rs))!=Error::ok)return e;
        bound=true;id=identity_bytes();Bytes marker;
        e=read_at(o.bundle_,archive_id_marker,marker);
        if(e==Error::ok&&marker!=id)return Error::conflict;if(e!=Error::ok&&e!=Error::missing)return e;
        Error identity=expected_file(archive,"archive.identity.v1",id);
        // A durable bundle identity may recover the exact reserved archive before
        // its identical local control was written. Neither missing binding may be guessed.
        if(identity==Error::missing&&e==Error::ok)return Error::ok;
        if(identity!=Error::ok)return identity;
        if(e==Error::missing&&expected_file(archive,"completion.v1",completion_bytes(p,original,id))!=Error::ok)return Error::conflict;
        return checkpoint("recovery_archive_loaded");
    }
    Error inventory(){
        Error e=checkpoint("recovery_inventory");if(e!=Error::ok)return e;
        std::vector<std::string> names;if((e=names_at(archive,names))!=Error::ok)return e;
        for(const auto &name:names)if(name!="objects"&&name!="originals"&&name!="archive.identity.v1"&&name!="archive.plan.v1"&&name!="completion.v1")return Error::conflict;
        if((e=names_at(originals,names))!=Error::ok)return e;
        for(const auto &name:names){bool known=false;for(size_t i=0;i<p.artifacts.size();++i)if(name==object_name(i))known=true;if(!known)return Error::conflict;}
        if((e=names_at(objects,names))!=Error::ok)return e;
        for(const auto &name:names){bool known=false;
            for(size_t i=0;i<p.artifacts.size();++i){const auto &a=p.artifacts[i];
                if(name==object_name(i)){Bytes b;struct stat st{};if(read_at(objects,name,b,&st,2)!=Error::ok||!planned(b,a))return Error::conflict;
                    if(st.st_nlink==2){unsigned aliases=0;std::string prefix=".copy-"+std::to_string(i)+"-";
                        for(const auto &candidate:names)if(candidate.compare(0,prefix.size(),prefix)==0&&hex_string(candidate.substr(prefix.size()),32)){
                            Bytes temp;struct stat ts{};if(read_at(objects,candidate,temp,&ts,2)==Error::ok&&same(st,ts)&&temp==b)++aliases;}
                        if(aliases!=1)return Error::conflict;}
                    known=true;break;}
                std::string prefix=".copy-"+std::to_string(i)+"-";
                if(name.compare(0,prefix.size(),prefix)==0&&hex_string(name.substr(prefix.size()),32)){
                    Bytes partial,source;struct stat ts{};bool active,saved;if(read_at(objects,name,partial,&ts,2)!=Error::ok||partial.size()>a.bytes||originals_state(i,source,active,saved)!=Error::ok||!std::equal(partial.begin(),partial.end(),source.begin()))return Error::conflict;
                    if(ts.st_nlink==2){Bytes target;struct stat cs{};if(read_at(objects,object_name(i),target,&cs,2)!=Error::ok||!same(ts,cs)||partial!=target||!planned(target,a))return Error::conflict;}
                    known=true;break;
                }
            }if(!known)return Error::conflict;
        }
        if(exists_at(archive,"archive.identity.v1")&&expected_file(archive,"archive.identity.v1",id)!=Error::ok)return Error::conflict;
        if(exists_at(archive,"archive.plan.v1")&&expected_file(archive,"archive.plan.v1",original)!=Error::ok)return Error::conflict;
        if(exists_at(archive,"completion.v1")&&expected_file(archive,"completion.v1",completion_bytes(p,original,id))!=Error::ok)return Error::conflict;
        for(size_t i=0;i<p.artifacts.size();++i){Bytes b;bool active,saved;if((e=originals_state(i,b,active,saved))!=Error::ok)return e;}
        return checkpoint("recovery_inventory_done");
    }
    Error proceed(const std::map<std::string,RecoveryFileFact> *captured){
        Error e=baseline(captured);if(e!=Error::ok)return e;
        if((e=inventory())!=Error::ok)return e;
        if((e=canonical_control("archive.identity.v1",id,"recovery_identity"))!=Error::ok)return e;
        std::vector<std::string> staged;if((e=names_at(objects,staged))!=Error::ok)return e;
        for(const auto &name:staged)if(name.compare(0,6,".copy-")==0){
            Bytes b;struct stat st{};if(read_at(objects,name,b,&st,2)!=Error::ok)return Error::conflict;
            if(st.st_nlink==2){if((e=sync(objects,"recovery_alias_resume_sync"))!=Error::ok)return e;
                if((e=unlink_name(objects,name,"recovery_alias_resume_unlink"))!=Error::ok)return e;
                if((e=sync(objects,"recovery_alias_resume_cleanup_sync"))!=Error::ok)return e;}}
        for(size_t i=0;i<p.artifacts.size();++i){
            Bytes source;bool active,saved;if((e=originals_state(i,source,active,saved))!=Error::ok)return e;
            std::string target=object_name(i);
            if(!exists_at(objects,target.c_str())){
                std::string random;if((e=random_hex(random))!=Error::ok)return e;std::string temp=".copy-"+std::to_string(i)+"-"+random;
                if((e=write_new(objects,temp,source,"recovery_copy"))!=Error::ok)return e;
                if((e=expected_file(objects,temp,source))!=Error::ok)return e;
                // Publish by no-overwrite link. Remove only this verified complete
                // alias after the object name is durable; partial attempts survive.
                if((e=link_name(objects,temp,objects,target,"recovery_object_link"))!=Error::ok)return e;
                if((e=sync(objects,"recovery_object_link_sync"))!=Error::ok)return e;
                if((e=unlink_name(objects,temp,"recovery_copy_alias_unlink"))!=Error::ok)return e;
                if((e=sync(objects,"recovery_copy_alias_sync"))!=Error::ok)return e;
            }
            Bytes b;if(read_at(objects,target,b)!=Error::ok||!planned(b,p.artifacts[i]))return Error::conflict;
            if((e=sync(objects,"recovery_object_verified_sync"))!=Error::ok)return e;
        }
        if((e=inventory())!=Error::ok)return e;
        if((e=canonical_control("archive.plan.v1",original,"recovery_archive_plan"))!=Error::ok)return e;
        for(size_t i=0;i<p.artifacts.size();++i){
            if((e=baseline(captured))!=Error::ok)return e;if((e=inventory())!=Error::ok)return e;
            Bytes b;bool active,saved;if((e=originals_state(i,b,active,saved))!=Error::ok)return e;
            if(active){
                if(!saved&&((e=link_name(o.directory_,p.artifacts[i].name,originals,object_name(i),"recovery_original_link"))!=Error::ok))return e;
                if((e=sync(originals,"recovery_original_link_sync"))!=Error::ok)return e;
                if((e=originals_state(i,b,active,saved))!=Error::ok||!active||!saved)return Error::conflict;
                // The fault seam may replace a source after the preceding read. Check
                // baseline, archive inventory and BOTH original names again after
                // that seam and immediately before unlinking the planned inode.
                if((e=checkpoint("recovery_active_unlink"))!=Error::ok)return e;
                if((e=baseline(captured))!=Error::ok)return e;
                if((e=inventory())!=Error::ok)return e;
                if((e=originals_state(i,b,active,saved))!=Error::ok||!active||!saved)return Error::conflict;
                if(unlinkat(o.directory_,p.artifacts[i].name.c_str(),0))return Error::io;
                if((e=checkpoint("recovery_active_unlink_done"))!=Error::ok)return e;
                if((e=sync(o.directory_,"recovery_active_directory_sync"))!=Error::ok)return e;
            }
        }
        if((e=baseline(captured))!=Error::ok)return e;if((e=inventory())!=Error::ok)return e;
        if((e=canonical_control("completion.v1",completion_bytes(p,original,id),"recovery_completion"))!=Error::ok)return e;
        if(exists_at(o.bundle_,recovery_marker_name)){
            if((e=expected_file(o.bundle_,recovery_marker_name,original))!=Error::ok)return e;
            if((e=unlink_name(o.bundle_,recovery_marker_name,"recovery_marker_unlink"))!=Error::ok)return e;
        }
        if((e=sync(o.bundle_,"recovery_marker_unlink_directory_sync"))!=Error::ok)return e;
        if(exists_at(o.bundle_,archive_id_marker)){
            if((e=expected_file(o.bundle_,archive_id_marker,id))!=Error::ok)return e;
            if((e=unlink_name(o.bundle_,archive_id_marker,"recovery_identity_marker_unlink"))!=Error::ok)return e;
        }
        if((e=sync(o.bundle_,"recovery_final_directory_sync"))!=Error::ok)return e;
        if((e=baseline(captured))!=Error::ok)return e;return inventory();
    }
    Error history(RecoveryHistory &h){
        Error e=load_archive();if(e!=Error::ok)return e;
        if((e=inventory())!=Error::ok)return e;
        h.nonce=p.nonce;h.original_plan_sha256=plan_hash(original);h.archive_valid=expected_file(archive,"archive.plan.v1",original)==Error::ok;
        h.completion_valid=expected_file(archive,"completion.v1",completion_bytes(p,original,id))==Error::ok;
        if(h.completion_valid){for(size_t i=0;i<p.artifacts.size();++i){Bytes b;bool active,saved;if(originals_state(i,b,active,saved)!=Error::ok||active||!saved)return Error::conflict;}}
        h.current_matches_baseline=baseline()==Error::ok;h.pending_marker=exists_at(o.bundle_,recovery_marker_name);h.identity_marker=exists_at(o.bundle_,archive_id_marker);return Error::ok;
    }
};
Error ColdRecoveryOwner::prepare_keep_current(Bytes &wire){
    std::shared_ptr<const RecoveryInspection> view;Error e=inspect(view);if(e!=Error::ok)return e;
    if((e=validate_library_settled())!=Error::ok)return e;
    if(!baseline_good(*view)||view->marker_present||view->marker_error!=Error::missing||exists_at(bundle_,archive_id_marker))return Error::conflict;
    auto issued=std::make_shared<Issued>();auto &p=issued->plan;p.id=view->intent.id;p.context_sha256=view->intent.context_sha256;p.owner_epoch=epoch_;
    if((e=random_hex(p.nonce))!=Error::ok)return e;
    p.generation=view->current.decoded->generation;p.directory_device=directory_device_;p.directory_inode=directory_inode_;p.owner_device=lock_device_;p.owner_inode=lock_inode_;p.transition_device=transition_device_;p.transition_inode=transition_inode_;
    for(const auto &f:view->files){
        if(f.name=="owner.lock")continue;
        if(f.name=="previous.v1"&&f.read_error==Error::missing)continue;
        if(f.read_error!=Error::ok||f.kind!=RecoveryFileKind::regular||f.links!=1)return Error::conflict;
        issued->source.emplace(f.name,f);
        if(f.name=="state.v1"){p.current_sha256=f.sha256;p.current_bytes=f.bytes;p.current_device=f.device;p.current_inode=f.inode;}
        else if(f.name=="identity.json")p.identity_sha256=f.sha256;
        else if(f.name=="creation.json")p.creation_sha256=f.sha256;
        else if(f.name=="creation.intent.v1")p.intent_sha256=f.sha256;
        else if(f.name=="creation-committed.json")p.receipt_sha256=f.sha256;
        else if(f.name=="previous.v1"){p.previous_present=true;p.previous_sha256=f.sha256;p.previous_bytes=f.bytes;}
        else {if(!artifact_name(f.name))return Error::conflict;RecoveryArtifactRecord a;a.name=f.name;a.sha256=f.sha256;a.bytes=f.bytes;a.device=f.device;a.inode=f.inode;p.artifacts.push_back(a);}
    }
    Bytes encoded;if((e=encode_recovery_plan(p,encoded))!=Error::ok)return e;issued->original=encoded;
    if((e=validate_ownership())!=Error::ok)return e;issued_[plan_hash(encoded)]=issued;wire.swap(encoded);return Error::ok;
}
static Error read_original(int bundle,const std::string &nonce,Bytes &original){
    if(!hex_string(nonce,32))return Error::invalid;
    Bytes marker;Error e=read_at(bundle,recovery_marker_name,marker);
    if(e==Error::ok){RecoveryPlanRecord p;if(decode_recovery_plan(marker,p)!=Error::ok||p.operation!=1||p.nonce!=nonce)return Error::conflict;original.swap(marker);return Error::ok;}
    if(e!=Error::missing)return e;
    int parent=openat(bundle,"recovery-artifacts",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);if(parent<0)return Error::missing;
    int archive=openat(parent,nonce.c_str(),O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);::close(parent);if(archive<0)return Error::missing;
    e=read_at(archive,"archive.plan.v1",original);::close(archive);return e;
}
Error ColdRecoveryOwner::prepare_resume(const std::string &nonce,Bytes &wire){
    Error e=validate_ownership();if(e!=Error::ok)return e;if((e=validate_library_settled())!=Error::ok)return e;Bytes original;if((e=read_original(bundle_,nonce,original))!=Error::ok)return e;
    RecoveryPlanRecord p;if(decode_recovery_plan(original,p)!=Error::ok||p.operation!=1||p.nonce!=nonce||p.owner_epoch==epoch_)return Error::conflict;
    if(p.directory_device!=directory_device_||p.directory_inode!=directory_inode_||p.owner_device!=lock_device_||p.owner_inode!=lock_inode_||p.transition_device!=transition_device_||p.transition_inode!=transition_inode_)return Error::conflict;
    RecoveryExecution x(*this,p,original);if((e=x.load_archive())!=Error::ok)return e;if((e=x.baseline())!=Error::ok)return e;if((e=x.inventory())!=Error::ok)return e;
    auto issued=std::make_shared<Issued>();issued->original=original;p.operation=2;p.original_plan_sha256=plan_hash(original);p.owner_epoch=epoch_;issued->plan=p;
    for(const auto *name:baseline_names){Bytes data;size_t budget=64*1024*1024;auto f=read_file(name,128+max_payload,data,budget);if(f.read_error==Error::missing&&std::string(name)=="previous.v1"&&!p.previous_present)continue;if(f.read_error!=Error::ok)return Error::conflict;issued->source.emplace(name,f);}
    Bytes encoded;if((e=encode_recovery_plan(p,encoded))!=Error::ok)return e;issued_[plan_hash(encoded)]=issued;wire.swap(encoded);return Error::ok;
}
Error ColdRecoveryOwner::execute(const Bytes &wire){
    Error e=validate_ownership();if(e!=Error::ok)return e;
    auto it=issued_.find(plan_hash(wire));if(it==issued_.end()||it->second->used)return Error::conflict;
    auto issued=it->second;issued->used=true;RecoveryPlanRecord p;
    if(decode_recovery_plan(wire,p)!=Error::ok||p.owner_epoch!=epoch_)return Error::conflict;
    RecoveryExecution x(*this,p,issued->original);
    if((e=x.baseline(&issued->source))!=Error::ok)return e;
    if(p.operation==1){if((e=x.initial_sources())!=Error::ok)return e;if(exists_at(bundle_,recovery_marker_name)||exists_at(bundle_,archive_id_marker))return Error::conflict;e=x.reserve();}
    else e=x.load_archive();
    if(e==Error::ok)e=x.proceed(&issued->source);
    // Once execution starts, any failed durable effect is indeterminate. The
    // retained journals and explicit fresh-owner resume, never absence, settle it.
    return e==Error::ok?Error::ok:Error::indeterminate;
}
Error ColdRecoveryOwner::inspect_history(const std::string &nonce,RecoveryHistory &out){
    Error e=validate_ownership();if(e!=Error::ok)return e;Bytes original;if((e=read_original(bundle_,nonce,original))!=Error::ok)return e;
    RecoveryPlanRecord p;if(decode_recovery_plan(original,p)!=Error::ok||p.operation!=1||p.nonce!=nonce)return Error::invalid;
    RecoveryExecution x(*this,p,original);RecoveryHistory result;if((e=x.history(result))!=Error::ok)return e;out=std::move(result);return Error::ok;
}
} // namespace ns_nvram

namespace ns_nvram {
namespace {
std::string bytes_hex(const std::string &value){static const char digits[]="0123456789abcdef";std::string out;for(unsigned char c:value){out+=digits[c>>4];out+=digits[c&15];}return out;}
const char *recovery_error_name(Error e){switch(e){
    case Error::ok:return "ok";case Error::missing:return "missing";case Error::invalid:return "invalid";case Error::version:return "version";case Error::layout:return "layout";case Error::identity:return "identity";case Error::conflict:return "conflict";case Error::busy:return "busy";case Error::io:return "io";case Error::indeterminate:return "indeterminate";
    }return "unknown";}
const char *kind_name(RecoveryFileKind kind){switch(kind){case RecoveryFileKind::missing:return "missing";case RecoveryFileKind::regular:return "regular";case RecoveryFileKind::symlink:return "symlink";case RecoveryFileKind::directory:return "directory";case RecoveryFileKind::other:return "other";}return "unknown";}
void snapshot_json(std::ostringstream &s,const RecoverySnapshotFact &f){
    s<<"{\"codec_error\":\""<<recovery_error_name(f.codec_error)<<"\",\"decoded\":"<<bool(f.decoded)<<",\"identity_matches_intent\":"<<f.identity_matches_intent<<",\"context_matches_intent\":"<<f.context_matches_intent<<",\"banks_checked\":"<<f.banks_checked;
    if(f.decoded)s<<",\"self_declared_id_hex\":\""<<bytes_hex(f.decoded->identity)<<"\",\"generation\":"<<f.decoded->generation;
    if(f.banks_checked){s<<",\"bank_result_code\":"<<int(f.bank_result);if(f.bank_result==ns_nvram_firmware_txn::Result::ok)s<<",\"selected_bank\":"<<f.selected.bank<<",\"bank_generation\":"<<f.selected.generation;}
    s<<"}";
}
}
std::string recovery_inspection_json(const RecoveryInspection &i){
    // All variable byte strings are hex, including untrusted POSIX names. This
    // facts view carries no raw guest bytes and cannot be submitted as a plan.
    std::ostringstream s;s.imbue(std::locale::classic());s<<std::boolalpha;
    s<<"{\"schema\":1,\"owner_epoch_hex\":\""<<bytes_hex(i.owner_epoch)<<"\",\"within_limits\":"<<i.within_limits<<",\"pending_marker\":"<<i.marker_present<<",\"identity_marker\":"<<i.identity_marker_present<<",\"marker_error\":\""<<recovery_error_name(i.marker_error)<<"\",\"intent_error\":\""<<recovery_error_name(i.intent_error)<<"\",\"identity_view_matches\":"<<i.identity_view_matches<<",\"creation_view_matches\":"<<i.creation_view_matches<<",\"receipt_matches_policy\":"<<i.receipt_matches_policy<<",\"generation_one_checked\":"<<i.generation_one_checked<<",\"generation_one_matches_genesis\":"<<i.generation_one_matches_genesis<<",\"current\":";
    snapshot_json(s,i.current);s<<",\"previous\":";snapshot_json(s,i.previous);s<<",\"files\":[";
    bool first=true;for(const auto &f:i.files){if(!first)s<<",";first=false;s<<"{\"name_hex\":\""<<bytes_hex(f.name)<<"\",\"kind\":\""<<kind_name(f.kind)<<"\",\"read_error\":\""<<recovery_error_name(f.read_error)<<"\",\"bytes\":"<<f.bytes<<",\"device\":"<<f.device<<",\"inode\":"<<f.inode<<",\"links\":"<<f.links<<",\"within_read_bound\":"<<f.within_read_bound<<",\"sha256_ascii_hex\":\""<<bytes_hex(f.sha256)<<"\"}";}
    s<<"]}";return s.str();
}
}
