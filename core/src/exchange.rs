//! Bounded, session-scoped audio and clipboard queues. Only the latest copy
//! is relevant. Reading a partial clipboard item never exposes it to the OS.
use crate::protocol::{packet, COPY, SOUND};
use anyhow::{ensure, Result};
use bytes::{Buf, BufMut, Bytes};
use std::time::{Duration, Instant};
use std::{
    collections::VecDeque,
    sync::{
        atomic::{AtomicU32, Ordering::Relaxed},
        Mutex,
    },
};
use tokio::sync::Notify;

pub const CHUNK: usize = 16 * 1024;
pub const MAX_COPY: usize = 8 * 1024 * 1024;
pub const MAX_TEXT: usize = 1024 * 1024;
pub const MAX_AUDIO: usize = 1000;
pub const TEXT: u8 = 1;
pub const PNG: u8 = 2;
pub const RICH: u8 = 3;
// Keep basic text styling and structure, never bring across document
// metadata, external resources, active links, scripts or arbitrary CSS.
fn simple_style(attrs: &str) -> String {
    let lower = attrs.to_ascii_lowercase();
    let Some((_, rest)) = lower.split_once("style") else {
        return String::new();
    };
    let Some(body) = rest.trim_start().strip_prefix('=').map(str::trim_start) else {
        return String::new();
    };
    let Some(quote @ ('\'' | '"')) = body.chars().next() else {
        return String::new();
    };
    let Some((rules, _)) = body[1..].split_once(quote) else {
        return String::new();
    };
    let mut out = String::new();
    for rule in rules.split(';') {
        let Some((name, v)) = rule.split_once(':') else {
            continue;
        };
        let name = name.trim();
        let v = v.trim();
        if !matches!(
            name,
            "font-weight"
                | "font-style"
                | "color"
                | "background-color"
                | "font-size"
                | "text-decoration"
                | "text-align"
                | "white-space"
        ) || v.is_empty()
            || v.len() > 64
        {
            continue;
        }
        let rgb = matches!(name, "color" | "background-color")
            && v.strip_prefix("rgb(")
                .and_then(|r| r.strip_suffix(')'))
                .is_some_and(|nums| {
                    nums.bytes()
                        .all(|b| b.is_ascii_digit() || matches!(b, b' ' | b','))
                });
        if !rgb
            && !v
                .bytes()
                .all(|b| b.is_ascii_alphanumeric() || matches!(b, b'-' | b'#' | b'.' | b'%' | b' '))
        {
            continue;
        }
        out.push_str(name);
        out.push(':');
        out.push_str(v);
        out.push(';');
    }
    out
}
fn sanitize_html(mut html: &str) -> Option<String> {
    let mut out = String::with_capacity(html.len());
    let mut open = Vec::<String>::new();
    let mut skip = None::<String>;
    while let Some((text, token)) = html.split_once('<') {
        if out.len() > MAX_TEXT {
            return None;
        }
        if skip.is_none() {
            out.push_str(text);
        }
        if let Some(comment) = token.strip_prefix("!--") {
            html = comment.split_once("-->")?.1;
            continue;
        }
        let (tag, rest) = token.split_once('>')?;
        html = rest;
        let closing = tag.starts_with('/');
        let raw = tag.trim_start_matches('/').trim_start();
        let len = raw
            .bytes()
            .take_while(|b| b.is_ascii_alphanumeric())
            .count();
        let name = raw[..len].to_ascii_lowercase();
        if let Some(hidden) = &skip {
            if closing && name == *hidden {
                skip = None;
            }
            continue;
        }
        if matches!(
            name.as_str(),
            "script" | "style" | "head" | "iframe" | "object" | "svg" | "template"
        ) {
            if !closing && !tag.ends_with('/') {
                skip = Some(name);
            }
            continue;
        }
        if matches!(name.as_str(), "br" | "hr") {
            if !closing {
                out.push_str(if name == "br" { "<br>" } else { "<hr>" });
            }
            continue;
        }
        if !matches!(
            name.as_str(),
            "p" | "div"
                | "span"
                | "b"
                | "strong"
                | "i"
                | "em"
                | "u"
                | "s"
                | "del"
                | "mark"
                | "sub"
                | "sup"
                | "pre"
                | "code"
                | "h1"
                | "h2"
                | "h3"
                | "h4"
                | "h5"
                | "h6"
                | "ul"
                | "ol"
                | "li"
                | "table"
                | "thead"
                | "tbody"
                | "tfoot"
                | "tr"
                | "th"
                | "td"
                | "blockquote"
        ) {
            continue;
        }
        if closing {
            if open.last() == Some(&name) {
                open.pop();
                out.push_str("</");
                out.push_str(&name);
                out.push('>');
            }
            continue;
        }
        if open.len() >= 64 {
            return None;
        }
        out.push('<');
        out.push_str(&name);
        let style = simple_style(&raw[len..]);
        if !style.is_empty() {
            out.push_str(" style=\"");
            out.push_str(&style);
            out.push('"');
        }
        out.push('>');
        open.push(name);
    }
    if skip.is_none() {
        out.push_str(html);
    }
    for tag in open.iter().rev() {
        out.push_str("</");
        out.push_str(tag);
        out.push('>');
    }
    (!out.trim().is_empty() && out.len() <= MAX_TEXT).then_some(out)
}

pub fn rich_copy(input: &[u8], modern: bool) -> Option<(u8, Bytes)> {
    if !valid_copy(RICH, input) {
        return None;
    }
    let (text, fragment) = std::str::from_utf8(input).ok()?.split_once('\0')?;
    if modern {
        if let Some(html) = sanitize_html(fragment) {
            return Some((RICH, Bytes::from(format!("{text}\0{html}"))));
        }
    }
    Some((TEXT, Bytes::copy_from_slice(text.as_bytes())))
}

#[derive(Default)]
pub struct Audio {
    packets: Mutex<VecDeque<Bytes>>,
    available: Notify,
}
impl Audio {
    pub fn clear(&self) {
        self.packets.lock().unwrap().clear();
    }
    pub fn push(&self, b: Bytes) {
        let mut queue = self.packets.lock().unwrap();
        // If a link stalls, skip old sound instead of replaying a growing delay.
        if queue.len() >= 6 {
            queue.drain(..4);
        }
        queue.push_back(b);
        self.available.notify_one();
    }
    pub fn pop(&self, prime: bool) -> Option<Bytes> {
        let mut q = self.packets.lock().unwrap();
        if prime && q.len() < 2 {
            return None;
        }
        q.pop_front()
    }
    async fn next(&self) -> Bytes {
        loop {
            if let Some(b) = self.pop(false) {
                return b;
            }
            self.available.notified().await;
        }
    }
    pub async fn stream(&self) -> Bytes {
        let b = self.next().await;
        let mut p = packet(SOUND, b.len());
        p.put(b);
        p.freeze()
    }
    pub async fn datagrams(
        &self,
        host: bool,
        q: Option<&quinn::Connection>,
        enabled: bool,
    ) -> Result<()> {
        let Some(q) = q.filter(|_| enabled) else {
            return std::future::pending().await;
        };
        if host {
            loop {
                let b = self.next().await;
                // A late or lost audio packet must never stop control traffic.
                let _ = q.send_datagram(b);
            }
        } else {
            let mut last = None;
            loop {
                let b = q.read_datagram().await?;
                if !(5..=MAX_AUDIO + 4).contains(&b.len()) {
                    continue;
                }
                let seq = u32::from_be_bytes(b[..4].try_into().unwrap());
                if last.is_some_and(|prior| (seq.wrapping_sub(prior) as i32) <= 0) {
                    continue;
                }
                last = Some(seq);
                self.push(b);
            }
        }
    }
}
pub struct CopyItem {
    pub serial: u32,
    pub kind: u8,
    pub data: Bytes,
}
fn valid_size(kind: u8, n: usize) -> bool {
    match kind {
        TEXT => (1..=MAX_TEXT).contains(&n),
        PNG => (33..=MAX_COPY).contains(&n),
        RICH => (3..=MAX_TEXT * 2 + 1).contains(&n),
        _ => false,
    }
}
pub fn valid_copy(kind: u8, d: &[u8]) -> bool {
    if !valid_size(kind, d.len()) {
        return false;
    }
    if kind == TEXT {
        return !d.contains(&0) && std::str::from_utf8(d).is_ok();
    }
    if kind == RICH {
        return d
            .iter()
            .position(|&c| c == 0)
            .is_some_and(|i| valid_copy(TEXT, &d[..i]) && valid_copy(TEXT, &d[i + 1..]));
    }
    if !d.starts_with(b"\x89PNG\r\n\x1a\n\0\0\0\rIHDR") {
        return false;
    }
    let w = u32::from_be_bytes(d[16..20].try_into().unwrap());
    let h = u32::from_be_bytes(d[20..24].try_into().unwrap());
    (1..=8192).contains(&w) && (1..=8192).contains(&h) && w * h <= 16_777_216
}
#[derive(Default)]
struct Outbox {
    current: Option<(CopyItem, usize)>,
    awaiting: Option<(u32, Instant)>,
    result: Option<(bool, Instant)>,
    preparing: Option<Instant>,
    paste: Option<Instant>,
    superseded: bool,
}
// The UI can receive Ctrl+V before the native clipboard worker has even
// seen a Windows copy. Sequence numbers remain local and contain no data.
#[derive(Default)]
struct NativeVersion {
    observed: Option<u32>,
    paste: Option<(u32, Instant)>,
}
#[derive(Default)]
pub struct Clipboard {
    native: Mutex<NativeVersion>,
    // Session totals count successful native writes, not network chunks.
    applied_here: AtomicU32,
    applied_there: AtomicU32,
    outgoing: Mutex<Outbox>,
    pub incoming: Mutex<Option<CopyItem>>,
    wake: Notify,
    // Keep copied screenshots from filling the connection's entire send window.
    sent: AtomicU32,
    acked: AtomicU32,
    received: AtomicU32,
}
impl Clipboard {
    pub fn local_write(&self) {
        self.applied_here.fetch_add(1, Relaxed);
    }
    pub fn counts(&self) -> (u32, u32) {
        (
            self.applied_there.load(Relaxed),
            self.applied_here.load(Relaxed),
        )
    }
    pub fn written(&self) -> bool {
        self.outgoing
            .lock()
            .unwrap()
            .result
            .is_some_and(|(ok, _)| ok)
    }
    pub fn defer_native(&self, stamp: u32) -> bool {
        let mut native = self.native.lock().unwrap();
        if native.observed == Some(stamp) {
            return false;
        }
        native.paste = Some((stamp, Instant::now()));
        true
    }
    pub fn observed(&self, stamp: u32, peer_start: Option<u32>) -> bool {
        let mut native = self.native.lock().unwrap();
        native.observed = Some(stamp);
        let Some((wanted, since)) = native.paste else {
            return false;
        };
        // Don't cancel a newer press when the worker finishes an older read.
        if (stamp.wrapping_sub(wanted) as i32) < 0 {
            return false;
        }
        native.paste = None;
        // An incoming copy can update several formats under one native
        // clipboard lock. Each SetClipboardData may advance the sequence.
        // Only the worker that held that lock can attest to the interval.
        let same_copy = match peer_start {
            Some(first) => {
                let delta = wanted.wrapping_sub(first);
                delta != 0 && delta <= stamp.wrapping_sub(first)
            }
            None => stamp == wanted,
        };
        same_copy && since.elapsed() < Duration::from_secs(2)
    }
    pub fn preparing(&self, busy: bool) {
        let mut out = self.outgoing.lock().unwrap();
        *out = Outbox {
            preparing: busy.then(Instant::now),
            ..Default::default()
        };
    }
    pub fn defer_paste(&self) -> bool {
        let mut out = self.outgoing.lock().unwrap();
        if out.superseded {
            return false;
        }
        if out.current.is_none()
            && out
                .awaiting
                .is_none_or(|(_, t)| t.elapsed() >= Duration::from_secs(12))
            && out
                .preparing
                .is_none_or(|t| t.elapsed() >= Duration::from_secs(8))
        {
            return false;
        }
        out.paste = Some(Instant::now());
        true
    }
    pub fn supersede(&self) {
        let mut out = self.outgoing.lock().unwrap();
        // Stop unsent chunks. For completed sends keep the actual write
        // receipt visible, but never paste that older selection again.
        if out.current.is_some() || out.preparing.is_some() {
            out.current = None;
            out.preparing = None;
            out.result = Some((false, Instant::now()));
        }
        out.paste = None;
        out.superseded = true;
    }
    pub fn cancel_paste(&self) {
        self.native.lock().unwrap().paste = None;
        self.outgoing.lock().unwrap().paste = None;
    }
    pub fn consume_paste(&self) -> bool {
        let mut out = self.outgoing.lock().unwrap();
        out.result.is_some_and(|(ok, _)| ok)
            && out
                .paste
                .take()
                .is_some_and(|t| t.elapsed() < Duration::from_secs(8))
    }
    pub fn reset_transport(&self) {
        *self.native.lock().unwrap() = NativeVersion::default();
        *self.outgoing.lock().unwrap() = Outbox::default();
        *self.incoming.lock().unwrap() = None;
        self.sent.store(0, Relaxed);
        self.acked.store(0, Relaxed);
        self.received.store(0, Relaxed);
    }
    pub fn publish(&self, kind: u8, src: &[u8]) -> bool {
        if !valid_copy(kind, src) {
            return false;
        }
        let item = CopyItem {
            serial: 0,
            kind,
            data: Bytes::copy_from_slice(src),
        };
        let mut out = self.outgoing.lock().unwrap();
        *out = Outbox {
            current: Some((item, 0)),
            paste: out.preparing.and(out.paste),
            ..Default::default()
        };
        self.wake.notify_one();
        true
    }
    fn chunk(&self) -> Option<Bytes> {
        let mut current = self.outgoing.lock().unwrap();
        let (item, offset) = current.current.as_mut()?;
        let n = item.data.len();
        let end = n.min(*offset + CHUNK);
        let mut b = packet(COPY, 9 + end - *offset);
        b.put_u8(item.kind);
        b.put_u32(n as u32);
        b.put_u32(*offset as u32);
        b.put_slice(&item.data[*offset..end]);
        if end == n {
            current.current = None;
            current.awaiting = Some((self.sent.load(Relaxed).wrapping_add(1), Instant::now()));
        } else {
            *offset = end
        }
        Some(b.freeze())
    }
    // The final fragment number identifies the copy, even when a newer
    // item supersedes it. Transport ACKs alone cannot confirm a native write.
    pub fn completed(&self, seq: u32, ok: bool) -> bool {
        let mut outbox = self.outgoing.lock().unwrap();
        if outbox.awaiting.is_some_and(|(n, _)| n == seq) {
            outbox.awaiting = None;
            outbox.result = Some((ok, Instant::now()));
            if ok {
                self.applied_there.fetch_add(1, Relaxed);
            } else {
                outbox.paste = None;
            }
            return outbox.paste.is_some();
        }
        false
    }
    pub fn status(&self) -> u32 {
        let outbox = self.outgoing.lock().unwrap();
        if outbox.current.is_some()
            || outbox
                .preparing
                .is_some_and(|t| t.elapsed() < Duration::from_secs(8))
        {
            return 1;
        }
        if let Some((seq, since)) = outbox.awaiting {
            if self.acked.load(Relaxed) != seq || since.elapsed() < Duration::from_secs(12) {
                return 1;
            }
            if since.elapsed() < Duration::from_secs(16) {
                return 3;
            }
        }
        if let Some((ok, time)) = outbox.result {
            if time.elapsed() < Duration::from_secs(3) {
                return if ok { 2 } else { 3 };
            }
        }
        0
    }
    pub fn acknowledge(&self, seq: u32) -> Result<()> {
        let previous = self.acked.load(Relaxed);
        ensure!(
            seq == previous.wrapping_add(1) && previous != self.sent.load(Relaxed),
            "剪贴板确认序号无效"
        );
        self.acked.store(seq, Relaxed);
        self.wake.notify_one();
        Ok(())
    }
    pub fn confirmed_packet(&self) -> u32 {
        self.received.fetch_add(1, Relaxed).wrapping_add(1)
    }
    pub async fn next(&self, window: u32) -> Bytes {
        loop {
            if self
                .sent
                .load(Relaxed)
                .wrapping_sub(self.acked.load(Relaxed))
                < window
            {
                if let Some(b) = self.chunk() {
                    self.sent.fetch_add(1, Relaxed);
                    return b;
                }
            }
            self.wake.notified().await;
        }
    }
}

#[derive(Default)]
pub struct Assembly {
    data: Vec<u8>,
    kind: u8,
    total: usize,
}
impl Assembly {
    pub fn accept(&mut self, mut b: Bytes, target: &Clipboard) -> Result<()> {
        ensure!((10..=CHUNK + 9).contains(&b.len()), "剪贴板包大小错误");
        let kind = b.get_u8();
        let n = b.get_u32() as usize;
        let pos = b.get_u32() as usize;
        ensure!(
            valid_size(kind, n) && pos < n && b.len() == CHUNK.min(n - pos),
            "剪贴板长度无效"
        );
        if pos == 0 {
            self.total = n;
            self.kind = kind;
            self.data.clear();
        }
        ensure!(
            self.kind == kind && self.total == n && self.data.len() == pos,
            "剪贴板顺序错误"
        );
        self.data.extend_from_slice(&b);
        if self.data.len() == n {
            ensure!(valid_copy(kind, &self.data), "剪贴板内容无效");
            let raw = std::mem::take(&mut self.data);
            let (kind, data) = if kind == RICH {
                rich_copy(&raw, true).ok_or_else(|| anyhow::anyhow!("富文本格式错误"))?
            } else {
                (kind, Bytes::from(raw))
            };
            let item = CopyItem {
                serial: target.received.load(Relaxed).wrapping_add(1),
                kind,
                data,
            };
            *target.incoming.lock().unwrap() = Some(item);
            self.total = 0;
        }
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::protocol::PREFIX;
    #[test]
    fn html_is_rebuilt_without_network_references_or_active_content() {
        let source = r#"<head><style>body{}</style></head><p id="bad"><b>你好</b><span style="font-weight:bold;color:#124; background:url(http://example.test/)" onclick="go()">abc</span><img src="https://example.test/img.png"><script>go()</script><a href="file:///secret">read</a></p>"#;
        let clean = sanitize_html(source).unwrap();
        assert!(
            clean.contains("<b>你好</b>")
                && clean.contains("font-weight:bold")
                && clean.contains("color:#124")
        );
        for s in [
            "onclick", "style>", "img", "url(", "go()", "script", "file:", "href", "//",
        ] {
            assert!(!clean.contains(s));
        }
        assert_eq!(sanitize_html(&clean).unwrap(), clean);
        assert!(sanitize_html("<p style=\"position:fixed;\">ok")
            .unwrap()
            .ends_with("</p>"));
    }
    #[test]
    fn rich_clipboard_needs_text_and_well_formed_utf8() {
        assert!(valid_copy(3, b"Hello\0<b>Hello</b>"));
        assert!(!valid_copy(3, b"\0<b></b>"));
        assert!(!valid_copy(3, b"Hello"));
        assert!(!valid_copy(3, b"hello\0"));
        assert!(!valid_copy(3, b"hi\0\xff"));
        assert!(!valid_copy(3, b"hi\0hi\0hi"));
        assert!(!valid_copy(3, &vec![42; 2 * MAX_TEXT + 2]));
    }
    #[test]
    fn clipboard_only_commits_complete_valid_objects() {
        let pipe = Clipboard::default();
        let mut a = Assembly::default();
        assert!(!pipe.publish(TEXT, b"\xff"));
        assert!(!pipe.publish(TEXT, b"x\0y"));
        assert!(!pipe.publish(PNG, &[0; 64]));
        assert!(!pipe.publish(TEXT, &vec![42; MAX_TEXT + 1]));
        let full = "远程复制 📎\n".repeat(12000);
        assert!(pipe.publish(TEXT, full.as_bytes()));
        let mut part = pipe.chunk().unwrap();
        part.advance(PREFIX);
        a.accept(part, &pipe).unwrap();
        assert!(pipe.incoming.lock().unwrap().is_none());
        assert!(pipe.publish(TEXT, b"new"));
        a.accept(pipe.chunk().unwrap().slice(PREFIX..), &pipe)
            .unwrap();
        assert_eq!(pipe.incoming.lock().unwrap().take().unwrap().data, "new");
        pipe.publish(TEXT, full.as_bytes());
        while let Some(part) = pipe.chunk() {
            a.accept(part.slice(PREFIX..), &pipe).unwrap()
        }
        assert_eq!(pipe.incoming.lock().unwrap().take().unwrap().data, full);
    }
    #[tokio::test]
    async fn clipboard_backpressure_and_superseding_copy() {
        let pipe = Clipboard::default();
        assert!(pipe.publish(TEXT, &vec![b'X'; MAX_TEXT]));
        for _ in 0..4 {
            let _ = pipe.next(4).await;
        }
        assert!(
            tokio::time::timeout(std::time::Duration::from_millis(10), pipe.next(4))
                .await
                .is_err()
        );
        assert!(pipe.acknowledge(3).is_err());
        assert!(pipe.publish(TEXT, b"latest"));
        pipe.acknowledge(1).unwrap();
        assert!(pipe.acknowledge(1).is_err());
        assert!(pipe.next(4).await.ends_with(b"latest"));
    }
    #[test]
    fn peer_copy_stops_partial_content_and_next_local_copy_can_defer_paste_again() {
        let pipe = Clipboard::default();
        let mut receiver = Assembly::default();
        assert!(pipe.publish(TEXT, &vec![b'A'; CHUNK + 1]));
        receiver
            .accept(pipe.chunk().unwrap().slice(PREFIX..), &pipe)
            .unwrap();
        assert!(pipe.defer_paste());
        pipe.supersede();
        assert!(pipe.chunk().is_none());
        assert!(!pipe.defer_paste());
        assert_eq!(pipe.status(), 3);
        assert!(pipe.publish(TEXT, b"next local selection"));
        assert!(pipe.defer_paste());
        receiver
            .accept(pipe.chunk().unwrap().slice(PREFIX..), &pipe)
            .unwrap();
        assert_eq!(
            pipe.incoming.lock().unwrap().take().unwrap().data,
            "next local selection"
        );
        assert!(pipe.completed(1, true));
        assert!(pipe.consume_paste());
        assert!(!pipe.consume_paste());
    }
    #[test]
    fn audio_queue_prioritizes_recent_packets() {
        let q = Audio::default();
        for n in 0..100u8 {
            q.push(Bytes::from(vec![n]));
        }
        assert!(q.pop(false).unwrap()[0] >= 94);
        while q.pop(true).is_some() {}
        assert_eq!(q.pop(false).unwrap()[0], 99);
    }
}
