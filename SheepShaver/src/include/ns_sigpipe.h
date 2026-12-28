/*
 *  ns_sigpipe.h - A log reader that goes away must not end the running Mac.
 *
 *  SheepStation reads the engine's stderr through a pipe, and Rust's Command starts the
 *  child with SIGPIPE at its default action. If the app dies, the next log line would
 *  kill the engine and the guest's unsaved work with it. Ignoring the signal turns that
 *  write into a failed one (EPIPE), which log writers discard.
 *
 *  Child processes: an ignored signal stays ignored across exec, so without care every
 *  shell the engine starts would ignore SIGPIPE. The fork()+exec sites (serial
 *  `|command`, net_if_script, slirp exec forwards) get the default action back from a
 *  pthread_atfork child handler. posix_spawn does not run atfork handlers, so system()
 *  (umount, diskutil eject) and the printer's Ghostscript inherit the ignore, as they
 *  already did whenever Ethernet was on; none of them is a pipeline that needs the signal.
 */

#ifndef NS_SIGPIPE_H
#define NS_SIGPIPE_H

#include <pthread.h>
#include <signal.h>

static void ns_sigpipe_atfork_child(void)
{
	signal(SIGPIPE, SIG_DFL);
}

/* Call first in main(). A few static initialisers log before that; losing the reader in
 * that instant still ends the process, but no guest exists yet to lose. */
static inline void ns_sigpipe_ignore_install(void)
{
	signal(SIGPIPE, SIG_IGN);
	pthread_atfork(NULL, NULL, ns_sigpipe_atfork_child);
}

#endif /* NS_SIGPIPE_H */
