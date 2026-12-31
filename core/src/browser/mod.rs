//! Optional HTTPS signaling and a direct WebRTC session for authorized links.
pub mod links;

pub(crate) mod detail;
pub(crate) mod http;
mod request;
pub(crate) mod rtc;
