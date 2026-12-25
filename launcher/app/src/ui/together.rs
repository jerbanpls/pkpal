// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! Play together: Link Play, this PC's addresses, the relay, a Cloud Islands server.

use super::keyboard::{Entry, Keys};
use super::overlay::{Answer, Overlay, Shown};
use super::picker::Picker;
use super::{widgets, Cx, Page, Tab};
use crate::i18n::{t, tf};
use crate::jobs::Loader;
use crate::net::addresses::{self, Address, Addresses};
use crate::net::cloud::{self, Server};
use crate::net::linkplay::{self, LinkPlay, HOST_PORT, NO_RELAY, RELAY_PORT};
use crate::net::relay::Relay;
use crate::players::settings::{self, File, Key};
use crate::Result;
use eframe::egui;
use std::time::Duration;

const INTERACT: Key = Key(File::Game, "pkp", "link_interact_everywhere");

/// How an internet player meets the others.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub(super) enum Role {
    #[default]
    Host,
    Visit,
    Relay,
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Mode {
    Off,
    Home,
    Internet,
}

#[derive(Clone)]
pub(super) enum Tag {
    Address,
    Password,
    RelayPort,
    RelayPassword,
    Cloud,
    CloudPort,
    Certificate,
}

#[derive(Clone)]
pub(super) struct Data {
    pub link: Result<LinkPlay>,
    pub interact: Result<Option<String>>,
    pub addresses: Result<Addresses>,
    pub server: Result<Server>,
}

pub struct TogetherPage {
    pub(super) data: Option<Loader<Data>>,
    pub(super) overlay: Overlay<Tag>,
    /// What the fields hold; taken from the file once it is read.
    pub(super) mode: Option<LinkPlay>,
    pub(super) internet: bool,
    pub(super) role: Role,
    address: String,
    password: String,
    relay_port: u16,
    relay_password: String,
    pub(super) relay: Option<Relay>,
    pub(super) show_cloud: bool,
    server: Server,
}

impl Default for TogetherPage {
    fn default() -> Self {
        TogetherPage {
            data: None,
            overlay: Overlay::default(),
            mode: None,
            internet: false,
            role: Role::Host,
            address: String::new(),
            password: String::new(),
            relay_port: RELAY_PORT,
            relay_password: String::new(),
            relay: None,
            show_cloud: false,
            server: Server::default(),
        }
    }
}

impl TogetherPage {
    /// Reads again what the page shows; the internet fields keep what was chosen and is not written yet.
    fn load(&mut self, cx: &mut Cx) {
        let dir = cx.game_dir.clone();
        Loader::again(&mut self.data, cx.wake(), move || Data {
            link: linkplay::read(&dir),
            interact: settings::get(&dir, INTERACT),
            addresses: addresses::read(),
            server: cloud::read(&dir),
        });
    }

    fn take(&mut self, link: LinkPlay, server: Server) {
        self.internet = matches!(link, LinkPlay::Internet { .. });
        if let LinkPlay::Internet { relay, password } = &link {
            self.role = match relay.as_str() {
                NO_RELAY => Role::Host,
                r if r.ends_with(&format!(":{HOST_PORT}")) => Role::Visit,
                _ => Role::Relay,
            };
            self.address = if relay == NO_RELAY { String::new() } else { relay.clone() };
            self.password = password.clone();
        }
        self.mode = Some(link);
        self.server = server;
    }

    fn write(&mut self, cx: &mut Cx, choice: LinkPlay) {
        if cx.ok(linkplay::write(&cx.game_dir, &choice)).is_some() {
            self.mode = Some(choice);
        }
    }

    /// Writes what the internet fields say, once they say enough.
    fn write_internet(&mut self, cx: &mut Cx) {
        let relay = if self.role == Role::Host { NO_RELAY.into() } else { self.address.clone() };
        if !relay.is_empty() {
            let password = self.password.clone();
            self.write(cx, LinkPlay::Internet { relay, password });
        }
    }

    fn link_play(&mut self, ui: &mut egui::Ui, cx: &mut Cx, interact: &Result<Option<String>>) {
        let now = match (&self.mode, self.internet) {
            (_, true) => Mode::Internet,
            (Some(LinkPlay::Off), _) => Mode::Off,
            _ => Mode::Home,
        };
        let modes = [(Mode::Off, t("together.off")), (Mode::Home, t("together.home")), (Mode::Internet, t("together.internet"))];
        if let Some(mode) = widgets::options(ui, t("together.link_play"), &now, &modes) {
            self.internet = mode == Mode::Internet;
            match mode {
                Mode::Off => self.write(cx, LinkPlay::Off),
                Mode::Home => self.write(cx, LinkPlay::HomeNetwork),
                Mode::Internet => self.write_internet(cx),
            }
        }
        match now {
            Mode::Off => widgets::note(ui, t("together.off_note")),
            Mode::Home => widgets::note(ui, t("together.home_note")),
            Mode::Internet => self.over_the_internet(ui, cx),
        }
        match interact {
            Ok(value) => {
                let mut on = value.as_deref().is_some_and(|v| v.trim().eq_ignore_ascii_case("true") || v.trim() == "1");
                if widgets::switch(ui, &mut on, t("together.build_everywhere")).changed() {
                    cx.ok(settings::set(&cx.game_dir, &[(INTERACT, Some(if on { "true" } else { "false" }))]));
                    self.load(cx);
                }
            }
            Err(e) => widgets::problem(ui, &e.text()),
        }
    }

    fn set_role(&mut self, cx: &mut Cx, role: Role) {
        self.role = role;
        self.address.clear();
        self.password.clear();
        self.write_internet(cx);
    }

    fn over_the_internet(&mut self, ui: &mut egui::Ui, cx: &mut Cx) {
        let roles = [(Role::Host, t("together.host")), (Role::Visit, t("together.visit")), (Role::Relay, t("together.use_relay"))];
        if let Some(role) = widgets::options(ui, t("together.how"), &self.role, &roles) {
            self.set_role(cx, role);
        }
        widgets::note(ui, t(match self.role {
            Role::Host => "together.host_note",
            Role::Visit => "together.visit_note",
            Role::Relay => "together.relay_note",
        }));
        if self.role != Role::Host {
            let name = if self.role == Role::Visit { t("together.host_address") } else { t("together.relay_address") };
            if widgets::value(ui, name, &self.address, t("together.type_address")).clicked() {
                self.overlay.write(Tag::Address, Entry::new(name, self.address.clone(), Keys::Address, 21));
            }
        }
        if self.role == Role::Relay {
            let shown = "*".repeat(self.password.chars().count().min(12));
            if widgets::value(ui, t("together.password"), &shown, t("together.none")).clicked() {
                self.overlay.write(Tag::Password, Entry::new(t("together.password"), self.password.clone(), Keys::Text, 64));
            }
        }
        if self.role != Role::Host && self.address.is_empty() {
            widgets::note(ui, t("together.not_saved_until_typed"));
        }
    }

    fn address_rows(ui: &mut egui::Ui, cx: &mut Cx, found: &[Address], port: u16) {
        for a in found {
            ui.horizontal_wrapped(|ui| {
                let text = format!("{}:{port}", a.ip);
                if widgets::button(ui, &tf("together.copy", &[("address", &text)])).clicked() {
                    ui.ctx().copy_text(text.clone());
                    cx.say(tf("together.copied", &[("address", &text)]));
                }
                widgets::note(ui, &a.via);
            });
        }
    }

    fn addresses(&mut self, ui: &mut egui::Ui, cx: &mut Cx, found: &Result<Addresses>) {
        let port = match &self.relay {
            Some(_) => self.relay_port,
            None => HOST_PORT,
        };
        match found {
            Err(e) => widgets::problem(ui, &e.text()),
            Ok(found) => {
                if found.home.is_empty() && found.overlay.is_empty() {
                    widgets::note(ui, t("together.no_address"));
                }
                Self::address_rows(ui, cx, &found.home, port);
                Self::address_rows(ui, cx, &found.overlay, port);
                if let Some(warning) = &found.warning {
                    widgets::problem(ui, warning);
                }
            }
        }
        widgets::note(ui, t("net.firewall"));
    }

    fn relay_card(&mut self, ui: &mut egui::Ui, cx: &mut Cx) {
        widgets::note(ui, t("together.relay_here_note"));
        if let Some(relay) = &self.relay {
            ui.label(tf("together.relay_running", &[("port", &self.relay_port), ("count", &relay.players())]));
            cx.ctx.request_repaint_after(Duration::from_secs(2));
            if widgets::button(ui, t("together.stop_relay")).clicked() {
                if let Some(relay) = self.relay.take() {
                    relay.stop();
                }
            }
            return;
        }
        if widgets::value(ui, t("together.port"), &self.relay_port.to_string(), "").clicked() {
            self.overlay.write(Tag::RelayPort, Entry::new(t("together.port"), self.relay_port.to_string(), Keys::Number, 5));
        }
        let shown = "*".repeat(self.relay_password.chars().count().min(12));
        if widgets::value(ui, t("together.password"), &shown, t("together.none")).clicked() {
            self.overlay.write(Tag::RelayPassword, Entry::new(t("together.password"), self.relay_password.clone(), Keys::Text, 64));
        }
        if widgets::button(ui, t("together.start_relay")).clicked() {
            self.relay = cx.ok(Relay::start(self.relay_port, &self.relay_password));
        }
    }

    fn cloud(&mut self, ui: &mut egui::Ui, cx: &mut Cx, read: &Result<Server>) {
        let mut on = cx.cfg.cloud_islands;
        if widgets::switch(ui, &mut on, t("together.cloud_on")).changed() {
            cx.change(|cfg| cfg.cloud_islands = on);
        }
        widgets::note(ui, t("together.cloud_note"));
        if let Err(e) = read {
            return widgets::problem(ui, &e.text());
        }
        if widgets::value(ui, t("together.cloud_address"), &self.server.address, t("together.type_address")).clicked() {
            self.overlay.write(Tag::Cloud, Entry::new(t("together.cloud_address"), self.server.address.clone(), Keys::Address, 15));
        }
        let port = self.server.storage_port.map(|p| p.to_string()).unwrap_or_default();
        if widgets::value(ui, t("together.cloud_port"), &port, "8080").clicked() {
            self.overlay.write(Tag::CloudPort, Entry::new(t("together.cloud_port"), port, Keys::Number, 5));
        }
        let certificate = self.server.certificate.as_ref().map(|c| c.display().to_string()).unwrap_or_default();
        if widgets::value(ui, t("together.certificate"), &certificate, t("together.none")).clicked() {
            let start = self.server.certificate.as_ref().and_then(|c| c.parent()).map(Into::into);
            self.overlay.pick(Tag::Certificate, Picker::file(t("together.certificate"), &["der", "crt", "cer"], start));
        }
        if self.server.certificate.is_some() && widgets::button(ui, t("together.no_certificate")).clicked() {
            self.write_server(cx, Server { certificate: None, ..self.server.clone() });
        }
    }

    fn write_server(&mut self, cx: &mut Cx, server: Server) {
        if cx.ok(cloud::write(&cx.game_dir, &server)).is_some() {
            self.server = server;
        }
    }

    fn port(text: &str, empty: u16) -> Option<u16> {
        if text.is_empty() { Some(empty) } else { text.parse().ok().filter(|p| *p > 0) }
    }

    pub(super) fn answer(&mut self, cx: &mut Cx, tag: Tag, answer: Answer) {
        match (tag, answer) {
            (Tag::Address, Answer::Text(text)) => {
                let port = if self.role == Role::Visit { HOST_PORT } else { RELAY_PORT };
                match linkplay::address(&text, port) {
                    Some(address) => {
                        self.address = address;
                        self.write_internet(cx);
                    }
                    None => cx.fail(&crate::net::bad_address(&text)),
                }
            }
            (Tag::Password, Answer::Text(text)) => {
                if cx.ok(linkplay::check_password(&text)).is_some() {
                    self.password = text;
                    self.write_internet(cx);
                }
            }
            (Tag::RelayPassword, Answer::Text(text)) => {
                if cx.ok(linkplay::check_password(&text)).is_some() {
                    self.relay_password = text;
                }
            }
            (Tag::RelayPort, Answer::Text(text)) => match Self::port(&text, RELAY_PORT) {
                Some(port) => self.relay_port = port,
                None => cx.fail(&crate::Error::new("net.bad_port").with("port", text)),
            },
            (Tag::Cloud, Answer::Text(address)) => self.write_server(cx, Server { address, ..self.server.clone() }),
            (Tag::CloudPort, Answer::Text(text)) => match Self::port(&text, 8080) {
                Some(port) => self.write_server(cx, Server { storage_port: Some(port), ..self.server.clone() }),
                None => cx.fail(&crate::Error::new("net.bad_port").with("port", text)),
            },
            (Tag::Certificate, Answer::Path(file)) => self.write_server(cx, Server { certificate: Some(file), ..self.server.clone() }),
            _ => (),
        }
    }
}

impl Page for TogetherPage {
    fn opened(&mut self, cx: &mut Cx) {
        (self.data, self.mode) = (None, None);
        self.load(cx);
    }

    fn back(&mut self, _cx: &mut Cx) -> bool {
        self.overlay.back()
    }

    fn show(&mut self, ui: &mut egui::Ui, cx: &mut Cx) {
        match self.overlay.show(ui, cx) {
            Shown::Asking => return,
            Shown::Answered(tag, answer) => self.answer(cx, tag, answer),
            Shown::Page => (),
        }
        widgets::heading(ui, Tab::Together.name());
        let Some(data) = self.data.as_ref().and_then(Loader::get) else { return widgets::note(ui, t("ui.reading")) };
        if self.mode.is_none() {
            let link = data.link.clone().unwrap_or(LinkPlay::HomeNetwork);
            self.take(link, data.server.clone().unwrap_or_default());
        }
        widgets::section(ui, t("together.link_play_title"), |ui| match &data.link {
            Ok(_) => self.link_play(ui, cx, &data.interact),
            Err(e) => widgets::problem(ui, &e.text()),
        });
        widgets::section(ui, t("together.addresses"), |ui| self.addresses(ui, cx, &data.addresses));
        widgets::section(ui, t("together.relay_here"), |ui| self.relay_card(ui, cx));
        widgets::section(ui, t("together.cloud"), |ui| {
            let label = if self.show_cloud { t("together.hide") } else { t("together.show") };
            if widgets::button(ui, label).clicked() {
                self.show_cloud = !self.show_cloud;
            }
            if self.show_cloud {
                self.cloud(ui, cx, &data.server);
            }
        });
    }
}

#[cfg(test)]
#[path = "together_tests.rs"]
mod tests;
