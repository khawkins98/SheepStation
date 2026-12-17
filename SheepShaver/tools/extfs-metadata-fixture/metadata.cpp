#include "sysdeps.h"
#include "extfs.h"
#include "extfs_defs.h"
#include "prefs.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <sys/attr.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

#define CHECK(expr) do { \
    if (!(expr)) { \
        std::fprintf(stderr, "%s:%d: %s failed (errno=%d)\n", __FILE__, __LINE__, #expr, errno); \
        std::exit(1); \
    } \
} while (false)

using Record = std::array<uint8, 16>;
using Info = std::array<Record, 2>;
static_assert(sizeof(Info) == 32);
constexpr uint32 basic = 1;
constexpr uint32 extended = basic + sizeof(Record);
static Info guest;
static const char *extfs_root;

const char *PrefsFindString(const char *name, int index)
{
    CHECK(std::strcmp(name, "extfs") == 0 && index == 0);
    return extfs_root;
}

int32 PrefsFindInt32(const char *name)
{
    if (std::strcmp(name, "name_encoding") == 0)
        return 0;  // kCFStringEncodingMacRoman
    std::abort();
}

uint8 ReadMacInt8(uint32 addr)
{
    CHECK(addr >= basic && addr < basic + sizeof(guest));
    return reinterpret_cast<const uint8 *>(&guest)[addr - basic];
}

void WriteMacInt8(uint32 addr, uint8 value)
{
    CHECK(addr >= basic && addr < basic + sizeof(guest));
    reinterpret_cast<uint8 *>(&guest)[addr - basic] = value;
}

uint32 TimeToMacTime(time_t value) { return static_cast<uint32>(value); }
time_t MacTimeToTime(uint32 value) { return static_cast<time_t>(value); }

static constexpr auto native_attr = "com.apple.FinderInfo";
static constexpr auto basic_attr = "org.BasiliskII.FinderInfo";
static constexpr auto extended_attr = "org.BasiliskII.ExtendedFinderInfo";
static constexpr auto fork_attr = "com.apple.ResourceFork";
static constexpr char data[] = "synthetic data fork";

#ifdef FORCE_XATTR_ENOTSUP
static int forced_xattr_errno = ENOTSUP;
extern "C" ssize_t getxattr(const char *, const char *, void *, size_t, u_int32_t, int)
{
    errno = forced_xattr_errno;
    return -1;
}
extern "C" int setxattr(const char *, const char *, const void *, size_t, u_int32_t, int)
{
    errno = forced_xattr_errno;
    return -1;
}
extern "C" int removexattr(const char *, const char *, int)
{
    errno = forced_xattr_errno;
    return -1;
}
#endif

template<typename T>
static void put_attr(const char *path, const char *name, const T &value)
{
    int fd = open(path, O_RDONLY);
    CHECK(fd >= 0);
    CHECK(fsetxattr(fd, name, &value, sizeof(value), 0, 0) == 0);
    close(fd);
}

template<typename T>
static T read_attr(const char *path, const char *name)
{
    T value{};
    int fd = open(path, O_RDONLY);
    CHECK(fd >= 0);
    CHECK(fgetxattr(fd, name, &value, sizeof(value), 0, 0) == sizeof(value));
    close(fd);
    return value;
}

static void check_missing_attr(const char *path, const char *name)
{
    int fd = open(path, O_RDONLY);
    CHECK(fd >= 0);
    CHECK(fgetxattr(fd, name, nullptr, 0, 0, 0) == -1 && errno == ENOATTR);
    close(fd);
}

static void write_file(const char *path, const void *value, size_t size)
{
    std::ofstream out(path, std::ios::binary);
    out.write(static_cast<const char *>(value), size);
    out.close();
    CHECK(out.good());
}

static void check_file(const char *path, const void *value, size_t size)
{
    std::ifstream in(path, std::ios::binary);
    CHECK(in.is_open());
    const std::string bytes{std::istreambuf_iterator<char>(in), {}};
    CHECK(bytes == std::string(static_cast<const char *>(value), size));
}

static Info records(uint8 marker, std::array<uint8, 2> extended_flags)
{
    return {{
        {'T', 'Y', 'P', marker, 'C', 'R', 'E', marker, 0x01, marker,
         0x11, marker, 0x12, marker, 0x13, marker},
        {0x21, marker, 0x22, marker, 0x23, marker, 0x24, marker,
         extended_flags[0], extended_flags[1], 0x25, marker, 0x26, marker, 0x27, marker},
    }};
}

static void check_xattrs()
{
    CHECK(mkdir(".finf", 0700) == 0);
    for (bool is_dir : {false, true}) {
        const char *path = is_dir ? "folder" : "file";
        const char *helper = is_dir ? ".finf/folder" : ".finf/file";
        if (is_dir)
            CHECK(mkdir(path, 0700) == 0);
        else
            write_file(path, data, sizeof(data));

        // Distinct nonzero flag bytes expose a missing mask on either byte.
        const Info native = records('N', {0x01, 0x42});
        const Info legacy = records('L', {0x02, 0x43});
        const Info emulated = records('E', {0x03, 0x44});
        put_attr(path, native_attr, native);
        CHECK(read_attr<Info>(path, native_attr) == native);
        write_file(helper, &legacy, sizeof(legacy));
        get_finfo(path, basic, extended, is_dir);
        // APFS delegates only the masked fields to native metadata. Missing
        // Basilisk xattrs in this mode leave defaults even when .finf exists.
        // Folders must not receive file defaults (kHasBeenInited / fdLocation = -1),
        // and native extendedFinderInfo bytes 8..9 (APFS extended_flags) must
        // neither leak into guest records nor be clobbered by set_finfo.
        Info expected{};
        if (!is_dir)
            expected[0][10] = expected[0][11] = expected[0][12] = expected[0][13] = 0xff;
        const unsigned native_start = is_dir ? 8 : 0;
        std::copy(native[0].begin() + native_start, native[0].begin() + 10,
                  expected[0].begin() + native_start);
        CHECK(guest == expected);

        put_attr(path, basic_attr, emulated[0]);
        std::copy(emulated[0].begin() + 10, emulated[0].end(), expected[0].begin() + 10);
        if (is_dir)
            std::copy_n(emulated[0].begin(), 8, expected[0].begin());
        get_finfo(path, basic, extended, is_dir);
        CHECK(guest == expected); // The basic read survives a missing extended xattr.

        put_attr(path, extended_attr, emulated[1]);
        expected[1] = emulated[1];
        get_finfo(path, basic, extended, is_dir);
        CHECK(guest == expected);

        const Info update = records('W', {0x04, 0x45});
        guest = update;
        set_finfo(path, basic, extended, is_dir);
        CHECK(read_attr<Record>(path, basic_attr) == update[0]);
        CHECK(read_attr<Record>(path, extended_attr) == update[1]);
        Info native_after = native;
        std::copy(update[0].begin() + native_start, update[0].begin() + 10,
                  native_after[0].begin() + native_start);
        CHECK(read_attr<Info>(path, native_attr) == native_after);
        guest = {};
        get_finfo(path, basic, extended, is_dir);
        CHECK(guest == update);

        // Basic-only writes preserve the unmasked native basic bytes and both
        // extended records. The guest read alone cannot see those native bytes.
        guest = records('B', {0x05, 0x46});
        set_finfo(path, basic, 0, is_dir);
        CHECK(read_attr<Record>(path, extended_attr) == update[1]);
        std::copy(guest[0].begin() + native_start, guest[0].begin() + 10,
                  native_after[0].begin() + native_start);
        CHECK(read_attr<Info>(path, native_attr) == native_after);
        CHECK(read_attr<Record>(path, basic_attr) == guest[0]);
        const Record basic_update = guest[0];
        guest[0].fill(0);
        guest[1].fill(0xaa);
        get_finfo(path, basic, 0, is_dir);
        CHECK(guest[0] == basic_update);
        CHECK(std::all_of(guest[1].begin(), guest[1].end(), [](uint8 byte) { return byte == 0xaa; }));
        check_file(helper, &legacy, sizeof(legacy));
        if (!is_dir)
            check_file(path, data, sizeof(data));
    }
}

static void check_finf()
{
#ifndef FORCE_XATTR_ENOTSUP
    std::fprintf(stderr, "finf check requires -DFORCE_XATTR_ENOTSUP\n");
    std::exit(1);
#else
    for (int err : {ENOTSUP, EOPNOTSUPP}) {
        forced_xattr_errno = err;
        const char *path = err == ENOTSUP ? "legacy_enotsup" : "legacy_eopnotsupp";
        const std::string finf_path = std::string(".finf/") + path;
        write_file(path, data, sizeof(data));
        const Info emulated = records('E', {0x03, 0x44});
        const Info legacy = records('L', {0x02, 0x43});
        const Info update = records('W', {0x04, 0x45});
        put_attr(path, basic_attr, emulated[0]);
        put_attr(path, extended_attr, emulated[1]);
        guest = legacy;
        set_finfo(path, basic, extended, false);
        check_file(finf_path.c_str(), &legacy, sizeof(legacy));

        guest = {};
        get_finfo(path, basic, extended, false);
        CHECK(guest == legacy);
        guest = update;
        set_finfo(path, basic, 0, false);
        const Info expected = {update[0], legacy[1]};
        check_file(finf_path.c_str(), &expected, sizeof(expected));
        guest = {};
        get_finfo(path, basic, extended, false);
        CHECK(guest == expected);
        CHECK(read_attr<Record>(path, basic_attr) == emulated[0]);
        CHECK(read_attr<Record>(path, extended_attr) == emulated[1]);
        check_file(path, data, sizeof(data));
    }
#endif
}

struct FinderAttrBuf {
    uint32 length;
    Record finderInfo;
    Record extendedFinderInfo;
};

static void check_extended_flags()
{
    for (bool is_dir : {false, true}) {
        const char *path = is_dir ? "eflags_dir" : "eflags_file";
        if (is_dir)
            CHECK(mkdir(path, 0700) == 0);
        else
            write_file(path, data, sizeof(data));

        struct attrlist al{};
        al.bitmapcount = ATTR_BIT_MAP_COUNT;
        al.commonattr = ATTR_CMN_FNDRINFO;
        FinderAttrBuf ab{};
        CHECK(getattrlist(path, &al, &ab, sizeof(ab), 0) == 0);
        ab.extendedFinderInfo[8] = 0x5a;
        ab.extendedFinderInfo[9] = 0xa5;
        CHECK(setattrlist(path, &al, ab.finderInfo.data(), 2 * sizeof(Record), 0) == 0);

        guest = records('X', {0x12, 0x34});
        set_finfo(path, basic, extended, is_dir);

        FinderAttrBuf after{};
        CHECK(getattrlist(path, &al, &after, sizeof(after), 0) == 0);
        CHECK(after.extendedFinderInfo[8] == 0x5a);
        CHECK(after.extendedFinderInfo[9] == 0xa5);

        guest = {};
        get_finfo(path, basic, extended, is_dir);
        CHECK(guest[1][8] == 0x12);
        CHECK(guest[1][9] == 0x34);
    }
}

static void check_folder_flags()
{
    CHECK(mkdir("plain_folder", 0700) == 0);
    guest = records('Z', {0x99, 0x88});
    get_finfo("plain_folder", basic, extended, true);
    const uint16 flags = (uint16(guest[0][8]) << 8) | guest[0][9];
    CHECK((flags & kHasBeenInited) == 0);
    CHECK(guest[0][10] == 0 && guest[0][11] == 0 && guest[0][12] == 0 && guest[0][13] == 0);

    guest = records('Z', {0x99, 0x88});
    get_finfo("missing_folder", basic, 0, true);
    const uint16 missing_flags = (uint16(guest[0][8]) << 8) | guest[0][9];
    CHECK((missing_flags & kHasBeenInited) == 0);
    CHECK(guest[0][10] == 0 && guest[0][11] == 0 && guest[0][12] == 0 && guest[0][13] == 0);
}

static void check_ext_and_alias()
{
    write_file("upper.TXT", data, sizeof(data));
    guest = {};
    get_finfo("upper.TXT", basic, 0, false);
    const uint32 got_type = (uint32(guest[0][0]) << 24) | (uint32(guest[0][1]) << 16) |
                            (uint32(guest[0][2]) << 8) | guest[0][3];
    const uint32 got_creator = (uint32(guest[0][4]) << 24) | (uint32(guest[0][5]) << 16) |
                               (uint32(guest[0][6]) << 8) | guest[0][7];
    CHECK(got_type == FOURCC('T', 'E', 'X', 'T'));
    CHECK(got_creator == FOURCC('t', 't', 'x', 't'));

    write_file("alias_empty", data, sizeof(data));
    Info alias_native{};
    alias_native[0][8] = uint8(kIsAlias >> 8);
    alias_native[0][9] = uint8(kIsAlias & 0xff);
    put_attr("alias_empty", native_attr, alias_native);
    CHECK(get_rfork_size("alias_empty") == 0);
    guest = {};
    get_finfo("alias_empty", basic, 0, false);
    CHECK((guest[0][8] & uint8(kIsAlias >> 8)) == 0);

    write_file("alias_with_rsrc", data, sizeof(data));
    std::array<uint8, 4> rf = {0x01, 0x02, 0x03, 0x04};
    put_attr("alias_with_rsrc", fork_attr, rf);
    put_attr("alias_with_rsrc", native_attr, alias_native);
    CHECK(get_rfork_size("alias_with_rsrc") == 4);
    guest = {};
    get_finfo("alias_with_rsrc", basic, 0, false);
    CHECK((guest[0][8] & uint8(kIsAlias >> 8)) != 0);
}

static void check_filename_conv()
{
    CHECK(host_encoding_to_macroman(nullptr) == nullptr);
    CHECK(macroman_to_host_encoding(nullptr) == nullptr);
    const char *converted = host_encoding_to_macroman("test\xf0\x9f\x98\x80.txt");
    CHECK(converted != nullptr);
    const std::string out(converted);
    CHECK(out.find("\xf0\x9f\x98\x80") == std::string::npos);
    CHECK(out.rfind("test?", 0) == 0);
    CHECK(out.size() >= 9 && out.substr(out.size() - 4) == ".txt");
    for (size_t i = 4; i < out.size() - 4; ++i)
        CHECK(out[i] == '?');
}

static void check_dynamic_xattrs()
{
    check_missing_attr(".", "org.BasiliskII.TestAttr");
    write_file("dyn_file", data, sizeof(data));
    guest = records('D', {0x11, 0x22});
    set_finfo("dyn_file", basic, extended, false);
    CHECK(read_attr<Record>("dyn_file", basic_attr) == guest[0]);
    CHECK(read_attr<Record>("dyn_file", extended_attr) == guest[1]);
    CHECK(access(".finf/dyn_file", F_OK) == -1 && errno == ENOENT);
    const Info expected = guest;
    guest = {};
    get_finfo("dyn_file", basic, extended, false);
    CHECK(guest == expected);
}

template<size_t N>
static void check_native_fork(const char *path, const std::array<uint8, N> &expected)
{
    // Darwin can return a prefix when the ResourceFork xattr buffer is too
    // small. Query the fork length independently before comparing the bytes.
    CHECK(getxattr(path, fork_attr, nullptr, 0, 0, 0) == N);
    CHECK((read_attr<std::array<uint8, N>>(path, fork_attr) == expected));
}

static void check_forks()
{
    const char *path = "with-fork";
    write_file(path, data, sizeof(data));
    std::array<uint8, 5> host = {0, 0xf1, 0x04, 0, 0x7f};
    put_attr(path, fork_attr, host);
    CHECK(get_rfork_size(path) == static_cast<int64_t>(host.size()));
    int fd = open_rfork(path, O_RDONLY);
    CHECK(fd >= 0);
    decltype(host) readback{};
    CHECK(extfs_read(fd, readback.data(), readback.size()) == readback.size());
    close_rfork(path, fd);
    CHECK(readback == host);

    const Info metadata = records('R', {0x06, 0x47});
    put_attr(path, native_attr, metadata);
    fd = open_rfork(path, O_RDWR);
    CHECK(fd >= 0);
    std::array<uint8, 2> prefix = {0xa0, 0x7d};
    CHECK(extfs_write(fd, prefix.data(), prefix.size()) == prefix.size());
    close_rfork(path, fd);
    std::copy(prefix.begin(), prefix.end(), host.begin());
    check_native_fork(path, host);
    CHECK(read_attr<Info>(path, native_attr) == metadata);
    check_file(path, data, sizeof(data));

    for (int mode : {O_WRONLY, O_RDWR}) {
        const char *fresh = mode == O_WRONLY ? "write-only" : "read-write";
        write_file(fresh, data, sizeof(data));
        CHECK(get_rfork_size(fresh) == 0);
        CHECK(open_rfork(fresh, O_RDONLY) == -1);
        check_missing_attr(fresh, fork_attr);
        fd = open_rfork(fresh, mode);
        CHECK(fd >= 0);
        std::array<uint8, 7> update = {0, 0x6a, 0xff, 0, 0x2b, uint8(mode), 0x55};
        CHECK(extfs_write(fd, update.data(), update.size()) == update.size());
        close_rfork(fresh, fd);
        CHECK(get_rfork_size(fresh) == static_cast<int64_t>(update.size()));
        check_native_fork(fresh, update);
        check_file(fresh, data, sizeof(data));
    }
}

int main(int argc, char **argv)
{
    CHECK(argc == 3);
    struct statfs fs{};
    CHECK(statfs(argv[2], &fs) == 0);
    if (std::strcmp(fs.f_fstypename, "apfs") != 0) {
        std::printf("UNMEASURED: fixture requires APFS (found %s)\n", fs.f_fstypename);
        return 77;
    }
    CHECK(chdir(argv[2]) == 0);
    const std::string mode = argv[1];
    extfs_root = (mode == "dynamic_xattrs") ? nullptr : ".";
    extfs_init();
    if (mode == "xattrs")
        check_xattrs();
    else if (mode == "finf")
        check_finf();
    else if (mode == "extended_flags")
        check_extended_flags();
    else if (mode == "folder_flags")
        check_folder_flags();
    else if (mode == "ext_and_alias")
        check_ext_and_alias();
    else if (mode == "filename_conv")
        check_filename_conv();
    else if (mode == "dynamic_xattrs")
        check_dynamic_xattrs();
    else {
        CHECK(mode == "rsrc");
        check_forks();
    }
    extfs_exit();
}
