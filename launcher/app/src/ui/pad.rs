// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! Pads. A thread of its own waits for them, so that the window need not be drawn again and again only to ask. What a pad does
//! reaches the window as an `Action`; while the window is not in front, nothing does.

use eframe::egui;
use gilrs::{Axis, Button, EventType, Gilrs};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::mpsc::{channel, Receiver};
use std::sync::Arc;
use std::time::{Duration, Instant};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Action {
    Up,
    Down,
    Left,
    Right,
    Press,
    Back,
    /// To the running task or the message, and on: Y.
    Bars,
    PreviousTab,
    NextTab,
}

/// A held direction goes on after this, then in these steps.
const HOLD: Duration = Duration::from_millis(420);
const REPEAT: Duration = Duration::from_millis(110);

/// From the events of all pads to actions. Pure, for the tests.
#[derive(Default)]
struct Mapper {
    /// Left or right, up or down, as the stick stands.
    stick: [Option<Action>; 2],
    held: Option<(Action, Instant)>,
}

impl Mapper {
    fn event(&mut self, event: &EventType, now: Instant) -> Option<Action> {
        let direction = |button: &Button| match button {
            Button::DPadUp => Some(Action::Up),
            Button::DPadDown => Some(Action::Down),
            Button::DPadLeft => Some(Action::Left),
            Button::DPadRight => Some(Action::Right),
            _ => None,
        };
        match event {
            EventType::ButtonPressed(button, _) => match button {
                Button::South => Some(Action::Press),
                Button::East => Some(Action::Back),
                Button::North => Some(Action::Bars),
                Button::LeftTrigger => Some(Action::PreviousTab),
                Button::RightTrigger => Some(Action::NextTab),
                _ => self.hold(direction(button)?, now),
            },
            EventType::ButtonReleased(button, _) => {
                self.release(direction(button)?);
                None
            }
            EventType::AxisChanged(Axis::LeftStickX, value, _) => self.stick(0, *value, Action::Left, Action::Right, now),
            EventType::AxisChanged(Axis::LeftStickY, value, _) => self.stick(1, *value, Action::Down, Action::Up, now),
            EventType::Disconnected => {
                *self = Mapper::default();
                None
            }
            _ => None,
        }
    }

    fn hold(&mut self, action: Action, now: Instant) -> Option<Action> {
        self.held = Some((action, now + HOLD));
        Some(action)
    }

    fn release(&mut self, action: Action) {
        if self.held.is_some_and(|(held, _)| held == action) {
            self.held = None;
        }
    }

    /// It counts as pushed from 0.6 on and as let go below 0.4, so that a hand's tremor at the edge is one push.
    fn stick(&mut self, axis: usize, value: f32, low: Action, high: Action, now: Instant) -> Option<Action> {
        let before = self.stick[axis];
        let toward = if value < 0.0 { low } else { high };
        let edge = if before == Some(toward) { 0.4 } else { 0.6 };
        let pushed = (value.abs() >= edge).then_some(toward);
        if pushed == before {
            return None;
        }
        self.stick[axis] = pushed;
        if let Some(before) = before {
            self.release(before);
        }
        self.hold(pushed?, now)
    }

    /// The next step of a held direction, when it is time.
    fn repeat(&mut self, now: Instant) -> Option<Action> {
        let (action, _) = self.held.filter(|(_, next)| *next <= now)?;
        self.held = Some((action, now + REPEAT));
        Some(action)
    }

    fn wait(&self, now: Instant) -> Option<Duration> {
        self.held.map(|(_, next)| next.saturating_duration_since(now))
    }
}

pub struct Pad {
    actions: Receiver<Action>,
    in_front: Arc<AtomicBool>,
    connected: Arc<AtomicBool>,
}

impl Pad {
    pub fn start(ctx: &egui::Context) -> Pad {
        let (send, actions) = channel();
        let in_front = Arc::new(AtomicBool::new(false));
        let connected = Arc::new(AtomicBool::new(false));
        let pad = Pad { actions, in_front: in_front.clone(), connected: connected.clone() };
        let ctx = ctx.clone();
        std::thread::spawn(move || {
            let mut gilrs = match Gilrs::new() {
                Ok(g) => g,
                Err(e) => return crate::log::line("pad", &format!("no pads: {e}")),
            };
            let mut mapper = Mapper::default();
            connected.store(gilrs.gamepads().next().is_some(), Ordering::Relaxed);
            loop {
                let event = gilrs.next_event_blocking(mapper.wait(Instant::now()));
                let now = Instant::now();
                let there = gilrs.gamepads().next().is_some();
                let changed = connected.swap(there, Ordering::Relaxed) != there;
                if !in_front.load(Ordering::Relaxed) {
                    mapper = Mapper::default();
                    continue;
                }
                let action = event.and_then(|e| mapper.event(&e.event, now)).or_else(|| mapper.repeat(now));
                if action.is_some_and(|a| send.send(a).is_err()) {
                    return; // the window is gone
                }
                if action.is_some() || changed {
                    ctx.request_repaint();
                }
            }
        });
        pad
    }

    /// What was pressed since the last picture. `in_front`: the window has the keyboard.
    pub fn take(&self, in_front: bool) -> Vec<Action> {
        self.in_front.store(in_front, Ordering::Relaxed);
        self.actions.try_iter().filter(|_| in_front).collect()
    }

    pub fn connected(&self) -> bool {
        self.connected.load(Ordering::Relaxed)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_pushed_stick_moves_once_then_repeats_until_let_go() {
        let (mut m, start) = (Mapper::default(), Instant::now());
        assert_eq!(m.stick(1, 0.7, Action::Down, Action::Up, start), Some(Action::Up));
        assert_eq!(m.stick(1, 0.5, Action::Down, Action::Up, start), None, "still pushed");
        assert_eq!(m.repeat(start + HOLD / 2), None);
        assert_eq!(m.repeat(start + HOLD), Some(Action::Up));
        assert_eq!(m.repeat(start + HOLD + REPEAT), Some(Action::Up));
        assert_eq!(m.stick(1, 0.1, Action::Down, Action::Up, start), None);
        assert_eq!((m.repeat(start + HOLD * 9), m.wait(start)), (None, None));
    }

    #[test]
    fn a_pause_of_the_thread_is_not_made_up_for() {
        let (mut m, start) = (Mapper::default(), Instant::now());
        m.hold(Action::Down, start);
        let late = start + HOLD * 10;
        assert_eq!((m.repeat(late), m.repeat(late)), (Some(Action::Down), None));
    }

    #[test]
    fn the_stick_turned_over_is_a_new_push() {
        let (mut m, now) = (Mapper::default(), Instant::now());
        assert_eq!(m.stick(0, -1.0, Action::Left, Action::Right, now), Some(Action::Left));
        assert_eq!(m.stick(0, 1.0, Action::Left, Action::Right, now), Some(Action::Right));
        assert_eq!(m.repeat(now + HOLD), Some(Action::Right));
    }
}
