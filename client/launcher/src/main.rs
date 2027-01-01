#![cfg_attr(windows, windows_subsystem = "windows")]

mod app;
mod backend;
mod discord;
mod featured;
mod files;
mod fonts;
mod game;
mod host;
mod launch;
mod log;
mod maps;
mod play;
mod servers;
mod sessions;
mod settings;
mod trust;
mod update;

fn main() {
    app::run();
}
