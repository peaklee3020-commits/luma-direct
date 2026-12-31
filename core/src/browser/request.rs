//! Minimal single-request HTTPS signaling protocol. Authority must be the
//! actual destination address, including port. Never accept URL credentials.
use crate::protocol::{Config, ADAPTIVE, AUDIO, MAP, SHARP, VIEW_ONLY};
#[cfg(test)]
use crate::protocol::{CLIP, FILES};
use anyhow::{anyhow, ensure, Result};
use std::net::SocketAddr;

#[derive(Debug, Copy, Clone, PartialEq, Eq)]
pub(super) enum Route {
    Page,
    Style,
    Script,
    Pixels,
    Info,
    Offer,
}
pub(super) struct Request<'a> {
    pub route: Route,
    pub len: usize,
    pub token: Option<&'a str>,
}
#[derive(Debug)]
pub(super) enum BadRequest {
    Malformed,
    // Only carry a body length after verifying the framing and size limit.
    Origin(usize),
    ContentType(usize),
}

fn json_type(value: &str) -> bool {
    // JSON signaling is UTF-8. Allow an explicit charset, but no other
    // parameters, duplicated charsets, or lookalike media types.
    let Some((media, parameter)) = value.split_once(';') else {
        return value.eq_ignore_ascii_case("application/json");
    };
    let Some((name, charset)) = parameter.split_once('=') else {
        return false;
    };
    let whitespace = [' ', '\t'];
    let charset = charset.trim_matches(whitespace);
    media
        .trim_end_matches(whitespace)
        .eq_ignore_ascii_case("application/json")
        && name
            .trim_matches(whitespace)
            .eq_ignore_ascii_case("charset")
        && (charset.eq_ignore_ascii_case("utf-8") || charset.eq_ignore_ascii_case("\"utf-8\""))
}

pub(super) fn parse(data: &[u8], local: SocketAddr) -> Result<Request<'_>, BadRequest> {
    use BadRequest::Malformed;
    let mut fields = [httparse::EMPTY_HEADER; 48];
    let mut req = httparse::Request::new(&mut fields);
    if !req.parse(data).map_err(|_| Malformed)?.is_complete() || req.version != Some(1) {
        return Err(Malformed);
    }
    let field = |name: &str| -> Result<Option<&str>, BadRequest> {
        let mut it = req
            .headers
            .iter()
            .filter(|h| h.name.eq_ignore_ascii_case(name));
        let value = it
            .next()
            .map(|h| std::str::from_utf8(h.value))
            .transpose()
            .map_err(|_| Malformed)?;
        if it.next().is_some() {
            return Err(Malformed);
        }
        Ok(value)
    };
    let authority = local.to_string();
    let length = field("Content-Length")?.unwrap_or("0");
    if field("Host")? != Some(&authority)
        || field("Transfer-Encoding")?.is_some()
        || field("Expect")?.is_some()
        || !length.bytes().all(|b| b.is_ascii_digit())
    {
        return Err(Malformed);
    }
    let len = length.parse::<usize>().map_err(|_| Malformed)?;
    let route = match (req.method, req.path) {
        (Some("GET"), Some("/")) => Route::Page,
        (Some("GET"), Some("/app.css")) => Route::Style,
        (Some("GET"), Some("/app.js")) => Route::Script,
        (Some("GET"), Some("/pixels.js")) => Route::Pixels,
        (Some("POST"), Some("/v1/info")) => Route::Info,
        (Some("POST"), Some("/v1/offer")) => Route::Offer,
        _ => return Err(Malformed),
    };
    let token = if matches!(route, Route::Info | Route::Offer) {
        if !(1..=96 * 1024).contains(&len) {
            return Err(Malformed);
        }
        if field("Origin")? != Some(&format!("https://{authority}"))
            || field("Sec-Fetch-Site")?.is_some_and(|v| v != "same-origin")
        {
            return Err(BadRequest::Origin(len));
        }
        if !field("Content-Type")?.is_some_and(json_type) {
            return Err(BadRequest::ContentType(len));
        }
        field("Authorization")?.and_then(|v| v.strip_prefix("Bearer "))
    } else {
        if len != 0 {
            return Err(Malformed);
        }
        None
    };
    Ok(Request { route, len, token })
}
pub(crate) struct Offer {
    pub sdp: String,
    pub platform: u32,
    fps: u32,
    edge: u32,
    audio: bool,
    detail: bool,
    pub displays: bool,
    // Optional second peer for the same authorized session. Its SDP is
    // separately validated by the full ICE implementation.
    pub paths: bool,
    pub direct: Option<String>,
}
impl Offer {
    pub fn decode(input: &[u8]) -> Result<Self> {
        let v: serde_json::Value = serde_json::from_slice(input)?;
        let number = |k: &str| {
            v[k].as_u64()
                .and_then(|n| u32::try_from(n).ok())
                .ok_or_else(|| anyhow!("invalid offer"))
        };
        let sdp = v["sdp"].as_str().ok_or_else(|| anyhow!("missing SDP"))?;
        let (platform, fps, edge) = (number("platform")?, number("fps")?, number("edge")?);
        ensure!(
            sdp.len() < 64 * 1024
                && (sdp.starts_with("v=0\r\n") || sdp.starts_with("v=0\n"))
                && sdp.contains("\nm=video ")
                && !sdp.contains('\0')
                && matches!(platform, 1 | 2)
                && matches!(fps, 30 | 60)
                && matches!(edge, 1280 | 1920 | 2560 | 3840),
            "unsupported offer"
        );
        Ok(Self {
            sdp: sdp.to_string(),
            paths: v["paths"].as_u64() == Some(1),
            direct: v["direct"]
                .as_str()
                .filter(|s| !s.is_empty() && s.len() <= 24 * 1024 && s.is_ascii())
                .map(str::to_owned),
            platform,
            fps,
            edge,
            audio: v["audio"].as_bool().unwrap_or(false),
            detail: v["detail"].as_bool().unwrap_or(false),
            displays: v["displays"].as_bool().unwrap_or(false),
        })
    }
    pub fn config(&self, host: Config, restricted: bool) -> Result<Config> {
        let flags = host.flags & (MAP | ADAPTIVE | VIEW_ONLY)
            | if self.audio { host.flags & AUDIO } else { 0 }
            | if self.detail { host.flags & SHARP } else { 0 }
            | if restricted { VIEW_ONLY } else { 0 };
        let mbps = match self.edge {
            1280 => 12,
            1920 => 40,
            2560 => 64,
            _ => 100,
        };
        Config {
            platform: self.platform,
            max_edge: self.edge.min(host.max_edge),
            codec: 1,
            fps: self.fps.min(host.fps),
            mbps: mbps.min(host.mbps),
            flags,
        }
        .validate()
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    fn origin() -> SocketAddr {
        "127.0.0.1:49329".parse().unwrap()
    }
    fn post(path: &str, host: &str, from: &str, extra: &str) -> String {
        format!("POST {path} HTTP/1.1\r\nHost: {host}\r\nOrigin: {from}\r\nContent-Type: application/json\r\nContent-Length: 2\r\nAuthorization: Bearer {}\r\n{extra}\r\n{{}}","f".repeat(64))
    }
    #[test]
    fn display_offer_is_opt_in_and_uses_the_existing_1440p_tier() {
        let host = Config {
            platform: 1,
            max_edge: 3840,
            codec: 0,
            fps: 120,
            mbps: 150,
            flags: MAP,
        };
        let web = Offer::decode(br#"{"sdp":"v=0\r\nm=video 9 UDP/TLS/RTP/SAVPF 102\r\n","edge":2560,"fps":60,"platform":2,"displays":true}"#).unwrap();
        assert!(web.displays);
        let c = web.config(host, true).unwrap();
        assert_eq!((c.max_edge, c.mbps, c.flags), (2560, 64, MAP | VIEW_ONLY));
        let old = Offer::decode(br#"{"sdp":"v=0\r\nm=video 9 UDP/TLS/RTP/SAVPF 102\r\n","edge":1920,"fps":60,"platform":2}"#).unwrap();
        assert!(!old.displays);
    }
    #[test]
    fn browser_is_same_origin_and_uses_only_the_token_header() {
        let host = "127.0.0.1:49329";
        let url = "https://127.0.0.1:49329";
        let raw = post("/v1/offer", host, url, "");
        let req = parse(raw.as_bytes(), origin()).unwrap();
        assert_eq!(req.route, Route::Offer);
        assert_eq!(req.token.unwrap().len(), 64);
        assert_eq!(req.len, 2);
        for invalid in [
            post("/v1/offer", host, "https://other.invalid", ""),
            post("/v1/offer", host, url, "Content-Length: 5\r\n"),
            post("/v1/info", "localhost:49329", url, ""),
            post("/v1/info", host, url, "Transfer-Encoding: chunked\r\n"),
            post("/v1/info?token=f", host, url, ""),
            post("/", host, url, ""),
            format!("GET /#token HTTP/1.1\r\nHost: {host}\r\n\r\n"),
        ] {
            assert!(parse(invalid.as_bytes(), origin()).is_err());
        }
    }
    #[test]
    fn mobile_json_posts_require_a_matching_origin_even_with_fetch_metadata() {
        let host = "127.0.0.1:49329";
        let url = "https://127.0.0.1:49329";
        let metadata = "Sec-Fetch-Site: same-origin\r\nSec-Fetch-Mode: same-origin\r\n\
                        Referer: https://127.0.0.1:49329/\r\nAccept: */*\r\n";
        for path in ["/v1/info", "/v1/offer"] {
            for extra in ["", metadata] {
                let raw = post(path, host, url, extra);
                for mime in [
                    "application/json",
                    "application/json;charset=UTF-8",
                    "Application/JSON; Charset = \"utf-8\"",
                ] {
                    let mobile = raw.replace("application/json", mime);
                    let req = parse(mobile.as_bytes(), origin()).unwrap();
                    assert_eq!(req.len, 2);
                    assert_eq!(req.token.unwrap().len(), 64);
                }
                for bad in [
                    raw.replace("Origin: https://127.0.0.1:49329\r\n", ""),
                    post(path, host, "null", extra),
                    post(path, host, "http://127.0.0.1:49329", extra),
                    post(path, host, "https://127.0.0.1:49328", extra),
                    post(path, host, "https://127.0.0.1:49329/", extra),
                ] {
                    assert!(parse(bad.as_bytes(), origin()).is_err());
                }
            }
        }
    }
    #[test]
    fn ambiguous_or_unsupported_mobile_headers_are_rejected() {
        let host = "127.0.0.1:49329";
        let url = "https://127.0.0.1:49329";
        let raw = post("/v1/info", host, url, "");
        for mime in [
            "text/plain",
            "application/jsonp",
            "application/json; charset=utf-16",
            "application/json; charset=\"UTF-8",
            "application/json; charset=utf-8; charset=utf-8",
            "application/json; other=1",
        ] {
            let bad = raw.replace("application/json", mime);
            assert!(parse(bad.as_bytes(), origin()).is_err());
        }
        for extra in [
            "sEc-FeTcH-SiTe: cross-site\r\n",
            "Sec-Fetch-Site: same-site\r\n",
            "Sec-Fetch-Site: same-origin\r\nSec-Fetch-Site: same-origin\r\n",
            "origin: https://127.0.0.1:49329\r\n",
            "authorization: Bearer other\r\n",
            "Content-Type: application/json\r\n",
            "Expect: 100-continue\r\n",
        ] {
            let bad = post("/v1/info", host, url, extra);
            assert!(parse(bad.as_bytes(), origin()).is_err());
        }
        for len in ["0", "+2", "98305", "2,2"] {
            let bad = raw.replace("Length: 2", &format!("Length: {len}"));
            assert!(parse(bad.as_bytes(), origin()).is_err());
        }
        for missing in [
            "Host: 127.0.0.1:49329\r\n",
            "Content-Length: 2\r\n",
            "Content-Type: application/json\r\n",
        ] {
            assert!(parse(raw.replace(missing, "").as_bytes(), origin()).is_err());
        }
        let overflow = post("/v1/info", host, url, &"X-Other: 1\r\n".repeat(48));
        assert!(parse(overflow.as_bytes(), origin()).is_err());
    }
    #[test]
    fn serving_the_page_does_not_require_a_remote_login() {
        let msg = "GET / HTTP/1.1\r\nHost: 127.0.0.1:49329\r\n\r\n";
        let req = parse(msg.as_bytes(), origin()).unwrap();
        assert_eq!(req.route, Route::Page);
        assert_eq!(req.len, 0);
        assert!(req.token.is_none());
        let msg = "GET /app.js HTTP/1.1\r\nHost: [fd00::1]:49329\r\n\r\n";
        assert_eq!(
            parse(msg.as_bytes(), "[fd00::1]:49329".parse().unwrap())
                .unwrap()
                .route,
            Route::Script
        );
    }
    #[test]
    fn offer_can_only_restrict_the_local_policy() {
        let host = Config {
            platform: 1,
            max_edge: 3840,
            codec: 0,
            fps: 120,
            mbps: 150,
            flags: MAP | CLIP | FILES | AUDIO | VIEW_ONLY,
        };
        let desktop=Offer::decode(br#"{"sdp":"v=0\r\nm=video 9 UDP/TLS/RTP/SAVPF 102\r\n","edge":1920,"fps":60,"platform":2,"audio":true}"#).unwrap();
        let cfg = desktop.config(host, false).unwrap();
        assert_eq!(
            cfg.flags & (VIEW_ONLY | CLIP | FILES | AUDIO),
            VIEW_ONLY | AUDIO
        );
        assert_eq!(
            (cfg.fps, cfg.mbps, cfg.max_edge, cfg.codec),
            (60, 40, 1920, 1)
        );
        let mut sharp = host;
        sharp.flags |= SHARP;
        assert_eq!(desktop.config(sharp, false).unwrap().flags & SHARP, 0);
        let mut desktop = desktop;
        desktop.detail = true;
        assert_eq!(desktop.config(sharp, true).unwrap().flags & SHARP, SHARP);
        assert_eq!(desktop.config(host, false).unwrap().flags & SHARP, 0);
        let mut open = host;
        open.flags = MAP;
        assert_eq!(
            desktop.config(open, true).unwrap().flags & (AUDIO | VIEW_ONLY),
            VIEW_ONLY
        );
        assert_eq!(
            desktop.config(open, false).unwrap().flags & (AUDIO | VIEW_ONLY),
            0
        );
        assert!(Offer::decode(br#"{"sdp":"not a description","platform":2}"#).is_err());
        assert!(Offer::decode(br#"{"sdp":"v=0\r\n","edge":8192,"fps":60}"#).is_err());
    }
}
