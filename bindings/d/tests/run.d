/* Integration tests for the D binding: the raw kit ABI, the idiomatic
 * wrappers, ownership and the event path.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
module run;

import bui;
import bui.internal.util : cslice;
import core.memory : GC;
import core.thread : Thread;
import core.time : dur;
import std.file : read;
import std.path : buildPath, dirName;
import std.stdio : writeln;

private void check(bool condition, string message) {
    if (!condition) {
        throw new Error("bui test failed: " ~ message);
    }
}

void main() {
    testVersion();
    testNodes();
    testRenderAndInput();
    testImage();
    testAnimation();
    testTextarea();
    testCanvas();
    testTree();
    testMenus();
    testCustom();
    testTouch();
    testCollected();
    testHostErrors();
    testTheme();
    testCss();
    testHtml();
    testRsx();
    testReviewFixes();
    testReviewRegressions();
    testCapi();
    testScreen();
    writeln("bindings/d: all tests passed");
}

private void testVersion() {
    check(BK_version() == BUI_KIT_VERSION, "BK_version matches the D constants");
    check(cslice(BK_version_string()) == BUI_KIT_VERSION_STRING,
          "BK_version_string matches the D constants");
}

private void testNodes() {
    auto root = new Node("frame");
    auto label = new Node("label");
    check(label.typeName() == "label", "node type name");

    label.set("text", "hello");
    check(label.str("text") == "hello", "string property round-trip");
    label.set("visible", false);
    check(label.num("visible") == 0, "boolean property round-trip");
    label.set("visible", true);
    check(label.num("visible") == 1, "boolean property round-trip");

    root.add(label);
    check(root.childCount() == 1, "child count");
    check(root.child(0) is label, "the kit returns the existing D wrapper");
    check(label.parent() is root, "parent wrapper");

    auto extra = new Node("label");
    root.add(extra);
    check(root.childCount() == 2, "second child");
    root.remove(extra);
    check(root.childCount() == 1, "remove detaches the child");
    check(extra.parent() is null, "removed child has no parent");
    extra.free();

    auto dropdown = new Node("dropdown");
    dropdown.setStrs("items", ["one", "two"]);
    check(dropdown.strs("items").length == 2, "string list count");
    check(dropdown.strs("items")[1] == "two", "string list value");

    root.free();
}

private void testRenderAndInput() {
    auto root = new Node("column");
    root.set("padding", 6);

    auto title = new Node("label");
    title.set("text", "D binding");
    root.add(title);

    int clicks;
    auto button = new Node("button");
    button.set("text", "Push");
    button.onClick((NodeEvent) {
        ++clicks;
    });
    root.add(button);
    button.pack("fill", 1);

    auto context = new Context(root);
    auto raster = new Raster(240, 140);

    context.render(raster, true);
    check(raster.width == 240 && raster.height == 140, "raster size");
    check(raster.pixels.length == 240 * 140, "raster pixels");

    const rect = button.rect();
    check(rect[2] > 0 && rect[3] > 0, "button was laid out");

    button.set("text", "Push again");
    check(context.needsRender(), "a property change requests a render");

    const x = rect[0] + rect[2] / 2;
    const y = rect[1] + rect[3] / 2;
    context.press(x, y, 0);
    context.release(x, y, 0);
    check(clicks == 1, "click callback");

    auto hit = context.hitAt(x, y);
    bool inside = false;
    for (auto node = hit; node !is null; node = node.parent()) {
        if (node.handle is button.handle) {
            inside = true;
            break;
        }
    }
    check(inside, "hit test");
    check(context.hitAt(-50, -50) is null, "hit test miss");

    check(!raster.alpha(), "raster alpha off");
    raster.setAlpha(true);
    check(raster.alpha(), "raster alpha on");
    raster.clear(0, 0, 4, 4);

    context.clipboard("from D");
    check(context.clipboard() == "from D", "clipboard round-trip");

    raster.free();
    context.free();
    root.free();
}

private void testImage() {
    const(ubyte)[] rgba = [
        255, 0, 0, 255,
        0, 255, 0, 255,
        0, 0, 255, 255,
        255, 255, 255, 255,
    ];
    auto image = Image.fromRgba(rgba, 2, 2);
    check(image.width == 2 && image.height == 2, "image size");
    check(image.pixels.length == 4, "image pixels");
    check(image.toRgba.length == 16, "RGBA copy");
    check(image.frames == 1, "still image frame count");

    auto root = new Node("column");
    auto node = new Node("image");
    node.setImage(image);
    root.add(node);
    node.pack("fill", 1);

    auto context = new Context(root);
    auto raster = new Raster(80, 60);
    context.render(raster, true);
    check(context.pendingError() is null, "image node rendered");

    raster.free();
    context.free();
    root.free();
    image.free();
}

private void testAnimation() {
    const data = read(buildPath(dirName(__FILE_FULL_PATH__), "..", "..", "..",
                             "tests", "images", "anim.gif"));
    auto animation = new Animation(data);
    const info = animation.info();
    check(info[3] > 1, "animated image frame count");

    int delayMs;
    auto frame = animation.next(delayMs);
    check(frame !is null && frame.handle !is null, "animation frame");
    check(frame.width > 0 && frame.height > 0, "animation frame size");
    frame.free();
    animation.free();
}

private void testTextarea() {
    auto textarea = new Node("textarea");
    textarea.set("value", "hello");
    check(textarea.str("value") == "hello", "textarea initial value");

    insertText(textarea, 0, "abc");
    check(textarea.str("value") == "abchello", "textarea insert");
    check(caret(textarea) == 3, "caret after insert");

    setCaret(textarea, 5);
    check(caret(textarea) == 5, "set caret");

    setSelection(textarea, 1, 4);
    check(selection(textarea) == [1, 4], "selection");

    deleteText(textarea, 1, 4);
    check(textarea.str("value") == "aello", "textarea delete");

    setSpans(textarea, [TextSpan.foreground(0, 2, [1, 0, 0, 1])]);
    // Clearing a textarea is spelled two ways that predate `setSpans` being
    // generic: `[]` deduces `void`, and a bare `null` cannot deduce anything.
    // Both have to keep compiling, so both are called here.
    setSpans(textarea, []);
    setSpans(textarea, null);
    see(textarea, 0);

    textarea.free();
}

private void testCanvas() {
    auto root = new Node("frame");
    auto canvas = new Node("canvas");
    root.add(canvas);
    canvas.pack("fill", 1);

    setItem(canvas, CanvasItem.rect(1, 4, 4, 60, 40, [0.2f, 0.4f, 0.8f, 1]));
    addItem(canvas, CanvasItem.oval(2, 10, 10, 50, 30, [0.8f, 0.4f, 0.2f, 1]));
    check(itemCount(canvas) == 2, "canvas item count");

    putItem(canvas, 0, CanvasItem.label(3, 8, 8, "label", [1, 1, 1, 1]));
    raiseItem(canvas, 3, true);
    deleteItem(canvas, 2);
    check(itemCount(canvas) == 1, "canvas delete");
    addItem(canvas, CanvasItem.rect(4, 2, 2, 10, 10, [1, 0, 0, 1]));
    check(itemCount(canvas) == 2, "canvas add after delete");
    truncate(canvas, 1);
    check(itemCount(canvas) == 1, "canvas truncate");

    auto styled = CanvasItem.label(5, 8, 24, "styled", [1, 1, 1, 1]);
    styled.family = "Segoe " ~ "UI"; /* a temporary heap string */
    setItem(canvas, styled);
    styled.family = null;
    GC.collect(); /* the canvas keeps the font family alive */

    auto context = new Context(root);
    auto raster = new Raster(100, 80);
    context.render(raster, true);
    check(context.pendingError() is null, "canvas node rendered");

    raster.free();
    context.free();
    root.free();
}

private void testTree() {
    auto tree = new Node("tree");
    auto rootItem = new TreeItem("Root");
    auto child = new TreeItem("Child");
    rootItem.add(child);

    check(rootItem.childCount() == 1, "tree item child count");
    check(rootItem.child(0) is child, "tree item child wrapper");
    check(child.parent() is rootItem, "tree item parent");

    setRoots(tree, [rootItem]);
    check(rowCount(tree) == 2, "visible tree rows");
    check(rowItem(tree, 0) is rootItem, "first row");
    check(rowItem(tree, 1) is child, "second row");

    select(tree, child);
    check(selected(tree) is child, "tree selection");
    select(tree, null);
    check(selected(tree) is null, "tree selection cleared");

    rootItem.free();
    check(rowCount(tree) == 2, "a tree root cannot be freed while the tree holds it");

    child.setValues(["a", "b"]);
    check(child.label == "Child", "tree item label");

    rootItem.expanded = false;
    check(!rootItem.expanded, "tree item collapse");
    check(rowCount(tree) == 1, "collapsed tree rows");
    rootItem.expanded = true;

    setRoots(tree, []);
    check(rowCount(tree) == 0, "empty tree");

    tree.free();

    // A host's pen for a row's two marks: the kit keeps the layout and says
    // which mark, where, in what ink, and whether the row is the selected one.
    auto frame = new Node("frame");
    auto rowTree = new Node("tree");
    rowTree.pack("fill", 1);
    frame.add(rowTree);
    auto folder = new TreeItem("Folder", iconId("FILE_FOLDER"));
    auto file = new TreeItem("File", iconId("FILE_BLANK"));
    folder.add(file);
    setRoots(rowTree, [folder]);
    select(rowTree, file);

    auto context = new Context(frame);
    auto raster = new Raster(240, 160);
    int disclosures, items, wrongIcon, wrongPart, selectedMarks;
    float markSize, markCx, markCy;
    bool sawRaster;
    RowIcon last;
    rowTree.setRowIcon((RowIcon at) {
        if (at.part == RowIconPart.disclosure) {
            ++disclosures;
        }
        else if (at.part == RowIconPart.item) {
            ++items;
            if (at.icon != iconId("FILE_FOLDER") && at.icon != iconId("FILE_BLANK")) {
                ++wrongIcon;
            }
        }
        else {
            ++wrongPart;
        }
        if (at.selected) {
            ++selectedMarks;
        }
        sawRaster = at.raster !is null;
        markSize = at.size;
        markCx = at.cx;
        markCy = at.cy;
        last = at;
    });
    context.render(raster, true);

    check(disclosures == 1, "one disclosure, on the row that has children");
    check(items == 2, "one item mark per visible row");
    check(wrongIcon == 0, "each mark reports the icon id the kit would have drawn");
    check(wrongPart == 0, "a mark is a disclosure or an item");
    check(selectedMarks == 1, "only the selected row's item says so");
    check(sawRaster && markSize > 0 && markCx > 0 && markCy > 0, "a mark comes with a raster and a place");
    check(last.item is file, "the last mark belongs to the last row");

    // Null goes back to the kit's own icons.
    items = 0;
    disclosures = 0;
    rowTree.setRowIcon(null);
    context.render(raster, true);
    check(items == 0 && disclosures == 0, "clearing the pen gives the icons back");

    // The tree's three metrics: a row's height, how far one level steps in, and
    // the hierarchy lines. They are the layout's, not the painter's, so what
    // moves is what the kit reports and where it puts the marks.
    const int unitH = unit();
    check(rowRect(rowTree, 0)[3] == unitH, "a row is one widget unit tall by default");
    check(rowRect(rowTree, 1)[1] - rowRect(rowTree, 0)[1] == unitH, "rows are one unit apart");

    rowTree.set("row_h", 24);
    context.render(raster, true);
    check(rowRect(rowTree, 0)[3] == 24, "row_h sets the row height");
    check(rowRect(rowTree, 1)[1] - rowRect(rowTree, 0)[1] == 24, "row_h sets the row pitch");
    check(rowTree.num("row_h") == 24, "row_h reads back");

    // The indent is what the child's icon sits past the parent's.
    float fileCx;
    rowTree.setRowIcon((RowIcon at) {
        if (at.part == RowIconPart.item && at.item is file) {
            fileCx = at.cx;
        }
    });
    const int ind0 = cast(int) rowTree.num("indent");
    context.render(raster, true);
    const float cxBefore = fileCx;
    rowTree.set("indent", ind0 + 12);
    context.render(raster, true);
    // A child's mark sits two steps past the root's: its own level, then the
    // column the label starts in.
    check(cast(int) (fileCx - cxBefore) == 2 * 12, "indent steps the row's marks with the label");

    // The guides are pixels: with them on, one column of the child's row
    // carries the line; with them off the same frame is the row alone.
    rowTree.set("indent", 18);
    rowTree.set("guides", 1);
    auto guided = new Raster(240, 160);
    context.render(guided, true);
    rowTree.set("guides", 0);
    context.render(raster, true);

    const int[4] childRow = rowRect(rowTree, 1);
    int guidePixels, minX = 9999, maxX = -1;
    foreach (i, px; raster.pixels()) {
        if (px != guided.pixels()[i]) {
            ++guidePixels;
            const int gx = cast(int) (i % raster.width());
            if (gx < minX) minX = gx;
            if (gx > maxX) maxX = gx;
        }
    }
    check(guidePixels == childRow[3], "guides draw one line, the height of the row");
    check(minX == childRow[0] + 9 && maxX == minX, "the line stands half a step in");
    check(rowTree.num("guides") == 0, "guides reads back");

    // A dimension the window could never show is clamped, and zero resets.
    rowTree.set("row_h", 1e9);
    check(rowTree.num("row_h") > 0 && rowTree.num("row_h") <= 65536,
          "an oversized row height is clamped");
    rowTree.set("row_h", 0);
    check(rowTree.num("row_h") == unitH, "a nonpositive row height resets");

    // A NaN is not a number: it resets the metric instead of becoming one.
    rowTree.set("row_h", double.nan);
    check(rowTree.num("row_h") == unitH, "a NaN row height resets");
    rowTree.set("indent", double.nan);
    check(rowTree.num("indent") > 0, "a NaN indent resets");

    // Re-registering replaces the handler; it never leaves the old one running.
    int oldCalls, newCalls;
    rowTree.setRowIcon((RowIcon at) { ++oldCalls; });
    rowTree.setRowIcon((RowIcon at) { ++newCalls; });
    context.render(raster, true);
    check(oldCalls == 0 && newCalls > 0, "a new mark replaces the old handler");

    // The mark's sink belongs to the node, not to a handler's lifetime: a
    // handler registered under a different epoch replaces the entry's
    // handlers, and it must not drop the sink - or the kit would draw into a
    // released sink. The probe runs on its own thread: a dead stack slot on
    // this one would keep the sink alive by itself, and the test would pass
    // with the bug it is meant to catch.
    markProbeCalls = 0;
    markProbeReleased = 0;
    markEpochProbe(&markProbeCalls, &markProbeReleased);
    GC.collect();
    check(markProbeCalls == 0, "the probe tree has no rows of its own");
    check(markProbeReleased == 0, "a handler under another epoch does not release a mark");
    freeMarkProbe();

    // The sink lives in the owning ancestor's store, so when the collector
    // takes that ancestor it must also take the native callbacks: a surviving
    // tree must not draw into the released sink.
    int staleMarkCalls;
    auto markSurvivor = collectedMarkProbe(&staleMarkCalls);
    GC.collect();
    new Node("frame").free(); // frees what the collection queued
    auto markContext = new Context(markSurvivor);
    auto markRaster = new Raster(160, 120);
    markContext.render(markRaster, true);
    check(staleMarkCalls == 0, "a collected owner clears its surviving tree's marks");
    markRaster.free();
    markContext.free();
    markSurvivor.free();

    // In multi-select mode the painted rows are the marked ones, and the host's
    // mark has to agree with them rather than with the active item.
    folder.marked(true);
    file.marked(false);
    rowTree.set("selmode", 1);
    bool folderSelected, fileSelected;
    rowTree.setRowIcon((RowIcon at) {
        if (at.part == RowIconPart.item && at.item is folder) {
            folderSelected = at.selected;
        }
        if (at.part == RowIconPart.item && at.item is file) {
            fileSelected = at.selected;
        }
    });
    context.render(raster, true);
    check(folderSelected && !fileSelected, "a mark reports multi-select state");
    rowTree.set("selmode", 0);

    // An icon with no label is centred by the kit, and by a host drawing the
    // same mark through the callback.
    auto named = new TreeItem("name", iconId("FILE_BLANK"));
    auto blank = new TreeItem("", iconId("FILE_BLANK"));
    float namedCx, blankCx;
    rowTree.setRowIcon((RowIcon at) {
        if (at.part == RowIconPart.item) {
            blankCx = at.cx;
        }
    });
    setRoots(rowTree, [named]);
    context.render(raster, true);
    namedCx = blankCx;
    setRoots(rowTree, [blank]);
    context.render(raster, true);
    check(blankCx > namedCx + unit(), "an icon-only row centres its mark");

    guided.free();
    raster.free();
    context.free();
    frame.free();
}

private void testMenus() {
    auto root = new Node("frame");
    auto context = new Context(root);
    auto raster = new Raster(320, 200);

    int clicks;
    context.openMenu(root, [new MenuItem("One", {
        ++clicks;
    })]);
    check(context.popupCount() == 1, "menu popup opened");

    auto menu = context.popup(0);
    check(menu !is null, "menu popup handle");
    check(context.menuRowCount(menu) == 1, "menu row count");
    check(context.menuRowText(menu, 0) == "One", "menu row text");

    context.render(raster, true);
    const row = context.menuRowRect(menu, 0);
    check(row[2] > 0 && row[3] > 0, "menu row laid out");
    context.press(row[0] + row[2] / 2, row[1] + row[3] / 2, 0);
    context.release(row[0] + row[2] / 2, row[1] + row[3] / 2, 0);
    check(clicks == 1, "menu callback");
    check(context.popupCount() == 0, "menu closed after picking");

    // A short menu that fits stays at its requested anchor instead of being
    // pushed up by the clipped-menu reserve.
    auto fitRoot = new Node("frame");
    auto fitContext = new Context(fitRoot);
    auto fitRaster = new Raster(240, 120);
    fitContext.openMenu(fitRoot, [new MenuItem("One", {})], null, 10, 90);
    fitContext.render(fitRaster, true);
    check(fitContext.popupCount() == 1, "short menu opened");
    auto fitMenu = fitContext.popup(0);
    const fitBox = fitMenu.rect();
    check(fitBox[1] == 90, "a fitting menu stays at its anchor");

    // Ten rows in a 100px window: the clipped menu keeps a complete row
    // between both arrows at any scroll alignment.
    auto clipRoot = new Node("frame");
    auto clipContext = new Context(clipRoot);
    auto clipRaster = new Raster(240, 100);
    clipContext.openMenu(clipRoot, [new MenuItem("One", {}), new MenuItem("Two", {}),
                                    new MenuItem("Three", {}), new MenuItem("Four", {}),
                                    new MenuItem("Five", {}), new MenuItem("Six", {}),
                                    new MenuItem("Seven", {}), new MenuItem("Eight", {}),
                                    new MenuItem("Nine", {}), new MenuItem("Ten", {})],
                          null, 10, 10);
    clipContext.render(clipRaster, true);
    auto clipMenu = clipContext.popup(0);
    const clipBox0 = clipMenu.rect();
    clipContext.wheel(cast(int) (clipBox0[0] + clipBox0[2] / 2),
                      cast(int) (clipBox0[1] + clipBox0[3] / 2), -1, 0);
    clipContext.render(clipRaster, true);
    const clipBox = clipMenu.rect();
    const clipRow = clipContext.menuRowRect(clipMenu, 0);
    const int clipRowH = clipRow[3];
    const int clipPad = cast(int) (0.2f * unit() + 0.5f);
    int clipBand = cast(int) (0.7f * unit() + 0.5f);
    if (clipBand < 1) {
        clipBand = 1;
    }
    const int viewTop = clipBox[1] + clipPad + clipBand;
    const int viewBot = clipBox[1] + clipBox[3] - clipPad - clipBand;
    bool fullRow = false;
    for (int i = 0; i < 10; i++) {
        auto rr = clipContext.menuRowRect(clipMenu, i);
        if (rr[1] >= viewTop && rr[1] + rr[3] <= viewBot) {
            fullRow = true;
        }
    }
    check(fullRow, "a complete row stays visible between the clip arrows");

    // Ten rows in a 120px window: the menu stops at the window edge and
    // scrolls instead of losing its last rows. Like Blender it shows scroll
    // arrows at the clipped ends and scrolls while one is hovered; the thin
    // scrollbar is an option on the menu node.
    auto tallRoot = new Node("frame");
    auto tallContext = new Context(tallRoot);
    auto tallRaster = new Raster(240, 120);
    int schedCalls, schedMs, schedTimer;
    tallContext.setHost(Host(schedule: (int ms, int timer) {
        ++schedCalls;
        schedMs = ms;
        schedTimer = timer;
    }));
    tallContext.openMenu(tallRoot, [new MenuItem("One", {}), new MenuItem("Two", {}),
                                     new MenuItem("Three", {}), new MenuItem("Four", {}),
                                     new MenuItem("Five", {}), new MenuItem("Six", {}),
                                     new MenuItem("Seven", {}), new MenuItem("Eight", {}),
                                     new MenuItem("Nine", {}), new MenuItem("Ten", {})],
                         null, 10, 10);
    check(tallContext.popupCount() == 1, "tall menu popup opened");
    auto tallMenu = tallContext.popup(0);
    tallContext.render(tallRaster, true);
    const before = tallContext.menuRowRect(tallMenu, 0);
    const box = tallMenu.rect();
    check(box[1] + box[3] <= 120, "the menu stops at the window edge");
    tallContext.scroll(cast(int) (box[0] + box[2] / 2), cast(int) (box[1] + box[3] / 2), 2.0f, 0.0f);
    tallContext.render(tallRaster, true);
    check(tallContext.menuRowRect(tallMenu, 0)[1] == before[1],
          "a sideways scroll leaves the menu where it is");
    // One notch walks one row by default (Blender's UI_UNIT_Y); the host can
    // change how many rows a notch moves.
    const row0 = tallContext.menuRowRect(tallMenu, 0);
    tallContext.wheel(cast(int) (box[0] + box[2] / 2), cast(int) (box[1] + box[3] / 2), -1, 0);
    tallContext.render(tallRaster, true);
    check(tallContext.menuRowRect(tallMenu, 0)[1] == row0[1] - row0[3],
          "one wheel notch scrolls a menu by one row");
    // Blender ignores the wheel while a modifier is held.
    for (int m = BK_SHIFT; m <= BK_ALT; m <<= 1) {
        tallContext.wheel(cast(int) (box[0] + box[2] / 2), cast(int) (box[1] + box[3] / 2), -1,
                          cast(int) m);
    }
    tallContext.render(tallRaster, true);
    check(tallContext.menuRowRect(tallMenu, 0)[1] == row0[1] - row0[3],
          "a modified wheel leaves the menu where it is");
    BK_set_menu_wheel_rows(3);
    check(BK_menu_wheel_rows() == 3, "the menu wheel step is readable");
    tallContext.wheel(cast(int) (box[0] + box[2] / 2), cast(int) (box[1] + box[3] / 2), 1, 0);
    tallContext.render(tallRaster, true);
    check(tallContext.menuRowRect(tallMenu, 0)[1] == row0[1],
          "the wheel step option sets how many rows a notch walks");
    BK_set_menu_wheel_rows(int.max);
    check(BK_menu_wheel_rows() == int.max, "the wheel step keeps the value it was given");
    tallContext.wheel(cast(int) (box[0] + box[2] / 2), cast(int) (box[1] + box[3] / 2), -1, 0);
    tallContext.render(tallRaster, true);
    const bottomRow = tallContext.menuRowRect(tallMenu, 9);
    check(bottomRow[1] + bottomRow[3] <= box[1] + box[3] && bottomRow[1] >= box[1],
          "an extreme wheel step stops at the bottom row");
    tallContext.wheel(cast(int) (box[0] + box[2] / 2), cast(int) (box[1] + box[3] / 2), 1, 0);
    tallContext.render(tallRaster, true);
    check(tallContext.menuRowRect(tallMenu, 0)[1] == row0[1],
          "an extreme wheel step back returns to the top");
    BK_set_menu_wheel_rows(1);

    // Default look: hovering the bottom clip arrow arms the scroll timer, and
    // its tick walks one row; leaving the arrow stops it.
    schedCalls = 0;
    schedMs = 0;
    schedTimer = 0;
    tallContext.motion(cast(int) (box[0] + box[2] / 2), cast(int) (box[1] + box[3] - 6), 0);
    check(schedCalls == 1 && schedTimer == -1 && schedMs >= 0 && schedMs <= 150,
          "hovering a scroll arrow arms the frame timer");
    Thread.sleep(dur!"msecs"(120));
    tallContext.timer(-1);
    tallContext.render(tallRaster, true);
    check(tallContext.menuRowRect(tallMenu, 0)[1] == row0[1] - row0[3],
          "hovering the bottom scroll arrow scrolls one row per tick");
    tallContext.motion(cast(int) (box[0] + box[2] / 2), cast(int) (box[1] + box[3] / 2), 0);
    Thread.sleep(dur!"msecs"(120));
    tallContext.timer(-1);
    tallContext.render(tallRaster, true);
    check(tallContext.menuRowRect(tallMenu, 0)[1] == row0[1] - row0[3],
          "leaving the scroll arrow stops the auto-scroll");
    tallContext.motion(cast(int) (box[0] + box[2] / 2), cast(int) (box[1] + box[3] - 6), 0);
    Thread.sleep(dur!"msecs"(120));
    tallContext.motion(1, 1, 0); // the pointer leaves the menu, no click
    Thread.sleep(dur!"msecs"(120));
    tallContext.timer(-1);
    tallContext.render(tallRaster, true);
    check(tallContext.menuRowRect(tallMenu, 0)[1] == row0[1] - row0[3],
          "the pointer leaving the menu stops the arrow scroll");
    // Back to the top, then opt into the thin scrollbar instead.
    tallContext.wheel(cast(int) (box[0] + box[2] / 2), cast(int) (box[1] + box[3] / 2), 1, 0);
    tallContext.render(tallRaster, true);
    check(tallMenu.num("scrollbar") == 0, "menus use Blender's scroll arrows by default");
    tallMenu.set("scrollbar", true);
    check(tallMenu.num("scrollbar") == 1, "the scrollbar option is readable");
    tallContext.render(tallRaster, true);
    schedCalls = 0;
    tallContext.motion(cast(int) (box[0] + box[2] / 2), cast(int) (box[1] + box[3] - 6), 0);
    check(schedCalls == 0, "the scrollbar option replaces the clip arrows");
    tallContext.press(cast(int) (box[0] + box[2] - 7), cast(int) (box[1] + 20), 0);
    tallContext.motion(cast(int) (box[0] + box[2] - 7), cast(int) (box[1] + box[3] - 8), 0);
    tallContext.release(cast(int) (box[0] + box[2] - 7), cast(int) (box[1] + box[3] - 8), 0);
    tallContext.render(tallRaster, true);
    const after = tallContext.menuRowRect(tallMenu, 0);
    check(after[1] < before[1], "dragging the scrollbar thumb scrolls the menu");
    const last = tallContext.menuRowRect(tallMenu, 9);
    check(last[1] + last[3] <= box[1] + box[3] && last[1] >= box[1],
          "dragging to the bottom reaches the last row");
    check(tallContext.popupCount() == 1, "a scrollbar drag does not pick a row");
    // Release off the scrollbar after pressing the track: still a scroll, not
    // a row picked under the pointer.
    tallContext.press(cast(int) (box[0] + box[2] - 7), cast(int) (box[1] + 8), 0);
    tallContext.release(cast(int) (box[0] + 8), cast(int) (box[1] + 8), 0);
    tallContext.render(tallRaster, true);
    const int afterTrack = tallContext.menuRowRect(tallMenu, 0)[1];
    check(afterTrack > after[1], "clicking above the thumb scrolls back");
    check(tallContext.popupCount() == 1, "a scrollbar track click does not pick a row");
    for (int i = 0; i < 10; i++) {
        tallContext.wheel(cast(int) (box[0] + box[2] / 2), cast(int) (box[1] + box[3] / 2), -1, 0);
    }
    tallContext.render(tallRaster, true);
    const lastRow = tallContext.menuRowRect(tallMenu, 9);
    tallContext.motion(cast(int) (lastRow[0] + lastRow[2] / 2),
                       cast(int) (lastRow[1] + lastRow[3] / 2), 0);
    auto shortRaster = new Raster(240, 80);
    tallContext.render(shortRaster, true);
    const shortBox = tallMenu.rect();
    const focused = tallContext.menuRowRect(tallMenu, 9);
    check(focused[1] >= shortBox[1] && focused[1] + focused[3] <= shortBox[1] + shortBox[3],
          "a resize keeps the focused row visible");
    shortRaster.free();
    tallContext.closePopups();
    tallRaster.free();
    tallContext.free();
    tallRoot.free();

    // A window resize that clamps the parent's scroll closes the submenu
    // instead of leaving it pointing at a row that moved.
    auto subRoot = new Node("frame");
    auto subContext = new Context(subRoot);
    auto subRaster = new Raster(240, 120);
    MenuItem[] subs;
    for (int i = 0; i < 15; i++) {
        subs ~= MenuItem.submenu("Sub", [new MenuItem("Leaf", {})]);
    }
    subContext.openMenu(subRoot, subs, null, 10, 10);
    subContext.render(subRaster, true);
    auto parentMenu = subContext.popup(0);
    for (int i = 0; i < 3; i++) {
        subContext.wheel(120, 60, -1, 0); // three notches: row 5 into the 86px window
    }
    subContext.render(subRaster, true);
    const row5 = subContext.menuRowRect(parentMenu, 5);
    subContext.press(row5[0] + row5[2] / 2, row5[1] + row5[3] / 2, 0);
    subContext.release(row5[0] + row5[2] / 2, row5[1] + row5[3] / 2, 0);
    check(subContext.popupCount() == 2, "submenu opened");
    auto bigRaster = new Raster(240, 300);
    subContext.render(bigRaster, true);
    check(subContext.popupCount() == 1, "a resize that clamps the scroll closes the submenu");
    bigRaster.free();
    subContext.closePopups();
    subRaster.free();
    subContext.free();
    subRoot.free();

    // A context menu near the bottom keeps its anchor and scrolls in place;
    // it does not jump to the top of the window.
    auto anchorRoot = new Node("frame");
    auto anchorContext = new Context(anchorRoot);
    auto anchorRaster = new Raster(320, 300);
    auto many = new MenuItem[20];
    for (int i = 0; i < 20; i++) {
        many[i] = new MenuItem("Row", {});
    }
    anchorContext.openMenu(anchorRoot, many, null, 10, 80);
    check(anchorContext.popupCount() == 1, "anchored menu popup opened");
    auto anchorMenu = anchorContext.popup(0);
    anchorContext.render(anchorRaster, true);
    check(anchorMenu.rect()[1] == 80, "a context menu keeps its anchor and scrolls");
    anchorContext.closePopups();
    anchorRaster.free();
    anchorContext.free();
    anchorRoot.free();

    raster.free();
    context.free();
    root.free();
}

private void testCustom() {
    auto root = new Node("column");
    auto node = new Node("custom");
    root.add(node);
    node.pack("fill", 1);

    int events, frames, draws;
    auto custom = setCustom(node, CustomHandlers(
        (Node, CustomEvent) {
            ++events;
            return 1;
        },
        (Node) {
            ++frames;
        },
        (Node, Raster, const(int)*) {
            ++draws;
        },
        (Node) {}, 80, 40));

    auto context = new Context(root);
    auto raster = new Raster(160, 100);
    context.render(raster, true);
    check(frames >= 1, "custom frame callback");
    check(draws >= 1, "custom draw callback");
    check(custom.raster !is null, "custom draw raster");
    check(custom.pendingError() is null, "no custom callback exception");

    const rect = node.rect();
    context.press(rect[0] + rect[2] / 2, rect[1] + rect[3] / 2, 0);
    context.release(rect[0] + rect[2] / 2, rect[1] + rect[3] / 2, 0);
    check(events >= 1, "custom event callback");

    raster.free();
    context.free();
    root.free();
}

/* Touch screens and trackpad gestures: a tap clicks, a spread over an "events" node and a
 * trackpad pinch are BK_EV_GESTURE, a raw custom node gets its contacts as they are. */
private void testTouch() {
    import std.conv : to;
    import std.string : split;

    auto root = new Node("column");
    int clicks;
    auto button = new Node("button");
    button.set("text", "Go");
    button.onClick((NodeEvent) {
        ++clicks;
    });
    root.add(button);
    auto pad = new Node("canvas");
    pad.set("events", 1);
    pad.set("height", 200);
    string[] gestures;
    double[] amounts;
    pad.on(BK_EV_GESTURE, (NodeEvent e) {
        gestures ~= e.text.idup;
        amounts ~= e.a;
    });
    root.add(pad);
    int[3][] touches;
    auto raw = new Node("custom");
    setCustom(raw, CustomHandlers(
        (Node, CustomEvent e) {
            if (e.type == BK_CUSTOM_TOUCH) {
                touches ~= [e.touchId, e.touchPhase, e.mods];
            }
            return e.type == BK_CUSTOM_TOUCH ? 1 : 0;
        },
        null, null, null, 200, 100));
    setTouch(raw, BK_TOUCH_MODE_RAW);
    root.add(raw);

    auto context = new Context(root);
    auto raster = new Raster(400, 500);
    context.render(raster, true);

    const b = button.rect();
    const bx = b[0] + b[2] / 2, by = b[1] + b[3] / 2;
    context.touch(1, BK_TOUCH_DOWN, bx, by);
    check(clicks == 0, "touch: no click before the finger lifts");
    context.touch(1, BK_TOUCH_UP, bx + 2, by);
    check(clicks == 1, "touch: a tap clicks");

    const p = pad.rect();
    const cx = p[0] + p[2] / 2, cy = p[1] + p[3] / 2;
    context.touch(2, BK_TOUCH_DOWN, cx - 20, cy);
    context.touch(3, BK_TOUCH_DOWN, cx + 20, cy);
    foreach (i; 1 .. 4) {
        context.touch(2, BK_TOUCH_MOVE, cx - 20 - 10 * i, cy);
        context.touch(3, BK_TOUCH_MOVE, cx + 20 + 10 * i, cy);
    }
    context.touch(2, BK_TOUCH_UP, cx - 50, cy);
    context.touch(3, BK_TOUCH_UP, cx + 50, cy);
    check(gestures.length == 3, "touch: a spread is three magnify gestures");
    const fields = gestures[0].split(" ");
    check((fields[0].to!int & BK_FROM_TOUCH) != 0, "touch: gesture mods carry BK_FROM_TOUCH");
    check(fields[1].to!int == BK_GESTURE_MAGNIFY && amounts[0] > 0, "touch: a spread magnifies");
    check(fields[2].to!int == cx - p[0] && fields[3].to!int == cy - p[1], "touch: gesture centre");

    gestures = null;
    amounts = null;
    check(context.magnify(cx, cy, 0.25f), "magnify changed something");
    check(gestures.length == 1 && amounts[0] == 0.25f, "magnify: a gesture event");
    check(gestures[0] == "0 1 " ~ (cx - p[0]).to!string ~ " " ~ (cy - p[1]).to!string,
        "magnify: gesture text");

    const r = raw.rect();
    context.touch(4, BK_TOUCH_DOWN, r[0] + 10, r[1] + 10);
    context.touch(4, BK_TOUCH_CANCEL, r[0] + 10, r[1] + 10);
    check(touches.length == 2 && touches[0][0] == 4 && touches[0][1] == BK_TOUCH_DOWN &&
        touches[1][1] == BK_TOUCH_CANCEL && (touches[0][2] & BK_FROM_TOUCH) != 0,
        "touch: raw custom contacts");

    raster.free();
    context.free();
    root.free();
}

/* Wrappers the garbage collector finalizes: their native nodes and contexts are queued and freed at
 * the next safe point, never from the finalizer, which must reach no other D object (the crash
 * this guards against was a finalizer walking a handler store the GC had already freed). */
private void testCollected() {
    foreach (i; 0 .. 20) {
        auto root = new Node("column");
        root.add(new Node("button"));
        auto custom = new Node("custom");
        setCustom(custom, CustomHandlers((Node, CustomEvent) { return 0; }, null, null, null, 10, 10));
        root.add(custom);
        root.on(BK_EV_CLICK, (NodeEvent) {});
        auto context = new Context(root);
        auto raster = new Raster(64, 64);
        context.render(raster, true);
        raster.free();
        new Node("label"); // detached, never freed by hand
    }
    GC.collect();
    auto after = new Node("frame"); // frees what the collection queued
    check(after.handle !is null, "collected: a node after a collection");
    after.free();
}

private void testHostErrors() {
    auto root = new Node("frame");
    auto label = new Node("label");
    root.add(label);

    auto context = new Context(root);
    context.setHost(Host(request: {
        throw new Exception("request failed");
    }));

    label.set("text", "changed");
    check(context.pendingError() !is null, "host exception stored");

    bool threw;
    try {
        context.check();
    }
    catch (Exception e) {
        threw = e.msg == "request failed";
    }
    check(threw, "host exception rethrown");
    check(context.pendingError() is null, "host exception cleared");

    context.free();
    root.free();
}

private void testTheme() {
    check(setTheme("dark"), "dark theme");
    check(themeName() == "dark", "theme name");

    float[4] color;
    check(themeColor("region_bg", color), "theme color");
    check(color[3] > 0, "theme color alpha");

    check(setTheme("light"), "light theme");
    check(themeColor("regular.inner", color), "light theme color");
    check(setTheme("dark"), "restore dark theme");

    const shadow = textShadow();
    setTextShadow(!shadow);
    check(textShadow() == !shadow, "text shadow");
    setTextShadow(shadow);

    const points = fontSizePoints();
    setFontSize(12);
    check(fontSizePoints() == 12.0f, "font size");
    setFontSize(points);

    const generation = themeGeneration();
    check(loadTheme(`{"name":"D test","themes":[{"name":"D Test Dark","mode":"dark",
          "colors":{"button.background":"#302d41"}}]}`) == 1, "load theme");
    check(themeCount() > 0, "theme count");
    check(themeAt(themeCount() - 1) == "D Test Dark", "theme at");
    check(themeIgnored() >= 0, "theme ignored");
    check(setTheme("D Test Dark"), "custom theme");
    check(themeMode() == "dark", "theme mode");
    check(themeGeneration() != generation, "theme generation");

    float[4] custom;
    check(themeColor("button.background", custom), "custom theme color");
    check(setThemeColor("button.background", [0.2f, 0.4f, 0.6f, 1]), "set theme color");
    check(themeColor("button.background", custom) && custom[0] > 0.19f && custom[0] < 0.21f,
          "theme color update");
    check(setThemeNum("button.roundness", 0.25), "set theme number");
    double roundness;
    check(themeNum("button.roundness", roundness) && roundness == 0.25, "theme number");

    check(loadTheme("{") == -1 && themeError().length > 0, "theme load error");
    check(setTheme("dark"), "restore dark theme");

    setScale(1);
    check(scale() == 1.0f, "scale");
    check(unit() > 0, "widget unit");
    check(iconCount() > 0, "icon count");
    check(iconName(1).length > 0, "icon name");
}

private void testCss() {
    auto sheet = Stylesheet.parse(`
        div { color: #ff0000; font-size: 20px; }
        .card { background: #202020; padding: 8px; }
        #main { border: 2px solid #00ff00; }
        div.card:hover { color: #0000ff; }
    `);
    check(sheet.ruleCount() == 4, "css rule count");

    auto element = div("x").class_("card").id("main");
    Style base = Style.init;
    base.fontSize = 11.0f;
    auto style = sheet.compute(element, base, "color: #00ff00");
    check(style.color.g == 1 && style.color.r == 0, "inline style wins");
    check(style.fontSize == 20.0f, "type selector");
    check(style.hasBackground && style.background.r > 0, "class background");
    check(style.borderWidth == 2.0f, "id border");
    check(style.padding[0] == 8.0f && style.padding[2] == 8.0f, "padding shorthand");

    element.setState("hover", true);
    auto hovered = sheet.compute(element, base);
    check(hovered.color.b == 1 && hovered.color.r == 0, "hover pseudo-class");
}

private void testHtml() {
    auto page = body_(
        h1("Hello"),
        p("World ", strong("bold"), " text"),
        div(
            input().attr("type", "text").attr("value", "abc"),
            button("OK")
        ).class_("card"),
        table(
            caption("Data"),
            tbody(
                tr(td("A"), td("B")),
                tr(td("1").attr("colspan", "2"))
            )
        ),
        select_(option("One"), option("Two").attr("selected"))
    );

    auto document = new Document(page, `
        .card { background: #202020; padding: 8px; border: 2px solid #ff8800; }
        button:hover { color: #00ff00; }
    `);

    auto heading = document.find("h1");
    check(heading !is null && heading.node.typeName() == "label", "html h1 label");
    check(heading.node.str("text") == "Hello", "html h1 text");
    check(heading.style().fontSize == 22.0f, "html h1 user-agent size");

    auto card = document.find(".card");
    check(card !is null && card.node.typeName() == "frame", "html card frame");
    check(card.style().hasBackground, "html card background");
    check(card.node.childCount() == 1, "html card flow child");

    auto text = document.find("input[type=text]");
    check(text !is null && text.node.str("value") == "abc", "html text input");

    auto pressable = document.find("button");
    check(pressable.node.typeName() == "button", "html button widget");
    pressable.setState("hover", true);
    document.restyle();
    check(pressable.style().color.g == 1, "html hover restyle");

    auto caption_ = document.find("caption");
    check(caption_ !is null && caption_.node.str("text") == "Data", "html caption");
    check(document.find("table").node.childCount() == 2, "html caption above grid");

    auto dropdown = document.find("select");
    check(dropdown.node.typeName() == "dropdown", "html select dropdown");
    check(dropdown.node.strs("items").length == 2, "html select options");
    check(dropdown.node.num("value") == 1, "html selected option");
}

private bool throwsBui(void delegate() action) {
    try {
        action();
    }
    catch (BuiException) {
        return true;
    }
    return false;
}

private void testReviewFixes() {
    // `[attr*=...]` with a needle longer than the value does not underflow.
    check(div().attr("title", "ab").query("[title*=abcd]").length == 0,
          "substring selector, long needle");
    check(div().attr("title", "xabcx").query("[title*=abc]").length == 1,
          "substring selector match");

    // grid-template-columns counts its tracks.
    auto sheet = Stylesheet.parse(`
        .two { grid-template-columns: 1fr 1fr; }
        .three { grid-template-columns: repeat(3, 1fr); }
    `);
    Style base = Style.init;
    check(sheet.compute(div().class_("two"), base).gridColumns == 2, "grid two tracks");
    check(sheet.compute(div().class_("three"), base).gridColumns == 3, "grid repeat tracks");

    // Negative strides are rejected.
    const(ubyte)[] rgba = new ubyte[16];
    check(throwsBui({ Image.fromRgba(rgba, 2, 2, -1); }), "negative stride");

    // Tree items cannot form cycles or have two parents.
    auto top = new TreeItem("top");
    auto mid = new TreeItem("mid");
    auto leaf = new TreeItem("leaf");
    top.add(mid);
    mid.add(leaf);
    check(throwsBui({ top.add(top); }), "tree self add");
    check(throwsBui({ leaf.add(top); }), "tree cycle add");
    check(throwsBui({ top.add(mid); }), "tree double parent");

    // Realiser fixes.
    auto page = body_(
        input().attr("type", "number").attr("value", "-3"),
        input().attr("type", "radio").attr("name", "g").attr("checked", "").id("r1"),
        input().attr("type", "radio").attr("name", "g").id("r2"),
        button(span("Deep")),
        table(tr(td("shown")), tr(td("gone")).attr("hidden", "").id("hidden"))
    );
    auto document = new Document(page);
    check(document.find("input[type=number]").node.num("value") == -3,
          "number input is not clamped at 0");
    check(document.find("button").node.str("text") == "Deep", "button descendant text");
    check(document.find("#hidden td").node is null, "hidden row not realised");

    auto first = document.find("#r1").node;
    auto second = document.find("#r2").node;
    second.set("value", 1);
    second.dispatch(BK_EV_TOGGLE, null, 0, 0);
    check(first.num("value") == 0 && second.num("value") == 1, "radio group exclusive");
}

private __gshared int collectFlags;

/// A probe object whose destructor records that the GC collected it.
private final class CollectFlag {
    int ticks;
    ~this() {
        ++collectFlags;
    }
}

private NodeHandler captureFlag(CollectFlag flag) {
    return (NodeEvent e) {
        ++flag.ticks;
    };
}

private NodeHandler captureNode(Node node) {
    return (NodeEvent e) {
        node.set("text", "tick");
    };
}

private __gshared int probeTicks;

/// A handler whose only state is a module-level counter, so nothing on the
/// registering frame keeps the delegate alive: its store does.
private NodeHandler captureTick() {
    return (NodeEvent e) {
        ++probeTicks;
    };
}

/// Free R in R -> A, B while A's handler is the only reference to its flag.
/// The caller keeps B, so one store shared by both survivors would keep A's
/// handler (and the flag) alive; a store per survivor root lets both go.
/// A thread gives the probe a stack the main collector no longer scans, so
/// nothing but the handler can reach the flag once `free()` returns.
private Node siblingRetentionProbe() {
    Node survivor;
    auto thread = new Thread({
        auto root = new Node("frame");
        auto first = new Node("frame");
        auto sibling = new Node("frame");
        root.add(first);
        root.add(sibling);
        first.on(BK_EV_CLICK, captureFlag(new CollectFlag()));
        root.free();
        survivor = sibling;
    });
    thread.start();
    thread.join();
    return survivor;
}

/// Build R -> B where B's handler captures R and R's own handler captures a
/// flag. B stays attached and kit-rooted; storing B's handler on B would keep
/// R, its store and the flag alive, so R would never free and release B. A
/// thread gives the probe a stack the main collector no longer scans.
private void ancestorRetentionProbe() {
    auto thread = new Thread({
        auto root = new Node("frame");
        auto child = new Node("frame");
        root.add(child);
        root.on(BK_EV_CLICK, captureFlag(new CollectFlag()));
        child.on(BK_EV_CLICK, captureNode(root));
    });
    thread.start();
    thread.join();
}

/// Free M in R -> M -> S while R stays alive and holds its own handler. S
/// keeps its own handler; if the owner kept a copy of the survivor's entry,
/// the flag would live as long as R. A thread gives the probe a stack the main
/// collector no longer scans.
private Node intermediateFreeProbe() {
    Node root;
    auto thread = new Thread({
        auto outer = new Node("frame");
        auto middle = new Node("frame");
        auto survivor = new Node("frame");
        outer.add(middle);
        middle.add(survivor);
        outer.on(BK_EV_CLICK, captureFlag(new CollectFlag()));
        survivor.on(BK_EV_CLICK, captureFlag(new CollectFlag()));
        middle.free();
        root = outer;
    });
    thread.start();
    thread.join();
    return root;
}

private void testReviewRegressions() {
    // `onKey` binds the key event only; the release must not repeat it.
    int keys;
    auto keyPage = body_(div("key").id("key").onKey((string key) {
        ++keys;
    }));
    auto keyDocument = new Document(keyPage);
    auto keyed = keyDocument.find("#key").node;
    keyed.dispatch(BK_EV_KEY, cast(void*) "a".ptr, 0, 0);
    keyed.dispatch(BK_EV_KEYRELEASE, cast(void*) "a".ptr, 0, 0);
    check(keys == 1, "onKey fires once per key event");

    // A rowspan reserves its column in the following row.
    auto tablePage = body_(table(
        tr(td("a").attr("rowspan", "2").id("span-a"), td("b")),
        tr(td("c").id("span-c"))
    ));
    auto tableDocument = new Document(tablePage);
    check(tableDocument.find("#span-c").outerNode().geom("column") == 1,
          "rowspan reserves a column");

    // A column flex container blockifies its inline children.
    auto flexPage = body_(div(span("a"), span("b")).id("flex")
        .style("display: flex; flex-direction: column"));
    auto flexDocument = new Document(flexPage);
    check(flexDocument.find("#flex").outerNode().childCount() == 2,
          "column flex keeps its items separate");

    // A hidden row group hides its rows.
    auto hiddenPage = body_(table(tbody(tr(td("gone")))
        .attr("hidden", "").id("hidden-body")));
    auto hiddenDocument = new Document(hiddenPage);
    check(hiddenDocument.find("#hidden-body").node is null,
          "hidden tbody is not realised");
    check(hiddenDocument.find("td").node is null,
          "hidden tbody row is not realised");

    // Tree operations reject a node that is not a tree.
    auto label = new Node("label");
    check(throwsBui({ setRoots(label, []); }), "tree type guard");
    label.free();

    // A handler registered before the node is attached moves to the owning
    // wrapper, so handlers added later do not hide it.
    int before, after;
    string order;
    auto handlerRoot = new Node("frame");
    auto handlerChild = new Node("label");
    handlerChild.on((NodeEvent e) {
        if (e.kind == BK_EV_CLICK) {
            ++before;
            order ~= "before";
        }
    });
    handlerRoot.add(handlerChild);
    handlerChild.on((NodeEvent e) {
        if (e.kind == BK_EV_CLICK) {
            ++after;
            order ~= "after";
        }
    });
    handlerChild.dispatch(BK_EV_CLICK, null, 0, 0);
    check(before == 1 && after == 1 && order == "beforeafter",
          "handlers before and after attach both run in order");
    handlerRoot.free();
    handlerChild.dispatch(BK_EV_CLICK, null, 0, 0);
    check(before == 2 && after == 2,
          "an owned child keeps its handlers after the parent is freed");
    handlerChild.free();

    // A handler built outside this frame is reachable only through the node's
    // store, so the store is the only thing keeping the delegate alive and the
    // observation channel lives outside the delegate.
    probeTicks = 0;
    Node probed;
    auto probeThread = new Thread({
        auto n = new Node("frame");
        n.on(BK_EV_CLICK, captureTick());
        probed = n;
    });
    probeThread.start();
    probeThread.join();
    GC.collect();
    probed.dispatch(BK_EV_CLICK, null, 0, 0);
    check(probeTicks == 1, "a store keeps a handler reachable across a collection");
    probed.free();

    // A surviving owned root keeps only its own handler store; sharing it
    // with a sibling would keep an unrelated sibling's handlers, and anything
    // they capture, alive for as long as the survivor lives.
    collectFlags = 0;
    auto surviving = siblingRetentionProbe();
    GC.collect();
    check(collectFlags > 0,
          "a surviving sibling does not pin another survivor's handlers");
    surviving.free();

    // An attached child is a GC root while its native tree lives, but its
    // handlers live on the owning ancestor, so they cannot root that ancestor
    // back and stop it from freeing the tree.
    collectFlags = 0;
    ancestorRetentionProbe();
    GC.collect();
    check(collectFlags > 0,
          "an attached child's handler does not pin its owning ancestor");

    // Freeing an intermediate node hands its survivor's entries to that
    // survivor only; the still-live owner must not keep a copy either.
    collectFlags = 0;
    auto keptRoot = intermediateFreeProbe();
    GC.collect();
    check(collectFlags > 0,
          "freeing an intermediate node does not pin its survivor's handlers");
    keptRoot.free();

    // Moving a handled subtree to another parent keeps its handlers.
    int moved;
    auto firstRoot = new Node("frame");
    auto secondRoot = new Node("frame");
    auto movedNode = new Node("label");
    movedNode.on((NodeEvent e) {
        if (e.kind == BK_EV_CLICK) {
            ++moved;
        }
    });
    firstRoot.add(movedNode);
    movedNode.on((NodeEvent e) {
        if (e.kind == BK_EV_CLICK) {
            ++moved;
        }
    });
    secondRoot.add(movedNode);
    movedNode.dispatch(BK_EV_CLICK, null, 0, 0);
    check(moved == 2 && movedNode.parent() is secondRoot,
          "handlers move with a reparented node");
    firstRoot.free();
    secondRoot.free();
    movedNode.free();

    // Moving an intermediate ancestor keeps handlers that live further up.
    int guarded;
    auto guardRoot = new Node("frame");
    auto guardMiddle = new Node("frame");
    auto guardLeaf = new Node("label");
    guardRoot.add(guardMiddle);
    guardLeaf.on((NodeEvent e) {
        if (e.kind == BK_EV_CLICK) {
            ++guarded;
        }
    });
    guardMiddle.add(guardLeaf);
    auto guardSecond = new Node("frame");
    guardSecond.add(guardMiddle);
    guardLeaf.dispatch(BK_EV_CLICK, null, 0, 0);
    check(guarded == 1, "handlers survive moving an intermediate ancestor");
    guardSecond.free();
    guardMiddle.free();
    guardLeaf.free();
    guardRoot.free();

    // A C-owned child gets one cached borrowed wrapper, and handlers added
    // through it see the kit's events.
    auto panel = new Node("panel");
    auto body = panel.child(0);
    check(body !is null, "panel body child");
    check(panel.child(0) is body, "borrowed wrapper is cached");
    body.set("events", true);
    int enters;
    body.on(BK_EV_ENTER, (NodeEvent) {
        ++enters;
    });
    auto content = new Node("label");
    content.set("text", "body");
    body.add(content);
    auto panelContext = new Context(panel);
    auto panelRaster = new Raster(200, 160);
    panelContext.render(panelRaster, true);
    const bodyRect = body.rect();
    check(bodyRect[2] > 0 && bodyRect[3] > 0, "panel body laid out");
    panelContext.motion(bodyRect[0] + bodyRect[2] / 2,
                        bodyRect[1] + bodyRect[3] / 2, 0);
    check(enters == 1, "borrowed wrapper handler runs");
    int refreshed;
    body.free();
    body.on(BK_EV_ENTER, (NodeEvent) {
        ++refreshed;
    });
    body.dispatch(BK_EV_ENTER, null, 0, 0);
    check(enters == 1 && refreshed == 1,
          "a freed borrowed wrapper does not revive its old handlers");
    // The handler lives on the owning wrapper's store, so collecting the
    // borrowed wrapper does not drop it.
    panelContext.motion(0, 0, 0);
    body = null;
    GC.collect();
    panelContext.motion(bodyRect[0] + bodyRect[2] / 2,
                        bodyRect[1] + bodyRect[3] / 2, 0);
    check(enters == 1 && refreshed == 2, "handlers outlive the borrowed wrapper");
    panelRaster.free();
    panelContext.free();
    panel.free();
    content.free();

    // The texture accessor returns the texture ID, not a success flag.
    static assert(is(typeof(Video.init.texture(0)) == int),
                  "Video.texture returns a texture id");

    // A document that takes over an existing element tree rebinds the state
    // callback instead of keeping the old document's hook.
    auto rebindPage = body_(div("x").id("box"));
    auto firstDocument = new Document(rebindPage, "#box { width: 50vw; }");
    auto secondDocument = new Document(rebindPage, "#box { width: 50vw; }");
    secondDocument.setViewport(200, 100);
    check(secondDocument.find("#box").outerNode().geom("reqwidth") == 100,
          "second document viewport applied");
    secondDocument.find("#box").node.dispatch(BK_EV_ENTER, null, 0, 0);
    check(secondDocument.find("#box").outerNode().geom("reqwidth") == 100,
          "state callback follows the current document");
    firstDocument.dispose();
    check(secondDocument.find("#box").node !is null,
          "disposing an older document leaves the newer mount");
    secondDocument.restyle();
    secondDocument.dispose();

    // A remount that fails (display: none) hands the element hooks back to
    // the document that still owns the realised tree.
    auto hookPage = body_(div("x").id("hook"));
    auto hookOwner = new Document(hookPage);
    auto hookElement = hookOwner.find("#hook");
    check(hookElement.node !is null, "ownership test element is realised");
    bool rejected;
    try {
        (new Document(hookPage, "body { display: none; }")).dispose();
    }
    catch (BuiException) {
        rejected = true;
    }
    check(rejected, "a display:none root is rejected");
    hookOwner.dispose();
    check(hookElement.node is null,
          "a failed remount restores the previous document's hooks");

    // Freeing a root closes the popups it owns before the C node disappears.
    auto popupRoot = new Node("frame");
    auto popupContext = new Context(popupRoot);
    popupContext.openMenu(popupRoot, [new MenuItem("One", {})]);
    check(popupContext.popupCount() == 1, "root popup opened");
    // The handler's body does not matter here: it parks an entry in the root's
    // store keyed by the popup's native node, which the kit destroys on close,
    // so neither the close nor the root's free may read that key as a node.
    popupContext.popup(0).on(BK_EV_CLICK, captureTick());
    popupContext.closePopups();
    check(popupContext.popupCount() == 0, "closePopups drops the popup");
    popupRoot.free();
    check(popupContext.popupCount() == 0, "freeing the root closes its popups");
    popupContext.free();

    // A disposed document releases its kit root and the element tree can be
    // mounted again.
    auto disposablePage = body_(div("x").id("box"));
    auto disposable = new Document(disposablePage);
    auto disposableRoot = disposable.node();
    check(disposableRoot !is null, "document root");
    disposable.dispose();
    check(disposable.node() is null, "document dispose drops the kit root");
    check(disposableRoot.handle is null, "disposed root node is freed");
    auto remounted = new Document(disposablePage, "#box { color: #00ff00; }");
    check(remounted.find("#box").node !is null, "element tree remounts after dispose");
    disposable.dispose();
    check(remounted.find("#box").node !is null,
          "disposing the old document again leaves the remounted nodes");
    remounted.restyle();
    remounted.dispose();

    // Disposing clears node wrappers for hidden elements too. The next
    // document skips them, so they must not keep pointing at freed nodes.
    auto hidingPage = body_(div("x").id("hidden-box"));
    auto hidingDocument = new Document(hidingPage);
    auto hiddenElement = hidingDocument.find("#hidden-box");
    check(hiddenElement !is null, "element for the hide test");
    hiddenElement.attr("hidden", "");
    hidingDocument.dispose();
    auto hidingAgain = new Document(hidingPage);
    check(hidingAgain.find("#hidden-box").node is null, "hidden element stays hidden");
    hidingAgain.restyle();
    hidingAgain.dispose();

    // `clear` detaches children so their wrappers can be released.
    auto detachRoot = new TreeItem("detach");
    auto detachChild = new TreeItem("child");
    detachRoot.add(detachChild);
    check(detachChild.parent() is detachRoot, "tree parent before clear");
    detachRoot.clear();
    check(detachChild.parent() is null, "tree clear detaches children");
    detachChild.free();
    check(detachChild.handle is null, "detached child frees");
    detachRoot.free();
    check(detachRoot.handle is null, "detached root frees");

    // Making a child a root detaches it from its old parent in the kit.
    auto oldParent = new TreeItem("parent");
    auto promoted = new TreeItem("child");
    oldParent.add(promoted);
    auto tree = new Node("tree");
    setRoots(tree, [promoted]);
    check(promoted.parent() is null, "a tree root has no parent");
    check(oldParent.childCount() == 0, "setRoots detaches from the old parent");
    setRoots(tree, []);
    tree.free();
    promoted.free();
    oldParent.free();

    // Promoting a selected item detaches it from the source parent; the
    // selection keeps the wrapper alive until it is cleared or the tree goes.
    auto sourceTree = new Node("tree");
    auto destTree = new Node("tree");
    auto sourceParent = new TreeItem("source");
    auto selectedChild = new TreeItem("selected");
    sourceParent.add(selectedChild);
    setRoots(sourceTree, [sourceParent]);
    select(sourceTree, selectedChild);
    setRoots(destTree, [selectedChild]);
    check(selectedChild.parent() is null, "promoted selection is detached");
    setRoots(destTree, []);
    selectedChild.free();
    check(selectedChild.handle !is null, "selection retains the promoted item");
    check(selected(sourceTree) is selectedChild, "source tree keeps its selection");
    select(sourceTree, null);
    selectedChild.free();
    check(selectedChild.handle is null, "clearing the selection releases the item");
    setRoots(sourceTree, []);
    sourceTree.free();
    destTree.free();
    sourceParent.free();

    // Promoting many siblings detaches them in one compaction pass.
    auto batchParent = new TreeItem("batch");
    TreeItem[] batchKids;
    foreach (i; 0 .. 64) {
        auto kid = new TreeItem("kid");
        batchParent.add(kid);
        batchKids ~= kid;
    }
    auto batchTree = new Node("tree");
    setRoots(batchTree, batchKids);
    check(batchParent.childCount() == 0, "setRoots detaches a batch of siblings");
    check(rowCount(batchTree) == 64, "batch roots are rows");
    setRoots(batchTree, []);
    batchTree.free();
    batchParent.free();
    foreach (kid; batchKids) {
        kid.free();
    }

    // Removing a tree's roots clears ownership for the whole subtree, so a
    // later promotion cannot follow a pointer to the freed tree.
    auto staleTree = new Node("tree");
    auto staleParent = new TreeItem("parent");
    auto staleChild = new TreeItem("child");
    auto staleLeaf = new TreeItem("leaf");
    staleParent.add(staleChild);
    staleChild.add(staleLeaf);
    setRoots(staleTree, [staleParent]);
    setRoots(staleTree, []);
    staleParent.free();
    staleTree.free();
    auto freshTree = new Node("tree");
    setRoots(freshTree, [staleLeaf]);
    check(rowCount(freshTree) == 1, "promotion after a freed tree still works");
    setRoots(freshTree, []);
    freshTree.free();
    staleLeaf.free();
    staleChild.free();

    // Promoting a row out of an idle tree redraws the tree that lost it.
    auto sourceShell = new Node("frame");
    auto invalidated = new Node("tree");
    invalidated.pack("fill", 1);
    auto invalidatedParent = new TreeItem("parent");
    auto invalidatedChild = new TreeItem("child");
    invalidatedParent.add(invalidatedChild);
    setRoots(invalidated, [invalidatedParent]);
    sourceShell.add(invalidated);
    auto sourceContext = new Context(sourceShell);
    auto sourceRaster = new Raster(240, 140);
    sourceContext.render(sourceRaster, true);
    check(!sourceContext.needsRender(), "source tree is idle after render");
    auto destinationShell = new Node("frame");
    auto destination = new Node("tree");
    destinationShell.add(destination);
    auto destinationContext = new Context(destinationShell);
    auto destinationRaster = new Raster(240, 140);
    destinationContext.render(destinationRaster, true);
    setRoots(destination, [invalidatedChild]);
    check(sourceContext.needsRender(), "promotion invalidates the source tree");
    setRoots(destination, []);
    setRoots(invalidated, []);
    sourceRaster.free();
    destinationRaster.free();
    sourceContext.free();
    destinationContext.free();
    sourceShell.free();
    destinationShell.free();
    invalidatedParent.free();
    invalidatedChild.free();

    // A rename keeps the item that started the edit, even when a promotion
    // shifts the source rows while the edit is open.
    auto renameShell = new Node("frame");
    auto renameTree = new Node("tree");
    renameTree.pack("fill", 1);
    auto renameBefore = new TreeItem("before");
    auto renameTarget = new TreeItem("target");
    auto renameAfter = new TreeItem("after");
    setRoots(renameTree, [renameBefore, renameTarget, renameAfter]);
    renameShell.add(renameTree);
    auto renameContext = new Context(renameShell);
    auto renameRaster = new Raster(240, 140);
    renameContext.render(renameRaster, true);
    const targetRect = rowRect(renameTree, 1);
    const targetX = targetRect[0] + targetRect[2] / 2;
    const targetY = targetRect[1] + targetRect[3] / 2;
    renameContext.press(targetX, targetY, 0);
    renameContext.press(targetX, targetY, 0);
    renameContext.release(targetX, targetY, 0);
    auto renameDestShell = new Node("frame");
    auto renameDest = new Node("tree");
    renameDestShell.add(renameDest);
    auto renameDestContext = new Context(renameDestShell);
    auto renameDestRaster = new Raster(240, 140);
    renameDestContext.render(renameDestRaster, true);
    auto renameHost = new TreeItem("host");
    setRoots(renameDest, [renameHost]);
    setRoots(renameDest, [renameHost, renameBefore]);
    renameContext.key("renamed");
    renameContext.key("", "Return");
    check(renameTarget.label == "renamed", "rename follows the promoted item");
    check(renameAfter.label == "after" && renameBefore.label == "before",
          "rename does not retarget a shifted row");
    setRoots(renameDest, []);
    setRoots(renameTree, []);
    renameRaster.free();
    renameDestRaster.free();
    renameContext.free();
    renameDestContext.free();
    renameShell.free();
    renameDestShell.free();
    renameBefore.free();
    renameTarget.free();
    renameAfter.free();
    renameHost.free();

    // A rename keeps its retained target when promoting a preceding nested
    // row shrinks the source below the index the edit started at.
    auto shiftShell = new Node("frame");
    auto shiftTree = new Node("tree");
    shiftTree.pack("fill", 1);
    int renameEvents;
    shiftTree.on(BK_EV_RENAME, (NodeEvent) {
        ++renameEvents;
    });
    auto shiftParent = new TreeItem("parent");
    auto shiftMiddle = new TreeItem("middle");
    auto shiftTarget = new TreeItem("target");
    shiftParent.add(shiftMiddle);
    shiftParent.add(shiftTarget);
    setRoots(shiftTree, [shiftParent]);
    shiftShell.add(shiftTree);
    auto shiftContext = new Context(shiftShell);
    auto shiftRaster = new Raster(240, 140);
    shiftContext.render(shiftRaster, true);
    check(rowCount(shiftTree) == 3, "nested tree rows before rename");
    const shiftRect = rowRect(shiftTree, 2);
    const shiftX = shiftRect[0] + shiftRect[2] / 2;
    const shiftY = shiftRect[1] + shiftRect[3] / 2;
    shiftContext.press(shiftX, shiftY, 0);
    shiftContext.press(shiftX, shiftY, 0);
    shiftContext.release(shiftX, shiftY, 0);
    auto shiftDestShell = new Node("frame");
    auto shiftDest = new Node("tree");
    shiftDestShell.add(shiftDest);
    auto shiftDestContext = new Context(shiftDestShell);
    auto shiftDestRaster = new Raster(240, 140);
    shiftDestContext.render(shiftDestRaster, true);
    setRoots(shiftDest, [shiftMiddle]);
    check(rowCount(shiftTree) == 2, "promotion shrinks the rename source");
    shiftContext.key("shifted");
    shiftContext.key("", "Return");
    check(shiftTarget.label == "shifted",
          "rename keeps the retained target past its old row index");
    check(shiftMiddle.label == "middle", "rename does not retarget the new row");
    check(renameEvents == 1, "rename reports its source row");

    // A target promoted out of the source during the edit still gets the new
    // label, but the source has no row to report, so it emits no event.
    const awayRect = rowRect(shiftTree, 1);
    const awayX = awayRect[0] + awayRect[2] / 2;
    const awayY = awayRect[1] + awayRect[3] / 2;
    shiftContext.press(awayX, awayY, 0);
    shiftContext.press(awayX, awayY, 0);
    shiftContext.release(awayX, awayY, 0);
    setRoots(shiftDest, [shiftTarget]);
    check(rowCount(shiftTree) == 1, "promotion removes the rename target");
    shiftContext.key("away");
    shiftContext.key("", "Return");
    check(shiftTarget.label == "away",
          "rename still updates a target promoted out of the tree");
    check(renameEvents == 1, "a promoted rename target reports no source row");
    check(rowCount(shiftTree) == 1, "the source keeps its remaining row");

    setRoots(shiftDest, []);
    setRoots(shiftTree, []);
    shiftRaster.free();
    shiftDestRaster.free();
    shiftContext.free();
    shiftDestContext.free();
    shiftShell.free();
    shiftDestShell.free();
    shiftMiddle.free();
    shiftTarget.free();
    shiftParent.free();

    // Every wrapper surface rejects an empty node the same way.
    Node empty;
    check(throwsBui({ insertText(empty, 0, "x"); }), "textarea handle guard");
    check(throwsBui({ addItem(empty, CanvasItem.rect(1, 0, 0, 1, 1)); }),
          "canvas handle guard");
    check(throwsBui({ requestFrame(empty); }), "custom frame guard");
    check(throwsBui({ setCursor(empty, 0); }), "custom cursor guard");
    check(throwsBui({ hasFocus(empty); }), "custom focus guard");

    // Rectangles and ovals share their construction path.
    auto rectItem = CanvasItem.rect(7, 1, 2, 3, 4,
                                    [0.1f, 0.2f, 0.3f, 0.4f],
                                    [0.5f, 0.6f, 0.7f, 0.8f]);
    check(rectItem.id == 7 && rectItem.type == BK_ITEM_RECT, "canvas rect type");
    check(rectItem.coords.length == 4 && rectItem.coords[0] == 1 &&
          rectItem.coords[3] == 4, "canvas rect coords");
    check(rectItem.fill[1] == 0.2f && rectItem.outline[3] == 0.8f,
          "canvas rect colors");
    auto ovalItem = CanvasItem.oval(8, 5, 6, 7, 8);
    check(ovalItem.id == 8 && ovalItem.type == BK_ITEM_OVAL, "canvas oval type");
    check(ovalItem.coords.length == 4 && ovalItem.coords[0] == 5 &&
          ovalItem.coords[3] == 8, "canvas oval coords");
    check(ovalItem.fill[3] == 0 && ovalItem.outline[3] == 0, "canvas oval defaults");

    // The color parser shares the CSS token helpers.
    Color parsed;
    check(tryParseColor("  ReD ", parsed) && parsed.r == 1 && parsed.g == 0 &&
          parsed.a == 1, "color name trim and case");
    check(tryParseColor("#0f08", parsed) && parsed.r == 0 && parsed.g == 1 &&
          parsed.b == 0 && parsed.a > 0.53 && parsed.a < 0.54,
          "color short hex with alpha");
    check(tryParseColor("rgb(100% 0% 50% / 50%)", parsed) &&
          parsed.r == 1 && parsed.b > 0.49 && parsed.b < 0.51 &&
          parsed.a > 0.49 && parsed.a < 0.51, "color rgb percentages");
    check(tryParseColor(" hsl(120, 100%, 25%) ", parsed) && parsed.g > 0.49,
          "color hsl whitespace");
    check(!tryParseColor("currentcolor", parsed), "color keyword rejected");
}

private void testRsx() {
    int count = 3;
    string label = "dynamic";

    auto page = mixin(rsx!`
        <body class="app">
            <style>
                .app { background: #202020; padding: 6px; }
                h1 { color: #ff0000; font-size: 22px; }
            </style>
            <h1>Hello &amp; welcome</h1>
            <p id="line">Count: {count} and {label}</p>
            <div id="main" class="panel card">
                <span>Span</span>
                <strong>Bold</strong>
            </div>
            <button onclick={() { ++count; }}>Go</button>
            <input type="text" value="abc">
            <input type="checkbox" checked>
            <img src="pic.png" width="32" height="32" alt="pic">
            <my-widget data-x="1">Custom</my-widget>
        </body>
    `);

    auto document = new Document(page);

    auto heading = document.find("h1");
    check(heading.node.str("text") == "Hello & welcome", "rsx entities");
    check(heading.style().fontSize == 22.0f, "rsx style element");

    auto line = document.find("#line");
    check(line.node.str("text") == "Count: 3 and dynamic", "rsx interpolation");
    line.setText("Count: 4");
    check(line.node.str("text") == "Count: 4", "rsx setText");

    auto main_ = document.find("#main");
    check(main_ !is null && main_.attrValue("class") == "panel card", "rsx class");
    check(main_.children().length == 2, "rsx children");

    auto button = document.find("button");
    check(button.node.typeName() == "button" && button.node.str("text") == "Go",
          "rsx button");

    auto text = document.find("input[type=text]");
    check(text.node.typeName() == "text" && text.node.str("value") == "abc",
          "rsx text input");

    auto checkbox = document.find("input[type=checkbox]");
    check(checkbox.node.typeName() == "checkbox" && checkbox.node.num("value") == 1,
          "rsx checkbox");

    auto image = document.find("img");
    check(image.node.typeName() == "image", "rsx image");
    check(document.find("my-widget").attrValue("data-x") == "1", "rsx custom tag");

    string cls = "one two";
    bool on = true;
    bool off = false;
    auto dynamic = mixin(rsx!`
        <div class={cls}>
            <span hidden={on}>x</span>
            <span disabled={off}>y</span>
        </div>
    `);
    check(dynamic.attrValue("class") == "one two", "rsx dynamic class");
    check(dynamic.children()[0].hasAttr("hidden"), "rsx dynamic flag on");
    check(!dynamic.children()[1].hasAttr("disabled"), "rsx dynamic flag off");

    auto raw = mixin(rsx!`
        <div id="raw">{r"C:\tmp\"}</div>
    `);
    auto rawDocument = new Document(raw);
    check(rawDocument.find("#raw").node.str("text") == r"C:\tmp\",
          "rsx raw string expression");

    // Delimited q strings can contain double quotes; the scanner must stop at
    // the matching close delimiter, not the first quote.
    auto delimited = mixin(rsx!`
        <div id="delimited">{q"[a \" }x]"}</div>
    `);
    auto delimitedDocument = new Document(delimited);
    check(delimitedDocument.find("#delimited").node.str("text") == q"[a \" }x]",
          "rsx delimited q string expression");

    // Nested delimiters are content until the matching outer close.
    auto nested = mixin(rsx!`
        <div id="nested">{q"(a (b) } c)"}</div>
    `);
    auto nestedDocument = new Document(nested);
    check(nestedDocument.find("#nested").node.str("text") == q"(a (b) } c)",
          "rsx nested delimited q string expression");
}

private void testCapi() {
    int major, minor, patch;
    bui_get_version(&major, &minor, &patch);
    check(major == BUI_KIT_VERSION_MAJOR && minor == BUI_KIT_VERSION_MINOR &&
          patch == BUI_KIT_VERSION_PATCH, "stable C API version");
    check(cslice(bui_version_string()) == "BUI " ~ BUI_KIT_VERSION_STRING,
          "stable C API version string");
}

/* Screens: a split, an edge dragged, a region sized and refused values, the layout saved. */
void testScreen() {
    auto screen = new Node("screen");
    auto first = new Node("area");
    first.set("editor", "3D Viewport");
    screen.add(first);
    int made;
    screen.onArea((NodeEvent e) {
        if (cast(int) e.b == BK_AREA_NEW) {
            made++;
        }
    });
    auto context = new Context(screen);
    auto raster = new Raster(800, 600);
    context.render(raster, true);
    auto right = first.split('v', 0.75f);
    check(right !is null && made == 1, "split makes an area");
    context.render(raster, false);
    auto r0 = first.rect, r1 = right.rect;
    check(r1[0] > r0[0] + r0[2], "the new area is on the right");
    const edge = r0[0] + r0[2] + 1;
    context.motion(edge, 300, 0);
    context.press(edge, 300, 0);
    context.motion(edge - 50, 300, 0);
    context.motion(edge - 100, 300, 0);
    context.release(edge - 100, 300, 0);
    context.render(raster, false);
    check(first.rect[2] < r0[2] - 90, "the edge moved");
    check(cslice(BK_get_str(screen.handle, "layout")).length > 0, "the layout as text");

    // A D-owned node in an area the screen made keeps its handlers when that area closes.
    auto pane = new Node("column");
    right.add(pane);
    int clicks;
    pane.onClick((NodeEvent) { ++clicks; });
    check(right.close(), "close an area");
    pane.dispatch(BK_EV_CLICK, null, 0, 0);
    check(clicks == 1, "a D-owned node keeps its handlers when its area closes");

    // ... and when its area joins into a neighbor (or is docked away: the same notice).
    auto joining = first.split('v', 0.75f);
    auto joined = new Node("column");
    joining.add(joined);
    int joinedClicks;
    joined.onClick((NodeEvent) { ++joinedClicks; });
    check(first.join(joining), "join an area");
    joined.dispatch(BK_EV_CLICK, null, 0, 0);
    check(joinedClicks == 1, "a D-owned node keeps its handlers when its area joins");

    // A close handler that frees a D-owned node of the closing area: no walk reaches it.
    auto closing = first.split('v', 0.75f);
    auto freed = new Node("column");
    closing.add(freed);
    freed.onClick((NodeEvent) {});
    closing.onArea((NodeEvent e) {
        if (cast(int) e.b == BK_AREA_CLOSE) {
            freed.free();
        }
    });
    check(closing.close(), "close an area whose handler frees its node");
    check(freed.handle is null, "the handler freed it");

    // A D-owned area that closes takes its nodes' handlers, as `remove()` does: its close
    // button, whose handler holds the area, keeps the handler when the area is freed after.
    auto other = first.split('v', 0.5f);
    auto closeButton = new Node("button");
    first.add(closeButton);
    int pressed;
    closeButton.onClick((NodeEvent) {
        if (first !is null) {
            ++pressed;
        }
    });
    check(other !is null && first.close(), "close the D-owned area");
    first.free();
    closeButton.dispatch(BK_EV_CLICK, null, 0, 0);
    check(pressed == 1, "the area's nodes keep their handlers once it is freed");

    auto area = new Node("area");
    auto side = new Node("sidebar");
    check(BK_set_num(side.handle, "size", 200) == 1, "a sidebar's size");
    check(BK_set_str(side.handle, "side", "top") == 0, "a sidebar is never on top");
    area.add(side);
    area.add(new Node("column"));
    check(BK_node_add(area.handle, (new Node("column")).handle, -1) == 0, "one main region");
    auto areaContext = new Context(area);
    areaContext.render(new Raster(600, 400), true);
    check(side.rect[2] == 200, "the sidebar is 200 px");
    writeln("screen: ok");
}

/// A probe for a mark's sink: its destructor reports that the handler which
/// owned it was released, so the caller can see a lost sink.
private final class MarkFlag {
    int* released;
    int ticks;
    this(int* released) {
        this.released = released;
    }
    ~this() {
        ++*released;
    }
}

/// A mark handler that owns a flag nothing else reaches: the flag is
/// released only when the handler is, so the collector reports a lost sink.
private RowIconHandler captureMarkFlag(int* calls, int* released) {
    auto flag = new MarkFlag(released);
    return (RowIcon at) {
        ++*calls;
        flag.ticks = flag.ticks; /* keep the flag alive in the closure */
    };
}

/// A host that outlives the probe thread, so the tree's owner keeps the
/// mark's sink: in the fixed binding the sink stays attached to the owner,
/// and in the broken one the handler's epoch drops it.
private __gshared Node g_markProbeHost;

/// The probe's counters outlive the probe: the sink may be finalized after the
/// call returns, and a stack slot would be gone by then.
private __gshared int markProbeCalls, markProbeReleased;

/// Register a mark and then a handler on a tree, and report whether the
/// mark's sink was released. A thread gives the probe a stack the main
/// collector no longer scans, so nothing but the owner reaches the sink.
private void markEpochProbe(int* calls, int* released) {
    auto thread = new Thread({
        auto host = new Node("frame");
        auto tree = new Node("tree");
        host.add(tree);
        tree.setRowIcon(captureMarkFlag(calls, released));
        tree.on((NodeEvent e) { });
        g_markProbeHost = host;
    });
    thread.start();
    thread.join();
}

private void freeMarkProbe() {
    if (g_markProbeHost !is null) {
        g_markProbeHost.free();
        g_markProbeHost = null;
    }
}

/// Build a frame around a marked tree and return the tree. The frame is
/// reachable only through the tree's native parent, so the next collection
/// takes it; a thread gives the probe a stack the main collector no longer
/// scans, so no D reference keeps the frame alive.
private Node collectedMarkProbe(int* calls) {
    Node tree;
    auto thread = new Thread({
        auto host = new Node("frame");
        auto t = new Node("tree");
        host.add(t);
        auto folder = new TreeItem("src");
        folder.add(new TreeItem("main.d"));
        setRoots(t, [folder]);
        t.setRowIcon((RowIcon at) { ++*calls; });
        tree = t;
    });
    thread.start();
    thread.join();
    return tree;
}
