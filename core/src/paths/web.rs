//! WebRTC alternatives exist only for a verified browser session. Never
//! contact an address supplied as a STUN server by the browser. Bound each
//! mapping request to the exact socket which will carry its ICE checks.
use super::{interfaces, stun};
use anyhow::{ensure, Result};
use std::net::{IpAddr, Ipv4Addr, SocketAddrV4, UdpSocket};

pub(crate) struct WebPort {
    pub socket: UdpSocket,
    pub mapped: Option<SocketAddrV4>,
    physical: Option<interfaces::Adapter>,
}
fn on_link(nic: &interfaces::Adapter, peer: Ipv4Addr) -> bool {
    interfaces::matches(nic, peer, interfaces::LAN, std::slice::from_ref(nic))
}
impl WebPort {
    pub(crate) fn allows_lan(&self, ip: Ipv4Addr) -> bool {
        match &self.physical {
            Some(nic) => on_link(nic, ip),
            None => ip == Ipv4Addr::LOCALHOST,
        }
    }
}
pub(crate) fn web_public(addr: SocketAddrV4) -> bool {
    addr.port() >= 1024 && stun::public(addr)
}

fn bind(ip: Ipv4Addr) -> Option<UdpSocket> {
    let mut ports = if cfg!(test) { 0..=0 } else { 49330..=49337 };
    let socket = ports.find_map(|p| UdpSocket::bind((ip, p)).ok())?;
    socket.set_nonblocking(true).ok()?;
    let buffers = socket2::SockRef::from(&socket);
    let _ = buffers.set_recv_buffer_size(1024 * 1024);
    let _ = buffers.set_send_buffer_size(512 * 1024);
    Some(socket)
}

fn alternate(card: &interfaces::Adapter, local: IpAddr, remote: IpAddr) -> bool {
    if card.kind != interfaces::LAN {
        return false;
    }
    // A routed HTTPS connection can enter the only Ethernet/Wi-Fi card.
    // Its original ICE-lite socket cannot punch a NAT. Skip that interface
    // only when the original path already connects two on-link LAN peers.
    match remote {
        IpAddr::V4(peer) if IpAddr::V4(card.ip) == local => !on_link(card, peer),
        _ => true,
    }
}

pub(crate) async fn web_ports(base_local: IpAddr, base_remote: IpAddr) -> Result<Vec<WebPort>> {
    let (local, remote) = (base_local.to_canonical(), base_remote.to_canonical());
    // Test services and local previews must not trigger an inventory or
    // disclose any external address, even to another local browser.
    if local.is_loopback() || remote.is_loopback() {
        ensure!(
            local == IpAddr::V4(Ipv4Addr::LOCALHOST) && remote == local,
            "本机预览只允许回环"
        );
        return Ok(vec![WebPort {
            socket: bind(Ipv4Addr::LOCALHOST)
                .ok_or_else(|| std::io::Error::from(std::io::ErrorKind::AddrInUse))?,
            mapped: None,
            physical: None,
        }]);
    }
    ensure!(
        !local.is_unspecified()
            && !remote.is_unspecified()
            && !local.is_multicast()
            && !remote.is_multicast(),
        "网页端点无效"
    );
    // No control-plane commands or overlay enumeration on the media thread.
    let mut ports: Vec<_> = tokio::task::spawn_blocking(move || {
        interfaces::snapshot(if_addrs::get_if_addrs(), [None, None])
            .unwrap_or_default()
            .into_iter()
            .filter(|card| alternate(card, local, remote))
            .filter_map(|card| {
                Some(WebPort {
                    socket: bind(card.ip)?,
                    mapped: None,
                    physical: Some(card),
                })
            })
            .take(2)
            .collect()
    })
    .await?;
    ensure!(!ports.is_empty(), "没有可用的独立 UDP 路径");
    if let Some(server) = stun::server().await {
        async fn lookup(port: Option<&WebPort>, server: SocketAddrV4) -> Option<SocketAddrV4> {
            stun::web_mapped(&port?.socket, server)
                .await
                .filter(|a| web_public(*a))
        }
        let (first, second) =
            tokio::join!(lookup(ports.first(), server), lookup(ports.get(1), server));
        for (port, mapped) in ports.iter_mut().zip([first, second]) {
            port.mapped = mapped;
        }
    }
    Ok(ports)
}
#[cfg(test)]
mod tests {
    use super::*;
    use std::time::Duration;
    #[test]
    fn physical_signaling_adapter_can_map_udp_for_an_off_link_peer() {
        // Synthetic /24. The loopback exception in web_ports itself still
        // prevents every real local preview from enumerating interfaces.
        let mut nic = interfaces::test_adapter(Ipv4Addr::LOCALHOST);
        let local = IpAddr::V4(nic.ip);
        let nearby = "127.0.0.2".parse().unwrap();
        let overlay = "100.66.0.9".parse().unwrap();
        assert!(!alternate(&nic, local, nearby));
        assert!(alternate(&nic, local, overlay));
        assert!(alternate(&nic, local, "192.168.30.5".parse().unwrap()));
        assert!(alternate(&nic, overlay, nearby));
        nic.kind = 2; // An overlay is never used as a physical adapter.
        assert!(!alternate(&nic, local, overlay));
        assert!(!alternate(&nic, overlay, nearby));
    }

    #[tokio::test]
    async fn web_loopback_is_local_only_and_keeps_the_udp_socket() {
        let ip = IpAddr::V4(Ipv4Addr::LOCALHOST);
        let mut list = web_ports(ip, ip).await.unwrap();
        assert_eq!(list.len(), 1);
        let port = list.remove(0);
        assert!(port.socket.local_addr().unwrap().ip().is_loopback());
        assert!(port.mapped.is_none());
        assert!(port.allows_lan(Ipv4Addr::LOCALHOST));
        assert!(!port.allows_lan(Ipv4Addr::new(10, 1, 2, 3)));
        assert!(!port.allows_lan(Ipv4Addr::new(127, 0, 0, 2)));
        assert!(web_ports(ip, "100.68.0.1".parse().unwrap()).await.is_err());
        assert!(web_ports("10.0.0.2".parse().unwrap(), ip).await.is_err());
        let peer = UdpSocket::bind((Ipv4Addr::LOCALHOST, 0)).unwrap();
        peer.set_read_timeout(Some(Duration::from_millis(500)))
            .unwrap();
        port.socket
            .send_to(b"local", peer.local_addr().unwrap())
            .unwrap();
        let mut buf = [0; 10];
        let (n, from) = peer.recv_from(&mut buf).unwrap();
        assert_eq!(&buf[..n], b"local");
        assert_eq!(from, port.socket.local_addr().unwrap());
    }
    #[test]
    fn web_matching_excludes_overlay_hosts_special_peers_and_privileged_ports() {
        for address in [
            "100.67.5.1:15000",
            "198.51.100.8:1200",
            "10.1.1.2:1200",
            "0.0.0.0:2000",
            "127.0.0.1:1234",
            "1.2.3.4:53",
            "1.2.3.4:1023",
        ] {
            assert!(!web_public(address.parse().unwrap()));
        }
        assert!(web_public("1.2.3.4:44444".parse().unwrap()));
    }
}
