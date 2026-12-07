// Private implementation helpers, included inside the owner's anonymous
// namespace. Canonical bounded wire records are evidence, never public tickets.
struct ArchiveRecord {
    uint32_t kind=0; // 1 mutable media/config, 2 dependency, 3 native
    bool present=true;
    std::string role,path,object,sha256;
    uint64_t bytes=0;
};
struct ArchivePlan {
    std::string nonce,id,incarnation,native_id,context;
    Bytes raw_profile;
    std::vector<ArchiveRecord> records;
};
constexpr size_t archive_manifest_limit=32*1024*1024;
void append_u32(Bytes &b,uint32_t n) {for(unsigned i=0;i<4;++i)b.push_back(uint8_t(n>>(8*i)));}
void append_u64(Bytes &b,uint64_t n) {for(unsigned i=0;i<8;++i)b.push_back(uint8_t(n>>(8*i)));}
void append_text(Bytes &b,const std::string &s) {append_u32(b,uint32_t(s.size()));b.insert(b.end(),s.begin(),s.end());}
Bytes encode_archive(const ArchivePlan &p) {
    Bytes b{'N','S','F','S','A','R','0','1'};append_u32(b,1);
    for(const auto &s:{p.nonce,p.id,p.incarnation,p.native_id,p.context})append_text(b,s);
    append_u32(b,uint32_t(p.raw_profile.size()));b.insert(b.end(),p.raw_profile.begin(),p.raw_profile.end());
    append_u32(b,uint32_t(p.records.size()));
    for(const auto &r:p.records) {
        append_u32(b,r.kind);append_u32(b,r.present?1:0);append_u64(b,r.bytes);
        for(const auto &s:{r.role,r.path,r.object,r.sha256})append_text(b,s);
    }
    return b;
}
bool lower_hash(const std::string &s,size_t length) {
    return s.size()==length && std::all_of(s.begin(),s.end(),[](char c){return(c>='0'&&c<='9')||(c>='a'&&c<='f');});
}
Error decode_archive(const Bytes &b,ArchivePlan &out) {
    if(b.size()<12 || b.size()>archive_manifest_limit || std::memcmp(b.data(),"NSFSAR01",8))return Error::invalid;
    size_t at=8;bool valid=true;
    auto u32=[&](){uint32_t n=0;if(at>b.size()||b.size()-at<4){valid=false;return n;}for(unsigned i=0;i<4;++i)n|=uint32_t(b[at++])<<(i*8);return n;};
    auto u64=[&](){uint64_t n=0;if(at>b.size()||b.size()-at<8){valid=false;return n;}for(unsigned i=0;i<8;++i)n|=uint64_t(b[at++])<<(i*8);return n;};
    auto text=[&](size_t limit){std::string s;uint32_t n=u32();if(!valid||n>limit||at>b.size()||n>b.size()-at){valid=false;return s;}s.assign(b.begin()+at,b.begin()+at+n);at+=n;if(s.find('\0')!=std::string::npos)valid=false;return s;};
    if(u32()!=1)return Error::version;
    ArchivePlan p;p.nonce=text(32);p.id=text(255);p.incarnation=text(512);p.native_id=text(32);p.context=text(64);
    auto raw=u32();if(!valid||raw>16*1024*1024||at>b.size()||raw>b.size()-at)return Error::invalid;
    p.raw_profile.assign(b.begin()+at,b.begin()+at+raw);at+=raw;
    auto count=u32();if(!valid||count<8||count>1030)return Error::invalid;
    p.records.reserve(count);
    for(uint32_t i=0;i<count;++i) {
        ArchiveRecord r;r.kind=u32();auto present=u32();r.present=present==1;r.bytes=u64();
        r.role=text(255);r.path=text(4096);r.object=text(255);r.sha256=text(64);
        if(!valid||r.kind<1||r.kind>3||present>1||r.role.empty()||r.path.empty()||
           (r.present&&!lower_hash(r.sha256,64))||(!r.present&&(r.kind!=3||r.role!="previous.v1"||r.bytes||!r.sha256.empty()||!r.object.empty()))||
           (r.kind==2&&!r.object.empty())||(r.present&&r.kind!=2&&!component(r.object)))return Error::invalid;
        p.records.push_back(std::move(r));
    }
    if(!valid||at!=b.size()||!lower_hash(p.nonce,32)||!component(p.id)||!lower_hash(p.native_id,32)||
       p.context!=launch_context_digest||p.incarnation.empty()||encode_archive(p)!=b)return Error::invalid;
    out=std::move(p);return Error::ok;
}
Error read_bounded(int directory,const char *name,size_t limit,Bytes &out) {
    FD fd(openat(directory,name,O_RDONLY|O_NONBLOCK|O_NOFOLLOW|O_CLOEXEC));
    struct stat held,named;
    if(fd.value<0||fstat(fd.value,&held)||!S_ISREG(held.st_mode)||held.st_nlink!=1||held.st_size<0||uint64_t(held.st_size)>limit)return Error::invalid;
    Bytes b(size_t(held.st_size));size_t offset=0;
    while(offset<b.size()){auto n=pread(fd.value,b.data()+offset,b.size()-offset,off_t(offset));if(n<0&&errno==EINTR)continue;if(n<=0)return Error::io;offset+=size_t(n);}
    if(fstatat(directory,name,&named,AT_SYMLINK_NOFOLLOW)||!same(held,named)||held.st_size!=named.st_size)return Error::conflict;
    out.swap(b);return Error::ok;
}
Error exact_names(int directory,const std::set<std::string> &expected) {
    FD fd(openat(directory,".",O_RDONLY|O_DIRECTORY|O_CLOEXEC));if(fd.value<0)return Error::io;
    DIR *stream=fdopendir(fd.value);if(!stream)return Error::io;fd.value=-1;
    std::set<std::string> actual;errno=0;
    while(auto entry=readdir(stream)){std::string n=entry->d_name;if(n!="."&&n!="..")actual.insert(n);}
    int error=errno;closedir(stream);return error?Error::io:actual==expected?Error::ok:Error::conflict;
}
Error write_new(int directory,const std::string &name,const Bytes &bytes) {
    FD fd(openat(directory,name.c_str(),O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600));
    if(fd.value<0)return Error::io;
    size_t offset=0;while(offset<bytes.size()){auto n=write(fd.value,bytes.data()+offset,bytes.size()-offset);if(n<0&&errno==EINTR)continue;if(n<=0)return Error::io;offset+=size_t(n);}
    return fsync(fd.value)?Error::io:Error::ok;
}
Error copy_held_file(const Media &source,int directory,const std::string &name,std::vector<uint8_t> &buffer) {
    FD fd(openat(directory,name.c_str(),O_RDWR|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600));if(fd.value<0)return Error::io;
    uint64_t offset=0,remaining=uint64_t(source.selected.st_size);
    while(remaining) {
        size_t count=size_t(std::min(uint64_t(buffer.size()),remaining));
        ssize_t got=pread(source.file->value,buffer.data(),count,off_t(offset));if(got<0&&errno==EINTR)continue;if(got<=0)return Error::io;
        size_t written=0;while(written<size_t(got)){auto n=pwrite(fd.value,buffer.data()+written,size_t(got)-written,off_t(offset+written));if(n<0&&errno==EINTR)continue;if(n<=0)return Error::io;written+=size_t(n);}
        offset+=uint64_t(got);remaining-=uint64_t(got);
    }
    if(fsync(fd.value))return Error::io;
    std::string digest;auto e=file_hash(fd.value,digest);return e!=Error::ok?e:digest==source.sha256?Error::ok:Error::conflict;
}
Error random_nonce(std::string &out) {
    FD fd(open("/dev/urandom",O_RDONLY|O_CLOEXEC));if(fd.value<0)return Error::io;
    uint8_t bytes[16];size_t offset=0;while(offset<sizeof(bytes)){auto n=read(fd.value,bytes+offset,sizeof(bytes)-offset);if(n<0&&errno==EINTR)continue;if(n<=0)return Error::io;offset+=size_t(n);}
    static const char hex[]="0123456789abcdef";std::string s;s.reserve(32);for(auto b:bytes){s+=hex[b>>4];s+=hex[b&15];}out=std::move(s);return Error::ok;
}
Error profile_field(uint64_t capture,uint32_t field,Bytes &out) {
    size_t size=0;if(ns_full_state_profile_field(capture,field,nullptr,0,&size)||size>16*1024*1024)return Error::invalid;
    Bytes b(size);if(ns_full_state_profile_field(capture,field,b.data(),b.size(),&size))return Error::conflict;out.swap(b);return Error::ok;
}
struct Publication {
    uint64_t profile=0,nonce=0;
    ~Publication(){if(nonce)ns_full_state_end_publication(profile,nonce);}
    Error begin(uint64_t captured,int library){profile=captured;return ns_full_state_begin_publication(profile,library,&nonce)?Error::conflict:Error::ok;}
    Error check(){return ns_full_state_check_publication(profile,nonce)?Error::conflict:Error::ok;}
    Error end(){auto e=ns_full_state_end_publication(profile,nonce);nonce=0;return e?Error::conflict:Error::ok;}
};
