#ifndef NS_NVRAM_ARCHIVE_PRODUCER_LOCK_HPP
#define NS_NVRAM_ARCHIVE_PRODUCER_LOCK_HPP
#include "nvram_store.h"
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

namespace ns_nvram {
namespace full_state_detail {
// A local producer transaction never delegates its exclusive archive custody.
// flock locks belong to the OFD, so close alone can leave an unrelated fork copy
// blocking the independent verifier. Only the acquiring process may end custody;
// a fork copy must close its descriptor without unlocking the live parent.
// This does NOT apply to shared VerifiedArchive or inherited bundle/Store leases.
class ArchiveProducerLock final {
public:
    explicit ArchiveProducerLock(int directory)
        : fd_(openat(directory,".archive.lock",O_RDWR|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600)) {}
    ~ArchiveProducerLock() {
        if(owns_current_process()) release();
        if(fd_>=0) ::close(fd_);
    }
    ArchiveProducerLock(const ArchiveProducerLock &)=delete;
    ArchiveProducerLock &operator=(const ArchiveProducerLock &)=delete;
    Error acquire() {
        if(fd_<0||owned_||flock(fd_,LOCK_EX|LOCK_NB))return Error::io;
        creator_=::getpid();owned_=true;return Error::ok;
    }
    int fd() const {return fd_;}
    Error release(Fault fault=nullptr,void *context=nullptr) {
        if(!owns_current_process())return Error::conflict;
        if(fault&&fault("full_archive_lock_release",context))return Error::io;
        // Retry interruption only while releasing our own acquired lock. There
        // is no Busy/acquisition retry and a failed release remains an error.
        int result;
        do {result=flock(fd_,LOCK_UN);}while(result<0&&errno==EINTR);
        if(result<0)return Error::io;
        owned_=false;return Error::ok;
    }
private:
    bool owns_current_process() const {return owned_&&creator_==::getpid();}
    int fd_=-1;
    pid_t creator_=0;
    bool owned_=false;
};
} // namespace full_state_detail
} // namespace ns_nvram
#endif
