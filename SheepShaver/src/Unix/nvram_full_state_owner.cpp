#include "nvram_full_state_owner.h"
#include "nvram_archive_producer_lock.hpp"
#include "nvram_full_state_bridge.h"
#include "nvram_launch_owner.h"
#include "nvram_recovery_owner.h"
#include "nvram_firmware_transaction.h"
#include <dirent.h>
#include <algorithm>
#include <cstring>
#include <limits>
#include <cerrno>
#include <set>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace ns_nvram {
namespace {
struct FD {
    int value = -1;
    explicit FD(int fd = -1): value(fd) {}
    ~FD() { if (value >= 0) ::close(value); }
    FD(const FD &) = delete;
    FD &operator=(const FD &) = delete;
};
bool same(const struct stat &a, const struct stat &b) {
    return a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}
bool same_stamp(const struct stat &a,const struct stat &b) {
#ifdef __APPLE__
    return a.st_mtimespec.tv_sec==b.st_mtimespec.tv_sec && a.st_mtimespec.tv_nsec==b.st_mtimespec.tv_nsec &&
        a.st_ctimespec.tv_sec==b.st_ctimespec.tv_sec && a.st_ctimespec.tv_nsec==b.st_ctimespec.tv_nsec;
#else
    return a.st_mtim.tv_sec==b.st_mtim.tv_sec && a.st_mtim.tv_nsec==b.st_mtim.tv_nsec &&
        a.st_ctim.tv_sec==b.st_ctim.tv_sec && a.st_ctim.tv_nsec==b.st_ctim.tv_nsec;
#endif
}
bool component(const std::string &s) {
    return !s.empty() && s != "." && s != ".." && s.size() <= 255 &&
        s.find('/') == std::string::npos && s.find('\\') == std::string::npos &&
        s.find('\0') == std::string::npos;
}
Error absent(int directory, const char *name) {
    struct stat st;
    if (!fstatat(directory, name, &st, AT_SYMLINK_NOFOLLOW)) return Error::conflict;
    return errno == ENOENT ? Error::ok : Error::io;
}
Error read_record(int directory, const char *name, Bytes &bytes) {
    FD file(openat(directory, name, O_RDONLY|O_NONBLOCK|O_NOFOLLOW|O_CLOEXEC));
    struct stat held, named;
    if (file.value < 0 || fstat(file.value,&held) || !S_ISREG(held.st_mode) || held.st_nlink != 1 ||
        held.st_size < 0 || held.st_size > 65536) return Error::invalid;
    bytes.resize(size_t(held.st_size));
    size_t offset=0;
    while(offset<bytes.size()) {
        ssize_t n=pread(file.value,bytes.data()+offset,bytes.size()-offset,off_t(offset));
        if(n<0 && errno==EINTR) continue;
        if(n<=0) return Error::io;
        offset+=size_t(n);
    }
    if(fstatat(directory,name,&named,AT_SYMLINK_NOFOLLOW) || !same(held,named) ||
       held.st_size!=named.st_size) return Error::conflict;
    return Error::ok;
}
Error canonical_metadata(int directory, CreationIntent &intent) {
    Bytes bytes;
    auto e=read_record(directory,"creation.intent.v1",bytes);
    if(e!=Error::ok || (e=decode_creation_intent(bytes,intent))!=Error::ok) return e;
    for(auto item: {std::make_pair("identity.json",creation_identity_json(intent)),
                    std::make_pair("creation.json",creation_journal_json(intent))}) {
        if((e=read_record(directory,item.first,bytes))!=Error::ok) return e;
        if(bytes!=Bytes(item.second.begin(),item.second.end())) return Error::identity;
    }
    return Error::ok;
}

Error validate_native_payload(const Snapshot &snapshot,const CreationIntent &intent) {
    if(snapshot.identity!=intent.id || snapshot.generation==0 || snapshot.payload.size()!=parameter_payload_bytes ||
       std::string(snapshot.payload.begin(),snapshot.payload.begin()+context_digest_bytes)!=intent.context_sha256) return Error::identity;
    Bytes banks(snapshot.payload.begin()+context_digest_bytes,snapshot.payload.end());
    ns_nvram_firmware_txn::Selection selected{0,0};
    if(ns_nvram_firmware_txn::select(banks,selected)!=ns_nvram_firmware_txn::Result::ok) return Error::invalid;
    if(snapshot.generation==1 && launch_sha256(snapshot.payload)!=recovery_factory_payload_sha256) return Error::identity;
    return Error::ok;
}
Error validate_native_selection(int directory,Store *store,const CreationIntent &intent) {
    FD scan(openat(directory,".",O_RDONLY|O_DIRECTORY|O_CLOEXEC));
    if(scan.value<0) return Error::io;
    DIR *entries=fdopendir(scan.value);if(!entries) return Error::io;scan.value=-1;
    std::set<std::string> names;Error e=Error::ok;errno=0;
    while(auto entry=readdir(entries)) {
        std::string name=entry->d_name;if(name=="."||name=="..") continue;
        if((name!="owner.lock" || !store) && name!="state.v1" && name!="previous.v1" && name!="creation.intent.v1" &&
           name!="identity.json" && name!="creation.json" && name!="creation-committed.json") {e=Error::conflict;break;}
        names.insert(name);
    }
    if(e==Error::ok && errno) e=Error::io;closedir(entries);if(e!=Error::ok) return e;
    Bytes raw;
    if((e=read_record(directory,"creation-committed.json",raw))!=Error::ok) return e;
    const std::string receipt="{\"schema\":1,\"id\":\""+intent.id+"\",\"transaction\":\""+intent.transaction+
        "\",\"machine_contract\":\""+launch_machine_contract+"\",\"format_version\":1,\"context_sha256\":\""+intent.context_sha256+
        "\",\"store_generation\":1,\"store_payload_sha256\":\""+recovery_factory_payload_sha256+"\"}\n";
    if(raw!=Bytes(receipt.begin(),receipt.end())) return Error::identity;
    std::shared_ptr<const Snapshot> current;
    if(store) {
        if((e=store->verify_current(current))!=Error::ok || !current) return e==Error::ok?Error::invalid:e;
    } else {
        if((e=read_record(directory,"state.v1",raw))!=Error::ok) return e;
        auto decoded=std::make_shared<Snapshot>();
        if((e=decode_for_layout(raw,intent.id,Layout::core99_parameter_banks,*decoded))!=Error::ok) return e;
        current=std::move(decoded);
    }
    if((e=validate_native_payload(*current,intent))!=Error::ok) return e;
    if(names.count("previous.v1")) {
        if((e=read_record(directory,"previous.v1",raw))!=Error::ok) return e;
        Snapshot previous;
        if((e=decode_for_layout(raw,intent.id,Layout::core99_parameter_banks,previous))!=Error::ok ||
           (e=validate_native_payload(previous,intent))!=Error::ok) return e;
        if(previous.generation>=current->generation || previous.generation+1!=current->generation) return Error::conflict;
    } else if(current->generation!=1) return Error::missing;
    return Error::ok;
}
Error validate_native_baseline(int directory,Store &store,const CreationIntent &intent) {return validate_native_selection(directory,&store,intent);}
struct Media {
    std::string role, leaf, path, sha256;
    std::unique_ptr<FD> parent, file;
    bool writable=false;
    struct stat selected{};
};
Error role_text(uint64_t profile,size_t index,uint32_t field,std::string &out) {
    size_t size=0; int writable=0;
    if(ns_full_state_profile_role(profile,index,field,nullptr,0,&size,&writable) || size<2 || size>4096) return Error::invalid;
    std::vector<char> bytes(size);
    if(ns_full_state_profile_role(profile,index,field,bytes.data(),bytes.size(),&size,&writable) || bytes.back()!=0) return Error::invalid;
    out.assign(bytes.data(),bytes.size()-1);return Error::ok;
}
Error file_hash(int fd,std::string &out) {
    char digest[65]={};if(ns_full_state_hash_file(fd,digest)) return Error::conflict;
    out.assign(digest,64);return Error::ok;
}
Error open_media(int bundle,const std::string &path,bool writable,Media &out,bool custody=true) {
    if(path.empty()) return Error::invalid;
    int root=path[0]=='/'?::open("/",O_RDONLY|O_DIRECTORY|O_CLOEXEC):fcntl(bundle,F_DUPFD_CLOEXEC,3);
    if(root<0) return Error::io;
    auto parent=std::make_unique<FD>(root);
    size_t begin=path[0]=='/'?1:0;
    while(true) {
        auto end=path.find('/',begin);
        auto part=path.substr(begin,end==std::string::npos?end:end-begin);
        if(!component(part)) return Error::invalid;
        if(end==std::string::npos) {out.leaf=part;break;}
        auto next=std::make_unique<FD>(openat(parent->value,part.c_str(),O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC));
        if(next->value<0) return Error::io;
        parent=std::move(next);begin=end+1;
    }
    auto file=std::make_unique<FD>(openat(parent->value,out.leaf.c_str(),(writable?O_RDWR:O_RDONLY)|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC));
    struct stat named;
    if(file->value<0 || fstat(file->value,&out.selected) || !S_ISREG(out.selected.st_mode) || out.selected.st_nlink!=1 ||
       fstatat(parent->value,out.leaf.c_str(),&named,AT_SYMLINK_NOFOLLOW) || !same(out.selected,named)) return Error::invalid;
    if(custody && flock(file->value,(writable?LOCK_EX:LOCK_SH)|LOCK_NB)) return errno==EWOULDBLOCK?Error::busy:Error::io;
    out.parent=std::move(parent);out.file=std::move(file);out.writable=writable;return Error::ok;
}
#include "nvram_full_state_archive.hpp"
}
struct FullStateOwner::Impl {
    FD library, bundle, lease, native;
    std::unique_ptr<Store> store;
    std::vector<Media> media, native_files;
    CreationIntent intent;
    Bytes profile_raw;
    Fault fault=nullptr;void *context=nullptr;
    uint64_t profile=0;
    std::string id,epoch;
    RestoreTicket::Impl *restore=nullptr;
    std::shared_ptr<int> lifetime=std::make_shared<int>(0);
    std::unique_ptr<RestoreTicket> pending_restore;
    Error validate_sources(bool full_digest=true) {
        struct stat held,named;
        if(fstat(bundle.value,&held) || fstatat(library.value,id.c_str(),&named,AT_SYMLINK_NOFOLLOW) || !same(held,named)) return Error::conflict;
        if(fstat(native.value,&held) || fstatat(bundle.value,"nvram-state",&named,AT_SYMLINK_NOFOLLOW) || !same(held,named)) return Error::conflict;
        if(fstat(lease.value,&held) || fstatat(bundle.value,".storage.lock",&named,AT_SYMLINK_NOFOLLOW) ||
           !same(held,named) || held.st_nlink!=1 || named.st_nlink!=1) return Error::conflict;
        auto e=absent(library.value,".library-commit.pending");if(e!=Error::ok) return e;
        for(auto marker:{".nvram-reset.pending", ".profile-migration.pending",".storage-transition.pending",".nvram-recovery.pending",".nvram-recovery.archive-id"}) {
            if((e=absent(bundle.value,marker))!=Error::ok) return e;
        }
        if((e=validate_native_baseline(native.value,*store,intent))!=Error::ok) return e;
        if(ns_full_state_archive_profile_valid(profile,profile_raw.data(),profile_raw.size()))return Error::conflict;
        for(auto group:{std::make_pair(bundle.value,&media),std::make_pair(native.value,&native_files)}) {
            for(auto &source:*group.second) {
                if(!source.file) {if((e=absent(group.first,source.path.c_str()))!=Error::ok) return e;continue;}
                Media current;
                if((e=open_media(group.first,source.path,false,current,false))!=Error::ok) return e;
                if(!same(source.selected,current.selected) || source.selected.st_size!=current.selected.st_size || !same_stamp(source.selected,current.selected)) return Error::conflict;
                if(!full_digest)continue;
                std::string digest;if((e=file_hash(current.file->value,digest))!=Error::ok || digest!=source.sha256) return e==Error::ok?Error::conflict:e;
            }
        }
        return Error::ok;
    }
    Error checkpoint(const char *stage) {
        if(fault && fault(stage,context)) return Error::io;
        return validate_sources();
    }
    ~Impl() {
        // Native Store/media custody ends before the independent bundle lease.
        // A previously closed Store alone never authorizes another full owner.
        media.clear();native_files.clear();
        store.reset();
        if(profile) ns_full_state_release_profile(profile);
    }
};
FullStateOwner::FullStateOwner(std::unique_ptr<Impl> impl): impl_(std::move(impl)) {}
FullStateOwner::~FullStateOwner() = default;
FullStateOwner::Result FullStateOwner::acquire(int library, const std::string &id,
    std::unique_ptr<FullStateOwner> &out, Fault fault, void *context) {
    out.reset();
    try {
        if(!component(id)) return {Error::invalid,false};
        auto p=std::make_unique<Impl>(); p->id=id;p->fault=fault;p->context=context;
        p->library.value=fcntl(library,F_DUPFD_CLOEXEC,3);
        struct stat library_stat;
        if(p->library.value<0 || fstat(p->library.value,&library_stat) || !S_ISDIR(library_stat.st_mode)) return {Error::invalid,false};
        for(auto marker:{".library-commit.pending"}) {
            auto e=absent(p->library.value,marker); if(e!=Error::ok) return {e,false};
        }
        p->bundle.value=openat(p->library.value,id.c_str(),O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
        if(p->bundle.value<0) return {Error::missing,false};
        // A separate open is essential: dup/adopting a launch OFD would let a
        // second owner share the old lock while media shutdown is still pending.
        p->lease.value=openat(p->bundle.value,".storage.lock",O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC,0600);
        if(p->lease.value<0) return {Error::io,false};
        struct stat held,named,bundle,named_bundle;
        if(fstat(p->lease.value,&held) || !S_ISREG(held.st_mode) || held.st_nlink!=1) return {Error::invalid,false};
        if(flock(p->lease.value,LOCK_EX|LOCK_NB)) return {errno==EWOULDBLOCK?Error::busy:Error::io,false};
        if(fstatat(p->bundle.value,".storage.lock",&named,AT_SYMLINK_NOFOLLOW) || !same(held,named) ||
           fstat(p->bundle.value,&bundle) || fstatat(p->library.value,id.c_str(),&named_bundle,AT_SYMLINK_NOFOLLOW) ||
           !same(bundle,named_bundle)) return {Error::conflict,false};
        for(auto marker:{".nvram-reset.pending", ".profile-migration.pending",".storage-transition.pending",".nvram-recovery.pending",".nvram-recovery.archive-id"}) {
            auto e=absent(p->bundle.value,marker); if(e!=Error::ok) return {e,false};
        }
        p->native.value=openat(p->bundle.value,"nvram-state",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
        if(p->native.value<0) return {Error::missing,false};
        auto epoch_error=random_nonce(p->epoch);if(epoch_error!=Error::ok)return {epoch_error,false};
        CreationIntent intent;
        auto e=canonical_metadata(p->native.value,intent); if(e!=Error::ok) return {e,false};
        p->store=std::make_unique<Store>();
        e=p->store->open_full_state_owned_at(p->native.value,intent.id,fault,context);
        if(e!=Error::ok) return {e,false};
        CreationIntent current;
        e=canonical_metadata(p->native.value,current);
        if(e!=Error::ok || current.id!=intent.id || current.transaction!=intent.transaction) return {e==Error::ok?Error::conflict:e,false};
        if((e=validate_native_baseline(p->native.value,*p->store,current))!=Error::ok) return {e,false};
        if(ns_full_state_capture_actual_profile(p->library.value,id.c_str(),uint64_t(bundle.st_dev),uint64_t(bundle.st_ino),&p->profile)) return {Error::conflict,false};
        if((e=profile_field(p->profile,0,p->profile_raw))!=Error::ok)return {e,false};
        p->intent=current;
        for(const char *name:{"creation.intent.v1","identity.json","creation.json","creation-committed.json","state.v1","previous.v1"}) {
            Media native;native.role=name;native.path=name;
            if(std::string(name)=="previous.v1" && absent(p->native.value,name)==Error::ok) {p->native_files.push_back(std::move(native));continue;}
            if((e=open_media(p->native.value,name,false,native))!=Error::ok ||
               (e=file_hash(native.file->value,native.sha256))!=Error::ok) return {e,false};
            p->native_files.push_back(std::move(native));
        }
        size_t count=0;
        if(ns_full_state_profile_role_count(p->profile,&count) || count<2 || count>1024) return {Error::invalid,false};
        p->media.reserve(count);
        std::set<std::pair<uint64_t,uint64_t>> mutable_objects;
        for(size_t i=0;i<count;++i) {
            Media media; std::string path;
            if((e=role_text(p->profile,i,0,media.role))!=Error::ok || (e=role_text(p->profile,i,1,path))!=Error::ok) return {e,false};
            size_t ignored=0;int writable=0;
            if(ns_full_state_profile_role(p->profile,i,1,nullptr,0,&ignored,&writable)) return {Error::invalid,false};
            media.path=path;
            if((e=open_media(p->bundle.value,path,writable!=0,media))!=Error::ok ||
               (e=file_hash(media.file->value,media.sha256))!=Error::ok) return {e,false};
            auto identity=std::make_pair(uint64_t(media.selected.st_dev),uint64_t(media.selected.st_ino));
            if(media.writable && !mutable_objects.insert(identity).second) return {Error::identity,false};
            p->media.push_back(std::move(media));
        }
        out.reset(new FullStateOwner(std::move(p)));
        return {Error::ok,false};
    } catch(...) { return {Error::io,false}; }
}
} // namespace ns_nvram

#include <map>
#include <mutex>
namespace {
std::mutex full_sessions_mutex;
std::map<uint64_t,std::unique_ptr<ns_nvram::FullStateOwner>> full_sessions;
uint64_t next_full_session=1;
}
extern "C" int ns_full_state_acquire(int library, const char *id, uint64_t *out) noexcept {
    try {
        if(!id || !out) return int(ns_nvram::Error::invalid);
        std::lock_guard<std::mutex> guard(full_sessions_mutex);
        if(!next_full_session) return int(ns_nvram::Error::conflict);
        std::unique_ptr<ns_nvram::FullStateOwner> owner;
        auto result=ns_nvram::FullStateOwner::acquire(library,id,owner);
        if(result.error!=ns_nvram::Error::ok) return int(result.error);
        auto handle=next_full_session;
        // Reserve registry bookkeeping before moving away the only live owner.
        full_sessions.emplace(handle,std::move(owner));
        ++next_full_session;
        *out=handle;
        return 0;
    } catch(...) { return int(ns_nvram::Error::io); }
}
extern "C" int ns_full_state_close(uint64_t handle) noexcept {
    try {
        std::lock_guard<std::mutex> guard(full_sessions_mutex);
        auto it=full_sessions.find(handle);
        if(it==full_sessions.end()) return int(ns_nvram::Error::conflict);
        full_sessions.erase(it);
        return 0;
    } catch(...) { return int(ns_nvram::Error::io); }
}

namespace ns_nvram {
struct FullStateOwner::VerifiedArchive::Impl {
    const FullStateOwner *owner=nullptr;
    std::string epoch;
    FD directory, lock, objects, native;
    ArchivePlan plan;
    Bytes manifest;
    std::vector<Media> copied;
};
FullStateOwner::VerifiedArchive::VerifiedArchive(std::unique_ptr<Impl> p):impl_(std::move(p)){}
FullStateOwner::VerifiedArchive::~VerifiedArchive()=default;
FullStateOwner::Result FullStateOwner::verify_archive(int directory,std::unique_ptr<VerifiedArchive> &out) {
    return verify_archive_contents(directory,out,true);
}
FullStateOwner::Result FullStateOwner::verify_archive_contents(int directory,std::unique_ptr<VerifiedArchive> &out,bool require_destination) {
    out.reset();
    try {
        auto &owner=*impl_;
        auto e=Error::ok;
        if(require_destination&&(e=owner.validate_sources())!=Error::ok)return {e,false};
        auto p=std::make_unique<VerifiedArchive::Impl>();p->owner=this;p->epoch=owner.epoch;
        p->directory.value=fcntl(directory,F_DUPFD_CLOEXEC,3);
        struct stat held,named;
        if(p->directory.value<0||fstat(p->directory.value,&held)||!S_ISDIR(held.st_mode))return {Error::invalid,false};
        p->lock.value=openat(p->directory.value,".archive.lock",O_RDWR|O_NOFOLLOW|O_CLOEXEC);
        if(p->lock.value<0||fstat(p->lock.value,&held)||!S_ISREG(held.st_mode)||held.st_nlink!=1)return {Error::invalid,false};
        if(flock(p->lock.value,LOCK_SH|LOCK_NB))return {Error::busy,false};
        if(fstatat(p->directory.value,".archive.lock",&named,AT_SYMLINK_NOFOLLOW)||!same(held,named)||named.st_nlink!=1)return {Error::conflict,false};
        if((e=exact_names(p->directory.value,{".archive.lock","archive.v1","objects","native"}))!=Error::ok)return {e,false};
        if((e=read_bounded(p->directory.value,"archive.v1",archive_manifest_limit,p->manifest))!=Error::ok||
           (e=decode_archive(p->manifest,p->plan))!=Error::ok)return {e,false};
        Bytes incarnation;if((e=profile_field(owner.profile,1,incarnation))!=Error::ok)return {e,false};
        if(p->plan.id!=owner.id||p->plan.native_id!=owner.intent.id||p->plan.context!=owner.intent.context_sha256||
           p->plan.incarnation!=std::string(incarnation.begin(),incarnation.end())||
           ns_full_state_archive_profile_valid(owner.profile,p->plan.raw_profile.data(),p->plan.raw_profile.size()))return {Error::identity,false};
        if(p->plan.records.size()!=owner.media.size()+owner.native_files.size())return {Error::invalid,false};
        p->objects.value=openat(p->directory.value,"objects",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
        p->native.value=openat(p->directory.value,"native",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
        if(p->objects.value<0||p->native.value<0)return {Error::invalid,false};
        std::set<std::string> object_names,native_names;
        p->copied.reserve(p->plan.records.size());
        for(size_t i=0;i<p->plan.records.size();++i) {
            const auto &r=p->plan.records[i];bool is_native=i>=owner.media.size();
            const auto &source=is_native?owner.native_files[i-owner.media.size()]:owner.media[i];
            uint32_t kind=is_native?3:source.writable?1:2;
            if(r.kind!=kind||r.role!=source.role||r.path!=source.path)return {Error::identity,false};
            if(!r.present) {if(!is_native||r.role!="previous.v1"||!r.object.empty())return {Error::invalid,false};continue;}
            if(kind==2) {
                if(r.bytes!=uint64_t(source.selected.st_size)||r.sha256!=source.sha256)return {Error::identity,false};
                continue;
            }
            const auto expected=is_native?r.role:"media-"+std::to_string(i)+".bin";
            if(r.object!=expected)return {Error::invalid,false};
            (is_native?native_names:object_names).insert(r.object);
            Media actual;actual.role=r.role;actual.path=r.path;
            if((e=open_media(is_native?p->native.value:p->objects.value,r.object,false,actual))!=Error::ok)return {e,false};
            if(uint64_t(actual.selected.st_size)!=r.bytes||(e=file_hash(actual.file->value,actual.sha256))!=Error::ok||actual.sha256!=r.sha256)return {e==Error::ok?Error::conflict:e,false};
            if(!is_native&&r.role=="prefs"&&ns_full_state_archive_prefs_valid(actual.file->value))return {Error::invalid,false};
            p->copied.push_back(std::move(actual));
        }
        if((e=exact_names(p->objects.value,object_names))!=Error::ok||(e=exact_names(p->native.value,native_names))!=Error::ok)return {e,false};
        CreationIntent archived;
        if((e=canonical_metadata(p->native.value,archived))!=Error::ok)return {e,false};
        if(archived.id!=owner.intent.id||archived.transaction!=owner.intent.transaction||archived.context_sha256!=owner.intent.context_sha256)return {Error::identity,false};
        if((e=validate_native_selection(p->native.value,nullptr,archived))!=Error::ok)return {e,false};
        if(!require_destination) {out.reset(new VerifiedArchive(std::move(p)));return {Error::ok,false};}
        if((e=owner.validate_sources())!=Error::ok)return {e,false};
        // Recheck the actual raw projection under the short library lock only
        // after streaming/census verification; hashing never holds this lock.
        Publication publication;if((e=publication.begin(owner.profile,owner.library.value))!=Error::ok||
            (e=publication.check())!=Error::ok)return {e,false};
        out.reset(new VerifiedArchive(std::move(p)));return {Error::ok,false};
    } catch(...) {return {Error::io,false};}
}
#include "nvram_full_state_restore.hpp"
FullStateOwner::Result FullStateOwner::archive(std::string &published_component) {
    published_component.clear();bool published=false;
    try {
        auto &owner=*impl_;auto e=owner.checkpoint("full_archive_begin");if(e!=Error::ok)return {e,false};
        ArchivePlan plan;plan.id=owner.id;plan.native_id=owner.intent.id;plan.context=owner.intent.context_sha256;
        if((e=random_nonce(plan.nonce))!=Error::ok)return {e,false};
        Bytes incarnation;if((e=profile_field(owner.profile,0,plan.raw_profile))!=Error::ok||
            (e=profile_field(owner.profile,1,incarnation))!=Error::ok)return {e,false};
        plan.incarnation.assign(incarnation.begin(),incarnation.end());
        plan.records.reserve(owner.media.size()+owner.native_files.size());
        for(size_t i=0;i<owner.media.size()+owner.native_files.size();++i) {
            bool native=i>=owner.media.size();const auto &source=native?owner.native_files[i-owner.media.size()]:owner.media[i];
            ArchiveRecord r;r.kind=native?3:source.writable?1:2;r.role=source.role;r.path=source.path;r.present=bool(source.file);
            if(r.present){r.bytes=uint64_t(source.selected.st_size);r.sha256=source.sha256;if(r.kind!=2)r.object=native?r.role:"media-"+std::to_string(i)+".bin";}
            plan.records.push_back(std::move(r));
        }
        Bytes manifest=encode_archive(plan);if(manifest.size()>archive_manifest_limit)return {Error::invalid,false};
        std::vector<uint8_t> buffer(65536); // Reserve copying/bookkeeping before effects.
        if((e=owner.checkpoint("full_archive_parent_mkdir"))!=Error::ok)return {e,false};
        if(mkdirat(owner.bundle.value,".full-state-archives",0700)&&errno!=EEXIST)return {Error::io,false};
        FD parent(openat(owner.bundle.value,".full-state-archives",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC));if(parent.value<0)return {Error::io,false};
        if((e=owner.checkpoint("full_archive_directory_mkdir"))!=Error::ok)return {e,false};
        if(mkdirat(parent.value,plan.nonce.c_str(),0700))return {Error::io,false};
        FD directory(openat(parent.value,plan.nonce.c_str(),O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC));if(directory.value<0)return {Error::io,false};
        full_state_detail::ArchiveProducerLock lock(directory.value);if((e=lock.acquire())!=Error::ok)return {e,false};
        if(mkdirat(directory.value,"objects",0700)||mkdirat(directory.value,"native",0700))return {Error::io,false};
        FD objects(openat(directory.value,"objects",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC));
        FD native(openat(directory.value,"native",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC));if(objects.value<0||native.value<0)return {Error::io,false};
        for(size_t i=0;i<plan.records.size();++i) {
            const auto &r=plan.records[i];if(!r.present||r.kind==2)continue;
            const auto &source=i<owner.media.size()?owner.media[i]:owner.native_files[i-owner.media.size()];
            if((e=owner.checkpoint("full_archive_object_copy"))!=Error::ok)return {e,false};
            if((e=copy_held_file(source,r.kind==3?native.value:objects.value,r.object,buffer))!=Error::ok)return {e,false};
            if((e=owner.checkpoint("full_archive_object_copied"))!=Error::ok)return {e,false};
        }
        if((e=owner.checkpoint("full_archive_objects_sync"))!=Error::ok)return {e,false};
        if(fsync(objects.value)||fsync(native.value)||fsync(lock.fd()))return {Error::io,false};
        if((e=owner.checkpoint("full_archive_manifest_publish"))!=Error::ok)return {e,false};
        Publication publication;if((e=publication.begin(owner.profile,owner.library.value))!=Error::ok)return {e,false};
        // Digests were re-read after the seam, before this short library lock.
        // Continuous bundle/media custody plus fresh named inode/size/timestamps
        // excludes a changed selection without hashing whole disks under it.
        if((e=owner.validate_sources(false))!=Error::ok||(e=publication.check())!=Error::ok)return {e,false};
        if((e=write_new(directory.value,"archive.v1",manifest))!=Error::ok) {
            struct stat st;published=!fstatat(directory.value,"archive.v1",&st,AT_SYMLINK_NOFOLLOW);return {e,published};
        }
        published=true;
        if((e=owner.validate_sources(false))!=Error::ok||(e=publication.check())!=Error::ok)return {e,true};
        if(fsync(directory.value)||fsync(parent.value)||fsync(owner.bundle.value))return {Error::indeterminate,true};
        if((e=publication.end())!=Error::ok)return {e,true};
        if((e=owner.checkpoint("full_archive_manifest_published"))!=Error::ok)return {e,true};
        // End the local transaction even if an unrelated pre-exec child still
        // holds a fork copy. Failure after publication must retain the archive
        // and report its visibility; it cannot be disguised as a verified result.
        if((e=lock.release(owner.fault,owner.context))!=Error::ok)return {e,true};
        std::unique_ptr<VerifiedArchive> verified;
        auto result=verify_archive(directory.value,verified);if(result.error!=Error::ok)return {result.error,true};
        published_component=plan.nonce;return {Error::ok,false};
    } catch(...) {return {Error::io,published};}
}
} // namespace ns_nvram

extern "C" int ns_full_state_archive(uint64_t handle,char *out,size_t capacity,int *visible) noexcept {
    try {
        if(!out||capacity<33||!visible)return int(ns_nvram::Error::invalid);
        *visible=0;std::lock_guard<std::mutex> guard(full_sessions_mutex);
        auto it=full_sessions.find(handle);if(it==full_sessions.end())return int(ns_nvram::Error::conflict);
        std::string component;auto result=it->second->archive(component);*visible=result.visible_indeterminate?1:0;
        if(result.error!=ns_nvram::Error::ok)return int(result.error);
        if(component.size()!=32)return int(ns_nvram::Error::invalid);
        std::memcpy(out,component.c_str(),33);return 0;
    }catch(...){if(visible)*visible=1;return int(ns_nvram::Error::indeterminate);}
}
extern "C" int ns_full_state_verify_archive(uint64_t handle,int directory) noexcept {
    try {
        std::lock_guard<std::mutex> guard(full_sessions_mutex);
        auto it=full_sessions.find(handle);if(it==full_sessions.end())return int(ns_nvram::Error::conflict);
        std::unique_ptr<ns_nvram::FullStateOwner::VerifiedArchive> verified;
        return int(it->second->verify_archive(directory,verified).error);
    }catch(...){return int(ns_nvram::Error::io);}
}
extern "C" int ns_full_state_restore(uint64_t handle,int directory,int *visible) noexcept {
    try {
        if(!visible)return int(ns_nvram::Error::invalid);*visible=0;
        std::lock_guard<std::mutex> guard(full_sessions_mutex);
        auto it=full_sessions.find(handle);if(it==full_sessions.end())return int(ns_nvram::Error::conflict);
        std::unique_ptr<ns_nvram::FullStateOwner::VerifiedArchive> verified;
        auto result=it->second->verify_archive(directory,verified);
        if(result.error!=ns_nvram::Error::ok)return int(result.error);
        std::unique_ptr<ns_nvram::FullStateOwner::RestoreTicket> ticket;
        result=it->second->prepare_restore(std::move(verified),ticket);
        if(result.error==ns_nvram::Error::ok)result=it->second->execute_restore(std::move(ticket));
        *visible=result.visible_indeterminate?1:0;return int(result.error);
    }catch(...){if(visible)*visible=1;return int(ns_nvram::Error::indeterminate);}
}
extern "C" int ns_full_state_resume(int library,const char *id,uint64_t *out,int *visible) noexcept {
    uint64_t reserved=0;
    try {
        if(!id||!out||!visible)return int(ns_nvram::Error::invalid);*out=0;*visible=0;
        std::lock_guard<std::mutex> guard(full_sessions_mutex);
        if(!next_full_session)return int(ns_nvram::Error::conflict);
        // Reserve registry bookkeeping before recovery can settle a publication
        // or install any selected file. Failure never loses its only live owner.
        reserved=next_full_session++;full_sessions.emplace(reserved,nullptr);
        std::unique_ptr<ns_nvram::FullStateOwner> owner;
        auto result=ns_nvram::FullStateOwner::acquire_resume(library,id,owner);
        std::unique_ptr<ns_nvram::FullStateOwner::ResumeTicket> ticket;
        if(result.error==ns_nvram::Error::ok)result=owner->prepare_resume("",ticket);
        if(result.error==ns_nvram::Error::ok)result=owner->execute_resume(std::move(ticket));
        *visible=result.visible_indeterminate?1:0;
        if(result.error!=ns_nvram::Error::ok){full_sessions.erase(reserved);return int(result.error);}
        full_sessions.find(reserved)->second=std::move(owner);*out=reserved;return 0;
    }catch(...){
        if(reserved){std::lock_guard<std::mutex> guard(full_sessions_mutex);full_sessions.erase(reserved);}
        if(visible)*visible=1;return int(ns_nvram::Error::indeterminate);
    }
}
// Fault-only binding for actual backend process controls. It cannot supply
// topology, source bytes or success authority; the concrete factory still reads
// the actual anchored profile and independently acquires every custody lock.
extern "C" int ns_full_state_acquire_fault(int library,const char *id,ns_nvram::Fault fault,void *context,uint64_t *out) noexcept {
    try {
        if(!id||!out)return int(ns_nvram::Error::invalid);*out=0;
        std::lock_guard<std::mutex> guard(full_sessions_mutex);
        std::unique_ptr<ns_nvram::FullStateOwner> owner;auto result=ns_nvram::FullStateOwner::acquire(library,id,owner,fault,context);
        if(result.error!=ns_nvram::Error::ok)return int(result.error);
        if(!next_full_session)return int(ns_nvram::Error::conflict);
        auto handle=next_full_session++;full_sessions.emplace(handle,std::move(owner));*out=handle;return 0;
    }catch(...){return int(ns_nvram::Error::io);}
}
