#include "nvram_store.h"
#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
namespace ns_nvram {
Store::Store() : directory_(-1), lock_(-1), poisoned_(false), fault_(nullptr), context_(nullptr) {
}
Store::~Store() {
    close();
}
void Store::close() {
    current_.reset();
    // close releases flock; never unlink this stable inode or a second opener
    // could own a replacement lock while the original writer is still alive.
    if (lock_ >= 0)
        ::close(lock_);
    if (directory_ >= 0)
        ::close(directory_);
    directory_ = lock_ = -1;
    poisoned_ = false;
}
int Store::fault(const char *stage) {
    return fault_ ? fault_(stage, context_) : 0;
}
Error Store::load(const char *name, Bytes &b) {
    int fd = openat(directory_, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return errno == ENOENT ? Error::missing : Error::io;
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_nlink != 1 || st.st_size < 128 ||
        uint64_t(st.st_size) > 128 + max_payload) {
        ::close(fd);
        return Error::invalid;
    }
    Bytes data(size_t(st.st_size));
    size_t pos = 0;
    while (pos < data.size()) {
        int e = fault("read");
        ssize_t n;
        if (e > 0) {
            errno = e;
            n = -1;
        } else if (e == -2)
            n = 0;
        else
            n = read(fd, data.data() + pos,
                     e == -1 ? std::min(size_t(3), data.size() - pos) : data.size() - pos);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0) {
            ::close(fd);
            return Error::io;
        }
        pos += size_t(n);
    }
    uint8_t extra;
    ssize_t n;
    do {
        n = read(fd, &extra, 1);
    } while (n < 0 && errno == EINTR);
    ::close(fd);
    if (n != 0)
        return Error::invalid;
    b.swap(data);
    return Error::ok;
}
Error Store::open_owned(const std::string &path, const std::string &id, Fault f, void *ctx) {
    return open_owned_layout(path, id, Layout::synthetic, f, ctx);
}
Error Store::open_owned_layout(const std::string &path, const std::string &id,
                               Layout layout, Fault f, void *ctx) {
    int directory = open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    return open_owned_directory(directory, id, layout, f, ctx, false);
}
Error Store::open_full_state_owned_at(int directory_fd, const std::string &id, Fault f, void *ctx) {
    // A NEW owner.lock OFD is acquired below; duplication anchors the directory
    // only. No launch or previous Store lock is adopted by the restore factory.
    int directory = fcntl(directory_fd, F_DUPFD_CLOEXEC, 0);
    return open_owned_directory(directory, id, Layout::core99_parameter_banks, f, ctx, true);
}
Error Store::open_owned_directory(int consumed, const std::string &id, Layout layout,
                                   Fault f, void *ctx, bool require_current) {
    close();
    directory_ = consumed;
    if (layout != Layout::synthetic && layout != Layout::core99_parameter_banks) {
        close(); return Error::layout;
    }
    layout_ = layout; identity_ = id; fault_ = f; context_ = ctx;
    Bytes check;
    if (encode(Snapshot{id, 1, {}}, check) != Error::ok) {
        close(); return Error::identity;
    }
    struct stat directory_stat{};
    if (directory_ < 0 || fstat(directory_, &directory_stat) || !S_ISDIR(directory_stat.st_mode)) {
        close(); return Error::io;
    }
    lock_ = openat(directory_, "owner.lock", O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
    struct stat st;
    if (lock_ < 0 || fstat(lock_, &st) || !S_ISREG(st.st_mode) || st.st_nlink != 1) {
        close();
        return Error::io;
    }
    if (flock(lock_, LOCK_EX | LOCK_NB)) {
        close();
        return Error::busy;
    }
    struct stat named_lock{};
    if (fstatat(directory_, "owner.lock", &named_lock, AT_SYMLINK_NOFOLLOW) ||
        !S_ISREG(named_lock.st_mode) || named_lock.st_nlink != 1 ||
        st.st_dev != named_lock.st_dev || st.st_ino != named_lock.st_ino) {
        close(); return Error::conflict;
    }
    Bytes bytes;
    Error e = load("state.v1", bytes);
    if (require_current && e == Error::missing) { close(); return e; }
    if (e == Error::missing) {
        // A previous generation with no current file is a recovery decision,
        // not a new empty store. Never promote it or temporary files implicitly.
        struct stat previous;
        if (!fstatat(directory_, "previous.v1", &previous, AT_SYMLINK_NOFOLLOW) ||
            errno != ENOENT) {
            close();
            return Error::invalid;
        }
        current_ = std::make_shared<const Snapshot>(Snapshot{id, 0, {}});
        return Error::ok;
    }
    Snapshot s;
    if (e == Error::ok)
        e = decode_for_layout(bytes, id, layout_, s);
    if (e != Error::ok) {
        close();
        return e;
    }
    current_ = std::make_shared<const Snapshot>(std::move(s));
    return Error::ok;
}
Error Store::publish(const char *name, const Bytes &b, bool &renamed) {
    renamed = false;
    // Directory-relative exclusive names prevent accidental replacement of an
    // abandoned transaction. Remnants are evidence and never recovery inputs.
    std::string tmp;
    int fd = -1;
    for (unsigned i = 0; i < 10000; ++i) {
        tmp = ".pending-" + std::to_string(getpid()) + "-" + std::to_string(i);
        fd = openat(directory_, tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
                    0600);
        if (fd >= 0 || errno != EEXIST)
            break;
    }
    if (fd < 0)
        return Error::io;
    size_t pos = 0;
    while (pos < b.size()) {
        int e = fault("write");
        ssize_t n;
        if (e > 0) {
            errno = e;
            n = -1;
        } else if (e == -2)
            n = 0;
        else
            n = write(fd, b.data() + pos,
                      e == -1 ? std::min(size_t(3), b.size() - pos) : b.size() - pos);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0) {
            ::close(fd);
            return Error::io;
        }
        pos += size_t(n);
    }
    int rc;
    do {
        int e = fault("file-sync");
        rc = e ? (errno = e, -1) : fsync(fd);
    } while (rc && errno == EINTR);
    if (::close(fd) || rc)
        return Error::io;
    int e = fault("rename");
    if (e || renameat(directory_, tmp.c_str(), directory_, name))
        return Error::io;
    renamed = true;
    do {
        e = fault("directory-sync");
        rc = e ? (errno = e, -1) : fsync(directory_);
    } while (rc && errno == EINTR);
    return rc ? Error::indeterminate : Error::ok;
}
Error Store::verify_current(std::shared_ptr<const Snapshot> &out) {
    if (poisoned_)
        return Error::indeterminate;
    if (!current_ || directory_ < 0 || lock_ < 0)
        return Error::invalid;
    // Generation zero describes an uninitialized owner, not a file or proof of
    // clean creation provenance. In particular abandoned .pending files remain
    // the launch owner's recovery decision; this API never adopts them.
    if (!current_->generation)
        return Error::missing;
    struct stat held, named;
    if (fstat(lock_, &held) || fstatat(directory_, "owner.lock", &named, AT_SYMLINK_NOFOLLOW) ||
        !S_ISREG(held.st_mode) || !S_ISREG(named.st_mode) || held.st_nlink != 1 ||
        named.st_nlink != 1 || held.st_dev != named.st_dev || held.st_ino != named.st_ino) {
        poisoned_ = true;
        return Error::conflict;
    }
    Bytes bytes;
    Snapshot actual;
    Error error = load("state.v1", bytes);
    if (error == Error::ok)
        error = decode_for_layout(bytes, identity_, layout_, actual);
    if (error == Error::ok && (actual.generation != current_->generation ||
                              actual.payload != current_->payload))
        error = Error::conflict;
    if (error != Error::ok) {
        // Preserve files and the lock. A failed re-read cannot attest the bytes
        // now published, so later cached reads/commits must not claim recovery.
        poisoned_ = true;
        return error;
    }
    out = std::make_shared<const Snapshot>(std::move(actual));
    return Error::ok;
}
Error Store::commit(uint64_t expected, const Bytes &payload) {
    if (poisoned_)
        return Error::indeterminate;
    if (!current_)
        return Error::invalid;
    if (expected != current_->generation)
        return Error::conflict;
    if (expected == std::numeric_limits<uint64_t>::max())
        return Error::invalid;
    Snapshot next{identity_, expected + 1, payload};
    Bytes bytes;
    Error e = encode_for_layout(next, layout_, bytes);
    if (e != Error::ok)
        return e;
    if (expected) {
        Bytes old;
        e = load("state.v1", old);
        Snapshot verified;
        if (e != Error::ok || decode_for_layout(old, identity_, layout_, verified) != Error::ok ||
            verified.generation != expected || verified.payload != current_->payload)
            return Error::conflict;
        bool renamed;
        e = publish("previous.v1", old, renamed);
        if (e != Error::ok) {
            poisoned_ = renamed;
            return e;
        }
    }
    bool renamed;
    e = publish("state.v1", bytes, renamed);
    // Rename is the visibility boundary. A failed following directory sync has
    // unknown durability: invalidate this session rather than claim rollback.
    if (e != Error::ok) {
        poisoned_ = renamed;
        return e;
    }
    current_ = std::make_shared<const Snapshot>(std::move(next));
    return Error::ok;
}
} // namespace ns_nvram
