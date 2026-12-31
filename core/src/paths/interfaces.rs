//! Local boundaries for authenticated path selection. Only the source
//! address and kind are advertised. The peer cannot supply a mask or ACL.
use crate::{lan, overlay};
use if_addrs::{IfAddr, Interface};
use std::{
    cmp::Reverse,
    net::{IpAddr, Ipv4Addr, SocketAddrV4},
    sync::Arc,
};

pub(super) const LAN: u8 = 1;
const NETBIRD: u8 = 2;
const TAILSCALE: u8 = 3;
// Inventory only. The session's smaller socket budget is applied after
// checking which entries already carry traffic.
const MAX_ADAPTERS: usize = 8;
type Provider = Option<(Ipv4Addr, Vec<Ipv4Addr>)>;

#[derive(Clone, Debug, Eq, PartialEq)]
pub(super) struct Adapter {
    pub(super) ip: Ipv4Addr,
    pub(super) kind: u8,
    mask: u32,
    peers: Arc<[Ipv4Addr]>,
    // Include local addresses even on excluded or truncated interfaces.
    own: Arc<[Ipv4Addr]>,
    // A failed enumeration can retain only already authenticated tuples.
    // Include this restriction in equality so changing it rebuilds the table.
    pub(super) verified: Arc<[(u8, SocketAddrV4)]>,
}

fn vpn_ip(ip: Ipv4Addr) -> bool {
    ip.is_private() || lan::shared_space(ip)
}

fn physical(i: &Interface) -> bool {
    if !i.is_oper_up() || !lan::local_link(i) || !i.mac_addr.is_some_and(|mac| !mac.is_zero()) {
        return false;
    }
    // Reject common virtual Ethernet adapters that report a hardware
    // address and lack the point-to-point flag. Never infer a VPN by name.
    let name = i.name.to_ascii_lowercase();
    ![
        "bridge", "vmnet", "veth", "vbox", "docker", "virbr", "br-", "wg", "ppp",
    ]
    .iter()
    .any(|p| name.starts_with(p))
        && !["virtual", "vmware", "hyper-v", "wireguard", "tunnel", "vpn"]
            .iter()
            .any(|p| name.contains(p))
}

// if-addrs 0.16 takes the first matching FirstPrefix for the mask,
// independently of the unicast address's OnLinkPrefixLength. Normalize
// only known Windows representations in this private path inventory.
#[cfg(any(windows, test))]
fn windows_masks(links: &mut [Interface]) {
    for link in links {
        let IfAddr::V4(a) = &mut link.addr else {
            continue;
        };
        if !(8..=30).contains(&a.prefixlen) {
            continue;
        }
        let mask = u32::MAX << (32 - a.prefixlen);
        let old = u32::from(a.netmask);
        let ip = u32::from(a.ip);
        // A missing FirstPrefix produces zero and no broadcast. When a
        // prefix did match, require the contiguous mask and broadcast that
        // if-addrs actually derives. Never widen a narrower subnet. The
        // host /32 is a separate per-address record, not a subnet.
        let missing = old == 0 && a.broadcast.is_none();
        let expected = (old < mask || old == u32::MAX)
            && old.leading_ones() == old.count_ones()
            && a.broadcast == Some((ip | !old).into());
        if missing || expected {
            a.netmask = mask.into();
            a.broadcast = Some((ip | !mask).into());
        }
    }
}

fn inventory(links: &[Interface], providers: [Provider; 2]) -> Vec<Adapter> {
    let mut own: Vec<_> = links
        .iter()
        .filter_map(|i| match i.ip().to_canonical() {
            IpAddr::V4(ip) => Some(ip),
            _ => None,
        })
        .collect();
    own.sort_unstable();
    own.dedup();
    let own: Arc<[Ipv4Addr]> = own.into();
    let mut adapters = Vec::new();
    for (slot, kind) in [NETBIRD, TAILSCALE].into_iter().enumerate() {
        let Some((ip, peers)) = &providers[slot] else {
            continue;
        };
        let other = providers[1 - slot].as_ref();
        if !vpn_ip(*ip)
            || other.is_some_and(|(other, _)| other == ip)
            || !links
                .iter()
                .any(|i| i.is_oper_up() && i.ip() == IpAddr::V4(*ip))
        {
            continue;
        }
        let mut peers: Vec<_> = peers
            .iter()
            .copied()
            .filter(|peer| {
                vpn_ip(*peer)
                    && own.binary_search(peer).is_err()
                    && !other.is_some_and(|(_, others)| others.contains(peer))
            })
            .collect();
        peers.sort_unstable();
        peers.dedup();
        if !peers.is_empty() {
            adapters.push(Adapter {
                ip: *ip,
                kind,
                mask: 0,
                peers: peers.into(),
                own: own.clone(),
                verified: Arc::default(),
            });
        }
    }
    // Reserve room for each usable VPN even on a host with many LAN IPs.
    let available = MAX_ADAPTERS - adapters.len();
    let mut local = Vec::new();
    for i in links {
        let IfAddr::V4(a) = &i.addr else { continue };
        let mask = u32::from(a.netmask);
        let host = u32::from(a.ip) & !mask;
        if a.ip.is_private()
            && physical(i)
            && host != 0
            && host != !mask
            && !providers.iter().flatten().any(|(ip, _)| *ip == a.ip)
        {
            let index = i.index.filter(|id| *id != 0);
            let card = (index, if index.is_some() { "" } else { i.name.as_str() });
            local.push((a.ip, Reverse(mask), card));
        }
    }
    // Multiple addresses of one NIC must not crowd out Ethernet or Wi-Fi.
    // Keep the most restrictive mask for a repeated IP, independent of
    // OS ordering. Excluded addresses are still in the own-address filter.
    local.sort_unstable();
    local.dedup_by_key(|(ip, ..)| *ip);
    let mut seen = Vec::with_capacity(available);
    adapters.extend(
        local
            .into_iter()
            .filter(|(_, _, card)| {
                if seen.contains(card) {
                    return false;
                }
                seen.push(*card);
                true
            })
            .take(available)
            .map(|(ip, Reverse(mask), _)| Adapter {
                ip,
                kind: LAN,
                mask,
                peers: Arc::default(),
                own: own.clone(),
                verified: Arc::default(),
            }),
    );
    adapters.sort_by_key(|a| (a.kind, a.ip));
    adapters
}

// Keep a fresh provider view even if the OS address snapshot failed.
// A confirmed empty snapshot must still withdraw all old addresses.
pub(super) struct Unavailable([Provider; 2]);
impl Unavailable {
    pub fn allows(&self, nic: &Adapter, remote: Ipv4Addr) -> bool {
        let slot = match nic.kind {
            LAN => return !self.0.iter().flatten().any(|(ip, _)| *ip == nic.ip),
            NETBIRD => 0,
            TAILSCALE => 1,
            _ => return false,
        };
        self.0[slot]
            .as_ref()
            .is_some_and(|(ip, peers)| *ip == nic.ip && peers.contains(&remote))
            && !self.0[1 - slot].as_ref().is_some_and(|(ip, peers)| {
                *ip == nic.ip || *ip == remote || peers.contains(&remote)
            })
    }
}
pub(super) fn interfaces() -> Result<Vec<Adapter>, Unavailable> {
    snapshot(if_addrs::get_if_addrs(), overlay::route_peers())
}
pub(super) fn snapshot(
    links: std::io::Result<Vec<Interface>>,
    providers: [Provider; 2],
) -> Result<Vec<Adapter>, Unavailable> {
    let Ok(links) = links else {
        return Err(Unavailable(providers));
    };
    #[cfg(windows)]
    let links = {
        let mut links = links;
        windows_masks(&mut links);
        links
    };
    Ok(inventory(&links, providers))
}

pub(super) fn matches(local: &Adapter, remote: Ipv4Addr, kind: u8, inventory: &[Adapter]) -> bool {
    if local.kind != kind
        || !inventory.contains(local)
        || local.own.binary_search(&remote).is_ok()
        || inventory.iter().any(|a| a.ip == remote)
    {
        return false;
    }
    match kind {
        LAN => {
            let private = remote.is_private() && local.ip.is_private();
            #[cfg(test)]
            let private = private || local.ip.is_loopback();
            private && lan::same_subnet_peer(local.ip, local.mask, remote)
        }
        NETBIRD | TAILSCALE => vpn_ip(remote) && local.peers.binary_search(&remote).is_ok(),
        _ => false,
    }
}

#[cfg(test)]
pub(super) fn test_adapter(ip: Ipv4Addr) -> Adapter {
    assert!(matches!(ip.octets(), [127, 0, 0, 1..=254]));
    Adapter {
        ip,
        kind: LAN,
        mask: 0xffffff00,
        peers: Arc::default(),
        own: Arc::from([ip]),
        verified: Arc::default(),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use if_addrs::{IfOperStatus, Ifv4Addr, MacAddr};

    fn ethernet(ip: Ipv4Addr, prefixlen: u8) -> Interface {
        Interface {
            name: "en0".into(),
            addr: IfAddr::V4(Ifv4Addr {
                ip,
                prefixlen,
                netmask: (u32::MAX << (32 - prefixlen)).into(),
                broadcast: None,
            }),
            index: Some(1),
            oper_status: IfOperStatus::Up,
            is_p2p: false,
            mac_addr: Some(MacAddr([2, 0, 0, 0, 0, 1])),
            #[cfg(windows)]
            adapter_name: "test".into(),
        }
    }
    fn lan(n: u8) -> Ipv4Addr {
        Ipv4Addr::new(192, 168, 7, n)
    }
    fn vpn(n: u8) -> Ipv4Addr {
        Ipv4Addr::new(100, 77, 7, n)
    }
    fn tunnel(ip: Ipv4Addr) -> Interface {
        let mut link = ethernet(ip, 32);
        link.name = "utun7".into();
        link.is_p2p = true;
        link.mac_addr = None;
        link
    }

    #[test]
    fn windows_host_prefix_does_not_hide_the_unicast_subnet() {
        let mut nic = ethernet(lan(66), 26);
        let IfAddr::V4(a) = &mut nic.addr else {
            unreachable!()
        };
        a.netmask = Ipv4Addr::BROADCAST;
        a.broadcast = Some(a.ip);
        assert!(!lan::local_link(&nic));
        let mut links = [nic.clone(), ethernet(lan(70), 32), tunnel(lan(71))];
        windows_masks(&mut links);
        let all = inventory(&links, [None, None]);
        assert_eq!(all.len(), 1);
        assert!(matches(&all[0], lan(74), LAN, &all));
        for ip in [lan(64), lan(66), lan(127), lan(128)] {
            assert!(!matches(&all[0], ip, LAN, &all));
        }
        assert!(!lan::local_link(&nic));
        let IfAddr::V4(a) = &mut nic.addr else {
            unreachable!()
        };
        a.prefixlen = 31;
        windows_masks(std::slice::from_mut(&mut nic));
        assert!(inventory(&[nic], [None, None]).is_empty());
    }

    #[test]
    fn physical_paths_keep_distinct_sources_but_exclude_every_local_address() {
        let mut links: Vec<_> = (1..12)
            .map(|n| {
                let mut link = ethernet(lan(n), 24);
                link.index = Some(n.into());
                link
            })
            .collect();
        links.push(ethernet(lan(1), 25));
        let mut down = ethernet(lan(14), 24);
        down.oper_status = IfOperStatus::Down;
        links.push(down);
        let all = inventory(&links, [None, None]);
        links.reverse();
        assert_eq!(all, inventory(&links, [None, None]));
        assert_eq!(all.len(), 8);
        assert_eq!(all[1].ip, lan(2));
        assert!(matches(&all[0], lan(126), LAN, &all));
        assert!(matches(&all[1], lan(128), LAN, &all));
        for remote in [
            lan(0),
            lan(1),
            lan(2),
            lan(11),
            lan(14),
            lan(127),
            lan(128),
            lan(255),
            vpn(2),
            Ipv4Addr::new(192, 168, 8, 2),
            Ipv4Addr::LOCALHOST,
            Ipv4Addr::BROADCAST,
        ] {
            assert!(!matches(&all[0], remote, LAN, &all), "{remote}");
        }
        assert!(!matches(&all[0], lan(126), NETBIRD, &all));
        assert!(!matches(&all[0], lan(126), LAN, &all[1..]));
    }

    #[test]
    fn aliases_of_a_physical_card_dont_consume_other_networks_slots() {
        let mut links: Vec<_> = (1..20).map(|n| ethernet(lan(n), 24)).collect();
        let mut wifi = ethernet(lan(80), 24);
        wifi.index = Some(2);
        links.push(wifi);
        let mut usb = ethernet(lan(99), 24);
        usb.index = None;
        usb.name = "en7".into();
        links.push(usb.clone());
        let IfAddr::V4(a) = &mut usb.addr else {
            unreachable!()
        };
        a.ip = lan(100);
        links.push(usb);
        let listed = inventory(&links, [None, None]);
        assert_eq!(
            listed.iter().map(|a| a.ip).collect::<Vec<_>>(),
            [lan(1), lan(80), lan(99)]
        );
        assert!(!matches(&listed[0], lan(19), LAN, &listed));
        links.reverse();
        assert_eq!(listed, inventory(&links, [None, None]));
    }

    #[test]
    fn a_private_ip_alone_cannot_identify_a_lan_interface() {
        let mut links = vec![
            ethernet(lan(0), 24),
            ethernet(lan(255), 24),
            tunnel(lan(1)),
            ethernet(Ipv4Addr::LOCALHOST, 8),
            ethernet(vpn(1), 24),
            ethernet(Ipv4Addr::new(169, 254, 7, 1), 16),
            ethernet(Ipv4Addr::new(192, 0, 2, 1), 24),
        ];
        for name in [
            "utun0",
            "vEthernet (Default Switch)",
            "VirtualBox",
            "NetBird",
            "wg0",
        ] {
            let mut link = ethernet(lan(7), 24);
            link.name = name.into();
            links.push(link);
        }
        let mut dormant = ethernet(lan(9), 24);
        dormant.oper_status = IfOperStatus::Dormant;
        let mut p2p = ethernet(lan(10), 24);
        p2p.is_p2p = true;
        let mut no_mac = ethernet(lan(11), 24);
        no_mac.mac_addr = None;
        links.extend([dormant, p2p, no_mac]);
        assert!(inventory(&links, [None, None]).is_empty());
    }

    #[test]
    fn providers_with_overlapping_subnets_must_not_share_permissions() {
        let mut links = vec![tunnel(vpn(1)), tunnel(vpn(2)), ethernet(lan(1), 24)];
        let public = Ipv4Addr::new(192, 0, 2, 1);
        let nb = Some((vpn(1), vec![vpn(3), vpn(3), vpn(5), vpn(2), public, lan(1)]));
        let ts = Some((vpn(2), vec![vpn(4), vpn(5), lan(7)]));
        let all = inventory(&links, [nb.clone(), ts.clone()]);
        assert_eq!(all.len(), 3);
        assert!(matches(&all[1], vpn(3), NETBIRD, &all));
        assert!(matches(&all[2], vpn(4), TAILSCALE, &all));
        assert!(matches(&all[2], lan(7), TAILSCALE, &all));
        assert!(!matches(&all[1], vpn(3), TAILSCALE, &all));
        assert!(!matches(&all[2], vpn(3), TAILSCALE, &all));
        for remote in [vpn(1), vpn(2), vpn(4), vpn(5), vpn(6), public, lan(1)] {
            assert!(!matches(&all[1], remote, NETBIRD, &all));
        }
        let same = Some((vpn(1), vec![vpn(9)]));
        assert_eq!(inventory(&links, [nb.clone(), same]).len(), 1);
        links[0].oper_status = IfOperStatus::Down;
        links.remove(1);
        assert_eq!(inventory(&links, [nb, ts]).len(), 1);
    }

    #[test]
    fn loopback_fixture_only_accepts_other_hosts_in_the_test_subnet() {
        let all = [test_adapter(Ipv4Addr::LOCALHOST)];
        assert!(matches(&all[0], Ipv4Addr::new(127, 0, 0, 2), LAN, &all));
        for ip in [
            [127, 0, 0, 0],
            [127, 0, 0, 1],
            [127, 0, 0, 255],
            [127, 0, 1, 1],
            [10, 0, 0, 1],
        ] {
            assert!(!matches(&all[0], ip.into(), LAN, &all));
        }
    }

    #[test]
    fn windows_unicast_prefix_survives_a_broader_first_prefix_or_missing_prefixes() {
        // if-addrs 0.16.0 returns the first matching adapter prefix (even
        // /0 or another alias' /16) and the actual unicast prefix separately.
        for (mask, broadcast) in [
            ([255, 255, 0, 0], Some(Ipv4Addr::new(192, 168, 255, 255))),
            ([0, 0, 0, 0], Some(Ipv4Addr::BROADCAST)),
            ([0, 0, 0, 0], None),
        ] {
            let mut link = ethernet(lan(66), 24);
            let IfAddr::V4(a) = &mut link.addr else {
                unreachable!()
            };
            a.netmask = mask.into();
            a.broadcast = broadcast;
            let mut links = [link];
            windows_masks(&mut links);
            let listed = inventory(&links, [None, None]);
            assert_eq!(listed.len(), 1, "{mask:?}");
            assert!(matches(&listed[0], lan(83), LAN, &listed));
            assert!(!matches(
                &listed[0],
                Ipv4Addr::new(192, 168, 8, 83),
                LAN,
                &listed
            ));
        }
    }

    #[test]
    fn windows_malformed_or_narrower_prefixes_do_not_open_a_subnet() {
        for (prefix, mask, broadcast) in [
            (24, [255, 255, 255, 192], Some(lan(127))),
            (24, [255, 0, 255, 0], Some(Ipv4Addr::new(192, 255, 7, 255))),
            (24, [255, 255, 0, 0], Some(lan(255))),
            (24, [255, 255, 255, 255], None),
            (0, [0; 4], None),
            (7, [0; 4], None),
            (31, [0; 4], None),
            (32, [0; 4], None),
            (255, [0; 4], None),
        ] {
            let mut link = ethernet(lan(66), 24);
            let IfAddr::V4(a) = &mut link.addr else {
                unreachable!()
            };
            a.netmask = mask.into();
            a.prefixlen = prefix;
            a.broadcast = broadcast;
            let mut links = [link];
            windows_masks(&mut links);
            assert!(
                inventory(&links, [None, None]).is_empty(),
                "{prefix} {mask:?}"
            );
        }
    }
    #[test]
    fn an_enumeration_failure_does_not_override_vpn_status_or_an_empty_snapshot() {
        let failed = |providers| {
            snapshot(Err(std::io::ErrorKind::Interrupted.into()), providers).unwrap_err()
        };
        let candidates = Some((vpn(1), vec![vpn(2)]));
        let nic = inventory(&[tunnel(vpn(1))], [candidates.clone(), None])
            .pop()
            .unwrap();
        assert!(failed([candidates.clone(), None]).allows(&nic, vpn(2)));
        assert!(!failed([None, None]).allows(&nic, vpn(2)));
        assert!(!failed([Some((vpn(1), vec![])), None]).allows(&nic, vpn(2)));
        assert!(!failed([candidates.clone(), Some((vpn(3), vec![vpn(2)]))]).allows(&nic, vpn(2)));
        assert!(matches!(snapshot(Ok(vec![]),[candidates,None]), Ok(list) if list.is_empty()));
    }
}
