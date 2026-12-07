// Quarantined resume custody is deliberately separate from ordinary open. It
// acquires a new owner.lock OFD without adopting any current Snapshot or lineage.
Error Store::open_full_state_resume_at(int native,const std::string &id,Fault f,void *ctx) {
    close();directory_=fcntl(native,F_DUPFD_CLOEXEC,3);
    layout_=Layout::core99_parameter_banks;identity_=id;fault_=f;context_=ctx;poisoned_=true;
    if(directory_<0)return Error::io;
    lock_=openat(directory_,"owner.lock",O_RDWR|O_NOFOLLOW|O_CLOEXEC);
    struct stat held,named;
    if(lock_<0||fstat(lock_,&held)||!S_ISREG(held.st_mode)||held.st_nlink!=1)return Error::invalid;
    if(flock(lock_,LOCK_EX|LOCK_NB))return errno==EWOULDBLOCK?Error::busy:Error::io;
    if(fstatat(directory_,"owner.lock",&named,AT_SYMLINK_NOFOLLOW)||!same(held,named)||named.st_nlink!=1)return Error::conflict;
    return Error::ok;
}
// Private Store definitions compiled only with the concrete FullStateOwner.
// The ordinary Store library gains no public byte/hash restore entry point.
Store::PreparedRestore::~PreparedRestore() { if(directory>=0)::close(directory); }
Error Store::prepare_full_restore(const FullStateOwner &owner,std::unique_ptr<PreparedRestore> &out) {
    out.reset();
    auto authority=owner.native_restore_authority(*this,false);
    if(!authority || authority->store!=this || authority->epoch.empty() || (!authority->resume && (poisoned_ || !current_)) ||
       layout_!=Layout::core99_parameter_banks || directory_<0 || lock_<0)return Error::identity;
    std::shared_ptr<const Snapshot> baseline;auto e=Error::ok;
    if(!authority->resume&&(e=verify_current(baseline))!=Error::ok)return e;
    Snapshot selected,previous;
    if((e=decode_for_layout(authority->state,identity_,layout_,selected))!=Error::ok)return e;
    if(authority->previous_present) {
        if((e=decode_for_layout(authority->previous,identity_,layout_,previous))!=Error::ok)return e;
        if(previous.generation==std::numeric_limits<uint64_t>::max() || previous.generation+1!=selected.generation)return Error::invalid;
    } else if(selected.generation!=1)return Error::invalid;
    auto prepared=std::make_unique<PreparedRestore>();
    prepared->owner=&owner;prepared->epoch=authority->epoch;
    prepared->state=authority->state;prepared->previous=authority->previous;
    prepared->previous_present=authority->previous_present;
    prepared->state_installed=authority->state_installed;prepared->previous_installed=authority->previous_installed;
    prepared->selected=std::make_shared<const Snapshot>(std::move(selected));
    prepared->directory=fcntl(authority->prepared_directory,F_DUPFD_CLOEXEC,3);
    if(prepared->directory<0)return Error::io;
    Bytes bytes;
    if((e=read_bounded(prepared->state_installed?directory_:prepared->directory,"state.v1",128+max_payload,bytes))!=Error::ok||bytes!=prepared->state)return Error::conflict;
    if(prepared->previous_present) {
        if((e=read_bounded(prepared->previous_installed?directory_:prepared->directory,"previous.v1",128+max_payload,bytes))!=Error::ok||bytes!=prepared->previous)return Error::conflict;
    } else if((e=absent(prepared->previous_installed?directory_:prepared->directory,"previous.v1"))!=Error::ok)return e;
    struct stat state,prior;
    if(fstatat(prepared->state_installed?directory_:prepared->directory,"state.v1",&state,AT_SYMLINK_NOFOLLOW))return Error::io;
    prepared->state_device=uint64_t(state.st_dev);prepared->state_inode=uint64_t(state.st_ino);
    if(prepared->previous_present) {
        if(fstatat(prepared->previous_installed?directory_:prepared->directory,"previous.v1",&prior,AT_SYMLINK_NOFOLLOW))return Error::io;
        prepared->previous_device=uint64_t(prior.st_dev);prepared->previous_inode=uint64_t(prior.st_ino);
    }
    out=std::move(prepared);return Error::ok;
}
Error Store::install_full_restore(PreparedRestore &prepared) {
    auto authority=prepared.owner?prepared.owner->native_restore_authority(*this,true):nullptr;
    if(!authority || authority->store!=this || authority->epoch!=prepared.epoch ||
       authority->state!=prepared.state || authority->previous!=prepared.previous ||
       authority->previous_present!=prepared.previous_present)return Error::identity;
    struct stat held,named;
    if(fstat(lock_,&held)||fstatat(directory_,"owner.lock",&named,AT_SYMLINK_NOFOLLOW)||
       !same(held,named)||held.st_nlink!=1||named.st_nlink!=1)return Error::conflict;
    Bytes bytes;auto e=read_bounded(prepared.state_installed?directory_:prepared.directory,"state.v1",128+max_payload,bytes);
    if(e!=Error::ok||bytes!=prepared.state)return Error::conflict;
    if(prepared.previous_present) {
        if((e=read_bounded(prepared.previous_installed?directory_:prepared.directory,"previous.v1",128+max_payload,bytes))!=Error::ok||bytes!=prepared.previous)return Error::conflict;
    } else if((e=absent(prepared.previous_installed?directory_:prepared.directory,"previous.v1"))!=Error::ok)return e;
    // From the first selected-file effect, cached state cannot authorize normal
    // commits. The exact same owner.lock stays held until actual verification.
    poisoned_=true;
    auto validate_stage=[&](bool previous) {
        Bytes current;struct stat named;
        const auto name=previous?"previous.v1":"state.v1";
        auto directory=(previous?prepared.previous_installed:prepared.state_installed)?directory_:prepared.directory;
        if(read_bounded(directory,name,128+max_payload,current)!=Error::ok||current!=(previous?prepared.previous:prepared.state)||
           fstatat(directory,name,&named,AT_SYMLINK_NOFOLLOW)||uint64_t(named.st_dev)!=(previous?prepared.previous_device:prepared.state_device)||
           uint64_t(named.st_ino)!=(previous?prepared.previous_inode:prepared.state_inode))return Error::conflict;
        return Error::ok;
    };
    if(fault("full_restore_native_previous"))return Error::io;
    if(prepared.owner->validate_native_restore_boundary(*this)!=Error::ok||validate_stage(false)!=Error::ok||
       (prepared.previous_present&&validate_stage(true)!=Error::ok))return Error::conflict;
    if(prepared.previous_installed) {
        // Already installed only when the actual canonical resume journal and
        // current selected inode reminted this private authority.
    } else if(prepared.previous_present) {
        if(renameat(prepared.directory,"previous.v1",directory_,"previous.v1"))return Error::io;
    } else if(unlinkat(directory_,"previous.v1",0)&&errno!=ENOENT)return Error::io;
    if(fsync(directory_)||fsync(prepared.directory))return Error::indeterminate;
    if(fault("full_restore_native_previous_done"))return Error::io;
    if(fault("full_restore_native_current"))return Error::io;
    if(prepared.owner->validate_native_restore_boundary(*this)!=Error::ok||validate_stage(false)!=Error::ok)return Error::conflict;
    if(!prepared.state_installed&&renameat(prepared.directory,"state.v1",directory_,"state.v1"))return Error::io;
    if(fsync(directory_)||fsync(prepared.directory))return Error::indeterminate;
    if(fault("full_restore_native_current_done"))return Error::io;
    return prepared.owner->validate_native_restore_boundary(*this);
}
Error Store::verify_full_restore(PreparedRestore &prepared) {
    auto authority=prepared.owner?prepared.owner->native_restore_authority(*this,true):nullptr;
    if(!authority||authority->store!=this||authority->epoch!=prepared.epoch||authority->state!=prepared.state||
       authority->previous!=prepared.previous||authority->previous_present!=prepared.previous_present)return Error::identity;
    Bytes actual;Snapshot selected;auto e=load("state.v1",actual);
    if(e!=Error::ok||actual!=prepared.state||decode_for_layout(actual,identity_,layout_,selected)!=Error::ok||
       selected.generation!=prepared.selected->generation||selected.payload!=prepared.selected->payload)return Error::conflict;
    if(prepared.previous_present) {
        if(load("previous.v1",actual)!=Error::ok||actual!=prepared.previous)return Error::conflict;
    } else if((e=absent(directory_,"previous.v1"))!=Error::ok)return e;
    struct stat held,named;
    if(fstat(lock_,&held)||fstatat(directory_,"owner.lock",&named,AT_SYMLINK_NOFOLLOW)||
       !same(held,named)||held.st_nlink!=1||named.st_nlink!=1)return Error::conflict;
    current_=prepared.selected;poisoned_=false;return Error::ok;
}
void Store::discard_full_restore(std::unique_ptr<PreparedRestore> &prepared) { prepared.reset(); }
