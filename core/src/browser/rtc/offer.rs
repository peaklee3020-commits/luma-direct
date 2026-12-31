//! Only a single bundled receiving desktop, optional system audio and SCTP.
//! Strip all untrusted candidates. The optional direct connection may
//! separately rebuild a bounded set of public endpoints for ICE checks.
use super::*;
use str0m::{change::SdpOffer, media::Direction};

pub(super) struct Offer {
    pub sdp: SdpOffer,
    pub video: Mid,
    pub audio: Option<Mid>,
}

pub(super) fn parse(raw: &str, audio: bool) -> Result<Offer> {
    ensure!(
        !raw.is_empty() && raw.len() <= 64 * 1024 && raw.is_ascii(),
        "浏览器协商信息过大或无效"
    );
    let n = if audio { 3 } else { 2 };
    let mut clean = String::with_capacity(raw.len());
    let mut bundle = None;
    let mut sections = 0;
    let mut fingerprint = None;
    let mut ufrag = None;
    let mut pwd = None;
    let mut needs_mux = false;
    let mut setup = false;
    let mut sctp = false;
    for (i, line) in raw.lines().enumerate() {
        ensure!(
            i < 768
                && (2..=2048).contains(&line.len())
                && line.as_bytes()[1] == b'='
                && !line.bytes().any(|b| b.is_ascii_control())
                && (i != 0 || line == "v=0"),
            "浏览器协商格式错误"
        );
        if line.starts_with("a=candidate:") || line == "a=end-of-candidates" {
            continue;
        }
        ensure!(
            line != "a=ice-lite"
                && !line.starts_with("a=remote-candidates:")
                && !line.starts_with("a=crypto:"),
            "浏览器连接方式不受支持"
        );
        if let Some(m) = line.strip_prefix("m=") {
            ensure!(!needs_mux, "浏览器必须复用 RTCP 端口");
            sections += 1;
            let mut fields = m.split_ascii_whitespace();
            let (name, port, proto) = (fields.next(), fields.next(), fields.next());
            ensure!(
                sections <= n
                    && port.is_some_and(|p| p.parse::<u16>().is_ok())
                    && match name {
                        Some("video" | "audio") => proto == Some("UDP/TLS/RTP/SAVPF"),
                        Some("application") =>
                            proto == Some("UDP/DTLS/SCTP")
                                && fields.next() == Some("webrtc-datachannel"),
                        _ => false,
                    },
                "浏览器需要加密 UDP 媒体与数据通道"
            );
            needs_mux = name != Some("application");
        } else if line == "a=rtcp-mux" {
            needs_mux = false;
        } else if let Some(value) = line.strip_prefix("a=ice-ufrag:") {
            ensure!(
                (4..=256).contains(&value.len())
                    && !value.contains(' ')
                    && ufrag.replace(value).is_none_or(|old| old == value),
                "浏览器 ICE 用户参数无效或不一致"
            );
        } else if let Some(value) = line.strip_prefix("a=ice-pwd:") {
            ensure!(
                (22..=256).contains(&value.len())
                    && !value.contains(' ')
                    && pwd.replace(value).is_none_or(|old| old == value),
                "浏览器 ICE 密钥参数无效或不一致"
            );
        } else if let Some(group) = line.strip_prefix("a=group:BUNDLE ") {
            ensure!(bundle.replace(group).is_none(), "浏览器连接组重复");
        } else if let Some(mid) = line.strip_prefix("a=mid:") {
            ensure!(
                (1..=16).contains(&mid.len()) && mid.bytes().all(|c| c.is_ascii_alphanumeric()),
                "浏览器媒体编号无效"
            );
        } else if let Some(fp) = line.strip_prefix("a=fingerprint:") {
            let hash = fp
                .strip_prefix("sha-256 ")
                .context("需要 SHA-256 DTLS 指纹")?;
            ensure!(
                hash.len() == 95
                    && hash
                        .split(':')
                        .all(|s| s.len() == 2 && s.bytes().all(|c| c.is_ascii_hexdigit()))
                    && fingerprint.replace(hash).is_none_or(|old| old == hash),
                "浏览器 DTLS 指纹无效或不一致"
            );
        } else if line.starts_with("a=setup:") {
            ensure!(line == "a=setup:actpass", "浏览器 DTLS 握手角色错误");
            setup = true;
        } else if let Some(port) = line.strip_prefix("a=sctp-port:") {
            ensure!(
                !sctp && port.parse::<u16>().is_ok_and(|p| p != 0),
                "浏览器数据通道端口无效"
            );
            sctp = true;
        }
        clean.push_str(line);
        clean.push_str("\r\n");
    }
    ensure!(
        setup
            && fingerprint.is_some()
            && ufrag.is_some()
            && pwd.is_some()
            && !needs_mux
            && sctp
            && sections == n,
        "浏览器协商缺少安全参数或媒体通道"
    );
    let mut ids: Vec<_> = bundle
        .context("缺少浏览器连接组")?
        .split_ascii_whitespace()
        .collect();
    ensure!(ids.len() == n, "浏览器连接组无效");
    let sdp = SdpOffer::from_sdp_string(&clean).map_err(|_| anyhow!("浏览器 SDP 无效"))?;
    ensure!(
        sdp.media_lines.len() == n
            && sdp.session.ice_candidates().next().is_none()
            && sdp
                .media_lines
                .iter()
                .all(|line| line.ice_candidates().next().is_none()),
        "浏览器媒体列表无效"
    );
    let (mut video, mut sound, mut data) = (None, None, false);
    for line in &sdp.media_lines {
        ensure!(
            !line.disabled && line.check_consistent().is_none(),
            "浏览器媒体轨道无效"
        );
        let mid = line.mid();
        let pos = ids
            .iter()
            .position(|s| *s == &*mid)
            .context("浏览器媒体编号重复或未分组")?;
        ids.swap_remove(pos);
        if line.typ.is_channel() {
            ensure!(!data, "浏览器数据通道重复");
            data = true;
        } else {
            ensure!(
                line.direction() == Direction::RecvOnly,
                "浏览器仅支持接收桌面和系统声音"
            );
            match line.typ.to_string().as_str() {
                "video" if video.is_none() => video = Some(mid),
                "audio" if audio && sound.is_none() => sound = Some(mid),
                _ => bail!("浏览器媒体重复或未启用声音"),
            }
        }
    }
    ensure!(data && sound.is_some() == audio, "浏览器媒体通道不匹配");
    Ok(Offer {
        sdp,
        video: video.context("缺少接收桌面的视频轨道")?,
        audio: sound,
    })
}
