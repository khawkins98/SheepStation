#include "nvram_launch_owner.h"
#include "nvram_firmware_format.h"
#include "rom_identity_digest.hpp"
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <climits>
#include <map>
#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace ns_nvram {
const char launch_machine_contract[] = "core99-mt28f008b3-bottom-x8-v1";
const char launch_context_policy[] = "newsheep-core99-parameter-only-erased-context-v1";
const char launch_context_digest[] = "6b50f4c4631bf4394a8c120c27dc65fb290f6ccb1d46fc7dc721973dbed10571";
static bool lower_hex(const std::string &s, size_t n) {
    return s.size() == n && std::all_of(s.begin(), s.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}
std::string launch_sha256(const Bytes &bytes) {
    char out[65]; rom_identity_sha256_hex(bytes.data(), bytes.size(), out);
    return out;
}
MicronFlash::Image launch_context() { return MicronFlash::Image(MicronFlash::capacity, 0xff); }
static void le32(Bytes &b, size_t at, uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) b[at+i] = uint8_t(value >> (i*8));
}
Error encode_creation_intent(const CreationIntent &intent, Bytes &out) {
    if (!lower_hex(intent.id, 32) || !lower_hex(intent.transaction, 32) ||
        intent.context_sha256 != launch_context_digest) return Error::identity;
    Bytes bytes(creation_intent_bytes, 0);
    const char magic[] = "NSNVI001";
    std::copy(magic, magic+8, bytes.begin());
    le32(bytes, 8, 1); le32(bytes, 12, creation_intent_bytes);
    le32(bytes, 16, 1); le32(bytes, 20, 1); le32(bytes, 24, 2); le32(bytes, 28, 1);
    std::copy(intent.id.begin(), intent.id.end(), bytes.begin()+32);
    std::copy(intent.transaction.begin(), intent.transaction.end(), bytes.begin()+64);
    std::copy(intent.context_sha256.begin(), intent.context_sha256.end(), bytes.begin()+96);
    std::copy(launch_machine_contract, launch_machine_contract+strlen(launch_machine_contract), bytes.begin()+160);
    std::copy(launch_context_policy, launch_context_policy+strlen(launch_context_policy), bytes.begin()+208);
    out.swap(bytes); return Error::ok;
}
Error decode_creation_intent(const Bytes &bytes, CreationIntent &out) {
    if (bytes.size() != creation_intent_bytes) return Error::invalid;
    CreationIntent candidate{std::string(bytes.begin()+32, bytes.begin()+64),
        std::string(bytes.begin()+64, bytes.begin()+96), std::string(bytes.begin()+96, bytes.begin()+160)};
    Bytes canonical;
    Error e = encode_creation_intent(candidate, canonical);
    if (e != Error::ok) return e;
    // Exact canonical comparison checks magic, every version/length, string
    // padding and all reserved bytes. Unknown fields never become ignored input.
    if (canonical != bytes) return Error::invalid;
    out = std::move(candidate); return Error::ok;
}

std::string creation_identity_json(const CreationIntent &i) {
    return "{\"schema\":1,\"id\":\""+i.id+"\",\"machine_contract\":\""+launch_machine_contract+
        "\",\"format_version\":1,\"envelope_version\":1,\"store_layout\":2,\"context_sha256\":\""+i.context_sha256+"\"}";
}
std::string creation_journal_json(const CreationIntent &i) {
    return "{\"schema\":1,\"provenance\":\"explicit-new-vm-v1\",\"identity\":"+
        creation_identity_json(i)+",\"transaction\":\""+i.transaction+"\"}";
}

Error parse_launch_options(const std::vector<std::string> &args, LaunchOptions &out,
                           std::vector<std::string> &remaining) {
    std::map<std::string,std::string> values;
    std::vector<std::string> rest;
    for(size_t i=0;i<args.size();++i) {
        const auto &key=args[i];
        if(key.compare(0,8,"--nvram-")!=0) { rest.push_back(key);continue; }
        if(key!="--nvram-id" && key!="--nvram-context-sha256" && key!="--nvram-store-dir" &&
           key!="--nvram-transition-fd" && key!="--nvram-create-transaction") return Error::invalid;
        if(i+1==args.size() || values.count(key)) return Error::invalid;
        values[key]=args[++i];
    }
    if(values.empty()) return Error::missing;
    for(auto key:{"--nvram-id","--nvram-context-sha256","--nvram-store-dir","--nvram-transition-fd"})
        if(!values.count(key)) return Error::invalid;
    const auto &fd=values["--nvram-transition-fd"];
    if(fd.empty() || fd.size()>10 || !std::all_of(fd.begin(),fd.end(),[](char c){return c>='0'&&c<='9';})) return Error::invalid;
    uint64_t number=0;for(auto c:fd) number=number*10+unsigned(c-'0');
    if(number<64 || number>INT_MAX || std::to_string(number)!=fd) return Error::invalid;
    LaunchOptions candidate;
    candidate.directory=values["--nvram-store-dir"];candidate.id=values["--nvram-id"];
    candidate.context_sha256=values["--nvram-context-sha256"];
    if(values.count("--nvram-create-transaction")) candidate.create_transaction=values.find("--nvram-create-transaction")->second;
    candidate.transition_fd=int(number);
    if(!lower_hex(candidate.id,32) || candidate.context_sha256!=launch_context_digest ||
       (values.count("--nvram-create-transaction") && !lower_hex(candidate.create_transaction,32)) ||
       candidate.directory.empty() || candidate.directory[0]!='/') return Error::identity;
    out=std::move(candidate);remaining.swap(rest);return Error::ok;
}
const char *launch_error_name(Error e) {
    switch (e) {
    case Error::ok: return "ok"; case Error::missing: return "missing";
    case Error::invalid: return "invalid"; case Error::version: return "version";
    case Error::layout: return "layout"; case Error::identity: return "identity";
    case Error::conflict: return "conflict"; case Error::busy: return "busy";
    case Error::io: return "io"; case Error::indeterminate: return "indeterminate";
    }
    return "unknown";
}
void LaunchOwner::close() {
    admitted_ = false; snapshot_.reset(); flash_.close();
    if (directory_ >= 0) ::close(directory_);
    if (transition_ >= 0) ::close(transition_);
    directory_ = transition_ = -1;
}
Error LaunchOwner::adopt_transition(const std::string &path) {
    if (path.empty() || path[0] != '/' || path.find('\0') != std::string::npos || path.size() < 12 || path.substr(path.size()-12) != "/nvram-state") {
        refused_check_ = "store-dir-shape"; return Error::invalid;
    }
    const std::string parent = path.substr(0, path.size()-12);
    int bundle = ::open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (bundle < 0) { refused_check_ = "bundle-open"; return Error::io; }
    int probe = openat(bundle, ".storage.lock", O_RDWR | O_NOFOLLOW | O_CLOEXEC);
    struct stat held{}, named{};
    // #81: a launcher that closes inherited descriptors (Python's default close_fds=True)
    // reaches here with the named number not open at all. Report that separately from an
    // open descriptor that names some other file, so the log says which relay broke.
    const bool held_open = !fstat(transition_, &held);
    bool same = probe >= 0 && !fstat(probe, &named) && held_open &&
        S_ISREG(held.st_mode) && held.st_nlink == 1 && named.st_nlink == 1 &&
        held.st_dev == named.st_dev && held.st_ino == named.st_ino;
    if (!same) {
        refused_check_ = probe < 0 ? "storage-lock-open" :
            !held_open ? "transition-fd-not-open" : "transition-fd-not-storage-lock";
        if (probe >= 0) ::close(probe); ::close(bundle); return Error::identity;
    }
    // A new unlocked descriptor must refuse, not acquire authority by assertion.
    // An independent opener must be busy while the inherited description itself
    // accepts EX|NB. Never explicitly unlock either inherited description.
    bool busy = flock(probe, LOCK_EX | LOCK_NB) != 0 && (errno == EWOULDBLOCK || errno == EAGAIN);
    ::close(probe);
    if (!busy) { refused_check_ = "storage-lock-not-held"; ::close(bundle); return Error::busy; }
    if (flock(transition_, LOCK_EX | LOCK_NB) != 0) {
        refused_check_ = "transition-fd-lock"; ::close(bundle); return Error::busy;
    }
    int flags = fcntl(transition_, F_GETFD);
    if (flags < 0 || fcntl(transition_, F_SETFD, flags | FD_CLOEXEC) < 0) {
        refused_check_ = "transition-fd-cloexec"; ::close(bundle); return Error::io;
    }
    // Any recovery marker, even partial or dangling, represents an unsettled
    // transition. Missing markers alone never settle recovery; only its explicit
    // cold-owner completion protocol may remove them.
    for (const char *name : {".nvram-recovery.pending", ".nvram-recovery.archive-id", ".nvram-reset.pending", ".profile-migration.pending", ".storage-transition.pending"}) {
        struct stat marker{};
        if (!fstatat(bundle, name, &marker, AT_SYMLINK_NOFOLLOW) || errno != ENOENT) {
            refused_check_ = "bundle-transition-marker"; ::close(bundle); return Error::conflict;
        }
    }
    int library = openat(bundle, "..", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    struct stat library_marker{};
    bool unsettled = library < 0 || !fstatat(library, ".library-commit.pending", &library_marker, AT_SYMLINK_NOFOLLOW) || errno != ENOENT;
    if (library >= 0) ::close(library);
    if (unsettled) { refused_check_ = "library-commit-marker"; ::close(bundle); return Error::conflict; }
    directory_ = openat(bundle, "nvram-state", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    ::close(bundle);
    if (directory_ < 0) { refused_check_ = "store-dir-open"; return Error::io; }
    return Error::ok;
}
Error LaunchOwner::census() const {
    // Fresh directory stream, not dup(directory_) sharing a consumed seek offset.
    int fd = openat(directory_, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return Error::io;
    DIR *dir = fdopendir(fd);
    if (!dir) { ::close(fd); return Error::io; }
    Error result = Error::ok;
    std::vector<std::string> names;
    errno = 0;
    while (auto entry = readdir(dir)) {
        std::string name(entry->d_name);
        if (name == "." || name == "..") continue;
        if (name != "identity.json" && name != "creation.json" && name != "creation.intent.v1" &&
            name != "owner.lock" && name != "state.v1" && name != "previous.v1" &&
            name != "creation-committed.json") { result = Error::conflict; break; }
        names.push_back(name);
    }
    if (result == Error::ok && errno) result = Error::io;
    closedir(dir);
    if (result != Error::ok) return result;
    // Detect all pending/unknown names BEFORE checking normal single-link finals:
    // receipt publication temporarily has two links and must retain that evidence.
    for (const auto &name : names) {
        struct stat st{};
        if (fstatat(directory_, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) ||
            !S_ISREG(st.st_mode) || st.st_nlink != 1) return Error::invalid;
    }
    return Error::ok;
}
Error LaunchOwner::read_record(const char *name, Bytes &out) const {
    int fd = openat(directory_, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return errno == ENOENT ? Error::missing : Error::io;
    struct stat st{};
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_nlink != 1 || st.st_size < 0 || st.st_size > 4096) {
        ::close(fd); return Error::invalid;
    }
    Bytes bytes(size_t(st.st_size)); size_t pos = 0;
    while (pos < bytes.size()) {
        int f = fault("owner_read");
        ssize_t n = f > 0 ? -1 : (f == -2 ? 0 : ::read(fd, bytes.data()+pos,
            f == -1 ? std::min(size_t(3), bytes.size()-pos) : bytes.size()-pos));
        if (n < 0 && f == 0 && errno == EINTR) continue;
        if (n <= 0) { ::close(fd); return Error::io; } pos += size_t(n);
    }
    uint8_t extra; ssize_t n;
    do { n = ::read(fd, &extra, 1); } while (n < 0 && errno == EINTR);
    ::close(fd);
    if (n != 0) return Error::invalid;
    out.swap(bytes); return Error::ok;
}
Error LaunchOwner::publish_receipt(const std::string &text) {
    const char *temporary = ".creation-committed.pending";
    if (fault("owner_receipt_open")) return Error::io;
    int fd = openat(directory_, temporary, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return Error::io;
    size_t pos = 0;
    while (pos < text.size()) {
        int f = fault("owner_receipt_write");
        ssize_t n = f > 0 ? -1 : (f == -2 ? 0 : ::write(fd, text.data()+pos,
            f == -1 ? std::min(size_t(3), text.size()-pos) : text.size()-pos));
        if (n < 0 && f == 0 && errno == EINTR) continue;
        if (n <= 0) { ::close(fd); return Error::io; } pos += size_t(n);
    }
    bool synced = !fault("owner_receipt_sync") && !fsync(fd);
    ::close(fd);
    if (!synced) return Error::io;
    // Link publishes without overwriting and keeps pending evidence until the
    // final name is durably synced. A crash with either link still pending must
    // refuse on census; do not auto-clean a half-published genesis receipt.
    if (fault("owner_receipt_link") || linkat(directory_, temporary, directory_, "creation-committed.json", 0))
        return Error::io;
    if (fault("owner_receipt_directory_sync") || fsync(directory_)) return Error::indeterminate;
    if (fault("owner_receipt_unlink") || unlinkat(directory_, temporary, 0)) return Error::indeterminate;
    if (fault("owner_receipt_cleanup_sync") || fsync(directory_)) return Error::indeterminate;
    return Error::ok;
}
static std::string genesis_receipt(const CreationIntent &intent, const Bytes &payload) {
    return "{\"schema\":1,\"id\":\""+intent.id+"\",\"transaction\":\""+intent.transaction+
        "\",\"machine_contract\":\""+launch_machine_contract+"\",\"format_version\":1,\"context_sha256\":\""+
        intent.context_sha256+"\",\"store_generation\":1,\"store_payload_sha256\":\""+launch_sha256(payload)+"\"}\n";
}
Error LaunchOwner::open(const LaunchOptions &options, Fault f, void *arg) {
    close(); fault_ = f; arg_ = arg; refused_check_ = nullptr;
    if (options.transition_fd < 64) { refused_check_ = "transition-fd-range"; return Error::invalid; }
    transition_ = options.transition_fd; // Explicit consume-on-call contract.
    // #81: every refusal names its check. adopt_transition() names its own; a check named
    // here only fills in when a callee left none, so the most specific name wins.
    auto refuse = [this](Error error, const char *check = "unnamed") {
        if (!refused_check_) refused_check_ = check;
        close(); return error;
    };
    if (!lower_hex(options.id, 32) || options.context_sha256 != launch_context_digest ||
        (!options.create_transaction.empty() && !lower_hex(options.create_transaction, 32)))
        return refuse(Error::identity, "option-identity");
    Error e = adopt_transition(options.directory);
    if (e != Error::ok) return refuse(e, "adopt-transition");
    Bytes raw;
    e = read_record("creation.intent.v1", raw);
    CreationIntent intent;
    if (e != Error::ok) return refuse(e, "creation-intent-read");
    if ((e = decode_creation_intent(raw, intent)) != Error::ok) return refuse(e, "creation-intent-decode");
    if (intent.id != options.id || intent.context_sha256 != options.context_sha256 ||
        (!options.create_transaction.empty() && intent.transaction != options.create_transaction))
        return refuse(Error::identity, "creation-intent-mismatch");
    // Fixed canonical serialization is an independent correspondence check,
    // not a permissive JSON parser. App serde must also check strict schemas;
    // even semantically equivalent noncanonical bytes are refused by this path.
    e = read_record("identity.json", raw);
    auto identity_json = creation_identity_json(intent);
    if (e != Error::ok) return refuse(e, "identity-json-read");
    if (raw != Bytes(identity_json.begin(), identity_json.end())) return refuse(Error::identity, "identity-json-mismatch");
    e = read_record("creation.json", raw);
    auto journal_json = creation_journal_json(intent);
    if (e != Error::ok) return refuse(e, "creation-json-read");
    if (raw != Bytes(journal_json.begin(), journal_json.end())) return refuse(Error::identity, "creation-json-mismatch");
    auto context = launch_context();
    auto unexposed = context;
    std::fill(unexposed.begin()+0x4000, unexposed.begin()+0x8000, 0);
    if (launch_sha256(unexposed) != intent.context_sha256) return refuse(Error::identity, "context-digest");
    Error loaded = flash_.open_firmware_owned(options.directory, options.id, context, f, arg, options.erased_genesis);
    if (loaded != Error::ok && loaded != Error::missing) return refuse(loaded, "store-open");
    // Store missing deliberately retains orphan .pending-* files. Explicitly
    // refuse every unknown artifact under held Store ownership before formatting.
    e = census(); if (e != Error::ok) return refuse(e, "store-dir-census");
    Bytes receipt;
    Error receipt_state = read_record("creation-committed.json", receipt);
    if (receipt_state != Error::ok && receipt_state != Error::missing) return refuse(receipt_state, "receipt-read");
    if (loaded == Error::missing && (options.create_transaction.empty() || receipt_state != Error::missing))
        return refuse(Error::conflict, "store-missing-without-create-authority");
    // On loaded valid state this pure producer constructs ONLY an independent
    // synthetic expected genesis for receipt comparison. It grants no creation
    // authority and never replaces loaded banks or infers newness from them.
    Bytes genesis;
    // The diagnostic creates a genuinely erased chip, never guest partitions or
    // defaults. Existing receipts bind this genesis too, preventing mode changes.
    if(options.erased_genesis) genesis.assign(parameter_bytes,0xff);
    else if (ns_nvram_firmware::format_new_device(ns_nvram_firmware::CreationContext::new_device,
        1, Bytes(parameter_bytes, 0xff), genesis) != ns_nvram_firmware::FormatResult::ok) return refuse(Error::invalid, "genesis-format");
    Bytes bound(intent.context_sha256.begin(), intent.context_sha256.end());
    bound.insert(bound.end(), genesis.begin(), genesis.end());
    const std::string expected = genesis_receipt(intent, bound);
    if (receipt_state == Error::ok && receipt != Bytes(expected.begin(), expected.end())) return refuse(Error::identity, "receipt-mismatch");
    if (loaded == Error::missing) {
        e = flash_.initialize(genesis); if (e != Error::ok) return refuse(e, "store-initialize");
    }
    std::shared_ptr<const Snapshot> verified;
    e = flash_.verify_launch_snapshot(verified);
    // A verification failure, even missing, is never creation authority.
    if (e != Error::ok) return refuse(e, "snapshot-verify");
    if (!verified || verified->identity != intent.id || !verified->generation || verified->payload.size() != parameter_payload_bytes)
        return refuse(Error::invalid, "snapshot-shape");
    // At generation one the actual Store must still be the attested genesis.
    // A matching receipt cannot legitimize different generation-one bytes; only
    // later committed generations may contain guest changes (including zeros).
    if (verified->generation == 1 && verified->payload != bound) return refuse(Error::identity, "generation-one-not-genesis");
    if (receipt_state == Error::missing) {
        if (verified->generation != 1 || verified->payload != bound) return refuse(Error::conflict, "receipt-missing-after-genesis");
        e = publish_receipt(expected); if (e != Error::ok) return refuse(e, "receipt-publish");
    }
    snapshot_ = verified; admitted_ = true; return Error::ok;
}
} // namespace ns_nvram
