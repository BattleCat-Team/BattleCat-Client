#![cfg_attr(windows, windows_subsystem = "windows")]

mod app;
mod backend;
mod discord;
mod fonts;
mod game;
mod launch;
mod log;
mod play;
mod servers;
mod sessions;
mod settings;
mod trust;
mod update;

fn main() {
    app::run();
}
