//! Hot patching of a running app with [Subsecond](https://crates.io/crates/subsecond), behind the
//! `hot-reload` feature: edit a view's code, save, and the open window draws the new code on its next
//! frame, with the app's state intact. The patches come from `dx serve --hotpatch`
//! (see "Hot reload" in docs/rust.md); this module applies them and asks every window to render again.
//!
//! Without the feature, [`call`] just runs its closure and nothing connects to anything.

/// Run `f` through Subsecond's jump table, so a patch changes what the next call runs.
/// Each view render goes through here.
#[cfg(feature = "hot-reload")]
pub(crate) fn call<O>(f: impl FnMut() -> O) -> O {
    subsecond::call(f)
}

#[cfg(not(feature = "hot-reload"))]
pub(crate) fn call<O>(mut f: impl FnMut() -> O) -> O {
    f()
}

/// Patches applied so far.
#[cfg(feature = "hot-reload")]
static PATCHES: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(0);

/// Subsecond never unloads a patch (its library and jump table are leaked on purpose: running code may
/// still point into them), so a long session grows with every save. gpui's hot reload restarts the app
/// at the same count; here it is a warning.
#[cfg(feature = "hot-reload")]
const PATCH_BUDGET: u32 = 256;

#[cfg(feature = "hot-reload")]
fn warn_when_leaky(applied: u32) {
    if applied == PATCH_BUDGET {
        eprintln!("blenderui: {applied} hot patches applied and none is ever unloaded: restart the app to release their memory");
    }
}

/// Apply each patch the dev server sends to this process, on the UI thread, then render every window
/// again. Does nothing when the app was not started by `dx serve` (there is no dev server to find).
#[cfg(feature = "hot-reload")]
pub(crate) fn connect(ui: crate::window::UiSender) {
    use dioxus_devtools::DevserverMsg;
    use std::sync::atomic::Ordering;
    dioxus_devtools::connect(move |msg| {
        let DevserverMsg::HotReload(patch) = msg else { return };
        let Some(table) = patch.jump_table else { return };
        if patch.for_pid != Some(std::process::id()) {
            return;
        }
        ui.send(move |app| {
            // SAFETY: the table is the dev server's patch for this very process, built against its binary.
            match unsafe { subsecond::apply_patch(table) } {
                Ok(()) => {
                    app.notify_all();
                    warn_when_leaky(PATCHES.fetch_add(1, Ordering::Relaxed) + 1);
                }
                Err(e) => eprintln!("blenderui: hot patch not applied: {e}"),
            }
        });
    });
}

#[cfg(test)]
mod tests {
    #[test]
    fn call_runs_the_closure_once_and_returns_its_value() {
        let mut runs = 0;
        let got = super::call(|| {
            runs += 1;
            runs * 2
        });
        assert_eq!((got, runs), (2, 1));
    }
}
