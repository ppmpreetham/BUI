//! Rust: `cargo add blenderui`, clippy's pedantic lints on, rustfmt.

use std::path::Path;

use anyhow::Result;
use serde::{Deserialize, Serialize};

use super::{File, Flavour, Step, Vars, read, render, step};
use crate::check::{self, Check, Fix};
use crate::registry;
use crate::sys::{Cmd, OS, Os};
use crate::tools::Tool;

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct RustApp {}

/// `cargo add blenderui`: adds the newest blenderui.
fn add(dir: &Path) -> Cmd {
    Cmd::new("cargo", ["add", "blenderui"]).in_dir(dir)
}

/// `cargo add blenderui@newest`: moves the requirement in `Cargo.toml` to `newest`, as the C project moves its
/// tag. `cargo update` stays inside the requirement (`^0.5` never reaches 0.6), and `cargo add` without a
/// version keeps the one a dependency has.
fn move_to(dir: &Path, newest: &str) -> Cmd {
    Cmd::new("cargo", ["add".to_owned(), format!("blenderui@{newest}")]).in_dir(dir)
}

impl Flavour for RustApp {
    fn label(&self) -> String {
        "Rust".into()
    }

    fn tools(&self) -> Vec<Tool> {
        // blenderui-sys builds BUI's C kit with CMake while it compiles
        vec![Tool::Rust, Tool::Cc, Tool::Cmake]
    }

    fn files(&self, vars: &Vars) -> Vec<File> {
        render(&["rust"], vars)
    }

    fn deps(&self, dir: &Path) -> Vec<Step> {
        vec![
            step("Adding blenderui (newest)", add(dir)),
            step(
                "Compiling BUI once (a few minutes now, seconds after)",
                Cmd::new("cargo", ["build"]).in_dir(dir),
            ),
        ]
    }

    fn dev_tools(&self, dir: &Path) -> Vec<Tool> {
        let mut tools = self.tools();
        if hot_reload(dir) {
            tools.push(Tool::Dx);
        }
        tools
    }

    fn dev(&self, dir: &Path, args: &[String]) -> Result<Vec<Cmd>> {
        if hot_reload(dir) {
            // `bui dev -- --features x` goes to `dx serve`, which takes cargo's arguments
            return Ok(vec![dx_serve(dir, args)]);
        }
        // `bui dev -- --release` is `cargo run --release`; the app's own arguments need a second `--`
        Ok(vec![Cmd::new("cargo", ["run"]).in_dir(dir).with_args(args)])
    }

    fn build(&self, dir: &Path, args: &[String]) -> Result<Vec<Cmd>> {
        Ok(vec![Cmd::new("cargo", ["build", "--release"]).in_dir(dir).with_args(args)])
    }

    fn checks(&self, dir: &Path) -> Vec<Check> {
        let Some(manifest) = read(dir, "Cargo.toml") else {
            return vec![Check::fail("Cargo.toml", "missing", None)];
        };
        // hot reload builds its patches with dx: a project that turned it on needs it
        let dx = hot_reload(dir).then(|| check::tool(Tool::Dx));
        let crate_check = match locked_version(dir, "blenderui") {
            None => {
                let fix = Fix::run("adds blenderui", vec![add(dir)]);
                let detail = if manifest.contains("blenderui") { "not fetched yet" } else { "not a dependency" };
                Check::fail("blenderui crate", detail, Some(fix))
            }
            Some(have) => {
                let newest = registry::bui_version();
                let fix = Fix::run("moves blenderui to the newest", newest.iter().map(|v| move_to(dir, v)).collect());
                check::newest("blenderui crate", &have, newest.as_deref(), fix)
            }
        };
        std::iter::once(crate_check).chain(dx).collect()
    }

    fn update(&self, dir: &Path) -> Vec<Step> {
        registry::bui_version().map(|v| step("Moving blenderui to the newest", move_to(dir, &v))).into_iter().collect()
    }
}

/// Whether the project's `Cargo.toml` turns on blenderui's `hot-reload` feature (`features = ["hot-reload"]` on
/// the dependency): `bui dev` then runs the app through `dx serve --hotpatch`.
fn hot_reload(dir: &Path) -> bool {
    read(dir, "Cargo.toml").and_then(|text| text.parse::<toml::Table>().ok()).is_some_and(|manifest| enables_hot_reload(&manifest))
}

fn enables_hot_reload(manifest: &toml::Table) -> bool {
    ["dependencies", "dev-dependencies"]
        .into_iter()
        .filter_map(|section| manifest.get(section)?.get("blenderui")?.get("features")?.as_array())
        .flatten()
        .any(|feature| feature.as_str() == Some("hot-reload"))
}

/// `dx serve --hotpatch` for this machine. `dx` cannot tell that a BUI app is a desktop app, so it is told the
/// platform; its dev server listens on this machine only (a patch is native code the app loads); and its
/// telemetry is off.
fn dx_serve(dir: &Path, args: &[String]) -> Cmd {
    let platform = match OS {
        Os::Windows => "--windows",
        Os::Mac => "--macos",
        Os::Linux => "--linux",
    };
    Cmd::new("dx", ["serve", "--hotpatch", "--addr", "127.0.0.1", platform])
        .in_dir(dir)
        .with_env(vec![("DX_TELEMETRY_ENABLED".to_owned(), "0".to_owned())])
        .with_args(args)
}

/// The version of `package` in `Cargo.lock`.
fn locked_version(dir: &Path, package: &str) -> Option<String> {
    let lock = read(dir, "Cargo.lock")?;
    let mut lines = lock.lines();
    while let Some(l) = lines.next() {
        if l == format!("name = \"{package}\"") {
            return lines.next()?.strip_prefix("version = \"")?.strip_suffix('"').map(str::to_owned);
        }
    }
    None
}

#[cfg(test)]
mod tests {
    use super::*;

    fn manifest(text: &str) -> toml::Table {
        text.parse().expect("a manifest")
    }

    #[test]
    fn hot_reload_is_the_dependency_feature() {
        let on = r#"[dependencies]
blenderui = { version = "0.6", features = ["gpu", "hot-reload"] }"#;
        assert!(enables_hot_reload(&manifest(on)));
        assert!(!enables_hot_reload(&manifest("[dependencies]\nblenderui = \"0.6\"")));
        assert!(!enables_hot_reload(&manifest("[dependencies]\nblenderui = { version = \"0.6\", features = [\"gpu\"] }")));
        assert!(!enables_hot_reload(&manifest("[package]\nname = \"x\"")));
    }

    #[test]
    fn hot_reload_runs_through_dx_on_this_machine_only() {
        let shown = dx_serve(Path::new("."), &["--features".to_owned(), "x".to_owned()]).display();
        assert!(shown.starts_with("dx serve --hotpatch --addr 127.0.0.1 --"), "{shown}");
        assert!(shown.ends_with("--features x"), "{shown}");
    }

    #[test]
    fn moving_names_the_version() {
        assert_eq!(move_to(Path::new("."), "0.6.0").display(), "cargo add blenderui@0.6.0");
    }
}
