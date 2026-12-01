//! RFCOMM is a bootstrap lifetime, not a media-session lifetime. This ledger
//! never infers native teardown from TCP/DNS failure or SI INITIALIZED alone.
use crate::receiver_control::ReceiverPhase;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Stage {
    Dormant,
    Starting,
    AwaitingMedia,
    Streaming,
    Draining,
    Blocked,
    AwaitPeer,
    AwaitRfcomm,
}

const RFCOMM_MAX_ATTEMPTS: u32 = 8;
const RFCOMM_BASE_BACKOFF_MS: u64 = 1000;
const RFCOMM_MAX_BACKOFF_MS: u64 = 30000;

pub struct Recovery {
    generation: Option<u32>,
    template: Option<Vec<u8>>,
    stage: Stage,
    due: u64,
    probing: bool,
    rfcomm_peer: Option<String>,
    rfcomm_attempts: u32,
}
impl Default for Recovery {
    fn default() -> Self {
        Self {
            generation: None,
            template: None,
            stage: Stage::Dormant,
            due: 0,
            probing: false,
            rfcomm_peer: None,
            rfcomm_attempts: 0,
        }
    }
}
impl Recovery {
    pub fn reset(&mut self, generation: Option<u32>) {
        *self = Self {
            generation,
            ..Self::default()
        };
    }
    pub fn offer(&mut self, generation: u32, reply: Vec<u8>) -> bool {
        if self.generation != Some(generation) {
            return false;
        }
        self.template = Some(reply);
        if !matches!(self.stage, Stage::Dormant | Stage::AwaitPeer) {
            return false;
        }
        self.stage = Stage::Starting;
        self.probing = false;
        true
    }
    pub fn started(&mut self, generation: u32, success: bool, now: u64) {
        if self.generation != Some(generation) || self.stage != Stage::Starting {
            return;
        }
        self.stage = if success {
            Stage::AwaitingMedia
        } else {
            Stage::AwaitPeer
        };
        self.due = now.saturating_add(2000);
        self.probing = false;
    }
    pub fn observe(&mut self, generation: u32, phase: ReceiverPhase, now: u64) -> bool {
        if self.generation != Some(generation) {
            return false;
        }
        let next = match phase {
            ReceiverPhase::Streaming => Stage::Streaming,
            ReceiverPhase::Draining => Stage::Draining,
            ReceiverPhase::Blocked => Stage::Blocked,
            ReceiverPhase::Ended | ReceiverPhase::Restarted => Stage::AwaitPeer,
            _ => return false,
        };
        self.stage = next;
        self.probing = false;
        self.due = now.saturating_add(1000);
        true // Cancel any old discovery/connect task on this native transition.
    }
    #[cfg_attr(not(target_os = "nto"), allow(dead_code))]
    pub fn probe_due(&mut self, now: u64, available: bool) -> Option<u32> {
        if !available
            || self.stage != Stage::AwaitPeer
            || self.probing
            || self.template.is_none()
            || now < self.due
        {
            return None;
        }
        self.probing = true;
        self.generation
    }
    #[cfg_attr(not(target_os = "nto"), allow(dead_code))]
    pub fn reachable(&mut self, generation: u32, available: bool) -> Option<Vec<u8>> {
        if self.generation != Some(generation)
            || self.stage != Stage::AwaitPeer
            || !self.probing
            || !available
        {
            return None;
        }
        self.stage = Stage::Starting;
        self.probing = false;
        self.template.clone()
    }
    #[cfg_attr(not(target_os = "nto"), allow(dead_code))]
    pub fn probe_cancelled(&mut self) {
        if self.stage == Stage::AwaitPeer {
            self.probing = false;
        }
    }
    /// Cold-boot with an already-connected BT peer before any RFCOMM handshake;
    /// monitor uap0 reachability in a bounded window until BT/RFCOMM establishes.
    pub fn seed_existing_peer(&mut self, peer: String, now: u64) {
        if peer.is_empty() || matches!(self.stage, Stage::Streaming | Stage::Starting | Stage::AwaitingMedia) {
            return;
        }
        self.rfcomm_peer = Some(peer);
        self.rfcomm_attempts = 0;
        self.stage = Stage::AwaitRfcomm;
        self.due = now.saturating_add(RFCOMM_BASE_BACKOFF_MS);
        self.probing = false;
    }
    /// RFCOMM bootstrap link dropped; schedule bounded uap0 reachability
    /// monitoring until BT/RFCOMM re-establishes unless media is still active.
    pub fn rfcomm_lost(&mut self, generation: u32, peer: String, now: u64) -> bool {
        if self.generation != Some(generation) || peer.is_empty() {
            return false;
        }
        if matches!(self.stage, Stage::Streaming | Stage::Draining) {
            return false; // Active IP media owns the session until native teardown.
        }
        self.generation = None;
        self.template = None;
        self.rfcomm_peer = Some(peer);
        self.rfcomm_attempts = 0;
        self.stage = Stage::AwaitRfcomm;
        self.due = now.saturating_add(RFCOMM_BASE_BACKOFF_MS);
        self.probing = false;
        true
    }
    /// Returns true while monitoring uap0 peer reachability in a bounded window
    /// for a known peer awaiting BT/RFCOMM re-establishment.
    #[cfg_attr(not(target_os = "nto"), allow(dead_code))]
    pub fn awaiting_rfcomm(&self) -> bool {
        self.stage == Stage::AwaitRfcomm
    }
    /// Called when an IP/mDNS probe confirms the peer is reachable on uap0 while
    /// awaiting BT/RFCOMM re-establishment; slows probes to the maximum interval
    /// without resetting the bounded attempt ceiling.
    #[cfg_attr(not(target_os = "nto"), allow(dead_code))]
    pub fn rfcomm_peer_reachable(&mut self, now: u64) {
        if self.stage == Stage::AwaitRfcomm {
            self.probing = false;
            self.due = now.saturating_add(RFCOMM_MAX_BACKOFF_MS);
        }
    }
    /// Returns the peer identifier when the next bounded uap0 reachability probe
    /// is due while awaiting BT/RFCOMM re-establishment.
    pub fn rfcomm_reconnect_due(&mut self, now: u64) -> Option<String> {
        if self.stage != Stage::AwaitRfcomm || now < self.due {
            return None;
        }
        if self.rfcomm_attempts >= RFCOMM_MAX_ATTEMPTS {
            self.stage = Stage::Dormant;
            self.probing = false;
            return None;
        }
        let peer = self.rfcomm_peer.clone()?;
        let shift = self.rfcomm_attempts.min(5);
        let delay = (RFCOMM_BASE_BACKOFF_MS << shift).min(RFCOMM_MAX_BACKOFF_MS);
        self.rfcomm_attempts += 1;
        self.due = now.saturating_add(delay);
        Some(peer)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn unchanged_bt_waits_for_native_end_then_same_peer_probe() {
        let mut r = Recovery::default();
        r.reset(Some(7));
        assert!(r.offer(7, vec![1]));
        assert!(!r.offer(7, vec![1]));
        r.started(7, true, 0);
        r.observe(7, ReceiverPhase::Streaming, 1);
        assert!(!r.offer(7, vec![2]));
        assert_eq!(r.probe_due(99999, true), None);
        r.observe(7, ReceiverPhase::Draining, 100000);
        assert_eq!(r.probe_due(200000, true), None);
        r.observe(7, ReceiverPhase::Ended, 200001);
        assert_eq!(r.probe_due(201000, true), None);
        assert_eq!(r.probe_due(201001, false), None);
        assert_eq!(r.probe_due(201001, true), Some(7));
        assert_eq!(r.probe_due(999999, true), None);
        assert_eq!(r.reachable(6, true), None);
        assert_eq!(r.reachable(7, true), Some(vec![2]));
        r.started(7, true, 201100);
        r.observe(7, ReceiverPhase::Streaming, 201200);
        assert!(!r.offer(7, vec![3])); // Repeated phone availability cannot re-activate.
        r.reset(Some(8));
        assert!(!r.observe(7, ReceiverPhase::Ended, 400000));
        assert_eq!(r.probe_due(500000, true), None);
    }
    #[test]
    fn native_si_child_restart_rechecks_peer_without_repeating_bluetooth_auth() {
        let mut r = Recovery::default();
        r.reset(Some(7));
        assert!(r.offer(7, vec![1]));
        r.started(7, true, 0);
        r.observe(7, ReceiverPhase::Streaming, 1);
        assert!(r.observe(7, ReceiverPhase::Restarted, 2));
        assert_eq!(r.probe_due(1001, true), None);
        assert_eq!(r.probe_due(1002, false), None);
        assert_eq!(r.probe_due(1002, true), Some(7));
        assert_eq!(r.reachable(7, true), Some(vec![1]));
        assert!(!r.offer(7, vec![2]));
    }
    #[test]
    fn wired_preemption_and_failed_start_never_skip_cleanup_signal() {
        let mut r = Recovery::default();
        r.reset(Some(1));
        assert!(r.offer(1, vec![1]));
        r.started(1, false, 0);
        r.observe(1, ReceiverPhase::Draining, 1);
        assert_eq!(r.probe_due(999999, true), None);
        r.observe(1, ReceiverPhase::Blocked, 2);
        assert!(!r.offer(1, vec![2]));
        assert_eq!(r.probe_due(999999, true), None);
        r.observe(1, ReceiverPhase::Ended, 1000);
        assert_eq!(r.probe_due(2000, true), Some(1));
    }
    #[test]
    fn cold_boot_existing_bt_peer_and_rfcomm_gap_backoff() {
        let mut r = Recovery::default();
        r.seed_existing_peer("bt:aa:bb:cc:dd:ee:ff".to_string(), 100);
        assert_eq!(r.rfcomm_reconnect_due(1099), None);
        assert_eq!(
            r.rfcomm_reconnect_due(1100),
            Some("bt:aa:bb:cc:dd:ee:ff".to_string())
        );
        // Backoff advances by 1000ms after attempt 0.
        assert_eq!(r.rfcomm_reconnect_due(2099), None);
        assert_eq!(
            r.rfcomm_reconnect_due(2100),
            Some("bt:aa:bb:cc:dd:ee:ff".to_string())
        );
        // New RFCOMM generation clears AwaitRfcomm cleanly.
        r.reset(Some(9));
        assert_eq!(r.rfcomm_reconnect_due(999999), None);
        assert!(r.offer(9, vec![42]));
        r.started(9, true, 3000);
        r.observe(9, ReceiverPhase::Streaming, 3100);
        // While streaming IP media, RFCOMM drop does not disrupt the session.
        assert!(!r.rfcomm_lost(9, "bt:aa:bb:cc:dd:ee:ff".to_string(), 3200));
        // After media ends, RFCOMM loss schedules bounded recovery.
        r.observe(9, ReceiverPhase::Ended, 4000);
        assert!(r.rfcomm_lost(9, "bt:aa:bb:cc:dd:ee:ff".to_string(), 4100));
        assert!(r.awaiting_rfcomm());
        assert_eq!(
            r.rfcomm_reconnect_due(5100),
            Some("bt:aa:bb:cc:dd:ee:ff".to_string())
        );
        // Reaching the peer on uap0 slows probes to RFCOMM_MAX_BACKOFF_MS without
        // resetting the bounded attempt counter.
        r.rfcomm_peer_reachable(5200);
        assert!(r.awaiting_rfcomm());
        assert_eq!(r.rfcomm_reconnect_due(5200 + RFCOMM_MAX_BACKOFF_MS - 1), None);
        assert_eq!(
            r.rfcomm_reconnect_due(5200 + RFCOMM_MAX_BACKOFF_MS),
            Some("bt:aa:bb:cc:dd:ee:ff".to_string())
        );
        // Repeated uap0 reachability confirmations must still exhaust
        // RFCOMM_MAX_ATTEMPTS and transition cleanly to Dormant.
        let mut now = 5200 + RFCOMM_MAX_BACKOFF_MS;
        for _ in 2..RFCOMM_MAX_ATTEMPTS {
            now += 100;
            r.rfcomm_peer_reachable(now);
            assert!(r.awaiting_rfcomm());
            assert_eq!(r.rfcomm_reconnect_due(now + RFCOMM_MAX_BACKOFF_MS - 1), None);
            now += RFCOMM_MAX_BACKOFF_MS;
            assert_eq!(
                r.rfcomm_reconnect_due(now),
                Some("bt:aa:bb:cc:dd:ee:ff".to_string())
            );
        }
        now += 100;
        r.rfcomm_peer_reachable(now);
        assert!(r.awaiting_rfcomm());
        now += RFCOMM_MAX_BACKOFF_MS;
        assert_eq!(r.rfcomm_reconnect_due(now), None);
        assert!(!r.awaiting_rfcomm());
        assert_eq!(r.rfcomm_reconnect_due(now + RFCOMM_MAX_BACKOFF_MS), None);
    }
}
