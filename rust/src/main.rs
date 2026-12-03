mod core;

use muda::{Menu, PredefinedMenuItem, Submenu};
use serde_json::{json, Value};
use tao::dpi::LogicalSize;
use tao::event::{Event, WindowEvent};
use tao::event_loop::{ControlFlow, EventLoopBuilder};
use tao::window::WindowBuilder;
use wry::http::{header::CONTENT_TYPE, Response};
use wry::WebViewBuilder;

const INDEX: &str = include_str!("../ui/index.html");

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

fn main() {
    // Finder-launched apps get a minimal PATH; git, gh and node tools live elsewhere.
    let path = std::env::var("PATH").unwrap_or_default();
    unsafe { std::env::set_var("PATH", format!("/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin:{path}")) };

    if std::env::args().any(|a| a == "--state") {
        println!("{}", core::state());
        println!("{}", core::chats());
        return;
    }

    let event_loop = EventLoopBuilder::new().build();
    let window = WindowBuilder::new()
        .with_title("Worktree Manager")
        .with_inner_size(LogicalSize::new(1280.0, 820.0))
        .build(&event_loop)
        .expect("window");

    let webview = WebViewBuilder::new()
        .with_asynchronous_custom_protocol("app".into(), |_id, request, responder| {
            std::thread::spawn(move || {
                let uri = request.uri().path().to_string();
                responder.respond(route(request.method().as_str(), &uri, request.body()));
            });
        })
        .with_url("app://localhost/")
        .build(&window)
        .expect("webview");

    // Copy/paste shortcuts in a webview need an Edit menu.
    let menu = Menu::new();
    let app_menu = Submenu::new("Worktree Manager", true);
    let edit_menu = Submenu::new("Edit", true);
    let view_menu = Submenu::new("View", true);
    let _ = app_menu.append(&PredefinedMenuItem::quit(None));
    let _ = edit_menu.append_items(&[
        &PredefinedMenuItem::undo(None),
        &PredefinedMenuItem::redo(None),
        &PredefinedMenuItem::separator(),
        &PredefinedMenuItem::cut(None),
        &PredefinedMenuItem::copy(None),
        &PredefinedMenuItem::paste(None),
        &PredefinedMenuItem::select_all(None),
    ]);
    let _ = view_menu.append(&PredefinedMenuItem::fullscreen(None));
    let _ = menu.append_items(&[&app_menu, &edit_menu, &view_menu]);
    #[cfg(target_os = "macos")]
    menu.init_for_nsapp();

    let _keep = &webview;
    event_loop.run(move |event, _, flow| {
        *flow = ControlFlow::Wait;
        if let Event::WindowEvent { event: WindowEvent::CloseRequested, .. } = event {
            *flow = ControlFlow::Exit;
        }
    });
}
