#! /bin/sh
# Run this to generate all the initial makefiles, etc.
# This was lifted from the Gimp, and adapted slightly by
# Christian Bauer.

# The build recipe runs here; refusing a wrong cwd avoids generating into an
# unrelated tree or reporting success against stale generated files.
if test ! -f configure.ac; then
    echo "autogen.sh: configure.ac not found; run from SheepShaver/src/Unix." >&2
    exit 1
fi

# #2064: configure's compiler probes are the same load a scored measurement's
# compiler census voids an arm for, so wait on the measurement lease exactly as a
# plain `make` does (src/Unix/ns-measurement-lease.mk).  Silent on a clear host;
# bounded by NS_MEASUREMENT_WAIT; NS_GATES_IGNORE_MEASUREMENT=1 overrides with a
# receipt.  A running ./configure typed by hand is NOT held -- it is generated.
if test -z "$NS_MEASUREMENT_LEASE_WAITED" && test -f ../../tools/ns-measurement-lease.sh; then
    bash ../../tools/ns-measurement-lease.sh wait --quiet --who "autogen.sh in `pwd`" >&2 || {
        echo "autogen.sh: a scored measurement still holds the host; not configuring." >&2
        echo "autogen.sh: retry later, or set NS_GATES_IGNORE_MEASUREMENT=1 and tell the lease owner." >&2
        exit 3
    }
fi

DIE=0

PROG="SheepShaver"

# Check how echo works in this /bin/sh
case `echo -n` in
-n) _echo_n=   _echo_c='\c';;
*)  _echo_n=-n _echo_c=;;
esac

(autoconf --version) < /dev/null > /dev/null 2>&1 || {
        echo
        echo "You must have autoconf installed to compile $PROG."
        echo "Download the appropriate package for your distribution,"
        echo "or get the source tarball at ftp://ftp.gnu.org/pub/gnu/"
        DIE=1
}

(aclocal --version) < /dev/null > /dev/null 2>&1 || {
	echo
	echo "**Error**: Missing aclocal. The version of automake"
	echo "installed doesn't appear recent enough."
	echo "Get ftp://ftp.gnu.org/pub/gnu/automake-1.3.tar.gz"
	echo "(or a newer version if it is available)"
	DIE=1
}

if test "$DIE" -eq 1; then
        exit 1
fi

if test -z "$ACLOCAL_FLAGS"; then
    aclocal_dir=$(aclocal --print-ac-dir) || exit $?
    ACLOCAL_FLAGS="-I $aclocal_dir -I m4"
fi

run_generator() {
    echo $_echo_n " + Running $1: $_echo_c"
    "$@"
    status=$?
    if test "$status" -ne 0; then
        echo "autogen.sh: $1 failed (exit $status); stopping." >&2
        return "$status"
    fi
    # Print success only after the generator succeeded; echo must not mask its
    # exit status, especially when NO_CONFIGURE skips the final configure step.
    echo "done."
}

# ACLOCAL_FLAGS is intentionally a shell word list, as in the existing interface.
run_generator aclocal $ACLOCAL_FLAGS || exit $?
run_generator autoheader || exit $?
run_generator autoconf || exit $?

rm -f config.cache

if [ x"$NO_CONFIGURE" = "x" ]; then
    echo " + Running 'configure $@':"
    if [ -z "$*" ]; then
        echo "   ** If you wish to pass arguments to ./configure, please"
        echo "   ** specify them on the command line."
    fi
    ./configure "$@"
fi
