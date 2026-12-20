//! ViceHA Setup: finds the emulator, asks for the Home Assistant login, and installs ViceHook and ViceHA.
#![windows_subsystem = "windows"]

mod detect;
mod install;
mod mqtt;
mod update;

use eframe::egui::{self, Color32, CornerRadius, Margin, RichText, Stroke, Vec2};
use std::path::PathBuf;
use std::sync::{Arc, Mutex};
use std::time::Instant;

const VERSION: &str = env!("CARGO_PKG_VERSION");
const REPO: &str = "https://github.com/dekiller82/ViceHA";

// Colours.
const BG: Color32 = Color32::from_rgb(0x0E, 0x11, 0x16);
const SIDE: Color32 = Color32::from_rgb(0x13, 0x18, 0x20);
const CARD: Color32 = Color32::from_rgb(0x1A, 0x20, 0x2A);
const LINE: Color32 = Color32::from_rgb(0x2A, 0x31, 0x3B);
const ACCENT: Color32 = Color32::from_rgb(0x18, 0xBC, 0xF2);
const TEXT: Color32 = Color32::from_rgb(0xE8, 0xEC, 0xF1);
const DIM: Color32 = Color32::from_rgb(0x8A, 0x94, 0xA3);
const GOOD: Color32 = Color32::from_rgb(0x5B, 0xD6, 0x8A);
const WARN: Color32 = Color32::from_rgb(0xFF, 0xB0, 0x20);
const BAD: Color32 = Color32::from_rgb(0xF2, 0x5F, 0x5C);

#[derive(Clone, Copy, PartialEq)]
enum Page {
    Overview,
    Game,
    Home,
    Install,
    Effects,
}

const PAGES: [(Page, &str, &str); 5] = [
    (Page::Overview, "Overview", "Updates and what's installed"),
    (Page::Game, "Game", "Where your emulator is"),
    (Page::Home, "Home Assistant", "Your MQTT login"),
    (Page::Install, "Install", "Put the files in place"),
    (Page::Effects, "Effects", "Lights and automations"),
];

#[derive(Default)]
struct Search {
    running: bool,
    note: String,
    results: Vec<detect::Found>,
    done: bool,
}

#[derive(Clone)]
enum Upd {
    Checking,
    Latest,
    Available(update::Release),
    Downloading(String),
    Failed(String),
}

enum Outcome {
    Good(String),
    Bad(String),
}

struct App {
    page: Page,
    path: String,
    found: Option<detect::Found>,
    search: Arc<Mutex<Search>>,
    settings: install::Settings,
    show_password: bool,
    test: Arc<Mutex<Option<Result<String, String>>>>,
    testing: bool,
    install_vicehook: bool,
    remove_vicehook_too: bool,
    log: Vec<(bool, String)>,
    outcome: Option<Outcome>,
    running: Vec<String>,
    running_checked: Option<Instant>,
    device: Arc<Mutex<Option<Result<String, String>>>>,
    adding_device: bool,
    upd: Arc<Mutex<Upd>>,
    just_updated: bool,
    /// Started by the old Setup after "Update": put the new files in the game as soon as it can.
    continue_update: bool,
}

impl App {
    fn new(cc: &eframe::CreationContext) -> Self {
        style(&cc.egui_ctx);
        let mut app = App {
            page: Page::Game,
            path: String::new(),
            found: None,
            search: Arc::default(),
            settings: install::Settings::default(),
            show_password: false,
            test: Arc::default(),
            testing: false,
            install_vicehook: true,
            remove_vicehook_too: false,
            log: Vec::new(),
            outcome: None,
            running: Vec::new(),
            running_checked: None,
            device: Arc::default(),
            adding_device: false,
            upd: Arc::new(Mutex::new(Upd::Checking)),
            just_updated: std::env::args().any(|a| a == "--updated"),
            continue_update: std::env::args().any(|a| a == "--updated"),
        };
        update::clean_old();
        app.check_update(&cc.egui_ctx);
        // For the README's screenshots: VICEHA_SETUP_PAGE=1..4 opens on that page.
        if let Ok(n) = std::env::var("VICEHA_SETUP_PAGE") {
            app.page = match n.trim() {
                "2" => Page::Home,
                "3" => Page::Install,
                "4" => Page::Effects,
                "5" => Page::Overview,
                _ => Page::Game,
            };
        }
        // A VODKA in its usual place is picked right away.
        if let Some(local) = std::env::var_os("LOCALAPPDATA") {
            let p = PathBuf::from(local).join("VODKA");
            if detect::inspect(&p).is_some() {
                app.pick(p);
            }
        }
        if std::env::var_os("VICEHA_SETUP_PAGE").is_some() {
            // Screenshots for the README: never show anyone's own login.
            app.settings = install::Settings::default();
        }
        // Installed already: open on the overview, with its update buttons.
        if std::env::var_os("VICEHA_SETUP_PAGE").is_none()
            && app
                .found
                .as_ref()
                .is_some_and(|f| install::status(&f.mods).viceha.is_some())
        {
            app.page = Page::Overview;
        }
        app
    }

    fn check_update(&mut self, ctx: &egui::Context) {
        *self.upd.lock().unwrap() = Upd::Checking;
        let (out, ctx) = (self.upd.clone(), ctx.clone());
        std::thread::spawn(move || {
            let r = match update::check(VERSION) {
                Ok(Some(rel)) => Upd::Available(rel),
                Ok(None) => Upd::Latest,
                Err(e) => Upd::Failed(e),
            };
            *out.lock().unwrap() = r;
            ctx.request_repaint();
        });
    }

    fn start_update(&mut self, rel: update::Release, ctx: &egui::Context) {
        *self.upd.lock().unwrap() = Upd::Downloading(rel.version.clone());
        let (out, ctx) = (self.upd.clone(), ctx.clone());
        std::thread::spawn(move || {
            // On success apply() starts the new version and ends this one.
            if let Err(e) = update::apply(&rel) {
                *out.lock().unwrap() = Upd::Failed(e);
                ctx.request_repaint();
            }
        });
    }

    fn start_add_device(&mut self, ctx: &egui::Context) {
        self.adding_device = true;
        *self.device.lock().unwrap() = None;
        let (st, out, ctx) = (self.settings.clone(), self.device.clone(), ctx.clone());
        std::thread::spawn(move || {
            *out.lock().unwrap() = Some(mqtt::add_device(&st, VERSION));
            ctx.request_repaint();
        });
    }

    /// The "add the device without the game" card, on the Home Assistant and Effects pages.
    fn device_card(&mut self, ui: &mut egui::Ui, ctx: &egui::Context) {
        if self.adding_device && self.device.lock().unwrap().is_some() {
            self.adding_device = false;
        }
        card(ui, |ui| {
            ui.label(RichText::new("Add the GTA VI device to Home Assistant now").strong());
            ui.label(
                RichText::new(
                    "So you can set up effects before you play. Otherwise the device appears the first time the game runs \
                     (and stays after that).",
                )
                .color(DIM),
            );
            ui.horizontal(|ui| {
                if ui
                    .add_enabled(!self.adding_device, egui::Button::new("Add the device"))
                    .clicked()
                {
                    self.start_add_device(ctx);
                }
                if self.adding_device {
                    ui.spinner();
                }
            });
            match &*self.device.lock().unwrap() {
                Some(Ok(m)) => {
                    ui.label(RichText::new(m).color(GOOD));
                }
                Some(Err(m)) => {
                    ui.label(RichText::new(m).color(BAD));
                }
                None => {}
            }
        });
    }

    /// The update banner at the top of every page, when there's something to say.
    fn update_banner(&mut self, ui: &mut egui::Ui, ctx: &egui::Context) {
        let state = match &*self.upd.lock().unwrap() {
            Upd::Available(r) => Some(Ok(r.clone())),
            Upd::Downloading(v) => Some(Err((true, format!("Downloading ViceHA {v}...")))),
            Upd::Failed(e) if !e.starts_with("Couldn't reach") && !e.starts_with("No release") => {
                Some(Err((false, format!("Update: {e}"))))
            }
            _ => None,
        };
        let just = self.just_updated;
        if state.is_none() && !just {
            return;
        }
        egui::Frame::new()
            .fill(ACCENT.gamma_multiply(0.14))
            .stroke(Stroke::new(1.0, ACCENT.gamma_multiply(0.5)))
            .corner_radius(CornerRadius::same(10))
            .inner_margin(Margin::symmetric(16, 10))
            .show(ui, |ui| {
                ui.set_width(ui.available_width());
                if just {
                    ui.horizontal(|ui| {
                        ui.label(
                            RichText::new(format!(
                                "Setup is updated to {VERSION}. The Overview page updates your game too."
                            ))
                            .color(TEXT),
                        );
                        if ui.small_button("OK").clicked() {
                            self.just_updated = false;
                        }
                    });
                }
                match state {
                    Some(Ok(r)) => {
                        ui.horizontal(|ui| {
                            ui.label(RichText::new(format!("ViceHA {} is out (you have {VERSION}).", r.version)).strong());
                            if primary(ui, "Update now", true) {
                                self.start_update(r.clone(), ctx);
                            }
                            if !r.page.is_empty() && ui.button("What's new").clicked() {
                                open_url(&r.page);
                            }
                        });
                    }
                    Some(Err((busy, m))) => {
                        ui.horizontal(|ui| {
                            if busy {
                                ui.spinner();
                            }
                            ui.label(RichText::new(m).color(if busy { TEXT } else { WARN }));
                            if !busy && ui.button("Release page").clicked() {
                                open_url(&format!("{REPO}/releases/latest"));
                            }
                        });
                    }
                    None => {}
                }
            });
        ui.add_space(10.0);
    }

    fn pick(&mut self, p: PathBuf) {
        self.path = shown(&p);
        self.found = detect::inspect(&p);
        self.outcome = None;
        if let Some(f) = &self.found {
            if let Some(s) = install::read_settings(&f.mods) {
                self.settings = s;
            }
            // Missing or older: Setup's ViceHook goes in. A newer one, or someone else's build, is kept unless they say so.
            self.install_vicehook = install::replace_by_default(&install::hook_state(&f.mods));
        }
    }

    fn start_search(&mut self, ctx: &egui::Context) {
        let s = self.search.clone();
        *s.lock().unwrap() = Search {
            running: true,
            ..Default::default()
        };
        let ctx = ctx.clone();
        std::thread::spawn(move || {
            let (s2, c2) = (s.clone(), ctx.clone());
            let results = detect::search(move |note| {
                s2.lock().unwrap().note = note.to_string();
                c2.request_repaint();
            });
            let mut g = s.lock().unwrap();
            g.results = results;
            g.running = false;
            g.done = true;
            ctx.request_repaint();
        });
    }

    fn start_test(&mut self, ctx: &egui::Context) {
        self.testing = true;
        *self.test.lock().unwrap() = None;
        let (h, p, u, pw) = (
            self.settings.host.clone(),
            self.settings.port,
            self.settings.username.clone(),
            self.settings.password.clone(),
        );
        let out = self.test.clone();
        let ctx = ctx.clone();
        std::thread::spawn(move || {
            let r = mqtt::test(&h, p, &u, &pw);
            *out.lock().unwrap() = Some(r);
            ctx.request_repaint();
        });
    }
}

fn style(ctx: &egui::Context) {
    let mut v = egui::Visuals::dark();
    v.panel_fill = BG;
    v.window_fill = CARD;
    v.extreme_bg_color = Color32::from_rgb(0x10, 0x14, 0x1A);
    v.override_text_color = Some(TEXT);
    v.selection.bg_fill = ACCENT.gamma_multiply(0.45);
    v.selection.stroke = Stroke::new(1.0, ACCENT);
    v.hyperlink_color = ACCENT;
    for w in [
        &mut v.widgets.inactive,
        &mut v.widgets.hovered,
        &mut v.widgets.active,
        &mut v.widgets.open,
    ] {
        w.corner_radius = CornerRadius::same(6);
    }
    v.widgets.inactive.weak_bg_fill = Color32::from_rgb(0x24, 0x2B, 0x36);
    v.widgets.inactive.bg_fill = Color32::from_rgb(0x24, 0x2B, 0x36);
    v.widgets.hovered.weak_bg_fill = Color32::from_rgb(0x2E, 0x37, 0x44);
    v.widgets.hovered.bg_fill = Color32::from_rgb(0x2E, 0x37, 0x44);
    v.widgets.hovered.bg_stroke = Stroke::new(1.0, ACCENT.gamma_multiply(0.6));
    v.widgets.active.weak_bg_fill = ACCENT.gamma_multiply(0.5);
    ctx.set_visuals(v);
    ctx.global_style_mut(|s| {
        s.spacing.item_spacing = Vec2::new(10.0, 10.0);
        s.spacing.button_padding = Vec2::new(14.0, 7.0);
        s.spacing.interact_size.y = 30.0;
        use egui::{FontId, TextStyle};
        s.text_styles
            .insert(TextStyle::Body, FontId::proportional(15.0));
        s.text_styles
            .insert(TextStyle::Button, FontId::proportional(15.0));
        s.text_styles
            .insert(TextStyle::Small, FontId::proportional(12.5));
        s.text_styles
            .insert(TextStyle::Heading, FontId::proportional(24.0));
    });
}

fn card<R>(ui: &mut egui::Ui, add: impl FnOnce(&mut egui::Ui) -> R) -> R {
    egui::Frame::new()
        .fill(CARD)
        .stroke(Stroke::new(1.0, LINE))
        .corner_radius(CornerRadius::same(10))
        .inner_margin(Margin::same(16))
        .show(ui, |ui| {
            ui.set_width(ui.available_width());
            add(ui)
        })
        .inner
}

fn primary(ui: &mut egui::Ui, text: &str, enabled: bool) -> bool {
    let b = egui::Button::new(
        RichText::new(text)
            .color(if enabled { BG } else { DIM })
            .strong(),
    )
    .fill(if enabled { ACCENT } else { LINE })
    .min_size(Vec2::new(120.0, 34.0));
    ui.add_enabled(enabled, b).clicked()
}

fn chip(ui: &mut egui::Ui, color: Color32, text: &str) {
    egui::Frame::new()
        .fill(color.gamma_multiply(0.16))
        .corner_radius(CornerRadius::same(12))
        .inner_margin(Margin::symmetric(10, 4))
        .show(ui, |ui| {
            ui.label(RichText::new(text).color(color).size(13.5));
        });
}

fn hook_short(h: &install::Hook) -> String {
    match h {
        install::Hook::Missing => "not there".into(),
        install::Hook::Current => install::VICEHOOK_VERSION.into(),
        install::Hook::Older(v) => v.clone().unwrap_or_else(|| "older".into()),
        install::Hook::Newer(v) => v.clone(),
        install::Hook::Other => "another build".into(),
    }
}
fn hook_text(h: &install::Hook) -> String {
    match h {
        install::Hook::Missing => "not there".into(),
        install::Hook::Current => format!("{}, up to date", install::VICEHOOK_VERSION),
        install::Hook::Older(v) => format!("{}: older", v.as_deref().unwrap_or("an older version")),
        install::Hook::Newer(v) => format!("{v}: newer, kept"),
        install::Hook::Other => "another build, kept".into(),
    }
}
fn hook_color(h: &install::Hook) -> Color32 {
    match h {
        install::Hook::Current | install::Hook::Newer(_) => GOOD,
        install::Hook::Missing | install::Hook::Older(_) => WARN,
        install::Hook::Other => DIM,
    }
}

fn heading(ui: &mut egui::Ui, title: &str, sub: &str) {
    ui.label(RichText::new(title).heading().strong());
    ui.label(RichText::new(sub).color(DIM));
    ui.add_space(6.0);
}

/// A path for the window. In screenshot mode (VICEHA_SETUP_PAGE) the user's own folder is hidden behind %LOCALAPPDATA%.
fn shown(p: &std::path::Path) -> String {
    let s = p.display().to_string();
    if std::env::var_os("VICEHA_SETUP_PAGE").is_none() {
        return s;
    }
    match std::env::var("LOCALAPPDATA") {
        Ok(l) if !l.is_empty() && s.to_lowercase().starts_with(&l.to_lowercase()) => {
            format!("%LOCALAPPDATA%{}", &s[l.len()..])
        }
        _ => s,
    }
}

/// The my.home-assistant.io link that imports one of ViceHA's blueprints.
fn import_url(file: &str) -> String {
    let src = format!("{REPO}/blob/main/blueprints/automation/viceha/{file}");
    let enc: String = src
        .bytes()
        .map(|b| {
            if b.is_ascii_alphanumeric() || b"-_.~".contains(&b) {
                (b as char).to_string()
            } else {
                format!("%{b:02X}")
            }
        })
        .collect();
    format!("https://my.home-assistant.io/redirect/blueprint_import/?blueprint_url={enc}")
}

fn open_url(url: &str) {
    use windows_sys::Win32::UI::Shell::ShellExecuteW;
    let w = |s: &str| {
        s.encode_utf16()
            .chain(std::iter::once(0))
            .collect::<Vec<u16>>()
    };
    let (op, u) = (w("open"), w(url));
    // SAFETY: NUL-terminated wide strings that outlive the call.
    unsafe {
        ShellExecuteW(
            std::ptr::null_mut(),
            op.as_ptr(),
            u.as_ptr(),
            std::ptr::null(),
            std::ptr::null(),
            1,
        );
    }
}

impl eframe::App for App {
    fn ui(&mut self, ui: &mut egui::Ui, _frame: &mut eframe::Frame) {
        let ctx = ui.ctx().clone();
        if self
            .running_checked
            .is_none_or(|t| t.elapsed().as_secs() >= 2)
        {
            self.running = detect::running();
            self.running_checked = Some(Instant::now());
            ctx.request_repaint_after(std::time::Duration::from_secs(2));
        }
        if self.testing && self.test.lock().unwrap().is_some() {
            self.testing = false;
        }

        egui::Panel::left("steps")
            .exact_size(230.0)
            .resizable(false)
            .show_separator_line(false)
            .frame(egui::Frame::new().fill(SIDE).inner_margin(Margin::same(18)))
            .show(ui, |ui| self.sidebar(ui));

        egui::CentralPanel::default()
            .frame(egui::Frame::new().fill(BG).inner_margin(Margin {
                left: 28,
                right: 28,
                top: 24,
                bottom: 18,
            }))
            .show(ui, |ui| {
                egui::ScrollArea::vertical()
                    .auto_shrink([false, false])
                    .show(ui, |ui| {
                        if self.page != Page::Overview {
                            self.update_banner(ui, &ctx);
                        }
                        match self.page {
                            Page::Overview => self.page_overview(ui, &ctx),
                            Page::Game => self.page_game(ui, &ctx),
                            Page::Home => self.page_home(ui, &ctx),
                            Page::Install => self.page_install(ui),
                            Page::Effects => self.page_effects(ui, &ctx),
                        }
                    });
            });
    }
}

impl App {
    fn step_done(&self, p: Page) -> bool {
        match p {
            Page::Game => self.found.is_some(),
            Page::Home => matches!(&*self.test.lock().unwrap(), Some(Ok(_))),
            Page::Install => self
                .found
                .as_ref()
                .is_some_and(|f| install::status(&f.mods).viceha == Some(true)),
            Page::Effects | Page::Overview => false,
        }
    }

    fn sidebar(&mut self, ui: &mut egui::Ui) {
        ui.horizontal(|ui| {
            ui.spacing_mut().item_spacing.x = 0.0;
            ui.label(RichText::new("Vice").size(30.0).strong().color(TEXT));
            ui.label(RichText::new("HA").size(30.0).strong().color(ACCENT));
        });
        ui.label(
            RichText::new("GTA VI  ·  Home Assistant")
                .color(DIM)
                .size(13.0),
        );
        ui.add_space(22.0);
        for (i, (p, title, sub)) in PAGES.iter().enumerate() {
            let on = self.page == *p;
            let done = self.step_done(*p);
            let resp = egui::Frame::new()
                .fill(if on {
                    ACCENT.gamma_multiply(0.14)
                } else {
                    Color32::TRANSPARENT
                })
                .corner_radius(CornerRadius::same(8))
                .inner_margin(Margin::symmetric(10, 8))
                .show(ui, |ui| {
                    ui.set_width(ui.available_width());
                    ui.horizontal(|ui| {
                        let col = if done {
                            GOOD
                        } else if on {
                            ACCENT
                        } else {
                            DIM
                        };
                        let (r, _) =
                            ui.allocate_exact_size(Vec2::splat(26.0), egui::Sense::hover());
                        let c = r.center();
                        ui.painter().circle_stroke(c, 12.0, Stroke::new(1.5, col));
                        if *p == Page::Overview {
                            ui.painter().circle_filled(c, 4.0, col);
                        } else if done {
                            // A drawn tick: the built-in fonts have no check mark.
                            let pts = vec![
                                c + Vec2::new(-5.0, 0.5),
                                c + Vec2::new(-1.5, 4.0),
                                c + Vec2::new(5.5, -4.0),
                            ];
                            ui.painter().line(pts, Stroke::new(2.0, col));
                        } else {
                            let n = format!("{i}");
                            ui.painter().text(
                                c,
                                egui::Align2::CENTER_CENTER,
                                n,
                                egui::FontId::proportional(13.0),
                                col,
                            );
                        }
                        ui.vertical(|ui| {
                            ui.spacing_mut().item_spacing.y = 1.0;
                            ui.label(RichText::new(*title).strong().color(if on {
                                TEXT
                            } else {
                                TEXT.gamma_multiply(0.85)
                            }));
                            ui.label(RichText::new(*sub).small().color(DIM));
                        });
                    });
                })
                .response
                .interact(egui::Sense::click());
            if resp.clicked() {
                self.page = *p;
            }
            if resp.hovered() {
                ui.ctx().set_cursor_icon(egui::CursorIcon::PointingHand);
            }
            ui.add_space(4.0);
        }
        ui.with_layout(egui::Layout::bottom_up(egui::Align::LEFT), |ui| {
            ui.label(
                RichText::new(format!(
                    "ViceHA {VERSION}  ·  ViceHook {}",
                    install::VICEHOOK_VERSION
                ))
                .small()
                .color(DIM),
            );
            let (checking, latest) = match &*self.upd.lock().unwrap() {
                Upd::Checking | Upd::Downloading(_) => (true, false),
                Upd::Latest => (false, true),
                _ => (false, false),
            };
            if checking {
                ui.label(RichText::new("Checking for updates...").small().color(DIM));
            } else if ui
                .link(
                    RichText::new(if latest {
                        "Up to date: check again"
                    } else {
                        "Check for updates"
                    })
                    .small(),
                )
                .clicked()
            {
                let ctx = ui.ctx().clone();
                self.check_update(&ctx);
            }
            if ui.link(RichText::new("ViceHA on GitHub").small()).clicked() {
                open_url(REPO);
            }
        });
    }

    fn next(&mut self, ui: &mut egui::Ui, to: Page, ok: bool) {
        ui.add_space(10.0);
        if primary(ui, "Next", ok) {
            self.page = to;
        }
    }

    fn page_game(&mut self, ui: &mut egui::Ui, ctx: &egui::Context) {
        heading(
            ui,
            "Where is your emulator?",
            "Pick the folder of VODKA, larp, VIctory or darner. ViceHA finds the mods folder from there.",
        );
        card(ui, |ui| {
            ui.horizontal(|ui| {
                let w = (ui.available_width() - 250.0).max(200.0);
                let r = ui.add(
                    egui::TextEdit::singleline(&mut self.path)
                        .hint_text("C:\\Games\\vodka")
                        .desired_width(w),
                );
                if r.lost_focus() && !self.path.trim().is_empty() {
                    let p = PathBuf::from(self.path.trim().trim_matches('"'));
                    self.pick(p);
                }
                if ui.button("Browse…").clicked() {
                    if let Some(p) = rfd::FileDialog::new()
                        .set_title("Pick your emulator's folder")
                        .pick_folder()
                    {
                        self.pick(p);
                    }
                }
                let searching = self.search.lock().unwrap().running;
                if ui
                    .add_enabled(!searching, egui::Button::new("Find it for me"))
                    .clicked()
                {
                    self.start_search(ctx);
                }
            });
            let (running, note, results, done) = {
                let s = self.search.lock().unwrap();
                (s.running, s.note.clone(), s.results.clone(), s.done)
            };
            if running {
                ui.horizontal(|ui| {
                    ui.spinner();
                    ui.label(RichText::new(note).color(DIM));
                });
            }
            if done && results.is_empty() {
                ui.label(
                    RichText::new("No emulator found. Use Browse… to pick its folder.").color(WARN),
                );
            }
            if !results.is_empty() {
                ui.label(RichText::new("Found:").color(DIM));
                for f in results {
                    let txt = format!("{}   {}", f.kind.name(), shown(&f.exe));
                    if ui
                        .selectable_label(self.found.as_ref().is_some_and(|x| x.exe == f.exe), txt)
                        .clicked()
                    {
                        self.pick(f.exe.clone());
                    }
                }
            }
        });
        ui.add_space(8.0);
        if let Some(f) = self.found.clone() {
            card(ui, |ui| {
                ui.horizontal(|ui| {
                    ui.label(RichText::new(f.kind.name()).size(20.0).strong());
                    chip(ui, GOOD, "found");
                });
                egui::Grid::new("found")
                    .num_columns(2)
                    .spacing([16.0, 8.0])
                    .show(ui, |ui| {
                        ui.label(RichText::new("Program").color(DIM));
                        ui.label(shown(&f.exe));
                        ui.end_row();
                        ui.label(RichText::new("Mods folder").color(DIM));
                        ui.horizontal(|ui| {
                            ui.label(shown(&f.mods));
                            if !f.mods.is_dir() {
                                chip(ui, DIM, "made when you install");
                            }
                        });
                        ui.end_row();
                        ui.label(RichText::new("Plugins").color(DIM));
                        match f.loads_vicehook {
                            Some(true) => chip(ui, GOOD, "this emulator loads ViceHook"),
                            Some(false) => chip(ui, WARN, "this build may not load ViceHook"),
                            None => chip(ui, DIM, "unknown"),
                        }
                        ui.end_row();
                    });
                if f.loads_vicehook == Some(false) {
                    ui.label(
                        RichText::new(
                            "This larp build doesn't seem to load plugins from its mods folder. VODKA, LarpCity and newer larp \
                             builds do; for an older one, install Kerosene's loader first (its install.bat does that).",
                        )
                        .color(WARN),
                    );
                }
            });
        } else if !self.path.trim().is_empty() {
            card(ui, |ui| {
                ui.label(
                    RichText::new("No emulator in that folder. Pick the folder with vodka.exe, larp.exe, victory.exe or darner.exe.")
                        .color(WARN),
                );
            });
        }
        let ok = self.found.is_some();
        self.next(ui, Page::Home, ok);
    }

    fn page_home(&mut self, ui: &mut egui::Ui, ctx: &egui::Context) {
        heading(
            ui,
            "Connect to Home Assistant",
            "ViceHA talks to Home Assistant through its MQTT broker (the Mosquitto broker app).",
        );
        card(ui, |ui| {
            egui::Grid::new("mqtt")
                .num_columns(2)
                .spacing([16.0, 10.0])
                .show(ui, |ui| {
                    ui.label("Address");
                    ui.horizontal(|ui| {
                        ui.add(
                            egui::TextEdit::singleline(&mut self.settings.host)
                                .hint_text("homeassistant.local or 192.168.1.10")
                                .desired_width(280.0),
                        );
                        ui.label(RichText::new("Port").color(DIM));
                        ui.add(egui::DragValue::new(&mut self.settings.port).range(1..=65535));
                    });
                    ui.end_row();
                    ui.label("User name");
                    ui.add(
                        egui::TextEdit::singleline(&mut self.settings.username)
                            .desired_width(280.0),
                    );
                    ui.end_row();
                    ui.label("Password");
                    ui.horizontal(|ui| {
                        ui.add(
                            egui::TextEdit::singleline(&mut self.settings.password)
                                .password(!self.show_password)
                                .desired_width(280.0),
                        );
                        ui.checkbox(&mut self.show_password, "show");
                    });
                    ui.end_row();
                });
            ui.label(
                RichText::new(
                    "Best: a Home Assistant user made just for this (Settings > People > Users > Add user). The password is kept in ViceHA.ini.",
                )
                .small()
                .color(DIM),
            );
            ui.horizontal(|ui| {
                if ui
                    .add_enabled(!self.testing, egui::Button::new("Test connection"))
                    .clicked()
                {
                    self.start_test(ctx);
                }
                if self.testing {
                    ui.spinner();
                }
                match &*self.test.lock().unwrap() {
                    Some(Ok(m)) => chip(ui, GOOD, m),
                    Some(Err(m)) => chip(ui, BAD, m),
                    None => {}
                }
            });
        });
        ui.add_space(8.0);
        card(ui, |ui| {
            egui::CollapsingHeader::new(RichText::new("More settings").strong()).show(ui, |ui| {
                egui::Grid::new("more").num_columns(2).spacing([16.0, 10.0]).show(ui, |ui| {
                    ui.label("Device name");
                    ui.add(egui::TextEdit::singleline(&mut self.settings.device_name).desired_width(220.0));
                    ui.end_row();
                    ui.label("Topic");
                    ui.add(egui::TextEdit::singleline(&mut self.settings.topic).desired_width(220.0))
                        .on_hover_text("Change it only for a second PC on the same broker");
                    ui.end_row();
                    ui.label("Discovery prefix");
                    ui.add(egui::TextEdit::singleline(&mut self.settings.discovery_prefix).desired_width(220.0));
                    ui.end_row();
                    ui.label("Debug menu key");
                    egui::ComboBox::from_id_salt("key").selected_text(format!("F{}", self.settings.debug_key)).show_ui(ui, |ui| {
                        for k in 1..=12u8 {
                            ui.selectable_value(&mut self.settings.debug_key, k, format!("F{k}"));
                        }
                    });
                    ui.end_row();
                    ui.label("Read the game every");
                    ui.add(egui::Slider::new(&mut self.settings.update_ms, 50..=1000).suffix(" ms"));
                    ui.end_row();
                    ui.label("Messages in game");
                    ui.checkbox(&mut self.settings.notifications, "show them");
                    ui.end_row();
                    ui.label("New versions");
                    ui.checkbox(&mut self.settings.check_updates, "say so in game and in Home Assistant")
                        .on_hover_text("Once per game start ViceHA asks GitHub for the newest version number. Nothing is downloaded.");
                    ui.end_row();
                    ui.label("Experimental");
                    ui.checkbox(&mut self.settings.experimental, "siren and on-a-bike values");
                    ui.end_row();
                });
            });
        });
        ui.add_space(8.0);
        self.device_card(ui, ctx);
        let tested = matches!(&*self.test.lock().unwrap(), Some(Ok(_)));
        ui.horizontal(|ui| {
            self.next(ui, Page::Install, true);
            if !tested {
                ui.label(
                    RichText::new("You can go on without testing; the game keeps retrying.")
                        .small()
                        .color(DIM),
                );
            }
        });
    }

    fn page_install(&mut self, ui: &mut egui::Ui) {
        heading(
            ui,
            "Install",
            "ViceHook loads plugins into the game; ViceHA is the plugin that talks to Home Assistant.",
        );
        let Some(f) = self.found.clone() else {
            card(ui, |ui| {
                ui.label(RichText::new("Pick your emulator first.").color(WARN));
                if ui.button("Go to Game").clicked() {
                    self.page = Page::Game;
                }
            });
            return;
        };
        let st = install::status(&f.mods);
        card(ui, |ui| {
            ui.label(RichText::new(format!("Into  {}", shown(&f.mods))).color(DIM));
            egui::Grid::new("what")
                .num_columns(3)
                .spacing([16.0, 10.0])
                .show(ui, |ui| {
                    ui.label(RichText::new("ViceHook.dll").strong());
                    let hook = install::hook_state(&f.mods);
                    chip(ui, hook_color(&hook), &hook_text(&hook));
                    match hook {
                        install::Hook::Current => {
                            ui.label("");
                        }
                        install::Hook::Missing => {
                            ui.checkbox(
                                &mut self.install_vicehook,
                                format!("install ViceHook {}", install::VICEHOOK_VERSION),
                            );
                        }
                        _ => {
                            ui.checkbox(
                                &mut self.install_vicehook,
                                format!("replace it with ViceHook {}", install::VICEHOOK_VERSION),
                            )
                            .on_hover_text("The old one goes to the ViceHA-backup folder.");
                        }
                    }
                    ui.end_row();
                    ui.label(RichText::new("ViceHA.asi").strong());
                    match st.viceha {
                        Some(true) => chip(ui, GOOD, "installed"),
                        Some(false) => chip(ui, WARN, "another version: will update"),
                        None => chip(ui, DIM, "not there"),
                    }
                    ui.label("");
                    ui.end_row();
                    ui.label(RichText::new("ViceHA.ini").strong());
                    chip(
                        ui,
                        if st.ini { GOOD } else { DIM },
                        if st.ini {
                            "settings saved"
                        } else {
                            "not there"
                        },
                    );
                    ui.label(RichText::new("your Home Assistant login and settings").color(DIM));
                    ui.end_row();
                });
        });
        ui.add_space(8.0);
        let blocked = !self.running.is_empty();
        if blocked {
            card(ui, |ui| {
                ui.label(
                    RichText::new(format!(
                        "Close {} first: its files can't be changed while it runs.",
                        self.running.join(", ")
                    ))
                    .color(WARN),
                );
            });
        }
        if !f.mods.join("ViceHook.dll").is_file() && !self.install_vicehook {
            ui.label(RichText::new("Without ViceHook nothing loads ViceHA.").color(WARN));
        }
        ui.horizontal(|ui| {
            if primary(ui, if st.viceha.is_some() { "Install / update" } else { "Install" }, !blocked) {
                self.do_install(&f.mods);
            }
            ui.add_space(20.0);
            if ui.add_enabled(!blocked && (st.viceha.is_some() || st.ini), egui::Button::new("Uninstall ViceHA")).clicked() {
                match install::uninstall(&f.mods, self.remove_vicehook_too) {
                    Ok(log) => {
                        self.log = log.into_iter().map(|l| (true, l)).collect();
                        self.outcome = Some(Outcome::Good("Removed. The files are in the ViceHA-backup folder if you want them back.".into()));
                    }
                    Err(e) => {
                        self.log = vec![(false, e.clone())];
                        self.outcome = Some(Outcome::Bad(e));
                    }
                }
            }
            ui.checkbox(&mut self.remove_vicehook_too, "and ViceHook");
        });
        self.outcome_card(ui);
        self.next(ui, Page::Effects, true);
    }

    fn do_install(&mut self, mods: &std::path::Path) {
        let plan = install::Plan {
            mods,
            settings: &self.settings,
            install_vicehook: self.install_vicehook,
        };
        match install::install(&plan) {
            Ok(log) => {
                self.log = log.into_iter().map(|l| (true, l)).collect();
                self.outcome = Some(Outcome::Good(format!(
                    "Done. Start the game: \"ViceHA: connected to Home Assistant\" shows in the corner, ViceHA has a row in the pause menu, and F{} opens the debug menu.",
                    self.settings.debug_key
                )));
            }
            Err((e, log)) => {
                self.log = log.into_iter().map(|l| (true, l)).collect();
                self.log.push((false, e.clone()));
                self.outcome = Some(Outcome::Bad(e));
            }
        }
    }

    fn outcome_card(&self, ui: &mut egui::Ui) {
        if let Some(o) = &self.outcome {
            ui.add_space(6.0);
            card(ui, |ui| {
                match o {
                    Outcome::Good(m) => ui.label(RichText::new(m).color(GOOD).strong()),
                    Outcome::Bad(m) => ui.label(RichText::new(m).color(BAD).strong()),
                };
                for (ok, l) in &self.log {
                    ui.label(
                        RichText::new(format!("{}  {l}", if *ok { "·" } else { "x" }))
                            .small()
                            .color(if *ok { DIM } else { BAD }),
                    );
                }
            });
        }
    }

    /// After setup, and whenever Setup opens on an installed game: one page that says what's out of date and updates
    /// all of it with one button. Setup first (it restarts and carries on), then the game's files, then the blueprint.
    fn page_overview(&mut self, ui: &mut egui::Ui, ctx: &egui::Context) {
        let Some(f) = self.found.clone() else {
            heading(
                ui,
                "Welcome",
                "ViceHA puts GTA VI's game state in Home Assistant, so your lights can play along.",
            );
            card(ui, |ui| {
                ui.label(RichText::new("ViceHA isn't set up yet.").strong());
                ui.label(RichText::new("Start with step 1: pick your emulator.").color(DIM));
                if primary(ui, "Start", true) {
                    self.page = Page::Game;
                }
            });
            return;
        };
        let st = install::status(&f.mods);
        let hook = install::hook_state(&f.mods);
        let blocked = !self.running.is_empty();
        let upd = self.upd.lock().unwrap().clone();
        let setup_old = matches!(upd, Upd::Available(_));
        let plugin_old = st.viceha != Some(true);
        let hook_old = self.install_vicehook && hook != install::Hook::Current;
        let game_old = plugin_old || hook_old;

        // After "Update": the new Setup carries on with the game's files by itself.
        if self.continue_update && !setup_old && !blocked {
            self.continue_update = false;
            if game_old && st.viceha.is_some() {
                self.do_install(&f.mods);
            }
        }

        let all_good = !setup_old && !game_old && self.outcome.is_none();
        heading(
            ui,
            if all_good {
                "Everything is up to date"
            } else {
                "Update ViceHA"
            },
            if all_good {
                "ViceHA, ViceHook and Setup are the newest versions."
            } else {
                "One click updates everything below. Your settings are kept, and replaced files go to a backup folder."
            },
        );

        card(ui, |ui| {
            egui::Grid::new("parts").num_columns(3).spacing([18.0, 12.0]).min_col_width(130.0).show(ui, |ui| {
                // Setup itself.
                ui.label(RichText::new("ViceHA Setup").strong());
                match &upd {
                    Upd::Checking => chip(ui, DIM, "checking for updates..."),
                    Upd::Latest => chip(ui, GOOD, &format!("{VERSION}, up to date")),
                    Upd::Available(r) => chip(ui, WARN, &format!("{VERSION} to {}", r.version)),
                    Upd::Downloading(v) => chip(ui, ACCENT, &format!("downloading {v}...")),
                    Upd::Failed(_) => chip(ui, DIM, &format!("{VERSION} (couldn't check)")),
                }
                ui.label(RichText::new("this program").color(DIM));
                ui.end_row();

                // The plugin.
                ui.label(RichText::new("ViceHA in your game").strong());
                match st.viceha {
                    Some(true) => chip(ui, GOOD, &format!("{VERSION}, up to date")),
                    Some(false) => chip(ui, WARN, &format!("{} to {VERSION}", st.viceha_version.as_deref().unwrap_or("older"))),
                    None => chip(ui, WARN, "not installed"),
                }
                ui.label(RichText::new(format!("{}  ·  {}", f.kind.name(), shown(&f.mods))).small().color(DIM));
                ui.end_row();

                // ViceHook.
                ui.label(RichText::new("ViceHook").strong());
                if hook_old {
                    chip(ui, WARN, &format!("{} to {}", hook_short(&hook), install::VICEHOOK_VERSION));
                } else {
                    chip(ui, hook_color(&hook), &hook_text(&hook));
                }
                match hook {
                    install::Hook::Newer(_) | install::Hook::Other | install::Hook::Older(_) => {
                        ui.checkbox(&mut self.install_vicehook, format!("use ViceHook {}", install::VICEHOOK_VERSION))
                            .on_hover_text(
                                "ViceHA's pause menu row and its newer values need ViceHook 0.28.1. \
                                 Untick to keep the ViceHook you have (another mod may have put it there).",
                            );
                    }
                    _ => {
                        ui.label(RichText::new("loads ViceHA into the game").color(DIM));
                    }
                }
                ui.end_row();
            });
            ui.add_space(4.0);
            if blocked {
                ui.label(
                    RichText::new(format!(
                        "Close {} first: its files can't be changed while it runs.",
                        self.running.join(", ")
                    ))
                    .color(WARN),
                );
            }
            let busy = matches!(upd, Upd::Downloading(_) | Upd::Checking);
            ui.horizontal(|ui| {
                if setup_old {
                    if primary(ui, "Update", !busy) {
                        if let Upd::Available(r) = upd.clone() {
                            self.start_update(r, ctx);
                        }
                    }
                    ui.label(
                        RichText::new(
                            "Setup updates itself first, restarts, then updates your game.",
                        )
                        .small()
                        .color(DIM),
                    );
                } else if game_old {
                    if primary(
                        ui,
                        if st.viceha.is_some() {
                            "Update"
                        } else {
                            "Install"
                        },
                        !blocked,
                    ) {
                        self.do_install(&f.mods);
                    }
                } else if busy {
                    ui.spinner();
                }
            });
        });
        self.outcome_card(ui);
        ui.add_space(4.0);

        // The blueprint: Setup can't see Home Assistant's copy, so this one is a link.
        card(ui, |ui| {
            ui.horizontal(|ui| {
                ui.vertical(|ui| {
                    ui.set_width((ui.available_width() - 290.0).max(200.0));
                    ui.label(RichText::new("Light effects blueprint").strong());
                    ui.label(
                        RichText::new(
                            "After an update, import it again to get the new effects: Home Assistant asks to re-import, and your \
                             automation keeps its settings. The game tells you when one of yours is out of date.",
                        )
                        .small()
                        .color(DIM),
                    );
                });
                if ui.button("Add / update in Home Assistant").clicked() {
                    open_url(&import_url("lights.yaml"));
                }
            });
        });
        ui.add_space(4.0);

        // Less often: the other pages.
        ui.horizontal_wrapped(|ui| {
            ui.label(RichText::new("Also:").small().color(DIM));
            if ui.small_button("MQTT login").clicked() {
                self.page = Page::Home;
            }
            if ui.small_button("Another emulator").clicked() {
                self.page = Page::Game;
            }
            if ui.small_button("Add the device").clicked() {
                self.page = Page::Effects;
            }
            if ui.small_button("More effects").clicked() {
                self.page = Page::Effects;
            }
            if ui.small_button("Uninstall").clicked() {
                self.page = Page::Install;
            }
        });
    }

    fn page_effects(&mut self, ui: &mut egui::Ui, ctx: &egui::Context) {
        heading(
            ui,
            "Effects",
            "Add a blueprint, make an automation from it, pick your lights, done.",
        );
        self.device_card(ui, ctx);
        ui.add_space(4.0);
        let effects = [
            (
                "Light effects (all in one)",
                "Police lights, Wasted, low health, underwater, driving speed, weather and time of day in one automation: \
                 tick the ones you want. The most important one shows, and your lights go back to exactly how they were \
                 when no effect is on any more.",
                "lights.yaml",
            ),
            (
                "Your own actions",
                "Run anything on game started or closed, wanted, lost the police, wasted, respawn, in or out of a car. \
                 Pause the music, turn on a fan, start a gaming scene...",
                "game_events.yaml",
            ),
        ];
        for (title, what, file) in effects {
            card(ui, |ui| {
                ui.horizontal(|ui| {
                    ui.vertical(|ui| {
                        ui.set_width((ui.available_width() - 210.0).max(150.0));
                        ui.label(RichText::new(title).strong().size(17.0));
                        ui.label(RichText::new(what).color(DIM));
                    });
                    if ui.button("Add to Home Assistant").clicked() {
                        open_url(&import_url(file));
                    }
                });
            });
            ui.add_space(4.0);
        }
        ui.label(
            RichText::new(
                "Moving from ViceHA 0.3's single-effect blueprints (police, wasted, ...)? Turn those automations off, or \
                 they and Light effects fight over the same lights. They stay on GitHub for anyone who wants them.",
            )
            .small()
            .color(DIM),
        );
        ui.add_space(4.0);
        card(ui, |ui| {
            ui.label(RichText::new("Try it without playing").strong().size(17.0));
            ui.label(
                RichText::new(format!(
                    "In game, press F{} for ViceHA's debug menu. Turn on Test mode and set any value (3 stars, low health, wasted): \
                     Home Assistant gets it right away, so you can watch your lights react.",
                    self.settings.debug_key
                ))
                .color(DIM),
            );
            ui.horizontal(|ui| {
                if ui.button("Open Home Assistant").clicked() {
                    open_url(&format!("http://{}:8123", self.settings.host.trim()));
                }
                if ui.button("Read the guide").clicked() {
                    open_url(REPO);
                }
            });
        });
    }
}

fn main() -> eframe::Result {
    let options = eframe::NativeOptions {
        viewport: egui::ViewportBuilder::default()
            .with_inner_size([980.0, 700.0])
            .with_min_inner_size([860.0, 600.0])
            .with_title("ViceHA Setup"),
        ..Default::default()
    };
    eframe::run_native(
        "ViceHA Setup",
        options,
        Box::new(|cc| Ok(Box::new(App::new(cc)))),
    )
}
