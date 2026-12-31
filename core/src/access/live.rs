//! One published host configuration per running share. Browser-only edits
//! never invalidate a native pairing, including one waiting for approval.
use super::{Check, Policy, Vault, PASSWORD, PIN, TRUSTED};
use crate::browser::links::Links;
use std::sync::Arc;
use tokio::sync::watch;

pub(crate) struct HostAccess {
    native: watch::Sender<Arc<Policy>>,
    pub web: watch::Sender<Arc<Links>>,
}

impl HostAccess {
    fn incoming(vault: &Vault) -> Policy {
        Policy {
            login: PIN,
            vault: Vault {
                fixed: vault.fixed.clone(),
                devices: vault
                    .devices
                    .iter()
                    .filter(|d| d.inbound)
                    .cloned()
                    .collect(),
                web: Links::default(),
            },
        }
    }

    pub fn new(vault: &Vault) -> Self {
        Self {
            native: watch::channel(Arc::new(Self::incoming(vault))).0,
            web: watch::channel(Arc::new(vault.web.clone())).0,
        }
    }
    pub fn native(&self) -> Arc<Policy> {
        self.native.borrow().clone()
    }
    pub fn matches_issuer(&self, vault: &Vault) -> bool {
        vault.enabled() && self.native.borrow().vault.fixed == vault.fixed
    }
    pub async fn revoked(&self, auth: &Check, policy: &Policy) {
        let mut changes = self.native.subscribe();
        let _ = changes
            .wait_for(|now| !auth.still_allowed(policy, now))
            .await;
    }
    pub fn publish(&self, vault: &Vault) {
        let next = Self::incoming(vault);
        self.native.send_if_modified(|native| {
            if native.vault.fixed == next.vault.fixed && native.vault.devices == next.vault.devices
            {
                return false;
            }
            *native = Arc::new(next);
            true
        });
        self.web.send_if_modified(|previous| {
            if previous.as_ref() == &vault.web {
                return false;
            }
            *previous = Arc::new(vault.web.refreshed(previous));
            true
        });
    }
}

impl Check {
    // Do not grandfather a credential revoked in the middle of a handshake.
    // The original check remains authoritative if settings became less strict.
    pub(crate) fn still_allowed(&self, old: &Policy, current: &Policy) -> bool {
        let before = &old.vault;
        let now = &current.vault;
        if self.enroll && (before.fixed != now.fixed || !now.room(true)) {
            return false;
        }
        match self.method {
            PIN => self.manual || now.personal(),
            PASSWORD => before.fixed == now.fixed && now.enabled(),
            TRUSTED => {
                now.enabled()
                    && before
                        .devices
                        .iter()
                        .any(|d| d.inbound && d.id == self.id && now.devices.contains(d))
            }
            _ => false,
        }
    }
}
