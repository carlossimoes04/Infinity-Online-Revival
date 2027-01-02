//! Debounced Pad State Tracker & Semantic `ToyEvent` stream.
//!
//! Responsibilities:
//! - Tracks stacked tags on each pad (Hex: up to 3 Hex discs / Play Set;
//!   Player 1 & Player 2: 1 Figure + up to 2 Round Power Discs).
//! - Debounces brief NFC contact bounces (e.g., tilting a figure while sliding
//!   a Round Power Disc underneath) within a configurable window (default 200 ms).
//! - Emits clean, deduplicated `ToyEvent`s and provides instant pad snapshots
//!   for game-bridge coalescing and UI visualization.

use std::collections::HashMap;
use std::time::{Duration, Instant};

use crate::protocol::Pad;
use crate::transport::BaseFamily;

/// Default debounce window (200 ms — right in the middle of the 150–250 ms spec).
pub const DEFAULT_DEBOUNCE: Duration = Duration::from_millis(200);

/// Maximum simultaneous tags expected per pad.
pub const MAX_TAGS_PER_PAD: usize = 3;

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ToyTag {
    pub pad: Pad,
    pub tag_index: u8,
    pub uid: [u8; 7],
    pub model_id: u32,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum ToyEvent {
    BaseConnected {
        family: BaseFamily,
        description: String,
    },
    BaseDisconnected,
    TagPlaced {
        pad: Pad,
        tag_index: u8,
        uid: [u8; 7],
        model_id: u32,
    },
    TagRemoved {
        pad: Pad,
        tag_index: u8,
        uid: [u8; 7],
        model_id: u32,
    },
}

/// Snapshot of all confirmed toys currently sitting on the base.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct BaseSnapshot {
    pub hex: Vec<ToyTag>,
    pub player1: Vec<ToyTag>,
    pub player2: Vec<ToyTag>,
}

impl BaseSnapshot {
    pub fn total_count(&self) -> usize {
        self.hex.len() + self.player1.len() + self.player2.len()
    }
}

#[derive(Debug, Clone)]
struct PendingPlace {
    tag: ToyTag,
    since: Instant,
}

#[derive(Debug, Clone)]
struct PendingRemove {
    tag: ToyTag,
    since: Instant,
}

/// Stateful, debounced tracker for all 3 physical pads.
///
/// Keyed by `(Pad, uid)` for logical identity (because base firmware can assign a
/// different `tag_index` if a figure briefly bounces off the pad and lands back).
pub struct PadStateTracker {
    debounce: Duration,
    /// Confirmed tags currently reported as active, keyed by `(Pad, uid)`.
    confirmed: HashMap<(Pad, [u8; 7]), ToyTag>,
    /// Lookup from firmware `tag_index` -> `(Pad, uid)` for fast removal handling.
    index_map: HashMap<u8, (Pad, [u8; 7])>,
    /// Newly placed tags waiting for the debounce window to settle.
    pending_places: HashMap<(Pad, [u8; 7]), PendingPlace>,
    /// Recently lifted tags waiting to see if they bounce back before emitting `TagRemoved`.
    pending_removes: HashMap<(Pad, [u8; 7]), PendingRemove>,
}

impl PadStateTracker {
    pub fn new(debounce: Duration) -> Self {
        Self {
            debounce,
            confirmed: HashMap::new(),
            index_map: HashMap::new(),
            pending_places: HashMap::new(),
            pending_removes: HashMap::new(),
        }
    }

    pub fn with_default_debounce() -> Self {
        Self::new(DEFAULT_DEBOUNCE)
    }

    /// Record a raw physical tag placement (UID + decrypted Model ID).
    pub fn on_raw_placed(&mut self, tag: ToyTag, now: Instant) {
        let key = (tag.pad, tag.uid);
        self.index_map.insert(tag.tag_index, key);

        // If this exact toy was pending removal on the same pad, cancel the removal (bounce!).
        if let Some(prev) = self.pending_removes.remove(&key) {
            let mut updated = prev.tag;
            updated.tag_index = tag.tag_index;
            self.confirmed.insert(key, updated);
            return;
        }

        // If already confirmed on this pad, just refresh its tag_index without re-emitting.
        if let Some(existing) = self.confirmed.get_mut(&key) {
            existing.tag_index = tag.tag_index;
            return;
        }

        // Otherwise stage as pending placement until the debounce window elapses.
        self.pending_places.insert(key, PendingPlace { tag, since: now });
    }

    /// Record a raw physical tag removal by firmware `tag_index`.
    pub fn on_raw_removed(&mut self, tag_index: u8, now: Instant) {
        let Some(key) = self.index_map.remove(&tag_index) else {
            return;
        };

        // If it never even settled as confirmed, simply discard the pending placement!
        if self.pending_places.remove(&key).is_some() {
            return;
        }

        // If it was confirmed, move to pending_removes so brief bounces are absorbed.
        if let Some(tag) = self.confirmed.remove(&key) {
            self.pending_removes
                .insert(key, PendingRemove { tag, since: now });
        }
    }

    /// Reconcile tracker state after an initial `Get Presence` scan (e.g., startup or reconnect).
    ///
    /// Tags present right now are confirmed immediately (no settle wait on boot) while any
    /// previously confirmed tags that are no longer present emit `TagRemoved`.
    pub fn reconcile_presence(&mut self, present_tags: Vec<ToyTag>) -> Vec<ToyEvent> {
        self.pending_places.clear();
        self.pending_removes.clear();
        self.index_map.clear();

        let mut new_confirmed: HashMap<(Pad, [u8; 7]), ToyTag> = HashMap::new();
        for tag in present_tags {
            let key = (tag.pad, tag.uid);
            self.index_map.insert(tag.tag_index, key);
            new_confirmed.insert(key, tag);
        }

        let mut events = Vec::new();

        // Emit removals for tags that disappeared while disconnected.
        for (key, old_tag) in &self.confirmed {
            if !new_confirmed.contains_key(key) {
                events.push(ToyEvent::TagRemoved {
                    pad: old_tag.pad,
                    tag_index: old_tag.tag_index,
                    uid: old_tag.uid,
                    model_id: old_tag.model_id,
                });
            }
        }

        // Emit placements for tags newly discovered on the base.
        for (key, new_tag) in &new_confirmed {
            if !self.confirmed.contains_key(key) {
                events.push(ToyEvent::TagPlaced {
                    pad: new_tag.pad,
                    tag_index: new_tag.tag_index,
                    uid: new_tag.uid,
                    model_id: new_tag.model_id,
                });
            }
        }

        self.confirmed = new_confirmed;
        events
    }

    /// Flush any pending placements/removals whose debounce window has elapsed.
    pub fn poll_events(&mut self, now: Instant) -> Vec<ToyEvent> {
        let mut events = Vec::new();

        // 1. Mature removals first (so swaps emit Removed before Placed).
        let ready_removes: Vec<(Pad, [u8; 7])> = self
            .pending_removes
            .iter()
            .filter(|(_, pr)| now.duration_since(pr.since) >= self.debounce)
            .map(|(&k, _)| k)
            .collect();

        for key in ready_removes {
            if let Some(pr) = self.pending_removes.remove(&key) {
                events.push(ToyEvent::TagRemoved {
                    pad: pr.tag.pad,
                    tag_index: pr.tag.tag_index,
                    uid: pr.tag.uid,
                    model_id: pr.tag.model_id,
                });
            }
        }

        // 2. Mature placements.
        let ready_places: Vec<(Pad, [u8; 7])> = self
            .pending_places
            .iter()
            .filter(|(_, pp)| now.duration_since(pp.since) >= self.debounce)
            .map(|(&k, _)| k)
            .collect();

        for key in ready_places {
            if let Some(pp) = self.pending_places.remove(&key) {
                let tag = pp.tag;
                events.push(ToyEvent::TagPlaced {
                    pad: tag.pad,
                    tag_index: tag.tag_index,
                    uid: tag.uid,
                    model_id: tag.model_id,
                });
                self.confirmed.insert(key, tag);
            }
        }

        events
    }

    /// Clear all state (e.g., on full reset; note: on temporary disconnect you may keep
    /// `confirmed` intact so `reconcile_presence` diffs cleanly on reconnect).
    pub fn clear(&mut self) {
        self.confirmed.clear();
        self.index_map.clear();
        self.pending_places.clear();
        self.pending_removes.clear();
    }

    /// Return a sorted snapshot of all confirmed tags grouped by pad.
    pub fn snapshot(&self) -> BaseSnapshot {
        let mut snap = BaseSnapshot::default();
        for tag in self.confirmed.values() {
            match tag.pad {
                Pad::Hex => snap.hex.push(tag.clone()),
                Pad::Player1 => snap.player1.push(tag.clone()),
                Pad::Player2 => snap.player2.push(tag.clone()),
                Pad::All => {}
            }
        }
        snap.hex.sort_by_key(|t| t.tag_index);
        snap.player1.sort_by_key(|t| t.tag_index);
        snap.player2.sort_by_key(|t| t.tag_index);
        snap
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn tag(pad: Pad, tag_index: u8, uid_last: u8, model_id: u32) -> ToyTag {
        ToyTag {
            pad,
            tag_index,
            uid: [0x04, 0x10, 0x20, 0x30, 0x40, 0x50, uid_last],
            model_id,
        }
    }

    #[test]
    fn test_debounce_absorbs_bounce_on_same_pad() {
        let mut tracker = PadStateTracker::new(Duration::from_millis(200));
        let t0 = Instant::now();

        // Place Anakin on P1
        tracker.on_raw_placed(tag(Pad::Player1, 0, 1, 1_000_200), t0);
        assert!(tracker.poll_events(t0 + Duration::from_millis(100)).is_empty());

        // Settles at 200 ms -> emits TagPlaced
        let evs = tracker.poll_events(t0 + Duration::from_millis(200));
        assert_eq!(evs.len(), 1);
        assert!(matches!(evs[0], ToyEvent::TagPlaced { model_id: 1_000_200, .. }));

        // Brief tilt/bounce: removed at +300 ms, lands back at +380 ms (even with new tag_index=2)
        tracker.on_raw_removed(0, t0 + Duration::from_millis(300));
        tracker.on_raw_placed(tag(Pad::Player1, 2, 1, 1_000_200), t0 + Duration::from_millis(380));

        // Even well past debounce, ZERO spurious Removed/Placed events are emitted!
        assert!(tracker.poll_events(t0 + Duration::from_millis(700)).is_empty());
        assert_eq!(tracker.snapshot().player1.len(), 1);
        assert_eq!(tracker.snapshot().player1[0].tag_index, 2);
    }

    #[test]
    fn test_brief_brush_by_never_emits() {
        let mut tracker = PadStateTracker::new(Duration::from_millis(200));
        let t0 = Instant::now();

        tracker.on_raw_placed(tag(Pad::Hex, 0, 9, 2_000_202), t0);
        tracker.on_raw_removed(0, t0 + Duration::from_millis(50));

        assert!(tracker.poll_events(t0 + Duration::from_millis(500)).is_empty());
        assert_eq!(tracker.snapshot().total_count(), 0);
    }

    #[test]
    fn test_stacked_discs_and_reconcile() {
        let mut tracker = PadStateTracker::new(Duration::from_millis(150));
        let t0 = Instant::now();

        // Stack 1 figure + 2 round discs on P1, plus 3 hex discs on Hex
        tracker.on_raw_placed(tag(Pad::Player1, 0, 1, 1_000_200), t0);
        tracker.on_raw_placed(tag(Pad::Player1, 1, 2, 4_000_001), t0);
        tracker.on_raw_placed(tag(Pad::Player1, 2, 3, 4_000_002), t0);
        tracker.on_raw_placed(tag(Pad::Hex, 3, 4, 3_000_001), t0);
        tracker.on_raw_placed(tag(Pad::Hex, 4, 5, 3_000_002), t0);
        tracker.on_raw_placed(tag(Pad::Hex, 5, 6, 3_000_003), t0);

        let evs = tracker.poll_events(t0 + Duration::from_millis(200));
        assert_eq!(evs.len(), 6);
        let snap = tracker.snapshot();
        assert_eq!(snap.player1.len(), 3);
        assert_eq!(snap.hex.len(), 3);

        // Reconnect presence with 1 disc removed and 1 new P2 figure added
        let diff = tracker.reconcile_presence(vec![
            tag(Pad::Player1, 0, 1, 1_000_200),
            tag(Pad::Player1, 1, 2, 4_000_001),
            tag(Pad::Hex, 3, 4, 3_000_001),
            tag(Pad::Hex, 4, 5, 3_000_002),
            tag(Pad::Hex, 5, 6, 3_000_003),
            tag(Pad::Player2, 6, 7, 1_000_203),
        ]);
        assert_eq!(diff.len(), 2);
        assert!(diff.iter().any(|e| matches!(e, ToyEvent::TagRemoved { model_id: 4_000_002, .. })));
        assert!(diff.iter().any(|e| matches!(e, ToyEvent::TagPlaced { model_id: 1_000_203, .. })));
    }
}
