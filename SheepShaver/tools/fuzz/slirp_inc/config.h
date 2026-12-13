/* Minimal offline POSIX config.h for standalone slirp fuzz builds. */
#ifndef SHEEPSHAVER_FUZZ_SLIRP_CONFIG_H
#define SHEEPSHAVER_FUZZ_SLIRP_CONFIG_H

#define HAVE_STDINT_H 1
#define HAVE_STDLIB_H 1
#define HAVE_STRING_H 1
#define HAVE_UNISTD_H 1
#define HAVE_SYS_TIME_H 1
#define HAVE_SYS_IOCTL_H 1
#define HAVE_SYS_SELECT_H 1
#define HAVE_SYS_WAIT_H 1
#define HAVE_STRDUP 1
#define HAVE_INET_ATON 1
#define HAVE_STRERROR 1
#define HAVE_INDEX 1
#define HAVE_GETHOSTID 1
#define HAVE_READV 1
#define HAVE_SETENV 1
#define TIME_WITH_SYS_TIME 1

#define SIZEOF_SHORT 2
#define SIZEOF_INT 4
#define SIZEOF_LONG 8
#define SIZEOF_LONG_LONG 8
#define SIZEOF_VOID_P 8

#if defined(__BYTE_ORDER__) && defined(__ORDER_BIG_ENDIAN__) && (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)
#define WORDS_BIGENDIAN 1
#endif

#endif
