# What
​
sheep_net is a character virtual device that bridge between BasiliskII and Physical Ethernet card(P)

Here is logical diagram:

Guest Mac OS in emulation (G) <==> Basilisk II (B) <==> /dev/sheep_net (S) <==> Physical Ethernet card on host (P)

sheep_net module masquerade and de-masquerade MAC address on Ethernet frame so that Guest OS and host share the same MAC address with different IP.

See details in [IP aliasing](https://en.wikipedia.org/wiki/IP_aliasing)

# How
## How it works

Sample Setting:

Guest Mac OS IP: 192.168.2.2, Fake MAC address: 84:38:35:5e:c5:5b

Host OS Physical Ethernet car IP: 192.168.2.3, physical MAC address: 84:38:35:5e:c5:5a

From outside, we see 192.168.2.2 and 192.168.2.3 share the same physical MAC address: 84:38:35:5e:c5:5a

From insides, sheep_net module masquerade and de-masquerade MAC address of Ethernet packet between Basilisk and

```
B ==> S ==> P: de-masquerade MAC, convert Fake to Physical
B <== S <== P: masquerade MAC, convert Physical to Fake
```

## How to compile
```
​cd Linux/NetDriver
make
//create sheep_net device node
sudo make dev
sudo chown [user account] /dev/sheep_net
sudo make install
sudo modprobe sheep_net
```

## Maintainer gate on a modern kernel

`sudo tools/test-sheep-net-module.sh` (from the repository root) builds against the running Linux
kernel, loads the module, attaches it to an isolated veth pair, writes a known Ethernet frame
through `/dev/sheep_net`, captures the exact demasqueraded frame on the peer, checks the transmit
counter and bounded kernel log, and unloads the module. The gate refuses
to reuse existing module, device, or interface state. A header-only build is not equivalent: it
cannot detect transmit-path ownership failures that occur when the kernel releases the packet.

The gate also preprocesses `sheep_net.c` for the *running* kernel and requires that no
`skb->sk = v->skt` assignment survives, because `sheep_net_close()` `sk_free()`s that socket
without waiting for packets the kernel still holds. A successful build proves nothing here — only
preprocessing shows which version branch is really compiled — so a second copy with the
pre-2.6.31 guard forced open must still contain the assignment. Without that positive control a
check that silently stopped looking would pass.

Measured on Ubuntu 24.04 AArch64, Linux 6.8.0-136-generic: RED on the unguarded transmit path,
GREEN on the guarded one, with a successful build/load/transmit/capture/unload in both arms. No
kernel fault was reproduced on that stock kernel before the guard; the guard removes an unowned
reference rather than a demonstrated crash.

## How to use
1. Disable IP forwarding on host (Recommended: By disabling it, guest OS won't receive duplicate IP packet from host again.)
2. Disable firewall on host (Recommended: host may send ICMP host unreachable to gateway. Or you can disable ICMP sending from host by changing iptables.)
3. sudo modprobe sheep_net
4. sudo chown [user account] /dev/sheep_net
5. Launch BasiliskII, choose your physical Ethernet card interface in network tab
