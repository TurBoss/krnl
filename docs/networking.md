# Networking

`net-srv` (`net/net-srv/`) owns the network cards and serves the protocol stack as files below `/net`.
Nothing in it has a fixed size: interfaces, addresses, routes, neighbours and connections live in tables
that grow with their use.

| File | Contents |
|------|----------|
| `iface.cc` | interfaces, link state, addresses, neighbour table |
| `route.cc` | routing table and source address selection |
| `ip.cc` | IPv4 and IPv6 input, output, fragments, forwarding, ICMP |
| `ndp.cc`, `dhcp.cc` | neighbour discovery and SLAAC, DHCPv4 per interface |
| `tcp.cc`, `udp.cc` | transport protocols |
| `query.cc` | ping, DNS, NTP and TFTP requests |
| `files.cc` | the `/net` tree and its commands |
| `net/drivers/probe.cc` | finds the network cards |

## 1. Interfaces

Wired cards are named `eth0`, `eth1`, ... and wireless ones `wlan0`, ...; `lo` is the loopback. A command
also takes the PCI address of a card instead of its name.

At boot net-srv takes every supported card that no process serves: the platform device, PCI functions and
isolated drivers (`/dev/ether0`, `/dev/ether1`, ...). USB adapters (`docs/device-model.md`) follow, or come first
with `net=usb` (or `net=usb-ncm`, `net=usb-ecm`, `net=usb-rndis`, `net=usb-ax88179` for one driver only) on the kernel command
line. Adapters plugged in later get an interface within a second, and it goes away when they are unplugged.
`echo scan > /net/ctl` looks for all kinds again, also for cards that were detached.

Every interface starts with DHCP and SLAAC. `cat /net/interfaces` or `ifconfig` shows them all.

```
echo 'static' > /net/eth1/ctl              # stop DHCP
echo 'add 10.1.0.1/24' > /net/eth1/ctl     # also IPv6; "del" removes an address
echo 'dns 10.1.0.53' > /net/eth1/ctl
echo 'mtu 1400' > /net/eth1/ctl
echo 'down' > /net/eth1/ctl                # "up", "dhcp"
echo 'detach eth1' > /net/ctl              # hands the card back, for example to an isolated driver
ifconfig eth1 add 10.1.0.1/24              # the same commands through ifconfig
```

## 2. Routing

The longest matching prefix wins, then the lowest metric. Interfaces are numbered from metric 100 (wired)
and 600 (wireless), so a cable is preferred when both lead to the Internet. A route is used only while its
interface has a link. Routes from DHCP and router advertisements carry their origin and lifetime, and a
static route exists beside them.

```
cat /net/route
echo 'route add 10.9.0.0/16 via 10.1.0.254 metric 50' > /net/ctl
echo 'route add default via 10.1.0.254' > /net/ctl       # "default6" for IPv6
echo 'route del default via 10.1.0.254' > /net/ctl
echo 'forward on' > /net/ctl                             # route packets between interfaces
```

Forwarding is off by default. A router decrements the hop limit, answers with time exceeded and packet too
big, and fragments IPv4 without the DF bit. There is no NAT and no packet filter.

## 3. Files

| Path | Use |
|------|-----|
| `/net/interfaces`, `/net/<if>/status` | state, addresses, counters, interrupt statistics |
| `/net/<if>/addr`, `/net/<if>/ctl` | hardware address, commands |
| `/net/route`, `/net/arp`, `/net/stats`, `/net/ctl` | routes, neighbours, IP counters, global commands |
| `/net/ip`, `/net/ip6`, `/net/mac`, `/net/dhcp` | summary of the interface with the default route |
| `/net/ping`, `/net/ping6`, `/net/dns`, `/net/ntp`, `/net/tftp` | write a request, read the answer |
| `/net/tcp/clone`, `/net/tcp/N/{ctl,data,listen,local,remote}` | TCP connections |
| `/net/udp/clone`, `/net/udp/N/*`, `/net/udp/datagram` | UDP conversations and datagram sockets |

`irq <line> wakeups <n> missed <m>` in the interface state: how often an interrupt ended a wait of `net-srv`, and how
often a wait of at least 50 ms timed out although a frame was there. After three missed ones without an interrupt between
them the card is polled every 10 ms, which `polled` behind the counters shows. The next interrupt that comes with a frame
ends that.

- `connect addr!port[!localport]` takes IPv4 and IPv6 (`[fd00::1]!80`). `announce port` listens on both.
  `nonblock` and `block` set how a connection waits.
- A read of no bytes from `data` or `listen` consumes nothing and answers 1 when there is something to read;
  a write of no bytes to `data` does the same for room to write. rivr builds `poll` on it, libc uses [kPoll](poll.md).
- These files have no size. `kStat` reports them as kind 4 (`include/abi/ring.h`), so that a reader does not
  stop at a size of 0.

## 4. TCP

Congestion control is NewReno (RFC 5681, 6582) with the retransmission timer of RFC 6298 and zero window
probes. Lost, duplicated and reordered segments are covered by the router test below.

## 5. Wi-Fi

The interface model has room for wireless cards, but **no wireless driver exists yet and this part is
untested**. A driver fills in `NicDev::wifi` (`WifiOps` in `net/drivers/nic.h`): `scan`, `bss`, `join`,
`leave`. `link_up` reports the association, so DHCP, SLAAC and the routes follow it like a cable.

```
echo 'scan' > /net/wlan0/ctl; cat /net/wlan0/scan
echo 'join <ssid> <passphrase>' > /net/wlan0/ctl          # "leave"
```

Still to be written with the first driver: firmware loading, 802.11 management frames and the WPA2/WPA3
handshake, unless the card does them in its firmware.

## 6. Tests

`scripts/test.sh` covers one interface per architecture, USB ECM on all four USB controllers, RNDIS on xHCI, emulated NCM, ECM
and RNDIS adapters on xHCI and EHCI, TFTP boot,
and three cards on three networks. Routing was tested by hand with three guests (a - router - b): IPv4 and
IPv6, a smaller MTU on the far link, and TCP transfers with up to 5 % lost, 2 % duplicated and 5 % reordered
frames.
