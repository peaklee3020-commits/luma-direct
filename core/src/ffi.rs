//! ABI is private to the desktop application. See native/shared/luma.h.
//! A handle belongs to the UI. All workers finish before its final ld_free.
//! Strings in calls are borrowed only for the duration of the call.
#[cfg(test)]
mod display_tests;

use crate::{
    access::{Policy, Vault, MAX_BLOB},
    auth,
    exchange::{CopyItem, MAX_AUDIO, MAX_COPY},
    protocol::*,
    session::{displays::DisplayList, Session, Stats},
};
use std::{
    ffi::{c_char, CStr},
    ptr,
    sync::{atomic::Ordering::Relaxed, Arc},
    thread,
    time::Duration,
};

pub struct Handle {
    state: Arc<Session>,
    worker: Option<thread::JoinHandle<()>>,
    stopping: std::sync::atomic::AtomicBool,
}
#[repr(C)]
pub struct NativeEvent {
    kind: u32,
    config: Config,
    text: [u8; 320],
}
#[repr(C)]
pub struct NativeMedia {
    data: *const u8,
    len: usize,
    width: u32,
    height: u32,
    codec: u32,
    key: u32,
    input: Input,
    input_revision: u32,
    private_data: *mut (Frame, Arc<Session>),
    upload: crate::desktop::Upload,
}
fn string_copy(dest: &mut [u8], text: &str) -> usize {
    let mut n = text.len().min(dest.len() - 1);
    while !text.is_char_boundary(n) {
        n -= 1
    }
    dest[..n].copy_from_slice(&text.as_bytes()[..n]);
    dest[n] = 0;
    n
}
#[no_mangle]
pub unsafe extern "C" fn ld_addresses(buffer: *mut c_char, capacity: usize) -> usize {
    if buffer.is_null() || capacity == 0 {
        return 0;
    }
    let mut entries: Vec<_> = if_addrs::get_if_addrs()
        .unwrap_or_default()
        .into_iter()
        .filter(|i| !i.is_loopback() && !i.is_link_local() && !i.ip().is_unspecified())
        .map(|i| {
            let ip = i.ip();
            let vpn = i.is_p2p()
                || i.name.to_lowercase().contains("tailscale")
                || i.name.to_lowercase().contains("netbird")
                || i.name.starts_with("utun");
            (
                ip.is_ipv6(),
                vpn || !crate::lan::local_link(&i),
                format!("{}\t{}", ip, i.name.replace(['\n', '\r', '\t'], " ")),
            )
        })
        .collect();
    entries.sort();
    entries.dedup();
    let lines = entries
        .into_iter()
        .map(|i| i.2)
        .collect::<Vec<_>>()
        .join("\n");
    string_copy(
        std::slice::from_raw_parts_mut(buffer.cast(), capacity),
        &lines,
    )
}
#[no_mangle]
pub extern "C" fn ld_pin() -> u32 {
    auth::pin()
}

// Keep the last check at the transport boundary. Textual variants such
// as expanded IPv6 or IPv4-mapped addresses must not loop into our own
// listener. Explicit alternative ports support other local endpoints.
fn targets_local_share(peer: &str, on_interface: impl FnOnce(std::net::IpAddr) -> bool) -> bool {
    crate::net::parse(peer).is_ok_and(|target| {
        target.port() == crate::net::PORT
            && (target.ip().is_loopback() || on_interface(target.ip()))
    })
}

#[cfg(test)]
#[test]
fn local_listener_is_not_a_valid_destination_even_under_other_spellings() {
    let here = |ip| {
        ip == std::net::IpAddr::from([100, 64, 0, 10])
            || ip == "fd00::3".parse::<std::net::IpAddr>().unwrap()
    };
    for address in [
        "100.64.0.10:49327",
        "[::ffff:6440:a]:49327",
        "fd00:0:0:0:0:0:0:3",
        "[::1]:49327",
        "127.2.3.1",
        "::ffff:127.0.0.1",
    ] {
        assert!(targets_local_share(address, here));
    }
    for address in ["100.64.0.11", "[fd00::4]:49327", "127.0.0.1:52100"] {
        assert!(!targets_local_share(address, here));
    }
}

#[no_mangle]
pub unsafe extern "C" fn ld_start(
    host: u32,
    peer: *const c_char,
    port: u32,
    pin: *const c_char,
    config: Config,
) -> *mut Handle {
    ld_connect(host, peer, port, pin, config, ptr::null(), 0)
}
#[no_mangle]
pub unsafe extern "C" fn ld_connect(
    host: u32,
    peer: *const c_char,
    port: u32,
    pin: *const c_char,
    config: Config,
    vault: *const Vault,
    mode: u32,
) -> *mut Handle {
    ld_connect_bound(host, peer, port, pin, config, vault, mode, ptr::null())
}
#[no_mangle]
pub unsafe extern "C" fn ld_connect_bound(
    host: u32,
    peer: *const c_char,
    port: u32,
    pin: *const c_char,
    config: Config,
    vault: *const Vault,
    mode: u32,
    local: *const c_char,
) -> *mut Handle {
    connect_native(host, peer, port, pin, config, vault, mode, local, false)
}
#[no_mangle]
pub unsafe extern "C" fn ld_connect_preferred(
    host: u32,
    peer: *const c_char,
    port: u32,
    pin: *const c_char,
    config: Config,
    vault: *const Vault,
    mode: u32,
    local: *const c_char,
) -> *mut Handle {
    connect_native(host, peer, port, pin, config, vault, mode, local, true)
}
#[allow(clippy::too_many_arguments)]
unsafe fn connect_native(
    host: u32,
    peer: *const c_char,
    port: u32,
    pin: *const c_char,
    config: Config,
    vault: *const Vault,
    mode: u32,
    local: *const c_char,
    preferred: bool,
) -> *mut Handle {
    let bind_ip = if local.is_null() {
        None
    } else {
        let Some(ip) = CStr::from_ptr(local)
            .to_str()
            .ok()
            .and_then(|v| v.parse::<std::net::IpAddr>().ok())
        else {
            return ptr::null_mut();
        };
        if host == 0
            || ip.is_multicast()
            || ip.is_unspecified()
            || !if_addrs::get_if_addrs().is_ok_and(|v| v.iter().any(|i| i.ip() == ip))
        {
            return ptr::null_mut();
        }
        Some(ip)
    };
    if mode > 5
        || peer.is_null()
        || pin.is_null()
        || port > u16::MAX.into()
        || (host != 0 && port == 0)
        || config.validate().is_err()
    {
        return ptr::null_mut();
    }
    let peer = CStr::from_ptr(peer).to_string_lossy().into_owned();
    if host == 0
        && targets_local_share(&peer, |ip| {
            if_addrs::get_if_addrs().is_ok_and(|v| v.iter().any(|i| i.ip().to_canonical() == ip))
        })
    {
        return ptr::null_mut();
    }
    let Ok(secret) = CStr::from_ptr(pin).to_str() else {
        return ptr::null_mut();
    };
    let policy = Policy {
        vault: vault.as_ref().cloned().unwrap_or_default(),
        login: mode as u8,
    };
    if !policy.valid(host != 0, secret) || peer.len() > 256 {
        return ptr::null_mut();
    }
    let pin = secret.to_owned();
    let (mut state, channels) = Session::new(host != 0, config);
    let settings = Arc::get_mut(&mut state).unwrap();
    settings.install_policy(policy);
    settings.bind_ip = bind_ip;
    if preferred {
        settings.use_desktop_routes();
    }
    let s = state.clone();
    let worker = thread::Builder::new()
        .name("luma-io".into())
        .spawn(move || {
            let result = tokio::runtime::Builder::new_current_thread()
                .enable_all()
                .build()
                .map_err(anyhow::Error::from)
                .and_then(|rt| {
                    rt.block_on(async {
                        let result = s.run(peer, port as u16, pin, channels).await;
                        // Keep the driver alive long enough to send QUIC CONNECTION_CLOSE.
                        // Otherwise the peer may keep remote keys pressed until idle timeout.
                        s.active.store(false, Relaxed);
                        s.done.store(true, Relaxed);
                        tokio::time::sleep(Duration::from_millis(35)).await;
                        result
                    })
                });
            s.done.store(true, Relaxed);
            let message = result
                .err()
                .map(|e| e.to_string())
                .unwrap_or_else(|| "已断开".to_owned());
            s.report(END, message, s.config);
        });
    match worker {
        Ok(w) => Box::into_raw(Box::new(Handle {
            state,
            worker: Some(w),
            stopping: false.into(),
        })),
        Err(_) => ptr::null_mut(),
    }
}
#[no_mangle]
pub unsafe extern "C" fn ld_refresh_access(handle: *const Handle, vault: *const Vault) -> u32 {
    let (Some(h), Some(vault)) = (handle.as_ref(), vault.as_ref()) else {
        return 0;
    };
    if h.stopping.load(Relaxed) {
        return 0;
    }
    u32::from(h.state.refresh_access(vault))
}
#[no_mangle]
pub unsafe extern "C" fn ld_prepare_rebind(handle: *const Handle) -> u32 {
    let Some(h) = handle.as_ref() else {
        return 0;
    };
    if h.stopping.load(Relaxed) || !h.state.prepare_rebind() {
        return 0;
    }
    h.stopping.store(true, Relaxed);
    1
}
#[cfg(test)]
#[test]
fn refresh_requires_a_running_host_and_accepts_an_initially_empty_vault() {
    let handle = |host| Handle {
        state: Session::new(host, Config::default()).0,
        worker: None,
        stopping: false.into(),
    };
    let host = handle(true);
    let viewer = handle(false);
    let mut vault = Vault::default();
    vault.web = crate::browser::links::Links::loopback_reader().0;
    unsafe {
        assert_eq!(ld_prepare_rebind(ptr::null()), 0);
        assert_eq!(ld_prepare_rebind(&viewer), 0);
        assert_eq!(ld_prepare_rebind(&host), 0);
        assert_eq!(ld_refresh_access(ptr::null(), &vault), 0);
        assert_eq!(ld_refresh_access(&host, ptr::null()), 0);
        assert_eq!(ld_refresh_access(&viewer, &vault), 0);
        assert_eq!(ld_refresh_access(&host, &vault), 1);
        assert_eq!(ld_refresh_access(&host, &vault), 1);
        ld_stop(&host);
        assert_eq!(ld_refresh_access(&host, &vault), 0);
        let finished = handle(true);
        finished.state.done.store(true, Relaxed);
        assert_eq!(ld_refresh_access(&finished, &vault), 0);
        assert_eq!(ld_prepare_rebind(&finished), 0);
    }
}
#[no_mangle]
pub extern "C" fn ld_approve(h: &Handle) {
    h.state.approved.notify_one()
}
#[no_mangle]
pub extern "C" fn ld_poll(h: &Handle, event: &mut NativeEvent) -> i32 {
    let Ok(e) = h.state.events.lock().unwrap().try_recv() else {
        return 0;
    };
    event.kind = e.kind;
    event.config = e.config;
    string_copy(&mut event.text, &e.text);
    1
}
#[no_mangle]
pub extern "C" fn ld_receive(h: &Handle, m: &mut NativeMedia, wait_ms: u32) -> i32 {
    receive(h, m, wait_ms, None)
}
#[no_mangle]
pub extern "C" fn ld_receive_video(
    h: &Handle,
    m: &mut NativeMedia,
    wait_ms: u32,
    smooth: u32,
) -> i32 {
    receive(h, m, wait_ms, Some(smooth != 0))
}
fn receive(h: &Handle, m: &mut NativeMedia, wait_ms: u32, smooth: Option<bool>) -> i32 {
    let state = &h.state;
    if state.done.load(Relaxed) {
        return -1;
    }
    let limit = Duration::from_millis(wait_ms.min(1000) as u64);
    let Some(media) = state.receive_media(limit, smooth) else {
        return 0;
    };
    let mut output = NativeMedia {
        data: ptr::null(),
        len: 0,
        width: 0,
        height: 0,
        codec: 0,
        key: 0,
        input: Input::default(),
        input_revision: 0,
        upload: Default::default(),
        private_data: ptr::null_mut(),
    };
    match media {
        Media::Input(i) if i.kind == RESET || state.accepts_display_input(0) => output.input = i,
        Media::DisplayInput(rev, i) if state.accepts_display_input(rev) => {
            // Native delivery may be preempted after dequeue, including a complete
            // switch back to the same screen. Keep the original epoch with the action.
            output.input = i;
            output.input_revision = rev;
        }
        Media::Input(_) | Media::DisplayInput(..) => return 0,
        Media::DisplayKey(revision, _) if !state.enter_display(revision) => {
            state.video_consumed();
            return 0;
        }
        Media::Video(ref f) if state.awaiting_display() => {
            if matches!(f.codec, 1 | 2 | crate::desktop::RGB) {
                state.video_consumed();
            }
            return 0;
        }
        Media::Video(f) | Media::DisplayKey(_, f) => {
            output.data = f.data.as_ptr();
            output.len = f.data.len();
            output.width = f.width;
            output.height = f.height;
            output.codec = f.codec;
            output.key = u32::from(f.key);
            output.upload = f.upload;
            output.private_data = Box::into_raw(Box::new((f, h.state.clone())));
        }
    }
    *m = output;
    1
}
#[no_mangle]
pub unsafe extern "C" fn ld_release(m: &mut NativeMedia) {
    if !m.private_data.is_null() {
        let (frame, state) = *Box::from_raw(m.private_data);
        if matches!(frame.codec, 1 | 2 | crate::desktop::RGB) {
            state.video_consumed();
        }
        if frame.codec == crate::desktop::RGB {
            state.still.rgb.recycle(frame.data, frame.upload);
        }
        m.private_data = ptr::null_mut()
    }
}
#[no_mangle]
pub extern "C" fn ld_input(h: &Handle, input: Input) {
    h.state.input(input)
}
#[no_mangle]
pub extern "C" fn ld_input_at_copy(h: &Handle, input: Input, stamp: u32) {
    h.state.input_at(input, Some(stamp));
}
#[no_mangle]
pub extern "C" fn ld_copy_observed(h: &Handle, stamp: u32, offered: u32) {
    h.state.observe_clipboard(stamp, offered != 0);
}
#[no_mangle]
pub extern "C" fn ld_copy_mirrored(h: &Handle, previous: u32, stamp: u32) {
    h.state.observe_mirrored_clipboard(previous, stamp);
}
#[no_mangle]
pub extern "C" fn ld_wants_frame(h: &Handle) -> u32 {
    h.state.wants()
}
#[cfg(test)]
#[test]
fn rejected_video_input_breaks_the_native_reference_chain() {
    let oversized = vec![0; MAX_VIDEO + 1];
    for (ptr, len) in [
        (oversized.as_ptr(), oversized.len()),
        (ptr::null(), 1),
        (oversized.as_ptr(), 0),
    ] {
        let (state, _channels) = Session::new(true, Config::default());
        let host = Handle {
            state,
            worker: None,
            stopping: false.into(),
        };
        host.state.active.store(true, Relaxed);
        let frame = [0, 0, 1, 5];
        let send =
            |key| unsafe { ld_video(&host, frame.as_ptr(), frame.len(), 1920, 1080, 1, key) };
        assert_eq!(send(1), 1);
        assert_eq!(unsafe { ld_video(&host, ptr, len, 1920, 1080, 1, 1) }, 0);
        assert_eq!(host.state.stats().dropped, 1);
        assert_eq!(send(0), 0);
        assert_eq!(host.state.stats().dropped, 2);
        assert_eq!(send(1), 1);
    }
}
#[no_mangle]
pub unsafe extern "C" fn ld_video(
    h: &Handle,
    data: *const u8,
    len: usize,
    w: u32,
    height: u32,
    codec: u32,
    key: u32,
) -> i32 {
    // A native encoder may already have pictures in flight that refer to
    // this one. Route a rejected input through the same key-frame gate as
    // an encoder drop, without reading an invalid buffer.
    let frame = if data.is_null() || len > MAX_VIDEO {
        &[][..]
    } else {
        std::slice::from_raw_parts(data, len)
    };
    i32::from(h.state.video(frame, w, height, codec, key != 0))
}
#[no_mangle]
pub extern "C" fn ld_request_key(h: &Handle) {
    h.state.request_key()
}
#[no_mangle]
pub extern "C" fn ld_presentation(h: &Handle, kind: u32, us: u32) {
    h.state.presentation(kind, us)
}
#[no_mangle]
pub extern "C" fn ld_web_stats(h: &Handle) -> crate::browser::http::WebStats {
    h.state.web_activity.snapshot()
}
#[no_mangle]
pub extern "C" fn ld_supports_displays(h: Option<&Handle>) -> i32 {
    i32::from(h.is_some_and(|h| h.state.supports_displays()))
}
#[no_mangle]
pub extern "C" fn ld_display_revision(h: Option<&Handle>) -> u32 {
    h.map_or(0, |h| h.state.display_revision())
}
#[no_mangle]
pub unsafe extern "C" fn ld_publish_displays(h: Option<&Handle>, raw: *const DisplayList) -> i32 {
    let Some(h) = h else {
        return 0;
    };
    if raw.is_null() {
        return 0;
    }
    // Ignore uninitialized trailing slots and the output-only pending field.
    let mut list = DisplayList {
        count: (*raw).count,
        active: (*raw).active,
        ..Default::default()
    };
    if list.count as usize > list.displays.len() {
        return 0;
    }
    ptr::copy_nonoverlapping(
        ptr::addr_of!((*raw).displays).cast(),
        list.displays.as_mut_ptr(),
        list.count as usize,
    );
    i32::from(h.state.publish_displays(list))
}
#[no_mangle]
pub extern "C" fn ld_displays(h: Option<&Handle>) -> DisplayList {
    h.map_or_else(DisplayList::default, |h| h.state.displays())
}
#[no_mangle]
pub extern "C" fn ld_take_display(h: Option<&Handle>) -> u32 {
    h.map_or(0, |h| h.state.take_display())
}
#[no_mangle]
pub extern "C" fn ld_select_display(h: Option<&Handle>, id: u32) -> i32 {
    i32::from(h.is_some_and(|h| h.state.select_display(id)))
}
#[no_mangle]
pub extern "C" fn ld_stats(h: &Handle) -> Stats {
    h.state.stats()
}
#[no_mangle]
pub extern "C" fn ld_stop(h: &Handle) {
    h.stopping.store(true, Relaxed);
    h.state.active.store(false, Relaxed);
    h.state.cancel.notify_one()
}
#[no_mangle]
pub unsafe extern "C" fn ld_free(handle: *mut Handle) {
    if handle.is_null() {
        return;
    }
    let mut h = Box::from_raw(handle);
    ld_stop(&h);
    if let Some(worker) = h.worker.take() {
        let _ = worker.join();
    }
}

#[no_mangle]
pub unsafe extern "C" fn ld_still(h: &Handle, src: *const u8, stride: usize, w: u32, height: u32) {
    if !h.state.sharp()
        || src.is_null()
        || crate::still::raw_len(w, height).is_none()
        || stride < w as usize * 4
        || stride > 65536
    {
        return;
    }
    h.state.still.submit(
        w,
        height,
        stride,
        std::slice::from_raw_parts(src, stride * height as usize),
    );
}

#[no_mangle]
pub unsafe extern "C" fn ld_vault_open(bytes: *const u8, len: usize) -> *mut Vault {
    if len > MAX_BLOB || (len > 0 && bytes.is_null()) {
        return ptr::null_mut();
    }
    let input = if len == 0 {
        &[]
    } else {
        std::slice::from_raw_parts(bytes, len)
    };
    Vault::decode(input)
        .map(|v| Box::into_raw(Box::new(v)))
        .unwrap_or(ptr::null_mut())
}
#[no_mangle]
pub extern "C" fn ld_vault_clone(v: &Vault) -> *mut Vault {
    Box::into_raw(Box::new(v.clone()))
}
#[no_mangle]
pub unsafe extern "C" fn ld_vault_free(v: *mut Vault) {
    if !v.is_null() {
        drop(Box::from_raw(v))
    }
}
#[no_mangle]
pub extern "C" fn ld_vault_flags(v: &Vault) -> u32 {
    if !v.enabled() {
        0
    } else if v.personal() {
        5
    } else if v.confirm() {
        3
    } else {
        1
    }
}
#[no_mangle]
pub unsafe extern "C" fn ld_vault_encode(v: &Vault, bytes: *mut u8, len: usize) -> usize {
    let b = v.encode();
    if bytes.is_null() || len < b.len() {
        return 0;
    }
    ptr::copy_nonoverlapping(b.as_ptr(), bytes, b.len());
    b.len()
}
#[no_mangle]
pub unsafe extern "C" fn ld_vault_configure(
    v: &mut Vault,
    flags: u32,
    password: *const c_char,
) -> i32 {
    if password.is_null() || !matches!(flags, 0 | 1 | 3 | 5) {
        return 0;
    }
    let Ok(pass) = CStr::from_ptr(password).to_str() else {
        return 0;
    };
    if flags == 5 {
        return i32::from(v.configure_personal(pass).is_ok());
    }
    i32::from(v.configure(flags & 1 != 0, flags & 2 != 0, pass).is_ok())
}
#[no_mangle]
pub unsafe extern "C" fn ld_vault_label(v: &Vault, index: u32, dst: *mut u8, n: usize) -> usize {
    if dst.is_null() || n == 0 {
        return 0;
    }
    let Some(d) = v.devices.get(index as usize) else {
        return 0;
    };
    string_copy(std::slice::from_raw_parts_mut(dst, n), &d.label())
}
#[no_mangle]
pub extern "C" fn ld_vault_system(v: &Vault, index: u32) -> u32 {
    v.trusted_system(index as usize)
}
#[no_mangle]
pub unsafe extern "C" fn ld_vault_peer(v: &Vault, index: u32, dst: *mut u8, n: usize) -> usize {
    if dst.is_null() || n == 0 {
        return 0;
    }
    let Some(peer) = v.trusted_endpoint(index as usize) else {
        return 0;
    };
    string_copy(std::slice::from_raw_parts_mut(dst, n), &peer)
}
#[no_mangle]
pub extern "C" fn ld_vault_remove(v: &mut Vault, index: u32) -> i32 {
    if index as usize >= v.devices.len() {
        return 0;
    }
    v.devices.remove(index as usize);
    1
}
#[no_mangle]
pub extern "C" fn ld_vault_enroll(h: &Handle, v: &mut Vault) -> i32 {
    i32::from(h.state.enroll(v))
}
#[cfg(test)]
#[test]
fn refresh_cannot_reenroll_an_old_host_grant_after_a_password_rotation() {
    let mut initial = Vault::default();
    initial.configure_personal("old test secret").unwrap();
    let mut rotated = initial.clone();
    rotated.configure_personal("new test secret").unwrap();
    let host = Handle {
        state: Session::new(true, Config::default()).0,
        worker: None,
        stopping: false.into(),
    };
    let pending = || {
        assert!(host.state.refresh_access(&initial));
        let peer = std::net::SocketAddr::from(([127, 0, 0, 1], 55123));
        *host.state.enrolled.lock().unwrap() = Some(crate::access::Device::new(peer, 2).unwrap());
    };
    pending();
    assert!(host.state.refresh_access(&rotated));
    assert_eq!(ld_vault_enroll(&host, &mut rotated), 0);
    assert!(rotated.devices.is_empty());
    // The save target can also have changed before the new settings have
    // been delivered to the network thread.
    pending();
    assert_eq!(ld_vault_enroll(&host, &mut rotated), 0);
    assert!(rotated.devices.is_empty());
    pending();
    let mut web_only = initial.clone();
    web_only.web = crate::browser::links::Links::loopback_reader().0;
    assert!(host.state.refresh_access(&web_only));
    assert_eq!(ld_vault_enroll(&host, &mut web_only), 1);
    assert_eq!(web_only.devices.len(), 1);
    assert_eq!(ld_vault_enroll(&host, &mut web_only), 0);
}
#[no_mangle]
pub extern "C" fn ld_grant(h: &Handle) {
    h.state.grant.store(true, Relaxed);
    h.state.approved.notify_one()
}
#[no_mangle]
pub unsafe extern "C" fn ld_audio_send(h: &Handle, seq: u32, data: *const u8, len: usize) -> i32 {
    if !h.state.host || !h.state.feature(AUDIO) || !(1..=MAX_AUDIO).contains(&len) || data.is_null()
    {
        return 0;
    }
    let mut block = Vec::with_capacity(len + 4);
    block.extend_from_slice(&seq.to_be_bytes());
    block.extend_from_slice(std::slice::from_raw_parts(data, len));
    h.state.audio.push(block.into());
    1
}
#[no_mangle]
pub unsafe extern "C" fn ld_audio_read(
    h: &Handle,
    prime: u32,
    seq: &mut u32,
    out: *mut u8,
    len: usize,
) -> usize {
    if h.state.host || !h.state.feature(AUDIO) || len < MAX_AUDIO || out.is_null() {
        return 0;
    }
    let Some(b) = h.state.audio.pop(prime != 0) else {
        return 0;
    };
    *seq = u32::from_be_bytes(b[..4].try_into().unwrap());
    ptr::copy_nonoverlapping(b[4..].as_ptr(), out, b.len() - 4);
    b.len() - 4
}
#[no_mangle]
pub unsafe extern "C" fn ld_copy_send(h: &Handle, kind: u32, data: *const u8, len: usize) -> i32 {
    if !h.state.feature(CLIP)
        || kind > crate::exchange::RICH as u32
        || data.is_null()
        || len > MAX_COPY
    {
        return 0;
    }
    let src = std::slice::from_raw_parts(data, len);
    if kind == crate::exchange::RICH as u32 {
        let Some((k, content)) = crate::exchange::rich_copy(src, h.state.stats().modern != 0)
        else {
            return 0;
        };
        return i32::from(h.state.clipboard.publish(k, &content));
    }
    i32::from(h.state.clipboard.publish(kind as u8, src))
}
#[repr(C)]
pub struct NativeCopy {
    kind: u32,
    serial: u32,
    data: *const u8,
    len: usize,
    private_data: *mut CopyItem,
}
#[no_mangle]
pub extern "C" fn ld_copy_read(h: &Handle, dst: &mut NativeCopy) -> i32 {
    if !h.state.feature(CLIP) {
        return 0;
    }
    let Some(item) = h.state.clipboard.incoming.lock().unwrap().take() else {
        return 0;
    };
    return_copy(item, dst)
}
fn return_copy(item: CopyItem, dst: &mut NativeCopy) -> i32 {
    *dst = NativeCopy {
        kind: item.kind as u32,
        serial: item.serial,
        data: item.data.as_ptr(),
        len: item.data.len(),
        private_data: Box::into_raw(Box::new(item)),
    };
    1
}
#[no_mangle]
pub unsafe extern "C" fn ld_copy_free(c: &mut NativeCopy) {
    if !c.private_data.is_null() {
        drop(Box::from_raw(c.private_data));
        c.private_data = ptr::null_mut();
        c.data = ptr::null();
        c.len = 0;
    }
}

#[no_mangle]
pub extern "C" fn ld_copy_result(h: &Handle, serial: u32, ok: u32) {
    h.state.copy_finished(serial, ok != 0);
}
#[repr(C)]
pub struct CopyCounts {
    sent: u32,
    received: u32,
}
#[no_mangle]
pub extern "C" fn ld_copy_counts(h: &Handle) -> CopyCounts {
    let (sent, received) = h.state.clipboard.counts();
    CopyCounts { sent, received }
}
#[no_mangle]
pub extern "C" fn ld_copy_status(h: &Handle) -> u32 {
    h.state.clipboard.status()
}
#[no_mangle]
pub extern "C" fn ld_copy_preparing(h: &Handle, busy: u32) {
    h.state.clipboard.preparing(busy != 0);
}
#[no_mangle]
pub extern "C" fn ld_copy_epoch(h: &Handle) -> u32 {
    if !h.state.feature(CLIP) {
        0
    } else {
        h.state.stats().rejoins.wrapping_add(1)
    }
}
#[no_mangle]
pub extern "C" fn ld_file_enabled(h: &Handle) -> i32 {
    i32::from(h.state.feature(FILES))
}
#[no_mangle]
pub unsafe extern "C" fn ld_file_root(h: &Handle, data: *const u8, len: usize) -> i32 {
    if data.is_null() || !(1..=32767).contains(&len) || !h.state.feature(FILES) {
        return 0;
    }
    let Ok(name) = std::str::from_utf8(std::slice::from_raw_parts(data, len)) else {
        return 0;
    };
    i32::from(!name.contains('\0') && h.state.files.root(name.into()))
}
#[no_mangle]
pub unsafe extern "C" fn ld_file_roots(
    h: &Handle,
    inbox: *const u8,
    inbox_len: usize,
    downloads: *const u8,
    downloads_len: usize,
) -> i32 {
    if !h.state.feature(FILES) {
        return 0;
    }
    unsafe fn folder(data: *const u8, len: usize) -> Option<std::path::PathBuf> {
        if data.is_null() || !(1..=32767).contains(&len) {
            return None;
        }
        let name = std::str::from_utf8(std::slice::from_raw_parts(data, len)).ok()?;
        (!name.contains('\0')).then(|| name.into())
    }
    i32::from(
        h.state
            .files
            .roots(folder(inbox, inbox_len), folder(downloads, downloads_len)),
    )
}
#[no_mangle]
pub unsafe extern "C" fn ld_file_offer(h: &Handle, data: *const u8, len: usize) -> i32 {
    if data.is_null() || !(2..=crate::exchange::MAX_TEXT).contains(&len) || !h.state.feature(FILES)
    {
        return 0;
    }
    i32::from(
        h.state
            .files
            .offer_paths(std::slice::from_raw_parts(data, len)),
    )
}
#[no_mangle]
pub unsafe extern "C" fn ld_file_copy(h: &Handle, data: *const u8, len: usize, cut: u32) -> i32 {
    if data.is_null()
        || !(2..=crate::exchange::MAX_TEXT).contains(&len)
        || cut > 1
        || !h.state.feature(FILES)
    {
        return 0;
    }
    // A file selection must not inherit a pending Ctrl+V from older text.
    h.state.clipboard.supersede();
    i32::from(
        h.state
            .files
            .native_paths(std::slice::from_raw_parts(data, len), cut != 0),
    )
}
#[no_mangle]
pub extern "C" fn ld_file_moved(h: &Handle, serial: u32) -> i32 {
    i32::from(h.state.feature(FILES) && h.state.files.moved(serial))
}
#[no_mangle]
pub extern "C" fn ld_file_changed(h: &Handle) {
    h.state.files.changed();
}
#[no_mangle]
pub extern "C" fn ld_file_read(h: &Handle, dst: &mut NativeCopy) -> i32 {
    if !h.state.feature(FILES) {
        return 0;
    }
    let Some(item) = h.state.files.delivery() else {
        return 0;
    };
    return_copy(item, dst)
}
#[no_mangle]
pub extern "C" fn ld_file_result(h: &Handle, serial: u32, ok: u32) {
    h.state.file_finished(serial, ok != 0);
}
#[no_mangle]
pub extern "C" fn ld_file_cache_observe(h: &Handle, stamp: u64) {
    if h.state.feature(FILES) {
        h.state.files.observe_cache(stamp);
    }
}
#[no_mangle]
pub unsafe extern "C" fn ld_file_cache_resume(inbox: *const u8, len: usize) {
    if !inbox.is_null() && (1..=32767).contains(&len) {
        if let Ok(path) = std::str::from_utf8(std::slice::from_raw_parts(inbox, len)) {
            if !path.contains('\0') {
                crate::files::cache_resume(path.into());
            }
        }
    }
}
#[no_mangle]
pub extern "C" fn ld_file_cache_watching() -> i32 {
    i32::from(crate::files::cache_watching())
}
#[no_mangle]
pub extern "C" fn ld_file_cache_idle(stamp: u64) {
    crate::files::cache_idle(stamp);
}
#[no_mangle]
pub extern "C" fn ld_file_result_at(h: &Handle, serial: u32, ok: u32, stamp: u64) {
    h.state.file_finished_at(serial, ok != 0, stamp);
}
#[no_mangle]
pub extern "C" fn ld_file_info(h: &Handle) -> crate::files::FileInfo {
    h.state.files.info()
}
#[no_mangle]
pub extern "C" fn ld_file_accept(h: &Handle) -> i32 {
    i32::from(h.state.feature(FILES) && h.state.files.accept())
}
#[no_mangle]
pub extern "C" fn ld_file_cancel(h: &Handle) -> i32 {
    i32::from(h.state.feature(FILES) && h.state.files.cancel())
}
#[no_mangle]
pub extern "C" fn ld_file_paste(h: &Handle) -> i32 {
    i32::from(h.state.feature(FILES) && h.state.files.send())
}

#[no_mangle]
pub unsafe extern "C" fn ld_rgb(
    h: &Handle,
    src: *const u8,
    stride: usize,
    w: u32,
    height: u32,
) -> i32 {
    ld_rgb_ordered(h, src, stride, w, height, None, std::ptr::null_mut())
}
#[no_mangle]
pub unsafe extern "C" fn ld_rgb_first(
    h: &Handle,
    src: *const u8,
    stride: usize,
    w: u32,
    height: u32,
) -> i32 {
    if src.is_null()
        || crate::still::raw_len(w, height).is_none()
        || stride < w as usize * 4
        || stride > 65536
    {
        return 0;
    }
    h.state.rgb_first(
        w,
        height,
        stride,
        std::slice::from_raw_parts(src, stride * height as usize),
    ) as i32
}
/// Optional synchronous gate used by an asynchronous hardware encoder.
/// It may only check its own prior completions, must return promptly and
/// must not call into the RGB encoder. Nothing is retained past this call.
#[no_mangle]
pub unsafe extern "C" fn ld_rgb_ordered(
    h: &Handle,
    src: *const u8,
    stride: usize,
    w: u32,
    height: u32,
    ready: Option<unsafe extern "C" fn(*mut std::ffi::c_void) -> i32>,
    context: *mut std::ffi::c_void,
) -> i32 {
    if src.is_null()
        || crate::still::raw_len(w, height).is_none()
        || stride < w as usize * 4
        || stride > 65536
    {
        return 0;
    }
    h.state.rgb(
        w,
        height,
        stride,
        std::slice::from_raw_parts(src, stride * height as usize),
        || ready.is_none_or(|gate| unsafe { gate(context) != 0 }),
    ) as i32
}
