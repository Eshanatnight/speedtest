//! Entry point for the `sp-gui` GPUI desktop application.

mod app;
mod charts;
mod history;
mod prefs;
mod theme;

use gpui_kit::component::{Root, Theme, ThemeMode};
use gpui_kit::{
    App, AppContext as _, Bounds, TitlebarOptions, WindowBounds, WindowOptions, px, size,
};

use app::SpeedTestView;
use prefs::{ThemeChoice, load_preferences};

const DEFAULT_WINDOW_W: f32 = 1120.0;
const DEFAULT_WINDOW_H: f32 = 760.0;
const MIN_WINDOW_W: f32 = 860.0;
const MIN_WINDOW_H: f32 = 620.0;

fn main() {
    gpui_kit::application().run(|cx: &mut App| {
        gpui_kit::init(cx);
        let initial_prefs = load_preferences();
        let initial_mode = match initial_prefs.theme {
            ThemeChoice::Dark => ThemeMode::Dark,
            ThemeChoice::Light => ThemeMode::Light,
        };
        Theme::change(initial_mode, None, cx);

        let bounds = Bounds::centered(None, size(px(DEFAULT_WINDOW_W), px(DEFAULT_WINDOW_H)), cx);
        let options = WindowOptions {
            window_bounds: Some(WindowBounds::Windowed(bounds)),
            window_min_size: Some(size(px(MIN_WINDOW_W), px(MIN_WINDOW_H))),
            titlebar: Some(TitlebarOptions {
                title: Some("speedtest".into()),
                ..Default::default()
            }),
            focus: true,
            ..Default::default()
        };

        let view_holder = std::rc::Rc::new(std::cell::RefCell::new(None));
        let holder_for_close = std::rc::Rc::clone(&view_holder);

        cx.open_window(options, move |window, cx| {
            let view = cx.new(|cx| SpeedTestView::new(window, cx));
            *view_holder.borrow_mut() = Some(view.clone());
            cx.new(|cx| Root::new(view, window, cx))
        })
        .expect("failed to open speedtest window");

        cx.on_window_closed(move |cx, _| {
            if let Some(view) = holder_for_close.borrow_mut().take() {
                view.read(cx).cancel_active();
            }
            cx.quit();
        })
        .detach();

        cx.activate(true);
    });
}
