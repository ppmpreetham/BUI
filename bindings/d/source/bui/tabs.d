/* The tab strip's two marks, drawn by the host.
 *
 * Blender's tabs are labels. A browser's tab is an icon, a name and a close
 * box, and neither mark is in any theme: the kit keeps the tab's width, the gap
 * either side of the label and the label's ellipsis, and hands the two boxes
 * over. A host that draws its own icon set draws them here.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

module bui.tabs;

import bui.context : Context;
import bui.errors : BuiException;
import bui.gpu : BuiRaster;
import bui.internal.util : cslice;
import bui.kit;
import bui.node : Node;
import bui.raster : Raster;

/// Which of a tab's two marks a `TabMarkHandler` is drawing.
enum TabMarkPart {
    icon = 0, /// the tab's icon, at its left
    close = 1, /// its close box, at its right
}

/// One mark of one tab, given to a `TabMarkHandler` as it is drawn.
struct TabMark {
    int index; /// the tab, in the strip's order: its page is the child at that index
    int part; /// `TabMarkPart`
    float x; /// the box the mark goes in, in the strip's pixels
    float y;
    float w;
    float h;
    bool active; /// this tab is the current one
    bool hot; /// the pointer is over this tab (where a browser shows the X)
    Raster raster; /// draw here; valid only during the call
}

/// The host's pen for a tab strip's marks.
alias TabMarkHandler = void delegate(TabMark mark);

private final class TabMarkSink {
    TabMarkHandler draw;
    Raster raster;
    BKNode* node;

    private static extern(C) void callback(void* data, const(BKTabMark)* mark) {
        auto self = cast(TabMarkSink) data;
        if (self is null || self.draw is null) {
            return;
        }
        if (self.raster is null) {
            self.raster = new Raster(cast(BuiRaster*) mark.raster, false);
        }
        else {
            // The frame's target is mutable; only the description is const.
            self.raster.handle = cast(BuiRaster*) mark.raster;
        }
        TabMark at;
        at.index = mark.index;
        at.part = mark.part;
        at.x = mark.x;
        at.y = mark.y;
        at.w = mark.w;
        at.h = mark.h;
        at.active = mark.active != 0;
        at.hot = mark.hot != 0;
        at.raster = self.raster;
        try {
            self.draw(at);
        }
        catch (Throwable e) {
            // The kit's frame must finish; check() rethrows for the host.
            if (auto ctx = Context.contextAt(BK_node_context(self.node))) {
                ctx.store(e);
            }
        }
    }
}

/// Both marks share one node-scoped registration, so clearing one releases
/// only that sink and re-registering never accumulates handlers.
private final class TabMarkSinks {
    TabMarkSink icon;
    TabMarkSink close;
}

private void keepSinks(Node tabs, TabMarkSinks sinks) {
    tabs.attachObject(sinks.icon is null && sinks.close is null ? null : sinks);
}

/// Draw each tab's icon in a `size` square box at the tab's left; null draws
/// none (the tab is a label, as Blender's are).
///
/// A press in the box selects the tab as any other press does: the icon is a
/// mark, not a button.
void setTabIcon(Node tabs, TabMarkHandler draw, int size = 16) {
    auto tabs_node = handle(tabs, "setTabIcon");
    auto sinks = cast(TabMarkSinks) tabs.attachedObject();
    if (draw is null) {
        BK_tabs_set_tab_icon(tabs_node, 0, null, null);
        if (sinks !is null) {
            sinks.icon = null;
            keepSinks(tabs, sinks);
        }
        return;
    }
    if (sinks is null) {
        sinks = new TabMarkSinks();
    }
    auto sink = sinks.icon;
    if (sink is null) {
        sink = new TabMarkSink();
        sink.node = tabs_node;
    }
    sink.draw = draw;
    BK_tabs_set_tab_icon(tabs_node, size, &TabMarkSink.callback, cast(void*) sink);
    sinks.icon = sink;
    keepSinks(tabs, sinks);
}

/// Draw each tab's close box in a `size` square box at its right; null draws
/// none and closes nothing.
///
/// A press in the box sends `BK_EV_CLOSE` with the tab's index instead of
/// selecting the tab: the host closes the page and takes the tab away, and the
/// kit keeps neither.
void setTabClose(Node tabs, TabMarkHandler draw, int size = 16) {
    auto tabs_node = handle(tabs, "setTabClose");
    auto sinks = cast(TabMarkSinks) tabs.attachedObject();
    if (draw is null) {
        BK_tabs_set_tab_close(tabs_node, 0, null, null);
        if (sinks !is null) {
            sinks.close = null;
            keepSinks(tabs, sinks);
        }
        return;
    }
    if (sinks is null) {
        sinks = new TabMarkSinks();
    }
    auto sink = sinks.close;
    if (sink is null) {
        sink = new TabMarkSink();
        sink.node = tabs_node;
    }
    sink.draw = draw;
    BK_tabs_set_tab_close(tabs_node, size, &TabMarkSink.callback, cast(void*) sink);
    sinks.close = sink;
    keepSinks(tabs, sinks);
}

private BKNode* handle(Node tabs, string operation) {
    if (tabs is null || tabs.handle is null) {
        throw new BuiException("Tabs." ~ operation, "no tabs node");
    }
    if (cslice(BK_node_type(tabs.handle)) != "tabs") {
        throw new BuiException("Tabs." ~ operation, "not a tabs node");
    }
    return tabs.handle;
}
