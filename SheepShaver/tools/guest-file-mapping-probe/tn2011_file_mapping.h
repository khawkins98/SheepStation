/*
 * Audited File Mapping declarations used by file_mapping_probe.c.
 *
 * Provenance: Apple Technical Note TN2011, "File Mapping in Mac OS 9.1",
 * 2001-01-25, File Mapping APIs section:
 * https://developer.apple.com/library/archive/technotes/tn/tn2011.html
 *
 * This is deliberately not a replacement for Apple's FileMapping.h.  It
 * contains only the four entry points and values exercised by this probe.
 */
#ifndef NEWSHEEP_TN2011_FILE_MAPPING_H
#define NEWSHEEP_TN2011_FILE_MAPPING_H

#include <Types.h>
#include <Files.h>

/* Retro68's multiversal headers predate these Universal Interfaces aliases. */
#ifdef NEWSHEEP_RETRO68_MULTIVERSE
typedef UInt32 OptionBits;
typedef UInt32 ByteCount;
typedef Ptr LogicalAddress;
typedef unsigned long long UInt64;
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OpaqueBackingFileID *BackingFileID;
typedef struct OpaqueFileViewID *FileViewID;

typedef OptionBits MappingPrivileges;
typedef OptionBits FileViewAccess;
typedef OptionBits FileViewOptions;

enum {
    kCanReadMappedFile = 0x00000001,
    kFileViewAccessReadBit = 0,
    kFileViewAccessExecuteBit = 2,
    kFileViewAccessReadMask = 1L << kFileViewAccessReadBit,
    kFileViewAccessExecuteMask = 1L << kFileViewAccessExecuteBit,
    kFileViewAccessReadOnly =
        kFileViewAccessReadMask | kFileViewAccessExecuteMask,
    kMapEntireFork = -1,
    gestaltFileMappingAttr = 'flmp'
};

/* kNilOptions is the sole FileViewOptions value supported by Mac OS 9.1. */
#ifndef kNilOptions
#define kNilOptions 0
#endif

OSErr FSpOpenMappedFile(const FSSpec *spec, Boolean mapResFork,
                        MappingPrivileges privileges,
                        BackingFileID *backingFile);
OSErr MapFileView(BackingFileID backingFile, const UInt64 *backingBase,
                  ByteCount backingLength, FileViewAccess access,
                  ByteCount guardLength, FileViewOptions options,
                  LogicalAddress *viewBase, ByteCount *viewLength,
                  FileViewID *theView);
OSErr UnmapFileView(FileViewID theView);
OSErr CloseMappedFile(BackingFileID backingFile);

#ifdef __cplusplus
}
#endif

/* C89-compatible compile-time checks for the 32-bit PowerPC CFM ABI. */
typedef char ns_tn2011_assert_option_bits_4[(sizeof(OptionBits) == 4) ? 1 : -1];
typedef char ns_tn2011_assert_byte_count_4[(sizeof(ByteCount) == 4) ? 1 : -1];
typedef char ns_tn2011_assert_logical_address_4
    [(sizeof(LogicalAddress) == 4) ? 1 : -1];
typedef char ns_tn2011_assert_backing_id_4[(sizeof(BackingFileID) == 4) ? 1 : -1];
typedef char ns_tn2011_assert_view_id_4[(sizeof(FileViewID) == 4) ? 1 : -1];
typedef char ns_tn2011_assert_read_privilege
    [(kCanReadMappedFile == 0x00000001) ? 1 : -1];
typedef char ns_tn2011_assert_read_bit
    [(kFileViewAccessReadBit == 0) ? 1 : -1];
typedef char ns_tn2011_assert_execute_bit
    [(kFileViewAccessExecuteBit == 2) ? 1 : -1];
typedef char ns_tn2011_assert_read_only
    [(kFileViewAccessReadOnly == 0x00000005) ? 1 : -1];
typedef char ns_tn2011_assert_entire_fork[(kMapEntireFork == -1) ? 1 : -1];
typedef char ns_tn2011_assert_nil_options[(kNilOptions == 0) ? 1 : -1];
typedef char ns_tn2011_assert_gestalt_selector
    [(gestaltFileMappingAttr == 'flmp') ? 1 : -1];

#endif
