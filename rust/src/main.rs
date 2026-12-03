mod core;

use muda::accelerator::{Accelerator, Code, Modifiers};
use muda::{Menu, MenuEvent, MenuItem, PredefinedMenuItem, Submenu};
use serde_json::{json, Value};
use tao::dpi::LogicalSize;
use tao::event::{Event, WindowEvent};
use tao::event_loop::{ControlFlow, EventLoopBuilder};
use tao::platform::macos::WindowBuilderExtMacOS;
use tao::window::WindowBuilder;
use wry::http::{header::CONTENT_TYPE, Response};
use wry::WebViewBuilder;

const INDEX: &str = include_str!("../../ui/index.html");

/// Events sent to the main thread from the menu bar and the web view.
enum AppEvent {
    Menu(String),
    DragWindow,
    ZoomWindow,
}

fn reply(code: u16, body: Value) -> Response<Vec<u8>> {
    Response::builder()
        .status(code)
        .header(CONTENT_TYPE, "application/json")
        .header("Cache-Control", "no-store")
        .body(body.to_string().into_bytes())
        .unwrap()
}

fn route(method: &str, path: &str, body: &[u8]) -> Response<Vec<u8>> {
    match (method, path) {
        ("GET", "/") => Response::builder()
            .header(CONTENT_TYPE, "text/html; charset=utf-8")
            .body(INDEX.as_bytes().to_vec())
            .unwrap(),
        ("GET", "/api/state") => reply(200, core::state()),
        ("GET", "/api/chats") => reply(200, core::chats()),
        ("POST", p) if p.starts_with("/api/") => {
            let args: Value = serde_json::from_slice(body).unwrap_or(Value::Null);
            match core::action(&p[5..], &args) {
                Ok(v) => reply(200, v),
                Err(e) => reply(500, json!({ "error": e })),
            }
        }
        _ => reply(404, json!({ "error": "not found" })),
    }
}

fn accel(mods: Modifiers, code: Code) -> Option<Accelerator> {
    Some(Accelerator::new(mods, code))
}

/// Builds the menu bar. Item ids are forwarded to the UI as commands (see `wtm.cmd` in index.html).
fn build_menu() -> Menu {
    let cmd = Modifiers::META;
    let item = |id: &str, text: &str, a: Option<Accelerator>| MenuItem::with_id(id, text, true, a);

    let menu = Menu::new();
    let app = Submenu::new("Worktree Manager", true);
    let _ = app.append_items(&[
        &PredefinedMenuItem::about(Some("About Worktree Manager"), None),
        &PredefinedMenuItem::separator(),
        &PredefinedMenuItem::services(None),
        &PredefinedMenuItem::separator(),
        &PredefinedMenuItem::hide(None),
        &PredefinedMenuItem::hide_others(None),
        &PredefinedMenuItem::show_all(None),
        &PredefinedMenuItem::separator(),
        &PredefinedMenuItem::quit(None),
    ]);

    let worktree = Submenu::new("Worktree", true);
    let _ = worktree.append_items(&[
        &item("openCode", "Open in Visual Studio Code", accel(cmd, Code::KeyO)),
        &item("openTerminal", "Open in Terminal", accel(cmd | Modifiers::SHIFT, Code::KeyT)),
        &item("openFinder", "Reveal in Finder", accel(cmd | Modifiers::SHIFT, Code::KeyR)),
        &item("newChat", "Start Claude Chat", accel(cmd | Modifiers::SHIFT, Code::KeyN)),
        &item("openPr", "Open Pull Request", accel(cmd | Modifiers::SHIFT, Code::KeyP)),
        &PredefinedMenuItem::separator(),
        &item("freeDeps", "Free Dependencies…", accel(cmd | Modifiers::SHIFT, Code::Backspace)),
        &item("remove", "Remove…", accel(cmd, Code::Backspace)),
    ]);

    let edit = Submenu::new("Edit", true);
    let _ = edit.append_items(&[
        &PredefinedMenuItem::undo(None),
        &PredefinedMenuItem::redo(None),
        &PredefinedMenuItem::separator(),
        &PredefinedMenuItem::cut(None),
        &PredefinedMenuItem::copy(None),
        &PredefinedMenuItem::paste(None),
        &PredefinedMenuItem::select_all(None),
        &PredefinedMenuItem::separator(),
        &item("find", "Find", accel(cmd, Code::KeyF)),
    ]);

    let view = Submenu::new("View", true);
    let group = Submenu::new("Group By", true);
    let _ = group.append_items(&[
        &item("group:ticket", "Ticket", accel(cmd, Code::Digit1)),
        &item("group:repo", "Repository", accel(cmd, Code::Digit2)),
        &item("group:none", "Nothing", accel(cmd, Code::Digit3)),
    ]);
    let _ = view.append_items(&[
        &item("sidebar", "Toggle Sidebar", accel(cmd | Modifiers::CONTROL, Code::KeyS)),
        &item("inspector", "Toggle Inspector", accel(cmd | Modifiers::ALT, Code::KeyI)),
        &PredefinedMenuItem::separator(),
        &group,
        &PredefinedMenuItem::separator(),
        &item("refresh", "Refresh", accel(cmd, Code::KeyR)),
        &PredefinedMenuItem::separator(),
        &PredefinedMenuItem::fullscreen(None),
    ]);

    let window = Submenu::new("Window", true);
    let _ = window.append_items(&[&PredefinedMenuItem::minimize(None), &PredefinedMenuItem::maximize(Some("Zoom"))]);

    let _ = menu.append_items(&[&app, &worktree, &edit, &view, &window]);
    #[cfg(target_os = "macos")]
    {
        menu.init_for_nsapp();
        window.set_as_windows_menu_for_nsapp();
    }
    menu
}

fn main() {
    // Finder-launched apps get a minimal PATH; git and gh live elsewhere.
    let path = std::env::var("PATH").unwrap_or_default();
    unsafe { std::env::set_var("PATH", format!("/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin:{path}")) };

    let has = |f: &str| std::env::args().any(|a| a == f);
    if has("--state") || has("--state-only") || has("--chats-only") {
        if !has("--chats-only") {
            println!("{}", core::state());
            if has("--sizes") {
                core::wait_sizes();
            }
        }
        if !has("--state-only") {
            println!("{}", core::chats());
        }
        return;
    }

    let event_loop = EventLoopBuilder::<AppEvent>::with_user_event().build();
    let proxy = event_loop.create_proxy();

    let window = WindowBuilder::new()
        .with_title("Worktree Manager")
        .with_inner_size(LogicalSize::new(1240.0, 780.0))
        .with_min_inner_size(LogicalSize::new(860.0, 520.0))
        .with_titlebar_transparent(true)
        .with_fullsize_content_view(true)
        .with_title_hidden(true)
        .build(&event_loop)
        .expect("window");

    let ipc_proxy = proxy.clone();
    let webview = WebViewBuilder::new()
        .with_asynchronous_custom_protocol("app".into(), |_id, request, responder| {
            std::thread::spawn(move || {
                let uri = request.uri().path().to_string();
                responder.respond(route(request.method().as_str(), &uri, request.body()));
            });
        })
        .with_ipc_handler(move |req| {
            let _ = match req.body().as_str() {
                "drag" => ipc_proxy.send_event(AppEvent::DragWindow),
                "zoom" => ipc_proxy.send_event(AppEvent::ZoomWindow),
                _ => Ok(()),
            };
        })
        .with_url("app://localhost/")
        .build(&window)
        .expect("webview");

    let _menu = build_menu();
    let menu_proxy = proxy.clone();
    MenuEvent::set_event_handler(Some(std::sync::Arc::new(move |e: MenuEvent| {
        let _ = menu_proxy.send_event(AppEvent::Menu(e.id.0.clone()));
    })));

    event_loop.run(move |event, _, flow| {
        *flow = ControlFlow::Wait;
        match event {
            Event::WindowEvent { event: WindowEvent::CloseRequested, .. } => *flow = ControlFlow::Exit,
            Event::UserEvent(AppEvent::DragWindow) => {
                let _ = window.drag_window();
            }
            Event::UserEvent(AppEvent::ZoomWindow) => window.set_maximized(!window.is_maximized()),
            Event::UserEvent(AppEvent::Menu(id)) => {
                let js = format!("window.wtm && window.wtm.cmd({})", Value::String(id));
                let _ = webview.evaluate_script(&js);
            }
            _ => {}
        }
    });
}
