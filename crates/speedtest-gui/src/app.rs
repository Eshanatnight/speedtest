//! Main GPUI view driving the C++ `speedtest-core` model and runner.

use std::cell::Cell;
use std::rc::Rc;
use std::sync::Arc;
use std::thread;
use std::time::Duration;

use gpui_kit::component::button::{Button, ButtonVariants as _};
use gpui_kit::component::input::{Input, InputState};
use gpui_kit::component::{Sizable as _, Theme, ThemeMode};
use gpui_kit::{
    App, AppContext as _, Bounds, ClipboardItem, Context, Entity, FocusHandle, Focusable as _,
    InteractiveElement as _, IntoElement, KeyDownEvent, MouseMoveEvent, ParentElement as _, Pixels,
    Render, StatefulInteractiveElement as _, Styled as _, Task, Window, div, linear_color_stop,
    linear_gradient, prelude::FluentBuilder as _, px, relative,
};
use speedtest_core::{
    BackendKind, Config, Event, LatencyStats, Model, ModelSnapshot, Phase, Runner, TransferSample,
    TransferStats, compute_bufferbloat_rating, compute_histogram, compute_quality_rating,
    dial_ceiling_mbps, format_axis_ms, format_axis_speed, format_bytes, format_location,
    nice_axis_max, validate_endpoint, version,
};

use crate::charts::{
    TransferChartSpec, latency_chart_canvas, overlay_chart_canvas, speed_dial_canvas,
    transfer_chart_canvas, whisker_bar_canvas,
};
use crate::history::{HistoryEntry, append_history, load_history};
use crate::prefs::{
    GuiPreferences, ThemeChoice, format_csv_export, format_markdown_summary, load_preferences,
    save_preferences, write_export_file,
};
use crate::theme::{Palette, SeriesPalette};

const HISTOGRAM_BINS: usize = 12;
const Y_HEADROOM_FACTOR: f64 = 1.12;
const MIN_PINGS: usize = 1;
const MAX_PINGS: usize = 50;
const MIN_STREAMS: usize = 1;
const MAX_STREAMS: usize = 8;
const MIN_DURATION_S: u64 = 1;
const MAX_DURATION_S: u64 = 60;
const PULSE_TICK: Duration = Duration::from_millis(75);
const COPY_RESET_DELAY: Duration = Duration::from_secs(2);

const PROGRESS_META: f64 = 0.06;
const PROGRESS_PING_START: f64 = 0.08;
const PROGRESS_PING_SPAN: f64 = 0.14;
const PROGRESS_DOWNLOAD_START: f64 = 0.22;
const PROGRESS_DOWNLOAD_SPAN: f64 = 0.39;
const PROGRESS_UPLOAD_START: f64 = 0.61;
const PROGRESS_UPLOAD_SPAN: f64 = 0.39;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum GraphMode {
    Split,
    Overlay,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum SettingsField {
    Pings,
    Streams,
    Duration,
}

struct DialCardSpec<'a> {
    title: &'a str,
    current_mbps: f64,
    peak_mbps: f64,
    avg_mbps: Option<f64>,
    bytes: u64,
    has_value: bool,
    is_active: bool,
    palette: SeriesPalette,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum ChartSlot {
    Download,
    Upload,
}

struct TransferCardSpec<'a> {
    id: &'a str,
    slot: ChartSlot,
    title: &'a str,
    empty_label: &'a str,
    samples: &'a [TransferSample],
    stats: Option<&'a TransferStats>,
    current_mbps: f64,
    elapsed_s: f64,
    is_active: bool,
    palette: SeriesPalette,
}

/// Interactive desktop view for running and visualizing speed tests.
pub struct SpeedTestView {
    theme: Palette,
    prefs: GuiPreferences,
    config: Config,
    model: Model,
    snapshot: ModelSnapshot,
    runner: Arc<Runner>,
    graph_mode: GraphMode,
    show_settings: bool,
    show_history: bool,
    history_entries: Vec<HistoryEntry>,
    dl_hover_frac: Option<f32>,
    ul_hover_frac: Option<f32>,
    dl_bounds: Rc<Cell<Bounds<Pixels>>>,
    ul_bounds: Rc<Cell<Bounds<Pixels>>>,
    endpoint_input: Entity<InputState>,
    endpoint_error: Option<String>,
    status_feedback: Option<String>,
    pulse_frame: u64,
    focus_handle: FocusHandle,
    active_run_id: u64,
    _event_task: Option<Task<()>>,
    _pulse_task: Option<Task<()>>,
    _copy_task: Option<Task<()>>,
}

impl SpeedTestView {
    /// Creates a new view and immediately begins a speed test.
    pub fn new(window: &mut Window, cx: &mut Context<Self>) -> Self {
        let prefs = load_preferences();
        let theme = match prefs.theme {
            ThemeChoice::Dark => Palette::dark(),
            ThemeChoice::Light => Palette::light(),
        };
        let config = prefs.to_config();
        let initial_endpoint = config.endpoint.clone();
        let model = Model::new(&config).expect("initial speedtest model allocation");
        let snapshot = model.snapshot();
        let runner = Arc::new(Runner::new().expect("speedtest runner allocation"));
        let endpoint_input = cx.new(|cx| {
            InputState::new(window, cx)
                .default_value(initial_endpoint)
                .placeholder("https://speed.cloudflare.com")
        });
        let focus_handle = cx.focus_handle();
        focus_handle.focus(window, cx);

        let mut view = Self {
            theme,
            prefs,
            config,
            model,
            snapshot,
            runner,
            graph_mode: GraphMode::Split,
            show_settings: false,
            show_history: false,
            history_entries: load_history(),
            dl_hover_frac: None,
            ul_hover_frac: None,
            dl_bounds: Rc::new(Cell::new(Bounds::default())),
            ul_bounds: Rc::new(Cell::new(Bounds::default())),
            endpoint_input,
            endpoint_error: None,
            status_feedback: None,
            pulse_frame: 0,
            focus_handle,
            active_run_id: 0,
            _event_task: None,
            _pulse_task: None,
            _copy_task: None,
        };
        view.start_pulse_loop(cx);
        view.start_run(cx);
        view
    }

    fn persist_prefs(&mut self) {
        self.prefs.sync_from_config(&self.config);
        save_preferences(&self.prefs);
    }

    fn set_feedback(&mut self, msg: String, cx: &mut Context<Self>) {
        self.status_feedback = Some(msg);
        self._copy_task = Some(cx.spawn(async move |this, cx| {
            cx.background_executor().timer(COPY_RESET_DELAY).await;
            let _ = this.update(cx, |view, cx| {
                view.status_feedback = None;
                cx.notify();
            });
        }));
        cx.notify();
    }

    fn toggle_theme(&mut self, cx: &mut Context<Self>) {
        self.prefs.theme = self.prefs.theme.toggled();
        self.theme = match self.prefs.theme {
            ThemeChoice::Dark => Palette::dark(),
            ThemeChoice::Light => Palette::light(),
        };
        let mode = match self.prefs.theme {
            ThemeChoice::Dark => ThemeMode::Dark,
            ThemeChoice::Light => ThemeMode::Light,
        };
        Theme::change(mode, None, cx);
        self.persist_prefs();
        cx.notify();
    }

    fn cycle_unit(&mut self, cx: &mut Context<Self>) {
        self.prefs.unit = self.prefs.unit.next();
        self.persist_prefs();
        cx.notify();
    }

    fn toggle_privacy(&mut self, cx: &mut Context<Self>) {
        self.prefs.privacy = self.prefs.privacy.toggled();
        self.persist_prefs();
        cx.notify();
    }

    fn set_backend(&mut self, backend: BackendKind, cx: &mut Context<Self>) {
        self.config.backend = backend;
        self.persist_prefs();
        cx.notify();
    }

    fn start_single_phase(&mut self, phase: Phase, cx: &mut Context<Self>) {
        let prev = (
            self.config.run_latency,
            self.config.run_download,
            self.config.run_upload,
        );
        self.config.run_latency = phase == Phase::Ping;
        self.config.run_download = phase == Phase::Download;
        self.config.run_upload = phase == Phase::Upload;
        self.start_run(cx);
        self.config.run_latency = prev.0;
        self.config.run_download = prev.1;
        self.config.run_upload = prev.2;
    }

    /// Cancels any active run (called on window close).
    pub fn cancel_active(&self) {
        self.runner.cancel();
    }

    fn sync_config_from_ui(&mut self, cx: &App) -> bool {
        let raw = self.endpoint_input.read(cx).value().to_string();
        match validate_endpoint(&raw) {
            Ok(normalized) => {
                self.endpoint_error = None;
                self.config.endpoint = normalized;
                true
            }
            Err(err) => {
                self.endpoint_error = Some(err.message().to_owned());
                false
            }
        }
    }

    fn start_run(&mut self, cx: &mut Context<Self>) {
        if !self.sync_config_from_ui(cx) {
            self.show_settings = true;
            cx.notify();
            return;
        }

        // Cancel any previous run immediately; stale events are ignored via `active_run_id`.
        self.runner.cancel();
        self.active_run_id = self.active_run_id.wrapping_add(1);
        let run_id = self.active_run_id;

        if let Err(err) = self.model.reset(&self.config) {
            self.endpoint_error = Some(err.message().to_owned());
            self.show_settings = true;
            cx.notify();
            return;
        }
        self.snapshot = self.model.snapshot();

        let (tx, rx) = async_channel::unbounded::<Event>();
        let runner = Arc::clone(&self.runner);
        let cfg = self.config.clone();

        thread::spawn(move || {
            let result = runner.run(&cfg, |event| {
                let _ = tx.send_blocking(event);
            });
            if let Err(err) = result {
                let _ = tx.send_blocking(Event::Failed(err));
            }
        });

        self._event_task = Some(cx.spawn(async move |this, cx| {
            while let Ok(event) = rx.recv().await {
                let should_continue = this
                    .update(cx, |view, cx| {
                        if view.active_run_id != run_id {
                            return false;
                        }
                        view.model.apply(&event);
                        view.snapshot = view.model.snapshot();
                        if matches!(event, Event::Finished) {
                            append_history(&view.snapshot);
                            view.history_entries = load_history();
                        }
                        cx.notify();
                        true
                    })
                    .unwrap_or(false);
                if !should_continue {
                    break;
                }
            }
        }));

        cx.notify();
    }

    fn cancel_run(&mut self, cx: &mut Context<Self>) {
        if self.snapshot.phase.is_running() {
            self.runner.cancel();
            cx.notify();
        }
    }

    fn start_pulse_loop(&mut self, cx: &mut Context<Self>) {
        self._pulse_task = Some(cx.spawn(async move |this, cx| {
            loop {
                cx.background_executor().timer(PULSE_TICK).await;
                let keep_going = this
                    .update(cx, |view, cx| {
                        if view.snapshot.phase.is_running() {
                            view.pulse_frame = view.pulse_frame.wrapping_add(1);
                            cx.notify();
                        }
                    })
                    .is_ok();
                if !keep_going {
                    break;
                }
            }
        }));
    }

    fn toggle_graph_mode(&mut self, cx: &mut Context<Self>) {
        self.graph_mode = match self.graph_mode {
            GraphMode::Split => GraphMode::Overlay,
            GraphMode::Overlay => GraphMode::Split,
        };
        cx.notify();
    }

    fn apply_preset_quick(&mut self, cx: &mut Context<Self>) {
        self.config = Config::quick(self.config.endpoint.clone());
        self.persist_prefs();
        cx.notify();
    }

    fn apply_preset_standard(&mut self, cx: &mut Context<Self>) {
        let endpoint = self.config.endpoint.clone();
        let backend = self.config.backend;
        self.config = Config {
            endpoint,
            backend,
            ..Config::new()
        };
        self.persist_prefs();
        cx.notify();
    }

    fn apply_preset_thorough(&mut self, cx: &mut Context<Self>) {
        self.config.ping_count = 20;
        self.config.stream_count = 6;
        self.config.phase_duration = Duration::from_secs(12);
        self.persist_prefs();
        cx.notify();
    }

    fn adjust_field(&mut self, field: SettingsField, delta: isize, cx: &mut Context<Self>) {
        match field {
            SettingsField::Pings => {
                self.config.ping_count = self
                    .config
                    .ping_count
                    .saturating_add_signed(delta)
                    .clamp(MIN_PINGS, MAX_PINGS);
            }
            SettingsField::Streams => {
                self.config.stream_count = self
                    .config
                    .stream_count
                    .saturating_add_signed(delta)
                    .clamp(MIN_STREAMS, MAX_STREAMS);
            }
            SettingsField::Duration => {
                let cur = self.config.phase_duration.as_secs();
                let next = cur
                    .saturating_add_signed(i64::try_from(delta).unwrap_or(0))
                    .clamp(MIN_DURATION_S, MAX_DURATION_S);
                self.config.phase_duration = Duration::from_secs(next);
            }
        }
        self.persist_prefs();
        cx.notify();
    }

    fn copy_json(&mut self, cx: &mut Context<Self>) {
        let json = self.model.to_json();
        cx.write_to_clipboard(ClipboardItem::new_string(json));
        self.set_feedback("Copied JSON ✓".to_owned(), cx);
    }

    fn copy_markdown(&mut self, cx: &mut Context<Self>) {
        let md = format_markdown_summary(&self.snapshot, self.prefs.unit, self.prefs.privacy);
        cx.write_to_clipboard(ClipboardItem::new_string(md));
        self.set_feedback("Copied Markdown ✓".to_owned(), cx);
    }

    fn save_json(&mut self, cx: &mut Context<Self>) {
        let json = self.model.to_json();
        let msg = match write_export_file("json", &json) {
            Ok(path) => format!(
                "Saved {}",
                path.file_name().and_then(|n| n.to_str()).unwrap_or("JSON")
            ),
            Err(err) => err,
        };
        self.set_feedback(msg, cx);
    }

    fn save_csv(&mut self, cx: &mut Context<Self>) {
        let csv = format_csv_export(&self.snapshot, self.prefs.privacy);
        let msg = match write_export_file("csv", &csv) {
            Ok(path) => format!(
                "Saved {}",
                path.file_name().and_then(|n| n.to_str()).unwrap_or("CSV")
            ),
            Err(err) => err,
        };
        self.set_feedback(msg, cx);
    }

    fn handle_key_down(
        &mut self,
        event: &KeyDownEvent,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        if self
            .endpoint_input
            .read(cx)
            .focus_handle(cx)
            .is_focused(window)
        {
            if event.keystroke.key == "escape" {
                self.focus_handle.focus(window, cx);
                cx.notify();
            } else if event.keystroke.key == "enter" {
                self.focus_handle.focus(window, cx);
                self.start_run(cx);
            }
            return;
        }

        match event.keystroke.key.as_str() {
            "r" | "enter" => self.start_run(cx),
            "g" | "tab" => self.toggle_graph_mode(cx),
            "escape" => {
                if self.snapshot.phase.is_running() {
                    self.cancel_run(cx);
                } else if self.show_settings {
                    self.show_settings = false;
                    cx.notify();
                }
            }
            "s" => {
                self.show_settings = !self.show_settings;
                cx.notify();
            }
            "h" => {
                self.show_history = !self.show_history;
                if self.show_history {
                    self.history_entries = load_history();
                }
                cx.notify();
            }
            _ => {}
        }
    }

    fn pulse_phase(&self) -> f32 {
        ((self.pulse_frame as f32 * 0.22).sin() + 1.0) * 0.5
    }

    fn overall_progress(&self) -> f64 {
        let s = &self.snapshot;
        match s.phase {
            Phase::Idle => 0.0,
            Phase::Metadata => PROGRESS_META,
            Phase::Ping => {
                let frac = if s.pings_total == 0 {
                    0.0
                } else {
                    (s.pings_sent as f64 / s.pings_total as f64).clamp(0.0, 1.0)
                };
                PROGRESS_PING_START + frac * PROGRESS_PING_SPAN
            }
            Phase::Download => {
                PROGRESS_DOWNLOAD_START
                    + s.download_progress.clamp(0.0, 1.0) * PROGRESS_DOWNLOAD_SPAN
            }
            Phase::Upload => {
                PROGRESS_UPLOAD_START + s.upload_progress.clamp(0.0, 1.0) * PROGRESS_UPLOAD_SPAN
            }
            Phase::Complete => 1.0,
            Phase::Failed | Phase::Cancelled => (PROGRESS_DOWNLOAD_START
                + s.download_progress * PROGRESS_DOWNLOAD_SPAN
                + s.upload_progress * PROGRESS_UPLOAD_SPAN)
                .clamp(0.0, 1.0),
            _ => 0.0,
        }
    }

    fn render_header(&self, cx: &mut Context<Self>) -> impl IntoElement {
        let t = self.theme;
        let phase = self.snapshot.phase;
        let running = phase.is_running();
        let status_col = t.phase_color(phase);
        let status_dot = if running {
            "◉"
        } else if phase == Phase::Complete {
            "✓"
        } else if phase == Phase::Failed {
            "✗"
        } else {
            "•"
        };

        div()
            .flex()
            .items_center()
            .justify_between()
            .gap_3()
            .child(
                div()
                    .flex()
                    .items_center()
                    .gap_3()
                    .child(
                        div()
                            .flex()
                            .items_baseline()
                            .gap_2()
                            .child(
                                div()
                                    .text_xl()
                                    .font_weight(gpui_kit::FontWeight::BOLD)
                                    .text_color(t.text)
                                    .child("speedtest"),
                            )
                            .child(
                                div()
                                    .text_xs()
                                    .text_color(t.text_dim)
                                    .child(format!("v{}", version())),
                            ),
                    )
                    .child(
                        div()
                            .flex()
                            .items_center()
                            .gap_1p5()
                            .px_2p5()
                            .py_1()
                            .rounded_full()
                            .bg(status_col.alpha(0.14))
                            .border_1()
                            .border_color(status_col.alpha(0.35))
                            .text_xs()
                            .font_weight(gpui_kit::FontWeight::SEMIBOLD)
                            .text_color(status_col)
                            .child(status_dot)
                            .child(phase.label()),
                    ),
            )
            .child(
                div()
                    .flex()
                    .items_center()
                    .gap_2()
                    .child(
                        Button::new("btn-theme")
                            .ghost()
                            .small()
                            .label(self.prefs.theme.toggle_label())
                            .on_click(cx.listener(|this, _, _, cx| this.toggle_theme(cx))),
                    )
                    .child(
                        Button::new("btn-unit")
                            .ghost()
                            .small()
                            .label(self.prefs.unit.label())
                            .on_click(cx.listener(|this, _, _, cx| this.cycle_unit(cx))),
                    )
                    .child(
                        Button::new("btn-privacy")
                            .ghost()
                            .small()
                            .label(if self.prefs.privacy.is_redacted() {
                                "Show IP"
                            } else {
                                "Hide IP"
                            })
                            .on_click(cx.listener(|this, _, _, cx| this.toggle_privacy(cx))),
                    )
                    .child(
                        Button::new("btn-history")
                            .ghost()
                            .small()
                            .label(if self.show_history {
                                "Hide History"
                            } else {
                                "History"
                            })
                            .on_click(cx.listener(|this, _, _, cx| {
                                this.show_history = !this.show_history;
                                if this.show_history {
                                    this.history_entries = load_history();
                                }
                                cx.notify();
                            })),
                    )
                    .child(
                        Button::new("btn-settings")
                            .ghost()
                            .small()
                            .label(if self.show_settings {
                                "Hide Settings"
                            } else {
                                "Settings"
                            })
                            .on_click(cx.listener(|this, _, _, cx| {
                                this.show_settings = !this.show_settings;
                                cx.notify();
                            })),
                    )
                    .child(
                        Button::new("btn-copy-json")
                            .ghost()
                            .small()
                            .label(self.status_feedback.as_deref().unwrap_or("Copy JSON"))
                            .on_click(cx.listener(|this, _, _, cx| this.copy_json(cx))),
                    )
                    .child(
                        Button::new("btn-copy-md")
                            .ghost()
                            .small()
                            .label("Copy MD")
                            .on_click(cx.listener(|this, _, _, cx| this.copy_markdown(cx))),
                    )
                    .when(running, |this| {
                        this.child(
                            Button::new("btn-cancel")
                                .danger()
                                .small()
                                .label("Cancel")
                                .on_click(cx.listener(|this, _, _, cx| this.cancel_run(cx))),
                        )
                    })
                    .child(
                        Button::new("btn-rerun")
                            .primary()
                            .small()
                            .label(if running { "Restart" } else { "Run Test" })
                            .on_click(cx.listener(|this, _, _, cx| this.start_run(cx))),
                    ),
            )
    }

    fn render_stepper(&self) -> impl IntoElement {
        let t = self.theme;
        let s = &self.snapshot;
        let rank = phase_rank(s.phase);
        let prog = self.overall_progress() as f32;
        let grad = match s.phase {
            Phase::Upload => linear_gradient(
                90.0,
                linear_color_stop(t.upload.start, 0.0),
                linear_color_stop(t.upload.end, 1.0),
            ),
            Phase::Ping => linear_gradient(
                90.0,
                linear_color_stop(t.ping_fast, 0.0),
                linear_color_stop(t.ping_mid, 1.0),
            ),
            Phase::Failed => linear_gradient(
                90.0,
                linear_color_stop(t.bad, 0.0),
                linear_color_stop(t.ping_high, 1.0),
            ),
            _ => linear_gradient(
                90.0,
                linear_color_stop(t.download.start, 0.0),
                linear_color_stop(t.download.end, 1.0),
            ),
        };

        let steps = [
            (1, "Meta"),
            (2, "Ping"),
            (3, "Download"),
            (4, "Upload"),
            (5, "Done"),
        ];
        let step_done = |step_r: i32| -> bool {
            if rank > step_r || rank == 5 {
                return true;
            }
            if rank < 0 {
                return match step_r {
                    1 => !s.metadata.ip.is_empty(),
                    2 => s.pings_sent > 0,
                    3 => !s.download_samples.is_empty() || s.download.is_some(),
                    4 => !s.upload_samples.is_empty() || s.upload.is_some(),
                    _ => false,
                };
            }
            false
        };

        div()
            .flex()
            .items_center()
            .gap_4()
            .child(
                div()
                    .flex()
                    .items_center()
                    .gap_2()
                    .children(steps.into_iter().enumerate().map(|(i, (r, label))| {
                        let done = step_done(r);
                        let active = rank == r;
                        let col = if done {
                            t.ok
                        } else if active {
                            t.phase_color(s.phase)
                        } else {
                            t.text_dim
                        };
                        let glyph = if done {
                            "●"
                        } else if active {
                            "◉"
                        } else {
                            "○"
                        };
                        div()
                            .flex()
                            .items_center()
                            .gap_2()
                            .when(i > 0, |el| {
                                el.child(div().text_xs().text_color(t.text_dim).child("›"))
                            })
                            .child(
                                div()
                                    .flex()
                                    .items_center()
                                    .gap_1()
                                    .text_xs()
                                    .font_weight(if active {
                                        gpui_kit::FontWeight::BOLD
                                    } else {
                                        gpui_kit::FontWeight::MEDIUM
                                    })
                                    .text_color(col)
                                    .child(glyph)
                                    .child(label),
                            )
                    })),
            )
            .child(
                div()
                    .flex_1()
                    .h(px(6.0))
                    .rounded_full()
                    .bg(t.track)
                    .overflow_hidden()
                    .child(
                        div()
                            .h_full()
                            .w(relative(prog.clamp(0.0, 1.0)))
                            .rounded_full()
                            .bg(grad),
                    ),
            )
            .child(
                div()
                    .w(px(40.0))
                    .text_right()
                    .text_xs()
                    .font_weight(gpui_kit::FontWeight::SEMIBOLD)
                    .text_color(t.text_muted)
                    .child(format!("{:3.0}%", prog * 100.0)),
            )
    }

    fn render_settings_bar(&self, cx: &mut Context<Self>) -> impl IntoElement {
        let t = self.theme;
        let is_quick = self.config.ping_count == 5
            && self.config.stream_count == 2
            && self.config.phase_duration == Duration::from_secs(4);
        let is_std = self.config.ping_count == 10
            && self.config.stream_count == 4
            && self.config.phase_duration == Duration::from_secs(8);

        let stepper =
            |id: &str, label: &str, value: String, field: SettingsField, cx: &mut Context<Self>| {
                div()
                    .flex()
                    .items_center()
                    .gap_1p5()
                    .child(
                        div()
                            .text_xs()
                            .text_color(t.text_muted)
                            .child(label.to_owned()),
                    )
                    .child(
                        Button::new(format!("{id}-dec"))
                            .ghost()
                            .xsmall()
                            .label("−")
                            .on_click(
                                cx.listener(move |this, _, _, cx| this.adjust_field(field, -1, cx)),
                            ),
                    )
                    .child(
                        div()
                            .min_w(px(30.0))
                            .text_center()
                            .text_xs()
                            .font_weight(gpui_kit::FontWeight::SEMIBOLD)
                            .text_color(t.text)
                            .child(value),
                    )
                    .child(
                        Button::new(format!("{id}-inc"))
                            .ghost()
                            .xsmall()
                            .label("+")
                            .on_click(
                                cx.listener(move |this, _, _, cx| this.adjust_field(field, 1, cx)),
                            ),
                    )
            };

        div()
            .flex()
            .flex_col()
            .gap_2()
            .p_3()
            .rounded_xl()
            .bg(t.surface_elevated)
            .border_1()
            .border_color(if self.endpoint_error.is_some() {
                t.bad.alpha(0.6)
            } else {
                t.border
            })
            .child(
                div()
                    .flex()
                    .items_center()
                    .gap_4()
                    .flex_wrap()
                    .child(
                        div()
                            .flex()
                            .items_center()
                            .gap_1p5()
                            .child(div().text_xs().text_color(t.text_muted).child("Preset"))
                            .child(
                                Button::new("preset-std")
                                    .with_variant(if is_std {
                                        gpui_kit::component::button::ButtonVariant::Secondary
                                    } else {
                                        gpui_kit::component::button::ButtonVariant::Ghost
                                    })
                                    .xsmall()
                                    .label("Standard")
                                    .on_click(
                                        cx.listener(|this, _, _, cx| {
                                            this.apply_preset_standard(cx)
                                        }),
                                    ),
                            )
                            .child(
                                Button::new("preset-quick")
                                    .with_variant(if is_quick {
                                        gpui_kit::component::button::ButtonVariant::Secondary
                                    } else {
                                        gpui_kit::component::button::ButtonVariant::Ghost
                                    })
                                    .xsmall()
                                    .label("Quick")
                                    .on_click(
                                        cx.listener(|this, _, _, cx| this.apply_preset_quick(cx)),
                                    ),
                            )
                            .child(
                                Button::new("preset-thorough")
                                    .ghost()
                                    .xsmall()
                                    .label("Thorough")
                                    .on_click(
                                        cx.listener(|this, _, _, cx| {
                                            this.apply_preset_thorough(cx)
                                        }),
                                    ),
                            ),
                    )
                    .child(
                        div()
                            .flex()
                            .items_center()
                            .gap_1()
                            .child(div().text_xs().text_color(t.text_muted).child("Backend"))
                            .child(
                                Button::new("backend-cf")
                                    .with_variant(
                                        if self.config.backend == BackendKind::Cloudflare {
                                            gpui_kit::component::button::ButtonVariant::Secondary
                                        } else {
                                            gpui_kit::component::button::ButtonVariant::Ghost
                                        },
                                    )
                                    .xsmall()
                                    .label("CF")
                                    .on_click(cx.listener(|this, _, _, cx| {
                                        this.set_backend(BackendKind::Cloudflare, cx)
                                    })),
                            )
                            .child(
                                Button::new("backend-ls")
                                    .with_variant(
                                        if self.config.backend == BackendKind::LibreSpeed {
                                            gpui_kit::component::button::ButtonVariant::Secondary
                                        } else {
                                            gpui_kit::component::button::ButtonVariant::Ghost
                                        },
                                    )
                                    .xsmall()
                                    .label("Libre")
                                    .on_click(cx.listener(|this, _, _, cx| {
                                        this.set_backend(BackendKind::LibreSpeed, cx)
                                    })),
                            )
                            .child(
                                Button::new("backend-gen")
                                    .with_variant(if self.config.backend == BackendKind::Generic {
                                        gpui_kit::component::button::ButtonVariant::Secondary
                                    } else {
                                        gpui_kit::component::button::ButtonVariant::Ghost
                                    })
                                    .xsmall()
                                    .label("Generic")
                                    .on_click(cx.listener(|this, _, _, cx| {
                                        this.set_backend(BackendKind::Generic, cx)
                                    })),
                            ),
                    )
                    .child(
                        div()
                            .flex()
                            .items_center()
                            .gap_1()
                            .child(
                                Button::new("run-ping-only")
                                    .ghost()
                                    .xsmall()
                                    .label("Ping Only")
                                    .on_click(cx.listener(|this, _, _, cx| {
                                        this.start_single_phase(Phase::Ping, cx)
                                    })),
                            )
                            .child(
                                Button::new("run-dl-only")
                                    .ghost()
                                    .xsmall()
                                    .label("DL Only")
                                    .on_click(cx.listener(|this, _, _, cx| {
                                        this.start_single_phase(Phase::Download, cx)
                                    })),
                            )
                            .child(
                                Button::new("run-ul-only")
                                    .ghost()
                                    .xsmall()
                                    .label("UL Only")
                                    .on_click(cx.listener(|this, _, _, cx| {
                                        this.start_single_phase(Phase::Upload, cx)
                                    })),
                            )
                            .child(
                                Button::new("save-json")
                                    .ghost()
                                    .xsmall()
                                    .label("Save JSON")
                                    .on_click(cx.listener(|this, _, _, cx| this.save_json(cx))),
                            )
                            .child(
                                Button::new("save-csv")
                                    .ghost()
                                    .xsmall()
                                    .label("Save CSV")
                                    .on_click(cx.listener(|this, _, _, cx| this.save_csv(cx))),
                            ),
                    )
                    .child(
                        div()
                            .flex()
                            .items_center()
                            .gap_2()
                            .flex_1()
                            .min_w(px(220.0))
                            .child(div().text_xs().text_color(t.text_muted).child("Endpoint"))
                            .child(Input::new(&self.endpoint_input).small().flex_1()),
                    )
                    .child(stepper(
                        "pings",
                        "Pings",
                        format!("{}", self.config.ping_count),
                        SettingsField::Pings,
                        cx,
                    ))
                    .child(stepper(
                        "streams",
                        "Streams",
                        format!("{}", self.config.stream_count),
                        SettingsField::Streams,
                        cx,
                    ))
                    .child(stepper(
                        "duration",
                        "Duration",
                        format!("{}s", self.config.phase_duration.as_secs()),
                        SettingsField::Duration,
                        cx,
                    )),
            )
            .when_some(self.endpoint_error.clone(), |el, msg| {
                el.child(div().text_xs().text_color(t.bad).child(msg))
            })
    }

    fn render_dial_card(&self, spec: DialCardSpec<'_>) -> impl IntoElement {
        let DialCardSpec {
            title,
            current_mbps,
            peak_mbps,
            avg_mbps,
            bytes,
            has_value,
            is_active,
            palette,
        } = spec;
        let t = self.theme;
        let ceiling = dial_ceiling_mbps(current_mbps.max(peak_mbps));
        let headline = if has_value {
            self.prefs.unit.format_speed(current_mbps)
        } else {
            "—".to_owned()
        };
        let avg_text = avg_mbps
            .map(|a| format!("avg {}", self.prefs.unit.format_speed(a)))
            .unwrap_or_else(|| "avg —".to_owned());
        let peak_text = if peak_mbps > 0.0 {
            format!("pk {}", format_axis_speed(peak_mbps))
        } else {
            "pk —".to_owned()
        };

        let dot = if is_active {
            "◉"
        } else if has_value {
            "●"
        } else {
            "○"
        };

        card(
            t,
            if is_active {
                palette.border_active
            } else {
                t.border
            },
        )
        .flex_1()
        .flex()
        .flex_col()
        .gap_1()
        .p_3p5()
        .child(
            div()
                .flex()
                .items_center()
                .justify_between()
                .child(
                    div()
                        .flex()
                        .items_center()
                        .gap_1p5()
                        .child(div().text_xs().text_color(palette.mid).child(dot))
                        .child(
                            div()
                                .text_xs()
                                .font_weight(gpui_kit::FontWeight::BOLD)
                                .text_color(palette.mid)
                                .child(title.to_owned()),
                        ),
                )
                .child(
                    div()
                        .text_xs()
                        .text_color(t.text_dim)
                        .child(format!("{peak_text}  ·  {}", format_bytes(bytes))),
                ),
        )
        .child(
            div()
                .h(px(116.0))
                .w_full()
                .relative()
                .child(speed_dial_canvas(
                    current_mbps,
                    peak_mbps,
                    ceiling,
                    palette,
                    t,
                    is_active,
                    self.pulse_phase(),
                ))
                .child(
                    div()
                        .absolute()
                        .left_0()
                        .right_0()
                        .bottom(px(8.0))
                        .flex()
                        .flex_col()
                        .items_center()
                        .child(
                            div()
                                .text_2xl()
                                .font_weight(gpui_kit::FontWeight::BOLD)
                                .text_color(if has_value { t.text } else { t.text_dim })
                                .child(headline),
                        )
                        .child(div().text_xs().text_color(t.text_muted).child(avg_text)),
                ),
        )
        .child(
            div()
                .flex()
                .justify_between()
                .text_xs()
                .text_color(t.text_dim)
                .px_2()
                .child("0")
                .child(format_axis_speed(ceiling * 0.5))
                .child(format_axis_speed(ceiling)),
        )
    }

    fn render_connection_card(&self) -> impl IntoElement {
        let t = self.theme;
        let s = &self.snapshot;
        let rating =
            compute_quality_rating(s.latency.as_ref(), s.download.as_ref(), s.upload.as_ref());

        let kv = |label: &str, value: String, color: gpui_kit::Hsla| {
            div()
                .flex()
                .items_center()
                .justify_between()
                .gap_3()
                .child(
                    div()
                        .text_xs()
                        .text_color(t.text_dim)
                        .child(label.to_owned()),
                )
                .child(
                    div()
                        .text_xs()
                        .font_weight(gpui_kit::FontWeight::MEDIUM)
                        .text_color(color)
                        .truncate()
                        .child(value),
                )
        };

        let ip = if self.prefs.privacy.is_redacted() {
            "redacted".to_owned()
        } else if s.metadata.ip.is_empty() {
            "discovering...".to_owned()
        } else {
            s.metadata.ip.clone()
        };
        let isp = if self.prefs.privacy.is_redacted() {
            "redacted".to_owned()
        } else if s.metadata.isp.is_empty() {
            "—".to_owned()
        } else {
            s.metadata.isp.clone()
        };
        let bloat = compute_bufferbloat_rating(
            s.latency.as_ref(),
            s.download_loaded_latency.as_ref(),
            s.upload_loaded_latency.as_ref(),
        );
        let proto = if s.metadata.http_version.is_empty() {
            "—".to_owned()
        } else {
            format!(
                "{} · dns {:.0}ms · tls {:.0}ms",
                s.metadata.http_version, s.metadata.dns_ms, s.metadata.tls_handshake_ms
            )
        };
        let loc = format_location(&s.metadata);
        let cfg_text = format!(
            "{}× streams · {}s · {} pings",
            s.stream_count, s.phase_duration_s, s.pings_total
        );

        card(
            t,
            if s.phase == Phase::Metadata {
                t.download.end.alpha(0.65)
            } else {
                t.border
            },
        )
        .w(px(270.0))
        .flex()
        .flex_col()
        .justify_between()
        .p_3p5()
        .gap_2()
        .child(
            div()
                .flex()
                .items_center()
                .justify_between()
                .child(
                    div()
                        .text_xs()
                        .font_weight(gpui_kit::FontWeight::BOLD)
                        .text_color(t.download.end)
                        .child("CONNECTION"),
                )
                .when_some(rating, |el, r| {
                    let gcol = t.grade_color(r.grade);
                    el.child(
                        div()
                            .px_2()
                            .py_0p5()
                            .rounded_full()
                            .bg(gcol.alpha(0.16))
                            .border_1()
                            .border_color(gcol.alpha(0.45))
                            .text_xs()
                            .font_weight(gpui_kit::FontWeight::BOLD)
                            .text_color(gcol)
                            .child(format!("{} · {}", r.grade, r.label)),
                    )
                }),
        )
        .child(
            div()
                .flex()
                .flex_col()
                .gap_1p5()
                .child(kv("IP", ip, t.text))
                .child(kv("ISP", isp, t.text))
                .child(kv("Location", loc, t.text))
                .child(kv("Proto", proto, t.text_muted))
                .when_some(bloat, |el, b| {
                    let bcol = t.grade_color(b.grade);
                    el.child(kv(
                        "Bloat",
                        format!("{} (+{:.1} ms)", b.grade, b.delta_ms),
                        bcol,
                    ))
                })
                .child(kv("Config", cfg_text, t.text_muted)),
        )
        .child(
            div()
                .pt_2()
                .border_t_1()
                .border_color(t.border_subtle)
                .flex()
                .items_center()
                .justify_between()
                .text_xs()
                .child(
                    div()
                        .flex()
                        .gap_1()
                        .child(div().text_color(t.download.mid).child("↓"))
                        .child(
                            div()
                                .text_color(t.text)
                                .child(format_bytes(s.download_bytes)),
                        ),
                )
                .child(
                    div()
                        .flex()
                        .gap_1()
                        .child(div().text_color(t.upload.mid).child("↑"))
                        .child(div().text_color(t.text).child(format_bytes(s.upload_bytes))),
                ),
        )
    }

    fn render_transfer_card(
        &self,
        spec: TransferCardSpec<'_>,
        cx: &mut Context<Self>,
    ) -> impl IntoElement {
        let TransferCardSpec {
            id,
            slot,
            title,
            empty_label,
            samples,
            stats,
            current_mbps,
            elapsed_s,
            is_active,
            palette,
        } = spec;
        let t = self.theme;
        let hover_frac = match slot {
            ChartSlot::Download => self.dl_hover_frac,
            ChartSlot::Upload => self.ul_hover_frac,
        };
        let bounds_slot = match slot {
            ChartSlot::Download => Rc::clone(&self.dl_bounds),
            ChartSlot::Upload => Rc::clone(&self.ul_bounds),
        };
        let sample_peak = samples
            .iter()
            .map(|s| s.mbps.max(0.0))
            .fold(0.0_f64, f64::max);
        let peak = sample_peak
            .max(current_mbps)
            .max(stats.map_or(0.0, |st| st.peak_mbps));
        let y_max = nice_axis_max(peak * Y_HEADROOM_FACTOR);
        let x_max_s = (self.snapshot.phase_duration_s as f64)
            .max(elapsed_s)
            .max(1.0);
        let headline = if is_active {
            self.prefs.unit.format_speed(current_mbps)
        } else if let Some(st) = stats {
            self.prefs.unit.format_speed(st.mbps)
        } else {
            String::new()
        };
        let hover_text = hover_frac.and_then(|frac| {
            let target_s = f64::from(frac) * x_max_s;
            samples
                .iter()
                .min_by(|a, b| {
                    (a.elapsed_s - target_s)
                        .abs()
                        .total_cmp(&(b.elapsed_s - target_s).abs())
                })
                .map(|s| {
                    format!(
                        "{:.1}s · {} · {}",
                        s.elapsed_s,
                        self.prefs.unit.format_speed(s.mbps),
                        format_bytes(s.bytes)
                    )
                })
        });
        let bounds_for_move = Rc::clone(&bounds_slot);

        card(
            t,
            if is_active {
                palette.border_active
            } else {
                t.border
            },
        )
        .flex_1()
        .flex()
        .flex_col()
        .p_3p5()
        .gap_2()
        .child(
            div()
                .flex()
                .items_center()
                .justify_between()
                .child(
                    div()
                        .flex()
                        .items_center()
                        .gap_2()
                        .child(
                            div()
                                .text_xs()
                                .font_weight(gpui_kit::FontWeight::BOLD)
                                .text_color(palette.mid)
                                .child(title.to_owned()),
                        )
                        .when(!headline.is_empty(), |el| {
                            el.child(
                                div()
                                    .text_xs()
                                    .font_weight(gpui_kit::FontWeight::BOLD)
                                    .text_color(t.text)
                                    .child(headline),
                            )
                        })
                        .when_some(hover_text, |el, txt| {
                            el.child(
                                div()
                                    .px_1p5()
                                    .py_0p5()
                                    .rounded_sm()
                                    .bg(t.surface_elevated)
                                    .border_1()
                                    .border_color(t.border)
                                    .text_xs()
                                    .text_color(t.text_muted)
                                    .child(txt),
                            )
                        }),
                )
                .when_some(stats, |el, st| {
                    el.child(div().text_xs().text_color(t.text_dim).child(format!(
                        "{} in {:.1}s",
                        format_bytes(st.bytes),
                        st.elapsed_s
                    )))
                }),
        )
        .child(
            div()
                .flex()
                .flex_1()
                .min_h(px(140.0))
                .gap_2()
                .child(render_y_axis(y_max, true, t))
                .child(
                    div()
                        .id(id.to_owned())
                        .flex_1()
                        .relative()
                        .on_hover(cx.listener(move |this, hovered: &bool, _, cx| {
                            if !*hovered {
                                match slot {
                                    ChartSlot::Download => this.dl_hover_frac = None,
                                    ChartSlot::Upload => this.ul_hover_frac = None,
                                }
                                cx.notify();
                            }
                        }))
                        .on_mouse_move(cx.listener(move |this, ev: &MouseMoveEvent, _, cx| {
                            let b = bounds_for_move.get();
                            let w = f32::from(b.size.width);
                            if w > 1.0 {
                                let frac = ((f32::from(ev.position.x) - f32::from(b.origin.x)) / w)
                                    .clamp(0.0, 1.0);
                                match slot {
                                    ChartSlot::Download => this.dl_hover_frac = Some(frac),
                                    ChartSlot::Upload => this.ul_hover_frac = Some(frac),
                                }
                                cx.notify();
                            }
                        }))
                        .child(transfer_chart_canvas(TransferChartSpec {
                            samples: samples.to_vec(),
                            y_max,
                            x_max_s,
                            avg_mbps: stats.map_or(0.0, |st| st.mbps),
                            palette,
                            theme: t,
                            is_active,
                            pulse_phase: self.pulse_phase(),
                            hover_frac,
                            bounds_slot: Some(bounds_slot),
                        }))
                        .when(samples.is_empty(), |el| {
                            el.child(
                                div()
                                    .absolute()
                                    .inset_0()
                                    .flex()
                                    .items_center()
                                    .justify_center()
                                    .text_xs()
                                    .text_color(t.text_dim)
                                    .child(empty_label.to_owned()),
                            )
                        }),
                ),
        )
        .child(render_x_axis(x_max_s, t))
    }

    fn render_overlay_card(&self) -> impl IntoElement {
        let t = self.theme;
        let s = &self.snapshot;
        let dl_peak = s
            .download_samples
            .iter()
            .map(|v| v.mbps)
            .fold(0.0_f64, f64::max);
        let ul_peak = s
            .upload_samples
            .iter()
            .map(|v| v.mbps)
            .fold(0.0_f64, f64::max);
        let peak = dl_peak
            .max(ul_peak)
            .max(s.download_current_mbps)
            .max(s.upload_current_mbps)
            .max(s.download.map_or(0.0, |st| st.peak_mbps))
            .max(s.upload.map_or(0.0, |st| st.peak_mbps));
        let y_max = nice_axis_max(peak * Y_HEADROOM_FACTOR);
        let x_max_s = (s.phase_duration_s as f64)
            .max(s.download_elapsed_s)
            .max(s.upload_elapsed_s)
            .max(1.0);
        let dl_active = s.phase == Phase::Download;
        let ul_active = s.phase == Phase::Upload;
        let border = if dl_active {
            t.download.border_active
        } else if ul_active {
            t.upload.border_active
        } else {
            t.border
        };

        let dl_lbl = if dl_active {
            self.prefs.unit.format_speed(s.download_current_mbps)
        } else {
            s.download.map_or_else(
                || "—".to_owned(),
                |st| self.prefs.unit.format_speed(st.mbps),
            )
        };
        let ul_lbl = if ul_active {
            self.prefs.unit.format_speed(s.upload_current_mbps)
        } else {
            s.upload.map_or_else(
                || "—".to_owned(),
                |st| self.prefs.unit.format_speed(st.mbps),
            )
        };

        card(t, border)
            .flex_1()
            .flex()
            .flex_col()
            .p_3p5()
            .gap_2()
            .child(
                div()
                    .flex()
                    .items_center()
                    .gap_4()
                    .child(
                        div()
                            .text_xs()
                            .font_weight(gpui_kit::FontWeight::BOLD)
                            .text_color(t.download.end)
                            .child("THROUGHPUT OVERLAY"),
                    )
                    .child(
                        div()
                            .flex()
                            .items_center()
                            .gap_1()
                            .text_xs()
                            .child(div().text_color(t.download.mid).child("● Download"))
                            .child(
                                div()
                                    .font_weight(gpui_kit::FontWeight::BOLD)
                                    .text_color(t.text)
                                    .child(dl_lbl),
                            ),
                    )
                    .child(
                        div()
                            .flex()
                            .items_center()
                            .gap_1()
                            .text_xs()
                            .child(div().text_color(t.upload.mid).child("● Upload"))
                            .child(
                                div()
                                    .font_weight(gpui_kit::FontWeight::BOLD)
                                    .text_color(t.text)
                                    .child(ul_lbl),
                            ),
                    ),
            )
            .child(
                div()
                    .flex()
                    .flex_1()
                    .min_h(px(140.0))
                    .gap_2()
                    .child(render_y_axis(y_max, true, t))
                    .child(
                        div()
                            .flex_1()
                            .relative()
                            .child(overlay_chart_canvas(
                                s.download_samples.clone(),
                                s.upload_samples.clone(),
                                y_max,
                                x_max_s,
                                t,
                                dl_active,
                                ul_active,
                                self.pulse_phase(),
                            ))
                            .when(
                                s.download_samples.is_empty() && s.upload_samples.is_empty(),
                                |el| {
                                    el.child(
                                        div()
                                            .absolute()
                                            .inset_0()
                                            .flex()
                                            .items_center()
                                            .justify_center()
                                            .text_xs()
                                            .text_color(t.text_dim)
                                            .child("awaiting transfer samples..."),
                                    )
                                },
                            ),
                    ),
            )
            .child(render_x_axis(x_max_s, t))
    }

    fn render_latency_card(&self) -> impl IntoElement {
        let t = self.theme;
        let s = &self.snapshot;
        let peak = s.latency.map_or(0.0, |l| l.max_ms);
        let y_max = nice_axis_max(peak * Y_HEADROOM_FACTOR);
        let avg_ms = s.latency.map_or(0.0, |l| l.avg_ms);
        let headline = if let Some(l) = s.latency {
            format!("{:.2} ms avg", l.avg_ms)
        } else if s.phase == Phase::Ping {
            "probing...".to_owned()
        } else {
            String::new()
        };

        card(
            t,
            if s.phase == Phase::Ping {
                t.ping_mid.alpha(0.65)
            } else {
                t.border
            },
        )
        .flex_1()
        .flex()
        .flex_col()
        .p_3p5()
        .gap_2()
        .child(
            div()
                .flex()
                .items_center()
                .justify_between()
                .child(
                    div()
                        .flex()
                        .items_center()
                        .gap_2()
                        .child(
                            div()
                                .text_xs()
                                .font_weight(gpui_kit::FontWeight::BOLD)
                                .text_color(t.ping_mid)
                                .child("LATENCY PROBES"),
                        )
                        .when(!headline.is_empty(), |el| {
                            el.child(
                                div()
                                    .text_xs()
                                    .font_weight(gpui_kit::FontWeight::BOLD)
                                    .text_color(t.text)
                                    .child(headline),
                            )
                        }),
                )
                .child(
                    div()
                        .text_xs()
                        .text_color(t.text_dim)
                        .child(format!("probes {}/{}", s.pings_sent, s.pings_total)),
                ),
        )
        .child(
            div()
                .flex()
                .h(px(118.0))
                .gap_2()
                .child(render_y_axis(y_max, false, t))
                .child(
                    div()
                        .flex_1()
                        .relative()
                        .child(latency_chart_canvas(
                            s.ping_samples_ms.clone(),
                            y_max,
                            avg_ms,
                            s.pings_total.max(s.ping_samples_ms.len()).max(1),
                            t,
                        ))
                        .when(s.ping_samples_ms.is_empty(), |el| {
                            el.child(
                                div()
                                    .absolute()
                                    .inset_0()
                                    .flex()
                                    .items_center()
                                    .justify_center()
                                    .text_xs()
                                    .text_color(t.text_dim)
                                    .child("awaiting latency probes..."),
                            )
                        }),
                ),
        )
    }

    fn render_distribution_card(&self) -> impl IntoElement {
        let t = self.theme;
        let s = &self.snapshot;

        let inner = if let Some(lat) = s.latency {
            render_distribution_body(lat, &s.ping_samples_ms, t).into_any_element()
        } else {
            div()
                .flex_1()
                .flex()
                .items_center()
                .justify_center()
                .text_xs()
                .text_color(t.text_dim)
                .child("no latency stats yet")
                .into_any_element()
        };

        card(t, t.border)
            .w(px(310.0))
            .flex()
            .flex_col()
            .p_3p5()
            .gap_2()
            .child(
                div()
                    .flex()
                    .items_center()
                    .justify_between()
                    .child(
                        div()
                            .text_xs()
                            .font_weight(gpui_kit::FontWeight::BOLD)
                            .text_color(t.ping_mid)
                            .child("RTT DISTRIBUTION"),
                    )
                    .when_some(s.latency, |el, lat| {
                        el.child(
                            div()
                                .text_xs()
                                .text_color(t.text_dim)
                                .child(format!("{}/{} ok", lat.received, lat.sent)),
                        )
                    }),
            )
            .child(inner)
    }

    fn render_history_panel(&self) -> impl IntoElement {
        let t = self.theme;
        let unit = self.prefs.unit;
        let latest = self.history_entries.first();
        let prev = self.history_entries.get(1);
        let delta_text = latest.zip(prev).map(|(cur, old)| {
            format!(
                "vs prev: ↓ {:+.1} Mbps  ↑ {:+.1} Mbps  ping {:+.1} ms",
                cur.download_mbps - old.download_mbps,
                cur.upload_mbps - old.upload_mbps,
                cur.ping_avg_ms - old.ping_avg_ms,
            )
        });

        card(t, t.border)
            .flex()
            .flex_col()
            .gap_2()
            .p_3()
            .child(
                div()
                    .flex()
                    .items_center()
                    .justify_between()
                    .child(
                        div()
                            .text_xs()
                            .font_weight(gpui_kit::FontWeight::BOLD)
                            .text_color(t.download.end)
                            .child("RECENT RUN HISTORY"),
                    )
                    .when_some(delta_text, |el, txt| {
                        el.child(div().text_xs().text_color(t.text_muted).child(txt))
                    }),
            )
            .when(self.history_entries.is_empty(), |el| {
                el.child(
                    div()
                        .text_xs()
                        .text_color(t.text_dim)
                        .child("No saved runs yet."),
                )
            })
            .children(self.history_entries.iter().take(6).map(|entry| {
                let ts = if entry.timestamp.is_empty() {
                    "—"
                } else {
                    entry.timestamp.as_str()
                };
                let colo = if entry.colo.is_empty() {
                    "—"
                } else {
                    entry.colo.as_str()
                };
                let grade = if entry.grade.is_empty() {
                    "—"
                } else {
                    entry.grade.as_str()
                };
                let bloat = if entry.bloat_grade.is_empty() {
                    "—"
                } else {
                    entry.bloat_grade.as_str()
                };
                div()
                    .flex()
                    .items_center()
                    .justify_between()
                    .text_xs()
                    .gap_4()
                    .child(div().text_color(t.text_dim).child(ts.to_owned()))
                    .child(div().text_color(t.text_muted).child(colo.to_owned()))
                    .child(
                        div()
                            .text_color(t.ping_mid)
                            .child(format!("{:.1} ms", entry.ping_avg_ms)),
                    )
                    .child(
                        div()
                            .text_color(t.download.mid)
                            .child(format!("↓ {}", unit.format_speed(entry.download_mbps))),
                    )
                    .child(
                        div()
                            .text_color(t.upload.mid)
                            .child(format!("↑ {}", unit.format_speed(entry.upload_mbps))),
                    )
                    .child(
                        div()
                            .text_color(t.grade_color(grade))
                            .font_weight(gpui_kit::FontWeight::BOLD)
                            .child(format!("{grade} / bloat {bloat}")),
                    )
            }))
    }

    fn render_footer(&self, cx: &mut Context<Self>) -> impl IntoElement {
        let t = self.theme;
        let s = &self.snapshot;
        let host = endpoint_host(&s.endpoint);
        let view_label = match self.graph_mode {
            GraphMode::Split => "Split",
            GraphMode::Overlay => "Overlay",
        };

        div()
            .flex()
            .flex_col()
            .gap_2()
            .when_some(s.error.as_ref(), |el, err| {
                el.child(
                    div()
                        .flex()
                        .items_center()
                        .gap_2()
                        .px_3()
                        .py_2()
                        .rounded_lg()
                        .bg(t.bad.alpha(0.12))
                        .border_1()
                        .border_color(t.bad.alpha(0.4))
                        .text_xs()
                        .text_color(t.bad)
                        .child("⚠")
                        .child(err.message().to_owned()),
                )
            })
            .child(
                div()
                    .flex()
                    .items_center()
                    .justify_between()
                    .text_xs()
                    .text_color(t.text_dim)
                    .child(
                        div()
                            .flex()
                            .items_center()
                            .gap_4()
                            .child(kbd_hint("R", "Rerun", t))
                            .child(
                                div()
                                    .id("toggle-view-hint")
                                    .cursor_pointer()
                                    .on_click(
                                        cx.listener(|this, _, _, cx| this.toggle_graph_mode(cx)),
                                    )
                                    .child(kbd_hint("G", &format!("View: {view_label}"), t)),
                            )
                            .child(kbd_hint("S", "Settings", t))
                            .child(kbd_hint("H", "History", t))
                            .child(kbd_hint("Esc", "Cancel", t)),
                    )
                    .child(format!("run #{}  ·  {}", s.run_id, host)),
            )
    }
}

impl Render for SpeedTestView {
    fn render(&mut self, _window: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        let t = self.theme;
        let s = &self.snapshot;
        let dl_active = s.phase == Phase::Download;
        let ul_active = s.phase == Phase::Upload;
        let dl_shown = if dl_active {
            s.download_current_mbps
        } else {
            s.download.map_or(0.0, |st| st.mbps)
        };
        let ul_shown = if ul_active {
            s.upload_current_mbps
        } else {
            s.upload.map_or(0.0, |st| st.mbps)
        };
        let dl_peak = s
            .download_current_mbps
            .max(s.download.map_or(0.0, |st| st.peak_mbps));
        let ul_peak = s
            .upload_current_mbps
            .max(s.upload.map_or(0.0, |st| st.peak_mbps));
        let dl_has = s.download.is_some() || dl_active || !s.download_samples.is_empty();
        let ul_has = s.upload.is_some() || ul_active || !s.upload_samples.is_empty();

        let graphs = match self.graph_mode {
            GraphMode::Split => div()
                .flex()
                .flex_1()
                .gap_3()
                .child(self.render_transfer_card(
                    TransferCardSpec {
                        id: "chart-dl",
                        slot: ChartSlot::Download,
                        title: "DOWNLOAD THROUGHPUT",
                        empty_label: "awaiting download samples...",
                        samples: &s.download_samples,
                        stats: s.download.as_ref(),
                        current_mbps: s.download_current_mbps,
                        elapsed_s: s.download_elapsed_s,
                        is_active: dl_active,
                        palette: t.download,
                    },
                    cx,
                ))
                .child(self.render_transfer_card(
                    TransferCardSpec {
                        id: "chart-ul",
                        slot: ChartSlot::Upload,
                        title: "UPLOAD THROUGHPUT",
                        empty_label: "awaiting upload samples...",
                        samples: &s.upload_samples,
                        stats: s.upload.as_ref(),
                        current_mbps: s.upload_current_mbps,
                        elapsed_s: s.upload_elapsed_s,
                        is_active: ul_active,
                        palette: t.upload,
                    },
                    cx,
                ))
                .into_any_element(),
            GraphMode::Overlay => self.render_overlay_card().into_any_element(),
        };

        div()
            .id("speedtest-root")
            .track_focus(&self.focus_handle)
            .on_key_down(cx.listener(Self::handle_key_down))
            .size_full()
            .bg(t.bg)
            .text_color(t.text)
            .p_5()
            .flex()
            .flex_col()
            .gap_3p5()
            .child(self.render_header(cx))
            .child(self.render_stepper())
            .when(self.show_settings, |el| {
                el.child(self.render_settings_bar(cx))
            })
            .when(self.show_history, |el| {
                el.child(self.render_history_panel())
            })
            .child(
                div()
                    .flex()
                    .gap_3()
                    .child(self.render_dial_card(DialCardSpec {
                        title: "DOWNLOAD",
                        current_mbps: dl_shown,
                        peak_mbps: dl_peak,
                        avg_mbps: s.download.map(|st| st.mbps),
                        bytes: s.download_bytes,
                        has_value: dl_has,
                        is_active: dl_active,
                        palette: t.download,
                    }))
                    .child(self.render_connection_card())
                    .child(self.render_dial_card(DialCardSpec {
                        title: "UPLOAD",
                        current_mbps: ul_shown,
                        peak_mbps: ul_peak,
                        avg_mbps: s.upload.map(|st| st.mbps),
                        bytes: s.upload_bytes,
                        has_value: ul_has,
                        is_active: ul_active,
                        palette: t.upload,
                    })),
            )
            .child(
                div()
                    .flex()
                    .items_center()
                    .justify_between()
                    .child(
                        div()
                            .text_xs()
                            .font_weight(gpui_kit::FontWeight::SEMIBOLD)
                            .text_color(t.text_dim)
                            .child("LIVE THROUGHPUT"),
                    )
                    .child(
                        div()
                            .flex()
                            .items_center()
                            .gap_1()
                            .p_0p5()
                            .rounded_lg()
                            .bg(t.surface)
                            .border_1()
                            .border_color(t.border_subtle)
                            .child(
                                Button::new("mode-split")
                                    .with_variant(if self.graph_mode == GraphMode::Split {
                                        gpui_kit::component::button::ButtonVariant::Secondary
                                    } else {
                                        gpui_kit::component::button::ButtonVariant::Ghost
                                    })
                                    .xsmall()
                                    .label("Split")
                                    .on_click(cx.listener(|this, _, _, cx| {
                                        this.graph_mode = GraphMode::Split;
                                        cx.notify();
                                    })),
                            )
                            .child(
                                Button::new("mode-overlay")
                                    .with_variant(if self.graph_mode == GraphMode::Overlay {
                                        gpui_kit::component::button::ButtonVariant::Secondary
                                    } else {
                                        gpui_kit::component::button::ButtonVariant::Ghost
                                    })
                                    .xsmall()
                                    .label("Overlay")
                                    .on_click(cx.listener(|this, _, _, cx| {
                                        this.graph_mode = GraphMode::Overlay;
                                        cx.notify();
                                    })),
                            ),
                    ),
            )
            .child(div().flex().flex_1().min_h(px(190.0)).child(graphs))
            .child(
                div()
                    .flex()
                    .gap_3()
                    .child(self.render_latency_card())
                    .child(self.render_distribution_card()),
            )
            .child(self.render_footer(cx))
    }
}

fn card(t: Palette, border: gpui_kit::Hsla) -> gpui_kit::Div {
    div()
        .rounded_xl()
        .bg(t.surface)
        .border_1()
        .border_color(border)
}

fn kbd_hint(key: &str, label: &str, t: Palette) -> impl IntoElement {
    div()
        .flex()
        .items_center()
        .gap_1p5()
        .child(
            div()
                .px_1p5()
                .py_0p5()
                .rounded_sm()
                .bg(t.surface_elevated)
                .border_1()
                .border_color(t.border)
                .text_color(t.text)
                .font_weight(gpui_kit::FontWeight::SEMIBOLD)
                .child(key.to_owned()),
        )
        .child(div().text_color(t.text_muted).child(label.to_owned()))
}

fn render_y_axis(y_max: f64, is_speed: bool, t: Palette) -> impl IntoElement {
    let fmt = |v: f64| {
        if is_speed {
            format_axis_speed(v)
        } else {
            format_axis_ms(v)
        }
    };
    div()
        .w(px(36.0))
        .h_full()
        .flex()
        .flex_col()
        .justify_between()
        .items_end()
        .text_xs()
        .text_color(t.text_dim)
        .child(fmt(y_max))
        .child(fmt(y_max * 0.5))
        .child("0")
}

fn render_x_axis(x_max_s: f64, t: Palette) -> impl IntoElement {
    div()
        .pl(px(44.0))
        .flex()
        .justify_between()
        .text_xs()
        .text_color(t.text_dim)
        .child("0s")
        .child(format!("{:.1}s", x_max_s * 0.5))
        .child(format!("{:.0}s", x_max_s))
}

fn render_distribution_body(lat: LatencyStats, rtts: &[f64], t: Palette) -> impl IntoElement {
    let bins = compute_histogram(rtts, HISTOGRAM_BINS, lat.min_ms, lat.max_ms);
    let max_bin = bins.iter().copied().max().unwrap_or(0);
    let loss_col = if lat.packet_loss_pct > 0.0 {
        t.bad
    } else {
        t.ping_fast
    };

    div()
        .flex_1()
        .flex()
        .flex_col()
        .justify_between()
        .gap_2()
        .child(
            div()
                .flex()
                .justify_between()
                .text_xs()
                .child(
                    div()
                        .text_color(t.ping_fast)
                        .child(format!("min {:.1}", lat.min_ms)),
                )
                .child(
                    div()
                        .text_color(t.text_muted)
                        .child(format!("med {:.1}", lat.median_ms)),
                )
                .child(
                    div()
                        .text_color(t.ping_high)
                        .child(format!("max {:.1}", lat.max_ms)),
                ),
        )
        .child(div().h(px(20.0)).w_full().child(whisker_bar_canvas(
            lat.min_ms,
            lat.median_ms,
            lat.avg_ms,
            lat.p95_ms,
            lat.max_ms,
            t,
        )))
        .child(
            div()
                .h(px(34.0))
                .w_full()
                .flex()
                .items_end()
                .gap_1()
                .children(bins.into_iter().enumerate().map(|(idx, count)| {
                    let frac = if max_bin == 0 {
                        0.0
                    } else {
                        count as f32 / max_bin as f32
                    };
                    let heat = if HISTOGRAM_BINS > 1 {
                        idx as f32 / (HISTOGRAM_BINS - 1) as f32
                    } else {
                        0.0
                    };
                    let bar_col = if count == 0 {
                        t.track
                    } else {
                        crate::theme::interpolate_triple(heat, t.ping_fast, t.ping_mid, t.ping_high)
                    };
                    let h = if count == 0 {
                        3.0
                    } else {
                        (frac * 32.0).max(5.0)
                    };
                    div().flex_1().h(px(h)).rounded_sm().bg(bar_col)
                })),
        )
        .child(
            div()
                .flex()
                .justify_between()
                .text_xs()
                .child(
                    div()
                        .text_color(t.text_muted)
                        .child(format!("jitter {:.1} ms", lat.jitter_ms)),
                )
                .child(
                    div()
                        .text_color(t.text_muted)
                        .child(format!("p95 {:.1}", lat.p95_ms)),
                )
                .child(
                    div()
                        .text_color(loss_col)
                        .child(format!("loss {:.1}%", lat.packet_loss_pct)),
                ),
        )
}

fn phase_rank(phase: Phase) -> i32 {
    match phase {
        Phase::Idle => 0,
        Phase::Metadata => 1,
        Phase::Ping => 2,
        Phase::Download => 3,
        Phase::Upload => 4,
        Phase::Complete => 5,
        Phase::Failed => -1,
        Phase::Cancelled => -2,
        _ => 0,
    }
}

fn endpoint_host(endpoint: &str) -> &str {
    let trimmed = endpoint
        .strip_prefix("https://")
        .or_else(|| endpoint.strip_prefix("http://"))
        .unwrap_or(endpoint);
    trimmed.split('/').next().unwrap_or(trimmed)
}
