// Private ticket state is created only after actual independent verification.
struct FullStateOwner::RestoreTicket::Impl {
    FullStateOwner *owner=nullptr;
    std::string session,epoch,old_archive;
    FD parent,directory,lock,install,objects,native;
    std::unique_ptr<VerifiedArchive> target,original;
    std::vector<Media> staged;
    Bytes journal;
    NativeRestoreAuthority authority;
    std::unique_ptr<Store::PreparedRestore> prepared;
    bool barrier=false;
    std::weak_ptr<int> lifetime;
    Error validate(bool final, bool full_digest=true);
    ~Impl() { if(!lifetime.expired() && owner && owner->impl_->restore==this)owner->impl_->restore=nullptr; }
};
Error FullStateOwner::RestoreTicket::Impl::validate(bool final,bool full_digest) {
    if(lifetime.expired()||!owner||owner->impl_->restore!=this)return Error::identity;
    auto &held=*owner->impl_;
    if(!owner->native_restore_authority(*held.store,barrier))return Error::identity;
    Bytes bytes;Error e=Error::ok;
    for(auto capability:{target.get(),original.get()}) {
    auto &archive=*capability->impl_;
    if(read_bounded(archive.directory.value,"archive.v1",archive_manifest_limit,bytes)!=Error::ok||bytes!=archive.manifest)return Error::conflict;
    e=exact_names(archive.directory.value,{".archive.lock","archive.v1","native","objects"});if(e!=Error::ok)return e;
    struct stat retained,named;
    for(auto entry:{std::make_pair(archive.lock.value,".archive.lock"),std::make_pair(archive.native.value,"native"),std::make_pair(archive.objects.value,"objects")}) {
        if(fstat(entry.first,&retained)||fstatat(archive.directory.value,entry.second,&named,AT_SYMLINK_NOFOLLOW)||!same(retained,named))return Error::conflict;
    }
    std::set<std::string> object_names,native_names;
    for(const auto &record:archive.plan.records) {
        if(!record.present||record.kind==2)continue;
        (record.kind==3?native_names:object_names).insert(record.object);
        Media actual;
        if((e=open_media(record.kind==3?archive.native.value:archive.objects.value,record.object,false,actual,false))!=Error::ok||uint64_t(actual.selected.st_size)!=record.bytes)return Error::conflict;
        Media *saved=nullptr;for(auto &candidate:archive.copied)if(candidate.role==record.role&&candidate.path==record.path){saved=&candidate;break;}
        if(!saved||!same(saved->selected,actual.selected))return Error::conflict;
        if(full_digest) {std::string hash;if(file_hash(actual.file->value,hash)!=Error::ok||hash!=record.sha256)return Error::conflict;saved->selected=actual.selected;}
        else if(!same_stamp(saved->selected,actual.selected))return Error::conflict;
    }
    if((e=exact_names(archive.native.value,native_names))!=Error::ok||(e=exact_names(archive.objects.value,object_names))!=Error::ok)return e;
    CreationIntent archived;if(canonical_metadata(archive.native.value,archived)!=Error::ok||archived.id!=held.intent.id||archived.transaction!=held.intent.transaction||
       validate_native_selection(archive.native.value,nullptr,archived)!=Error::ok)return Error::identity;
    }
    auto &archive=*target->impl_;
    std::set<std::string> remaining_objects,remaining_native;
    std::set<std::string> selected_native{"owner.lock","state.v1","creation.intent.v1","identity.json","creation.json","creation-committed.json"};
    struct stat previous;
    if(!fstatat(held.native.value,"previous.v1",&previous,AT_SYMLINK_NOFOLLOW))selected_native.insert("previous.v1");
    else if(errno!=ENOENT)return Error::io;
    if((e=exact_names(held.native.value,selected_native))!=Error::ok)return e;
    for(size_t i=0;i<archive.plan.records.size();++i) {
        const auto &record=archive.plan.records[i];bool native=i>=held.media.size();
        auto &original=native?held.native_files[i-held.media.size()]:held.media[i];
        Media actual;auto directory=native?held.native.value:held.bundle.value;
        e=open_media(directory,original.path,false,actual,false);
        bool missing=e!=Error::ok&&absent(directory,original.path.c_str())==Error::ok;
        if(e!=Error::ok&&!missing)return e;
        bool old=this->original->impl_->plan.records[i].present?(original.file&&!missing&&same(original.selected,actual.selected)):missing;
        bool restored=record.present?(!missing&&staged[i].file&&same(staged[i].selected,actual.selected)):missing;
        if(record.kind==2)restored=old;
        if((final&&!restored)||(!final&&!old&&!restored))return Error::conflict;
        if(record.kind!=2&&staged[i].file) {
            auto staged_directory=native?this->native.value:objects.value;
            if(restored) {if(absent(staged_directory,record.object.c_str())!=Error::ok)return Error::conflict;}
            else {
                (native?remaining_native:remaining_objects).insert(record.object);
                Media pending;
                if(open_media(staged_directory,record.object,false,pending,false)!=Error::ok||!same(staged[i].selected,pending.selected)||uint64_t(pending.selected.st_size)!=record.bytes)return Error::conflict;
                if(full_digest){std::string digest;if(file_hash(pending.file->value,digest)!=Error::ok||digest!=record.sha256)return Error::conflict;staged[i].selected=pending.selected;}
                else if(!same_stamp(staged[i].selected,pending.selected))return Error::conflict;
            }
        }
        if(missing)continue;
        const auto &hash=restored?record.sha256:original.sha256;
        const auto size=restored?record.bytes:uint64_t(original.selected.st_size);
        if(uint64_t(actual.selected.st_size)!=size)return Error::conflict;
        auto &chosen=restored&&record.kind!=2?staged[i]:original;
        if(full_digest) {std::string digest;if(file_hash(actual.file->value,digest)!=Error::ok||digest!=hash)return Error::conflict;chosen.selected=actual.selected;}
        else if(!same_stamp(chosen.selected,actual.selected))return Error::conflict;
    }
    if((e=exact_names(objects.value,remaining_objects))!=Error::ok||(e=exact_names(native.value,remaining_native))!=Error::ok)return e;
    return Error::ok;
}
FullStateOwner::RestoreTicket::RestoreTicket(std::unique_ptr<Impl> p):impl_(std::move(p)){}
FullStateOwner::RestoreTicket::~RestoreTicket()=default;
const FullStateOwner::NativeRestoreAuthority *FullStateOwner::native_restore_authority(const Store &store,bool barrier) const {
    auto &owner=*impl_;auto ticket=owner.restore;
    if(!ticket||ticket->owner!=this||ticket->session!=owner.epoch||ticket->authority.store!=&store||
       owner.store.get()!=&store||ticket->authority.epoch!=ticket->epoch)return nullptr;
    struct stat held,named;
    if(fstat(owner.bundle.value,&held)||fstatat(owner.library.value,owner.id.c_str(),&named,AT_SYMLINK_NOFOLLOW)||!same(held,named)||
       fstat(owner.lease.value,&held)||fstatat(owner.bundle.value,".storage.lock",&named,AT_SYMLINK_NOFOLLOW)||!same(held,named)||held.st_nlink!=1||named.st_nlink!=1||
       fstat(owner.native.value,&held)||fstatat(owner.bundle.value,"nvram-state",&named,AT_SYMLINK_NOFOLLOW)||!same(held,named)||
       fstat(ticket->directory.value,&held)||fstatat(ticket->parent.value,ticket->epoch.c_str(),&named,AT_SYMLINK_NOFOLLOW)||!same(held,named))return nullptr;
    for(auto entry:{std::make_pair(ticket->parent.value,std::make_pair(owner.bundle.value,".full-state-restores")),
        std::make_pair(ticket->install.value,std::make_pair(ticket->directory.value,"install")),
        std::make_pair(ticket->native.value,std::make_pair(ticket->install.value,"native")),
        std::make_pair(ticket->objects.value,std::make_pair(ticket->install.value,"objects")),
        std::make_pair(ticket->lock.value,std::make_pair(ticket->directory.value,".restore.lock")),
        std::make_pair(ticket->target->impl_->directory.value,std::make_pair(ticket->directory.value,"target"))}) {
        if(fstat(entry.first,&held)||fstatat(entry.second.first,entry.second.second,&named,AT_SYMLINK_NOFOLLOW)||!same(held,named))return nullptr;
    }
    FD archives(openat(owner.bundle.value,".full-state-archives",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC));
    if(archives.value<0||fstat(ticket->original->impl_->directory.value,&held)||fstatat(archives.value,ticket->old_archive.c_str(),&named,AT_SYMLINK_NOFOLLOW)||!same(held,named))return nullptr;
    Bytes bytes;
    if(read_bounded(ticket->directory.value,"journal.v1",archive_manifest_limit*2,bytes)!=Error::ok||bytes!=ticket->journal)return nullptr;
    if(barrier && (read_bounded(owner.bundle.value,".storage-transition.pending",archive_manifest_limit*2,bytes)!=Error::ok||bytes!=ticket->journal))return nullptr;
    return &ticket->authority;
}
Error FullStateOwner::validate_native_restore_boundary(const Store &store) const {
    if(!native_restore_authority(store,true))return Error::identity;
    // A native hook may have changed retained evidence after the caller's last
    // validation. Reread the real old/target sets and mixed selection before
    // each native effect; a once-admitted private ticket is not lasting proof.
    return impl_->restore->validate(false);
}
#include "nvram_full_state_store.hpp"

FullStateOwner::Result FullStateOwner::prepare_restore(std::unique_ptr<VerifiedArchive> source,std::unique_ptr<RestoreTicket> &out) {
    out.reset();
    try {
        auto &owner=*impl_;if(owner.restore||!source||source->impl_->owner!=this||source->impl_->epoch!=owner.epoch)return {Error::identity,false};
        auto e=owner.checkpoint("full_restore_prepare");if(e!=Error::ok)return {e,false};
        std::unique_ptr<VerifiedArchive> verified;auto result=verify_archive(source->impl_->directory.value,verified);
        if(result.error!=Error::ok)return result;
        auto p=std::make_unique<RestoreTicket::Impl>();p->owner=this;p->session=owner.epoch;p->lifetime=owner.lifetime;
        if((e=random_nonce(p->epoch))!=Error::ok)return {e,false};
        if((result=archive(p->old_archive)).error!=Error::ok)return result;
        FD old_parent(openat(owner.bundle.value,".full-state-archives",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC));
        FD old(openat(old_parent.value,p->old_archive.c_str(),O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC));
        if(old.value<0)return {Error::io,false};
        if((result=verify_archive(old.value,p->original)).error!=Error::ok)return result;
        // All records and copy buffers are reserved before selected-file effects.
        p->staged.resize(verified->impl_->plan.records.size());std::vector<uint8_t> buffer(65536);
        if(mkdirat(owner.bundle.value,".full-state-restores",0700)&&errno!=EEXIST)return {Error::io,false};
        p->parent.value=openat(owner.bundle.value,".full-state-restores",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
        if(p->parent.value<0||mkdirat(p->parent.value,p->epoch.c_str(),0700))return {Error::io,false};
        p->directory.value=openat(p->parent.value,p->epoch.c_str(),O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
        if(p->directory.value<0)return {Error::io,false};
        p->lock.value=openat(p->directory.value,".restore.lock",O_RDWR|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
        if(p->lock.value<0||flock(p->lock.value,LOCK_EX|LOCK_NB)||mkdirat(p->directory.value,"target",0700)||mkdirat(p->directory.value,"install",0700))return {Error::io,false};
        FD target(openat(p->directory.value,"target",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC));
        p->install.value=openat(p->directory.value,"install",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
        if(target.value<0||p->install.value<0)return {Error::io,false};
        FD target_lock(openat(target.value,".archive.lock",O_RDWR|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600));
        if(target_lock.value<0||mkdirat(target.value,"objects",0700)||mkdirat(target.value,"native",0700)||
           mkdirat(p->install.value,"objects",0700)||mkdirat(p->install.value,"native",0700))return {Error::io,false};
        FD objects(openat(target.value,"objects",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC));
        FD native(openat(target.value,"native",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC));
        p->objects.value=openat(p->install.value,"objects",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
        p->native.value=openat(p->install.value,"native",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
        if(objects.value<0||native.value<0||p->objects.value<0||p->native.value<0)return {Error::io,false};
        const auto &plan=verified->impl_->plan;
        for(size_t i=0;i<plan.records.size();++i) {
            const auto &r=plan.records[i];if(!r.present||r.kind==2)continue;
            const Media *actual=nullptr;for(const auto &item:verified->impl_->copied)if(item.role==r.role&&item.path==r.path){actual=&item;break;}
            if(!actual)return {Error::invalid,false};
            if((e=owner.checkpoint("full_restore_stage_copy"))!=Error::ok)return {e,false};
            if((e=copy_held_file(*actual,r.kind==3?native.value:objects.value,r.object,buffer))!=Error::ok||
               (e=copy_held_file(*actual,r.kind==3?p->native.value:p->objects.value,r.object,buffer))!=Error::ok)return {e,false};
            auto &staged=p->staged[i];staged.role=r.role;staged.path=r.path;staged.sha256=r.sha256;
            if((e=open_media(r.kind==3?p->native.value:p->objects.value,r.object,true,staged))!=Error::ok)return {e,false};
            if((e=owner.checkpoint("full_restore_stage_copied"))!=Error::ok)return {e,false};
        }
        if((e=write_new(target.value,"archive.v1",verified->impl_->manifest))!=Error::ok||fsync(objects.value)||fsync(native.value)||
           fsync(target_lock.value)||fsync(target.value)||fsync(p->objects.value)||fsync(p->native.value)||fsync(p->install.value))return {Error::io,false};
        if((result=verify_archive(target.value,p->target)).error!=Error::ok)return result;
        // Canonical journal binds complete old/target plans and the actual
        // original/staged inode choices, not an asserted caller hash.
        p->journal=Bytes{'N','S','F','S','R','S','0','1'};
        append_text(p->journal,p->epoch);append_text(p->journal,p->old_archive);
        append_u32(p->journal,uint32_t(p->target->impl_->manifest.size()));p->journal.insert(p->journal.end(),p->target->impl_->manifest.begin(),p->target->impl_->manifest.end());
        append_u32(p->journal,uint32_t(p->original->impl_->manifest.size()));p->journal.insert(p->journal.end(),p->original->impl_->manifest.begin(),p->original->impl_->manifest.end());
        for(size_t i=0;i<plan.records.size();++i) {
            const auto &original=i<owner.media.size()?owner.media[i]:owner.native_files[i-owner.media.size()];
            for(auto n:{uint64_t(original.selected.st_dev),uint64_t(original.selected.st_ino),uint64_t(p->staged[i].selected.st_dev),uint64_t(p->staged[i].selected.st_ino)})append_u64(p->journal,n);
        }
        if((e=owner.checkpoint("full_restore_journal_publish"))!=Error::ok)return {e,false};
        if((e=write_new(p->directory.value,"journal.v1",p->journal))!=Error::ok||fsync(p->directory.value)||fsync(p->parent.value)||fsync(owner.bundle.value))return {Error::io,false};
        if((e=owner.checkpoint("full_restore_journal_published"))!=Error::ok)return {e,false};
        p->authority.store=owner.store.get();p->authority.epoch=p->epoch;p->authority.prepared_directory=p->native.value;
        if((e=read_bounded(p->native.value,"state.v1",128+max_payload,p->authority.state))!=Error::ok)return {e,false};
        p->authority.previous_present=absent(p->native.value,"previous.v1")!=Error::ok;
        if(p->authority.previous_present&&(e=read_bounded(p->native.value,"previous.v1",128+max_payload,p->authority.previous))!=Error::ok)return {e,false};
        owner.restore=p.get();
        if((e=owner.store->prepare_full_restore(*this,p->prepared))!=Error::ok)return {e,false};
        if((e=owner.checkpoint("full_restore_barrier_publish"))!=Error::ok)return {e,false};
        Publication publication;if((e=publication.begin(owner.profile,owner.library.value))!=Error::ok)return {e,false};
        if((e=owner.validate_sources(false))!=Error::ok||(e=publication.check())!=Error::ok)return {e,false};
        if((e=write_new(owner.bundle.value,".storage-transition.pending",p->journal))!=Error::ok) {
            struct stat st;bool visible=!fstatat(owner.bundle.value,".storage-transition.pending",&st,AT_SYMLINK_NOFOLLOW);return {e,visible};
        }
        p->barrier=true;
        if(fsync(owner.bundle.value))return {Error::indeterminate,true};
        if((e=publication.check())!=Error::ok)return {e,true};
        if((e=publication.end())!=Error::ok)return {e,true};
        out.reset(new RestoreTicket(std::move(p)));return {Error::ok,false};
    } catch(...) {struct stat st;return {Error::io,!fstatat(impl_->bundle.value,".storage-transition.pending",&st,AT_SYMLINK_NOFOLLOW)};}
}

FullStateOwner::Result FullStateOwner::execute_restore(std::unique_ptr<RestoreTicket> consumed) {
    if(!consumed||!consumed->impl_)return {Error::identity,false};
    auto &p=*consumed->impl_;auto &owner=*impl_;
    if(p.owner!=this||p.session!=owner.epoch||owner.restore!=&p||!p.barrier)return {Error::identity,false};
    try {
        auto checkpoint=[&](const char *stage,bool final=false,bool digest=true) {
            if(owner.fault&&owner.fault(stage,owner.context))return Error::io;
            return p.validate(final,digest);
        };
        auto e=checkpoint("full_restore_install_begin");if(e!=Error::ok)return {e,true};
        const auto &records=p.target->impl_->plan.records;
        for(size_t i=0;i<records.size();++i) {
            const auto &r=records[i];if(!r.present||r.kind==2||r.role=="state.v1"||r.role=="previous.v1")continue;
            if((e=checkpoint("full_restore_component_install"))!=Error::ok)return {e,true};
            bool native=r.kind==3;Media destination;
            if((e=open_media(native?owner.native.value:owner.bundle.value,r.path,false,destination,false))!=Error::ok)return {e,true};
            if(same(destination.selected,p.staged[i].selected))continue;
            if(renameat(native?p.native.value:p.objects.value,r.object.c_str(),destination.parent->value,destination.leaf.c_str()))return {Error::io,true};
            if(fsync(destination.parent->value)||fsync(native?p.native.value:p.objects.value))return {Error::indeterminate,true};
            if((e=checkpoint("full_restore_component_installed"))!=Error::ok)return {e,true};
        }
        if((e=checkpoint("full_restore_native_install"))!=Error::ok)return {e,true};
        if((e=owner.store->install_full_restore(*p.prepared))!=Error::ok)return {e,true};
        if((e=owner.store->verify_full_restore(*p.prepared))!=Error::ok)return {e,true};
        if((e=validate_native_baseline(owner.native.value,*owner.store,owner.intent))!=Error::ok)return {e,true};
        if((e=checkpoint("full_restore_selection_verified",true))!=Error::ok)return {e,true};
        Publication publication;if((e=publication.begin(owner.profile,owner.library.value))!=Error::ok)return {e,true};
        // All streaming readback is complete before this short lock. Recheck
        // actual names/inodes, metadata/native census and raw incarnation here.
        if((e=checkpoint("full_restore_manifest_publish",true,false))!=Error::ok||(e=publication.check())!=Error::ok)return {e,true};
        int visible=0;const auto &raw=p.target->impl_->plan.raw_profile;
        if(ns_full_state_publish_restored_profile(owner.profile,publication.nonce,p.epoch.c_str(),raw.data(),raw.size(),&visible))return {visible?Error::indeterminate:Error::conflict,true};
        if((e=checkpoint("full_restore_manifest_published",true,false))!=Error::ok||(e=publication.check())!=Error::ok)return {e,true};
        if((e=publication.end())!=Error::ok)return {e,true};
        if((e=checkpoint("full_restore_complete",true))!=Error::ok)return {e,true};
        // Completion is durable before clearing the canonical admission barrier.
        // Both full old and target archives remain; no guessed rollback occurs.
        Bytes completed;
        if(read_bounded(p.directory.value,"completion.v1",archive_manifest_limit*2,completed)==Error::ok) {
            if(completed!=p.journal)return {Error::conflict,true};
        } else if((e=write_new(p.directory.value,"completion.v1",p.journal))!=Error::ok)return {e,true};
        if(fsync(p.directory.value)||fsync(p.parent.value)||fsync(owner.bundle.value))return {Error::indeterminate,true};
        if((e=checkpoint("full_restore_marker_unlink",true))!=Error::ok)return {e,true};
        if(unlinkat(owner.bundle.value,".storage-transition.pending",0))return {Error::indeterminate,true};
        if(owner.fault&&owner.fault("full_restore_marker_unlinked",owner.context))return {Error::indeterminate,true};
        if(fsync(owner.bundle.value))return {Error::indeterminate,true};
        if(owner.fault&&owner.fault("full_restore_marker_directory_synced",owner.context))return {Error::indeterminate,true};
        // Move retained locked installed descriptors into the ordinary live
        // owner. Future commits use current state, not historical restore hashes.
        for(size_t i=0;i<records.size();++i) {
            const auto &r=records[i];if(r.kind==2)continue;
            bool native=i>=owner.media.size();auto &destination=native?owner.native_files[i-owner.media.size()]:owner.media[i];
            if(!r.present){destination.file.reset();destination.selected={};destination.sha256.clear();continue;}
            Media named;if((e=open_media(native?owner.native.value:owner.bundle.value,r.path,false,named,false))!=Error::ok)return {e,true};
            p.staged[i].parent=std::move(named.parent);p.staged[i].leaf=std::move(named.leaf);p.staged[i].selected=named.selected;
            destination=std::move(p.staged[i]);
        }
        if((e=profile_field(owner.profile,0,owner.profile_raw))!=Error::ok)return {e,true};
        owner.restore=nullptr;
        if((e=owner.validate_sources())!=Error::ok)return {e,true};
        return {Error::ok,false};
    }catch(...){return {Error::indeterminate,true};}
}

namespace {
struct RestoreJournal {
    std::string epoch,original;
    Bytes target_manifest,original_manifest;
    ArchivePlan target,old;
    struct Inodes {uint64_t old_device,old_inode,new_device,new_inode;};
    std::vector<Inodes> records;
};
Error decode_restore_journal(const Bytes &bytes,RestoreJournal &out) {
    if(bytes.size()<8||bytes.size()>archive_manifest_limit*2||std::memcmp(bytes.data(),"NSFSRS01",8))return Error::invalid;
    size_t offset=8;bool valid=true;
    auto u32=[&](){uint32_t n=0;if(offset>bytes.size()||bytes.size()-offset<4){valid=false;return n;}for(unsigned i=0;i<4;++i)n|=uint32_t(bytes[offset++])<<(8*i);return n;};
    auto u64=[&](){uint64_t n=0;if(offset>bytes.size()||bytes.size()-offset<8){valid=false;return n;}for(unsigned i=0;i<8;++i)n|=uint64_t(bytes[offset++])<<(8*i);return n;};
    auto blob=[&](size_t limit){Bytes b;auto length=u32();if(!valid||length>limit||offset>bytes.size()||length>bytes.size()-offset){valid=false;return b;}b.assign(bytes.begin()+offset,bytes.begin()+offset+length);offset+=length;return b;};
    RestoreJournal p;auto epoch=blob(32),original=blob(32);p.epoch.assign(epoch.begin(),epoch.end());p.original.assign(original.begin(),original.end());
    p.target_manifest=blob(archive_manifest_limit);p.original_manifest=blob(archive_manifest_limit);
    if(!valid||!lower_hash(p.epoch,32)||!lower_hash(p.original,32)||decode_archive(p.target_manifest,p.target)!=Error::ok||decode_archive(p.original_manifest,p.old)!=Error::ok||p.old.nonce!=p.original||p.old.records.size()!=p.target.records.size())return Error::invalid;
    p.records.reserve(p.target.records.size());
    for(size_t i=0;i<p.target.records.size();++i)p.records.push_back({u64(),u64(),u64(),u64()});
    if(!valid||offset!=bytes.size())return Error::invalid;
    Bytes canonical{'N','S','F','S','R','S','0','1'};append_text(canonical,p.epoch);append_text(canonical,p.original);
    for(auto manifest:{&p.target_manifest,&p.original_manifest}){append_u32(canonical,uint32_t(manifest->size()));canonical.insert(canonical.end(),manifest->begin(),manifest->end());}
    for(auto record:p.records)for(auto n:{record.old_device,record.old_inode,record.new_device,record.new_inode})append_u64(canonical,n);
    if(canonical!=bytes)return Error::invalid;out=std::move(p);return Error::ok;
}
}

FullStateOwner::Result FullStateOwner::acquire_resume(int library,const std::string &id,std::unique_ptr<FullStateOwner> &out,Fault fault,void *context) {
    out.reset();
    try {
        if(!component(id))return {Error::invalid,false};
        auto initial=std::make_unique<Impl>();initial->id=id;initial->fault=fault;initial->context=context;
        initial->library.value=fcntl(library,F_DUPFD_CLOEXEC,3);struct stat held,named,bundle;
        if(initial->library.value<0||fstat(initial->library.value,&held)||!S_ISDIR(held.st_mode))return {Error::invalid,false};
        initial->bundle.value=openat(initial->library.value,id.c_str(),O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
        if(initial->bundle.value<0)return {Error::missing,false};
        initial->lease.value=openat(initial->bundle.value,".storage.lock",O_RDWR|O_NOFOLLOW|O_CLOEXEC);
        if(initial->lease.value<0||fstat(initial->lease.value,&held)||!S_ISREG(held.st_mode)||held.st_nlink!=1)return {Error::invalid,false};
        if(flock(initial->lease.value,LOCK_EX|LOCK_NB))return {errno==EWOULDBLOCK?Error::busy:Error::io,false};
        if(fstatat(initial->bundle.value,".storage.lock",&named,AT_SYMLINK_NOFOLLOW)||!same(held,named)||named.st_nlink!=1||
           fstat(initial->bundle.value,&bundle)||fstatat(initial->library.value,id.c_str(),&named,AT_SYMLINK_NOFOLLOW)||!same(bundle,named))return {Error::conflict,false};
        for(auto marker:{".nvram-reset.pending", ".profile-migration.pending",".nvram-recovery.pending",".nvram-recovery.archive-id"}){auto e=absent(initial->bundle.value,marker);if(e!=Error::ok)return {e,true};}
        Bytes marker;auto e=read_bounded(initial->bundle.value,".storage-transition.pending",archive_manifest_limit*2,marker);if(e!=Error::ok)return {e,false};
        RestoreJournal journal;if((e=decode_restore_journal(marker,journal))!=Error::ok||journal.target.id!=id||journal.old.id!=id)return {Error::invalid,true};
        auto acquired=std::unique_ptr<FullStateOwner>(new FullStateOwner(std::move(initial)));auto &owner=*acquired->impl_;
        if((e=random_nonce(owner.epoch))!=Error::ok)return {e,true};
        auto p=std::make_unique<RestoreTicket::Impl>();p->owner=acquired.get();p->session=owner.epoch;p->lifetime=owner.lifetime;p->epoch=journal.epoch;p->old_archive=journal.original;p->journal=marker;p->barrier=true;
        p->parent.value=openat(owner.bundle.value,".full-state-restores",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
        p->directory.value=openat(p->parent.value,p->epoch.c_str(),O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
        if(p->parent.value<0||p->directory.value<0)return {Error::invalid,true};
        p->lock.value=openat(p->directory.value,".restore.lock",O_RDWR|O_NOFOLLOW|O_CLOEXEC);
        if(p->lock.value<0||flock(p->lock.value,LOCK_EX|LOCK_NB))return {Error::busy,true};
        if(fstat(p->lock.value,&held)||!S_ISREG(held.st_mode)||held.st_nlink!=1||fstatat(p->directory.value,".restore.lock",&named,AT_SYMLINK_NOFOLLOW)||!same(held,named))return {Error::identity,true};
        Bytes actual;if(read_bounded(p->directory.value,"journal.v1",archive_manifest_limit*2,actual)!=Error::ok||actual!=marker)return {Error::conflict,true};
        std::set<std::string> names{".restore.lock","journal.v1","target","install"};
        if(absent(p->directory.value,"completion.v1")!=Error::ok)names.insert("completion.v1");
        if((e=exact_names(p->directory.value,names))!=Error::ok)return {e,true};
        if(names.count("completion.v1")&&(read_bounded(p->directory.value,"completion.v1",archive_manifest_limit*2,actual)!=Error::ok||actual!=marker))return {Error::conflict,true};
        p->install.value=openat(p->directory.value,"install",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
        p->objects.value=openat(p->install.value,"objects",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
        p->native.value=openat(p->install.value,"native",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
        if(p->install.value<0||p->objects.value<0||p->native.value<0||exact_names(p->install.value,{"objects","native"})!=Error::ok)return {Error::invalid,true};
        owner.native.value=openat(owner.bundle.value,"nvram-state",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
        if(owner.native.value<0||(e=canonical_metadata(owner.native.value,owner.intent))!=Error::ok)return {Error::identity,true};
        owner.store=std::make_unique<Store>();if((e=owner.store->open_full_state_resume_at(owner.native.value,owner.intent.id,fault,context))!=Error::ok)return {e,true};
        if(ns_full_state_capture_pending_profile(owner.library.value,id.c_str(),uint64_t(bundle.st_dev),uint64_t(bundle.st_ino),&owner.profile))return {Error::conflict,true};
        if((e=profile_field(owner.profile,0,owner.profile_raw))!=Error::ok)return {e,true};
        size_t count=0;if(ns_full_state_profile_role_count(owner.profile,&count)||count<2||count>1024)return {Error::invalid,true};
        owner.media.resize(count);
        for(size_t i=0;i<count;++i) {
            auto &media=owner.media[i];size_t ignored=0;int writable=0;
            if(role_text(owner.profile,i,0,media.role)!=Error::ok||role_text(owner.profile,i,1,media.path)!=Error::ok||ns_full_state_profile_role(owner.profile,i,1,nullptr,0,&ignored,&writable))return {Error::invalid,true};
            if((e=open_media(owner.bundle.value,media.path,writable!=0,media))!=Error::ok||(e=file_hash(media.file->value,media.sha256))!=Error::ok)return {e,true};
        }
        for(auto name:{"creation.intent.v1","identity.json","creation.json","creation-committed.json","state.v1","previous.v1"}) {
            Media media;media.role=name;media.path=name;
            if(std::string(name)!="previous.v1"||absent(owner.native.value,name)!=Error::ok) {
                if((e=open_media(owner.native.value,name,false,media))!=Error::ok||(e=file_hash(media.file->value,media.sha256))!=Error::ok)return {e,true};
            }
            owner.native_files.push_back(std::move(media));
        }
        FD target(openat(p->directory.value,"target",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC));
        FD archives(openat(owner.bundle.value,".full-state-archives",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC));
        FD original(openat(archives.value,p->old_archive.c_str(),O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC));
        if(target.value<0||original.value<0)return {Error::invalid,true};
        auto result=acquired->verify_archive_contents(target.value,p->target,false);if(result.error!=Error::ok)return {result.error,true};
        result=acquired->verify_archive_contents(original.value,p->original,false);if(result.error!=Error::ok)return {result.error,true};
        if(p->target->impl_->manifest!=journal.target_manifest||p->original->impl_->manifest!=journal.original_manifest)return {Error::conflict,true};
        if(ns_full_state_resume_projection_valid(owner.profile,journal.old.raw_profile.data(),journal.old.raw_profile.size(),journal.target.raw_profile.data(),journal.target.raw_profile.size()))return {Error::conflict,true};
        p->staged.resize(journal.records.size());
        for(size_t i=0;i<journal.records.size();++i) {
            bool native=i>=count;auto &current=native?owner.native_files[i-count]:owner.media[i];
            const auto &target_record=journal.target.records[i];const auto &old_record=journal.old.records[i];const auto &ids=journal.records[i];
            if(target_record.role!=old_record.role||target_record.path!=old_record.path||target_record.kind!=old_record.kind)return {Error::identity,true};
            bool was_old=current.file?uint64_t(current.selected.st_dev)==ids.old_device&&uint64_t(current.selected.st_ino)==ids.old_inode:!old_record.present;
            bool installed=current.file?uint64_t(current.selected.st_dev)==ids.new_device&&uint64_t(current.selected.st_ino)==ids.new_inode:!target_record.present;
            if(target_record.kind==2) {
                if(!was_old||!current.file||current.sha256!=old_record.sha256||current.sha256!=target_record.sha256)return {Error::identity,true};continue;
            }
            if(!was_old&&!installed)return {Error::identity,true};
            auto &stage=p->staged[i];stage.role=target_record.role;stage.path=target_record.path;stage.sha256=target_record.sha256;
            if(target_record.present) {
                if(installed) {
                    if(current.sha256!=target_record.sha256||uint64_t(current.selected.st_size)!=target_record.bytes)return {Error::conflict,true};
                    stage=std::move(current);stage.role=target_record.role;stage.path=target_record.path;stage.sha256=target_record.sha256;
                    if(flock(stage.file->value,LOCK_EX|LOCK_NB))return {Error::busy,true};
                } else {
                    if((e=open_media(native?p->native.value:p->objects.value,target_record.object,true,stage))!=Error::ok||
                       uint64_t(stage.selected.st_dev)!=ids.new_device||uint64_t(stage.selected.st_ino)!=ids.new_inode||uint64_t(stage.selected.st_size)!=target_record.bytes)return {Error::identity,true};
                    std::string hash;if(file_hash(stage.file->value,hash)!=Error::ok||hash!=target_record.sha256)return {Error::conflict,true};
                }
            }
            if(was_old&&current.file&&(current.sha256!=old_record.sha256||uint64_t(current.selected.st_size)!=old_record.bytes))return {Error::conflict,true};
            current.role=old_record.role;current.path=old_record.path;current.sha256=old_record.sha256;
            current.selected.st_dev=dev_t(ids.old_device);current.selected.st_ino=ino_t(ids.old_inode);current.selected.st_size=off_t(old_record.bytes);
            if(target_record.role=="state.v1")p->authority.state_installed=installed;
            if(target_record.role=="previous.v1")p->authority.previous_installed=installed;
        }
        p->authority.store=owner.store.get();p->authority.epoch=p->epoch;p->authority.resume=true;p->authority.prepared_directory=p->native.value;
        if(read_bounded(p->target->impl_->native.value,"state.v1",128+max_payload,p->authority.state)!=Error::ok)return {Error::invalid,true};
        p->authority.previous_present=absent(p->target->impl_->native.value,"previous.v1")!=Error::ok;
        if(p->authority.previous_present&&read_bounded(p->target->impl_->native.value,"previous.v1",128+max_payload,p->authority.previous)!=Error::ok)return {Error::invalid,true};
        owner.restore=p.get();
        if((e=p->validate(false))!=Error::ok)return {e,true};
        // A pending sole CAS can exist only after complete installation. The
        // actual settlement additionally verifies its exact retained plan/data.
        if(absent(owner.library.value,".library-commit.pending")!=Error::ok&&(e=p->validate(true))!=Error::ok)return {e,true};
        if(ns_full_state_settle_own_publication(owner.profile,p->epoch.c_str()))return {Error::conflict,true};
        if((e=owner.store->prepare_full_restore(*acquired,p->prepared))!=Error::ok)return {e,true};
        owner.pending_restore.reset(new RestoreTicket(std::move(p)));out=std::move(acquired);return {Error::ok,false};
    }catch(...){return {Error::indeterminate,true};}
}
struct FullStateOwner::ResumeTicket::Impl {
    FullStateOwner *owner=nullptr;std::string session;
    std::unique_ptr<RestoreTicket> restore;
};
FullStateOwner::ResumeTicket::ResumeTicket(std::unique_ptr<Impl> p):impl_(std::move(p)){}
FullStateOwner::ResumeTicket::~ResumeTicket()=default;
FullStateOwner::Result FullStateOwner::prepare_resume(const std::string &component,std::unique_ptr<ResumeTicket> &out) {
    out.reset();auto &owner=*impl_;
    if(!owner.pending_restore||(!component.empty()&&component!=owner.pending_restore->impl_->epoch))return {Error::identity,true};
    auto e=owner.pending_restore->impl_->validate(false);if(e!=Error::ok)return {e,true};
    auto ticket=std::make_unique<ResumeTicket::Impl>();ticket->owner=this;ticket->session=owner.epoch;ticket->restore=std::move(owner.pending_restore);
    out.reset(new ResumeTicket(std::move(ticket)));return {Error::ok,false};
}
FullStateOwner::Result FullStateOwner::execute_resume(std::unique_ptr<ResumeTicket> consumed) {
    if(!consumed||consumed->impl_->owner!=this||consumed->impl_->session!=impl_->epoch)return {Error::identity,true};
    return execute_restore(std::move(consumed->impl_->restore));
}
