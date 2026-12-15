package main

import (
	"context"
	"flag"
	"fmt"
	"net"
	"os"
	"os/signal"
	"syscall"
)

func main() {
	fd := flag.Int("fd", -1, "inherited socketpair fd wired to QEMU -netdev stream")
	unixPath := flag.String("unix", "", "optional Unix socket path to connect/dial QEMU stream")
	verbose := flag.Bool("verbose", false, "log blocked egress attempts on stderr")
	flag.Parse()

	var rw net.Conn
	var err error
	switch {
	case *fd >= 0:
		f := os.NewFile(uintptr(*fd), "qemu-net-stream")
		if f == nil {
			fmt.Fprintf(os.Stderr, "uc-egress: invalid fd %d\n", *fd)
			os.Exit(2)
		}
		rw, err = net.FileConn(f)
		_ = f.Close()
		if err != nil {
			fmt.Fprintf(os.Stderr, "uc-egress: FileConn(%d): %v\n", *fd, err)
			os.Exit(1)
		}
	case *unixPath != "":
		rw, err = net.Dial("unix", *unixPath)
		if err != nil {
			fmt.Fprintf(os.Stderr, "uc-egress: dial %s: %v\n", *unixPath, err)
			os.Exit(1)
		}
	default:
		fmt.Fprintln(os.Stderr, "uc-egress: specify --fd or --unix")
		os.Exit(2)
	}

	policy := DefaultPolicy()
	dns := NewDNSProxy(policy, nil, *verbose)
	proxy, err := NewProxy(rw, policy, dns, *verbose)
	if err != nil {
		_ = rw.Close()
		fmt.Fprintf(os.Stderr, "uc-egress: init: %v\n", err)
		os.Exit(1)
	}

	ctx, stop := signal.NotifyContext(context.Background(), syscall.SIGINT, syscall.SIGTERM)
	defer stop()

	if err := proxy.Run(ctx); err != nil && ctx.Err() == nil {
		fmt.Fprintf(os.Stderr, "uc-egress: %v\n", err)
		printStats(policy)
		os.Exit(1)
	}
	printStats(policy)
}

func printStats(policy *Policy) {
	fmt.Fprintf(
		os.Stderr,
		"[UC-EGRESS-STATS] allowed_tcp=%d allowed_udp=%d allowed_dns=%d blocked_tcp=%d blocked_udp=%d blocked_dns_rebind=%d\n",
		policy.AllowedTCP.Load(),
		policy.AllowedUDP.Load(),
		policy.AllowedDNS.Load(),
		policy.BlockedTCP.Load(),
		policy.BlockedUDP.Load(),
		policy.BlockedDNSRebind.Load(),
	)
}
