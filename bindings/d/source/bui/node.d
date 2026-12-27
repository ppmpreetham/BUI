/* A node in the kit's retained tree: layouts, widgets, views, editors.
 *
 * `new Node("button")` owns its C node; `free()` releases it (the destructor
 * does it too). Nodes attached to a parent are kept alive by the kit's
 * reference hooks, exactly like Python wrappers: dropping the D reference is
 * safe while the parent holds the node.
 *
 * A node the kit owns (a panel body, a popup, a picker part) gets one cached
 * borrowed wrapper, retained by the kit for the node's lifetime, so handlers
 * added through `parent().child(i)` see the node's events too. Those handlers
 * are stored on the topmost D-owned wrapper, not on the rooted borrowed
 * wrapper, so a handler closure cannot keep the owning tree alive. When that
 * wrapper is freed, each detached D-owned child takes its own subtree's
 * handlers into its own store.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
module bui.node;

import core.memory : GC;

import bui.errors : BuiException;
import bui.image : Image;
import bui.internal.collected : deferFree, freeCollected;
import bui.internal.refs : ensureRefHooks;
import bui.internal.util : cslice, cstr;
import bui.kit;
import bui.menu : MenuItem, setMenuItems;
import bui.video : Video;

/// One event from the kit, delivered to a node's handlers.
struct NodeEvent {
    /// The node that received it.
    Node node;
    /// `BK_EV_*`.
    int kind;
    /// The kit's payload: a callback object, a C string for raw events and gestures, or null.
    void* ref_;
    double a;
    double b;
    /// The text of a raw event (`BK_EV_PRESS` .. `BK_EV_WHEEL`, `BK_EV_KEYRELEASE`) or a gesture
    /// (`BK_EV_GESTURE`: "mods kind x y"), else empty.
    const(char)[] text;
}

alias NodeHandler = void delegate(NodeEvent event);

/// A live view of a node's string list property (`BK_strs_*`), without copying.
struct Strs {
    Node node;
    string key;

    int length() const {
        return BK_strs_count(node.handle, cstr(key));
    }

    const(char)[] opIndex(size_t i) const {
        return cslice(BK_strs_get(node.handle, cstr(key), cast(int) i));
    }

    int opApply(scope int delegate(const(char)[] value) dg) const {
        const auto n = length;
        foreach (i; 0 .. n) {
            if (auto r = dg(opIndex(i))) {
                return r;
            }
        }
        return 0;
    }
}

/// Handlers for one node plus the wrapper epoch they were registered under.
/// `Node.free()` bumps a borrowed wrapper's epoch, which invalidates those
/// handlers even though the kit still owns the native node.
private struct HandlerSet {
    NodeHandler[] handlers;
    size_t epoch;
}

private __gshared size_t g_handlerEpoch;

private size_t nextHandlerEpoch() {
    return ++g_handlerEpoch;
}

private struct HandlerEntry {
    BKNode* node;
    HandlerSet set;
    /// One node-scoped object, e.g. the sink behind a host-drawn mark. It
    /// lives on the entry, not on the handler set: a new epoch replaces the
    /// handlers, and the sink belongs to the node, so it must survive that.
    Object attached;
    HandlerEntry* next;
}

/// Event handlers registered on kit-owned nodes, keyed by the node they
/// belong to. The store lives on the topmost D-owned wrapper, so a borrowed
/// wrapper rooted by the kit stays free of handler closures and an attached
/// child never roots its owning ancestor through one.
///
/// Entries are allocated one at a time and linked, so handing a detached
/// survivor its entries is a pointer move: `Node.free()` also runs from the GC
/// finalizer, where allocating is not allowed. A block per handled node also
/// keeps one store from pinning another store's handler closures.
///
/// A key can outlive its native node: the kit destroys a popup without a word
/// to D, so the entry stays behind. Lookups only compare the pointer, and the
/// subtree moves below walk the live native tree instead of the entries, so a
/// dead key is never dereferenced.
private struct HandlerStore {
    private HandlerEntry* first;

    /// True when nothing is registered here, so a subtree walk has nothing to
    /// look up.
    bool empty() const {
        return first is null;
    }

    private HandlerEntry* find(BKNode* node) {
        for (auto entry = first; entry !is null; entry = entry.next) {
            if (entry.node is node) {
                return entry;
            }
        }
        return null;
    }

    void add(BKNode* node, NodeHandler handler, size_t epoch) {
        auto entry = find(node);
        if (entry is null) {
            first = new HandlerEntry(node, HandlerSet([handler], epoch), null, first);
        }
        else if (entry.set.epoch != epoch) {
            // A new epoch replaces the handlers, but the attached object
            // belongs to the node: the kit still draws into it, so it stays.
            entry.set = HandlerSet([handler], epoch);
        }
        else {
            entry.set.handlers ~= handler;
        }
    }

    /// Take `entry` over from another store. It is a pointer move, so the
    /// handler closures and the attached object are not copied, and a store
    /// that already holds an entry for the same node takes them over, so a
    /// node is never listed twice.
    void adopt(HandlerEntry* entry) {
        if (entry is null) {
            return;
        }
        auto existing = find(entry.node);
        if (existing !is null) {
            if (entry.set.handlers.length) {
                if (existing.set.epoch != entry.set.epoch) {
                    existing.set = entry.set;
                }
                else {
                    existing.set.handlers ~= entry.set.handlers;
                }
            }
            if (entry.attached !is null) {
                existing.attached = entry.attached;
            }
            return;
        }
        entry.next = first;
        first = entry;
    }

    /// Replace the one object attached to `node` (a draw sink, not an event
    /// handler): a new registration releases the old one by overwriting it.
    void attach(BKNode* node, Object value) {
        auto entry = find(node);
        if (entry is null) {
            first = new HandlerEntry(node, HandlerSet.init, value, first);
        }
        else {
            entry.attached = value;
        }
    }

    Object attached(BKNode* node) {
        auto entry = find(node);
        return entry is null ? null : entry.attached;
    }

    /// Take the entry for `node` out of this store, or null when it has none.
    /// The entry travels as a pointer: its handlers and its attached object
    /// stay with it.
    HandlerEntry* take(BKNode* node) {
        for (auto p = &first; *p !is null; p = &(*p).next) {
            if ((*p).node is node) {
                auto entry = *p;
                *p = entry.next;
                entry.next = null;
                return entry;
            }
        }
        return null;
    }

    HandlerSet get(BKNode* node) {
        auto entry = find(node);
        return entry is null ? HandlerSet.init : entry.set;
    }

    /// Move the entry for `node`, if there is one, into `target`.
    private void moveEntry(BKNode* node, HandlerStore* target) {
        target.adopt(take(node));
    }

    /// Move every entry for `root`'s subtree into `target`, walking the native
    /// tree so only live nodes are looked up: a key left by a node the kit
    /// destroyed is never read.
    void takeSubtree(BKNode* root, HandlerStore* target) {
        if (empty) {
            return;
        }
        moveEntry(root, target);
        for (int i = 0, n = BK_node_child_count(root); i < n; ++i) {
            takeSubtree(BK_node_child(root, i), target);
        }
    }

    /// Move every entry for `root`'s subtree into an empty `target`, without
    /// searching it: the two stores are disjoint, so one subtree walk plus one
    /// link per entry is enough. A target that already holds entries uses
    /// `takeSubtree` instead, because those entries may collide.
    void takeSubtreeDisjoint(BKNode* root, HandlerStore* target) {
        if (empty) {
            return;
        }
        target.append(take(root));
        for (int i = 0, n = BK_node_child_count(root); i < n; ++i) {
            takeSubtreeDisjoint(BK_node_child(root, i), target);
        }
    }

    /// Drop every entry for `root`'s subtree, over the native tree for the same
    /// reason.
    void dropSubtree(BKNode* root) {
        if (empty) {
            return;
        }
        take(root);
        for (int i = 0, n = BK_node_child_count(root); i < n; ++i) {
            dropSubtree(BK_node_child(root, i));
        }
    }

    void drop() {
        first = null;
    }

    /// Invalidate every handler without releasing attached objects. A
    /// borrowed wrapper's native node is the kit's and may still draw through
    /// an attached sink, so the sink must stay reachable; only the handlers
    /// registered through this wrapper go. Entries that hold no sink are
    /// unlinked, so they do not keep their closures alive.
    void clearHandlers() {
        for (auto p = &first; *p !is null;) {
            auto entry = *p;
            entry.set = HandlerSet.init;
            if (entry.attached is null) {
                *p = entry.next;
            }
            else {
                p = &entry.next;
            }
        }
    }

    /// Append an entry without looking for its key: the caller knows the
    /// source and target stores are disjoint.
    private void append(HandlerEntry* entry) {
        if (entry is null) {
            return;
        }
        entry.next = first;
        first = entry;
    }
}

/// The existing wrapper for a C node, owned or borrowed, if any.
private Node wrapperAt(BKNode* h) {
    if (h is null) {
        return null;
    }
    if (auto ref_ = BK_node_ref(h)) {
        return cast(Node) ref_;
    }
    if (auto ref_ = BK_node_borrowed_ref(h)) {
        return cast(Node) ref_;
    }
    return null;
}

/// Wrap a C node: the existing wrapper when the kit has one, else a borrowed one.
package Node wrapNode(BKNode* h) {
    if (h is null) {
        return null;
    }
    if (auto wrapper = wrapperAt(h)) {
        return wrapper;
    }
    auto wrapper = new Node(h, false);
    BK_node_set_borrowed_ref(h, cast(void*) wrapper);
    return wrapper;
}

/// A wrapper's C handle; throws when the wrapper has no node.
package BKNode* requireHandle(Node node, string context, string message) {
    if (node is null || node.handle is null) {
        throw new BuiException(context, message);
    }
    return node.handle;
}

/// A node in the kit's tree.
final class Node {
    /// The C handle, for calls into the raw `bui.kit` API.
    BKNode* handle;

    private {
        bool owned;
        bool freeing;
        size_t handlerEpoch_;
        bool hasHandlers_;
        HandlerStore store_;
        Image keepImage;
        Video keepVideo;
        Object[] keepAlive_;
        const(char)[][] keepStrings_;
    }

    /// Create a node of `type` (`"frame"`, `"button"`, `"slider"`, ...).
    this(string type) {
        ensureRefHooks();
        freeCollected();
        handle = BK_node_new(cstr(type));
        if (handle is null) {
            throw new BuiException("Node", "unknown node type '" ~ type ~ "'");
        }
        owned = true;
        handlerEpoch_ = nextHandlerEpoch();
        BK_node_set_ref(handle, cast(void*) this);
    }

    /// Wrap an existing C node. `owned` wrappers free it; borrowed ones don't.
    package this(BKNode* existing, bool owned) {
        ensureRefHooks();
        this.handle = existing;
        this.owned = owned;
        handlerEpoch_ = nextHandlerEpoch();
        if (owned) {
            BK_node_set_ref(handle, cast(void*) this);
        }
    }

    ~this() {
        if (GC.inFinalizer) {
            collected();
            return;
        }
        free();
    }

    /// The GC finalized this wrapper (see bui.internal.collected): the D objects it reaches may be
    /// gone already, so only native links are cut here and the node is freed at the next safe
    /// point. A borrowed wrapper's node is the kit's.
    private void collected() {
        auto h = handle;
        if (h is null || !owned) {
            return;
        }
        handle = null;
        BK_node_set_ref(h, null);
        BK_custom_set(h, null, null); /* a custom node's handlers are D objects; 0 for other nodes */
        // A D-owned descendant survives BK_node_free, but a host-drawn mark's
        // sink belongs to the topmost wrapper's store - this one - and becomes
        // unreachable with it. Clear the native callbacks now, without touching
        // that store: a survivor with its own store would keep its marks, but
        // the kit cannot tell whose sink a callback points at, and a live
        // callback into a released sink would be fatal.
        BK_node_clear_marks(h);
        deferFree(h, false);
    }

    /// Free the C node. A rooted tree's C-owned children are freed by the kit;
    /// wrapper-owned children are detached and live on until their wrappers go.
    /// A borrowed wrapper only drops its handlers here; the kit owns its node.
    void free() {
        auto h = handle;
        if (h is null || freeing) {
            return;
        }
        freeing = true;
        if (!owned) {
            // The kit may have freed the native node before this wrapper's
            // destructor runs; never dereference `h` here. A new epoch makes
            // the owning wrapper ignore handlers registered through this
            // borrowed wrapper, and a later `on()` replaces them. The store
            // keeps its attached objects: the native node is still the kit's
            // and may draw through a mark's sink, so that sink must stay
            // reachable until the callback is replaced or the node is freed.
            handlerEpoch_ = nextHandlerEpoch();
            store_.clearHandlers();
            // Keep hasHandlers_ set: the owner's store may still hold this
            // subtree's attached sink, and a move must migrate it with the
            // native node. A stale true only costs one extra walk.
            freeing = false;
            return;
        }
        dropHandlers(h);
        if (auto parent = BK_node_parent(h)) {
            BK_node_remove(parent, h);
        }
        else if (auto ctx = BK_node_context(h)) {
            // A root skips `node_detach`, so the kit cannot drop popups
            // whose parent lives in this tree. Close them before the
            // parent pointer dangles.
            if (BK_popup_count(ctx) > 0) {
                BK_close_popups(ctx);
            }
        }
        BK_node_free(h);
        handle = null;
        keepImage = null;
        keepVideo = null;
        keepAlive_ = null;
        keepStrings_ = null;
        freeing = false;
    }

    /// The topmost D-owned wrapper above this node. Handlers live there so an
    /// attached (kit-rooted) child never roots its owning ancestor through a
    /// handler closure, and a borrowed wrapper stays free of closures.
    private Node handlerOwner() {
        return ownerOf(handle);
    }

    /// The topmost D-owned wrapper at or above `h`.
    private static Node ownerOf(BKNode* h) {
        Node owner;
        for (; h !is null; h = BK_node_parent(h)) {
            if (auto ref_ = BK_node_ref(h)) {
                owner = cast(Node) ref_;
            }
        }
        return owner;
    }

    /// Move handlers registered before the node gained an owner into the
    /// owner's store, so one list holds them and registration order survives.
    private void moveHandlersTo(Node owner) {
        bool moved;
        for (auto h = handle; h !is null; h = BK_node_parent(h)) {
            auto wrapper = wrapperAt(h);
            if (wrapper is owner) {
                break;
            }
            if (wrapper is null) {
                continue;
            }
            auto entry = wrapper.store_.take(handle);
            if (entry is null) {
                continue;
            }
            // Handlers of an older epoch are stale, but the attached object
            // is not: it belongs to the node, so it moves with the entry.
            if (!(entry.set.handlers.length && entry.set.epoch == handlerEpoch_)) {
                entry.set = HandlerSet.init;
            }
            owner.store_.adopt(entry);
            moved = true;
        }
        if (moved) {
            // The wrappers between this node and its owner now guard a subtree
            // with handlers too, so a later move of any of them keeps them.
            markHandlerAncestors();
        }
    }

    /// Remember that this node's subtree holds handlers, so moving it knows
    /// to migrate them. Stale `true` values only cost a walk on the next move.
    private void markHandlerAncestors() {
        for (auto h = handle; h !is null; h = BK_node_parent(h)) {
            if (auto wrapper = wrapperAt(h)) {
                wrapper.hasHandlers_ = true;
            }
        }
    }

    /// Take this node's handlers out of their stores and keep them locally,
    /// so a move cannot leave them in the old owner.
    private void stashHandlers() {
        if (handle is null) {
            return;
        }
        for (auto h = handle; h !is null; h = BK_node_parent(h)) {
            auto wrapper = wrapperAt(h);
            if (wrapper is null) {
                continue;
            }
            auto entry = wrapper.store_.take(handle);
            if (entry is null) {
                continue;
            }
            // Handlers of an older epoch are stale; the attached object is
            // not: it belongs to the node, not to a handler.
            if (!(entry.set.handlers.length && entry.set.epoch == handlerEpoch_)) {
                entry.set = HandlerSet.init;
            }
            store_.adopt(entry);
        }
    }

    /// Put this node's local handlers on `owner`, or on its current owner
    /// when that is null, if it has one.
    private void rehomeHandlers(Node owner) {
        if (owner is null) {
            owner = handlerOwner();
        }
        if (owner !is null && owner !is this) {
            moveHandlersTo(owner);
        }
    }

    /// Snapshot the handlers of a subtree before it leaves its owner.
    private void stashSubtreeHandlers() {
        if (hasHandlers_ && handle !is null) {
            stashSubtree(handle);
        }
    }

    private static void stashSubtree(BKNode* h) {
        if (auto wrapper = wrapperAt(h)) {
            wrapper.stashHandlers();
        }
        for (int i = 0, n = BK_node_child_count(h); i < n; ++i) {
            stashSubtree(BK_node_child(h, i));
        }
    }

    /// Give a subtree's handlers to its new owner after a move: `owner`, or
    /// each node's own when null (an owner known before the move is done).
    private void rehomeSubtreeHandlers(Node owner = null) {
        if (hasHandlers_ && handle !is null) {
            rehomeSubtree(handle, owner);
        }
    }

    private static void rehomeSubtree(BKNode* h, Node owner) {
        if (auto wrapper = wrapperAt(h)) {
            wrapper.rehomeHandlers(owner);
        }
        for (int i = 0, n = BK_node_child_count(h); i < n; ++i) {
            rehomeSubtree(BK_node_child(h, i), owner);
        }
    }

    /// This node's handlers: the topmost owner's store, or this node's own
    /// store while it is detached or has no D-owned ancestor.
    private NodeHandler[] handlersOf() {
        auto owner = handlerOwner();
        if (owner !is null) {
            auto found = owner.store_.get(handle);
            if (found.handlers.length && found.epoch == handlerEpoch_) {
                return found.handlers;
            }
        }
        auto found = store_.get(handle);
        return found.epoch == handlerEpoch_ ? found.handlers : null;
    }

    /// Drop this node's and its subtree's handlers before the native node goes
    /// away. Only an owned node reaches here; a borrowed wrapper has no say
    /// over the kit's native node. A detached D-owned child survives the free,
    /// so it takes its own subtree's entries into its own store while entries
    /// for the freed tree go away. Not from a GC finalizer: that path is
    /// `collected`, which reaches no D object.
    private void dropHandlers(BKNode* h) {
        auto owner = handlerOwner();
        auto store = owner is null ? &store_ : &owner.store_;
        // A tree nobody registered on has nothing to look up, so skip both
        // walks. A stale `hasHandlers_` only costs one.
        if (hasHandlers_ || !store.empty) {
            partitionHandlers(h, store);
            dropSubtreeStores(h);
        }
        if (owner is null || owner is this) {
            // This wrapper held the store, so nothing below is reachable any
            // more: whatever is left keys a node the tree no longer owns (a
            // popup the kit destroyed) or one it never did.
            store.drop();
        }
    }

    /// Hand each detached D-owned child of `h` the entries for its own subtree,
    /// then drop the rest of `h`'s entries. Relinking is allocation-free, and
    /// each entry is its own block, so a survivor never keeps a sibling's
    /// handler closures alive.
    private static void partitionHandlers(BKNode* h, HandlerStore* store) {
        handOffSurvivors(h, store);
        store.dropSubtree(h);
    }

    private static void handOffSurvivors(BKNode* h, HandlerStore* store) {
        for (int i = 0, n = BK_node_child_count(h); i < n; ++i) {
            auto child = BK_node_child(h, i);
            if (BK_node_ref(child) is null) {
                // A C-owned child is freed with `h`; its D-owned descendants
                // are the survivors.
                handOffSurvivors(child, store);
                continue;
            }
            auto wrapper = wrapperAt(child);
            if (wrapper is null) {
                continue;
            }
            // Keep whatever the survivor already holds: a mark registered while
            // it was detached stores its sink here, and the native callback
            // still points at it. The parent's entries move in beside them;
            // disjoint stores splice, overlapping ones fall back to adopt().
            if (wrapper.store_.empty) {
                store.takeSubtreeDisjoint(child, &wrapper.store_);
            }
            else {
                store.takeSubtree(child, &wrapper.store_);
            }
        }
    }

    private static void dropSubtreeStores(BKNode* h) {
        if (auto wrapper = wrapperAt(h)) {
            wrapper.store_.drop();
            wrapper.hasHandlers_ = false;
        }
        for (int i = 0, n = BK_node_child_count(h); i < n; ++i) {
            auto child = BK_node_child(h, i);
            // The kit detaches wrapper-owned children and leaves them alive.
            if (BK_node_ref(child) is null) {
                dropSubtreeStores(child);
            }
        }
    }

    /// Keep `object` alive for as long as this node holds it (custom nodes).
    package void keepAlive(Object object) {
        if (object !is null) {
            keepAlive_ ~= object;
        }
    }

    /// Keep one object for this node on the topmost D-owned wrapper: the sink
    /// behind a host-drawn mark goes where an event handler would go, so it
    /// cannot root an owning ancestor through an attached child, and it moves
    /// with its owner when the subtree is detached or reparented. Repeating
    /// this replaces - and releases - the previous object.
    package void attachObject(Object object) {
        auto h = handle;
        if (h is null) {
            return;
        }
        auto owner = handlerOwner();
        if (owner is null || owner is this) {
            store_.attach(h, object);
        }
        else {
            owner.store_.attach(h, object);
        }
        markHandlerAncestors();
    }

    /// The object last attached to this node with `attachObject`, if any.
    package Object attachedObject() {
        if (handle is null) {
            return null;
        }
        if (auto owner = handlerOwner()) {
            if (auto value = owner.store_.attached(handle)) {
                return value;
            }
        }
        return store_.attached(handle);
    }

    /// Keep a C string the kit stores without copying (a canvas item's font
    /// family) alive, and return the pointer to hand to the kit. A string with
    /// the same contents reuses the retained copy.
    package const(char)* keepCString(const(char)* value) {
        if (value is null) {
            return null;
        }
        const slice = cslice(value);
        foreach (existing; keepStrings_) {
            if (existing == slice) {
                return existing.ptr;
            }
        }
        keepStrings_ ~= slice;
        return value;
    }

    /// The node's type name.
    string typeName() const {
        return cslice(BK_node_type(handle)).idup;
    }

    /* -- tree -------------------------------------------------------------- */

    /// Add `child`; returns this node for chaining.
    Node add(Node child, int index = -1) {
        if (child is null || child.handle is null) {
            throw new BuiException("Node.add", "no child");
        }
        child.stashSubtreeHandlers();
        if (BK_node_add(handle, child.handle, index) == 0) {
            child.rehomeSubtreeHandlers();
            throw new BuiException("Node.add", "the kit refused the child");
        }
        child.rehomeSubtreeHandlers();
        return this;
    }

    /// Remove `child`; the child wrapper stays valid as a detached node.
    void remove(Node child) {
        if (child is null || child.handle is null) {
            return;
        }
        child.stashSubtreeHandlers();
        BK_node_remove(handle, child.handle);
        child.rehomeSubtreeHandlers();
    }

    int childCount() const {
        return BK_node_child_count(handle);
    }

    /// The child at `i`; a C-owned child comes back as a cached borrowed wrapper.
    Node child(int i) const {
        return wrapNode(BK_node_child(handle, i));
    }

    /// The parent, if there is one.
    Node parent() const {
        return wrapNode(BK_node_parent(handle));
    }

    /* -- screens: an "area" in a "screen" (BK_area_*) ------------------------ */

    /// Split this area: `axis` 'v' puts the new area beside it (`factor` from the left), 'h'
    /// above or below (from the bottom); the new area is the side past 0.5, or null when this
    /// one is too small. The screen made it: a borrowed wrapper, gone when the area closes.
    Node split(char axis, float factor) {
        if (axis != 'h' && axis != 'v') {
            throw new BuiException("Node.split", "axis must be 'h' or 'v'");
        }
        return wrapNode(BK_area_split(handle, axis, factor));
    }

    /// `gone` joins into this area (they share an edge). D-owned nodes in an area that leaves the
    /// screen keep their handlers, however it leaves (see `areaLeaving`).
    bool join(Node gone) {
        return gone !is null && BK_area_join(handle, gone.handle) != 0;
    }

    /// Move this area beside `target` (`BK_DOCK_LEFT` ... taking `factor` of it) or into its
    /// place (`BK_DOCK_CENTER`).
    bool dock(Node target, int where, float factor = 0.5f) {
        return target !is null && BK_area_dock(handle, target.handle, where, factor) != 0;
    }

    bool swap(Node other) {
        return other !is null && BK_area_swap(handle, other.handle) != 0;
    }

    /// A neighbor takes this area's place. D-owned nodes inside the area are detached, not freed,
    /// and keep their handlers: they move with the area when it survives (a D-owned area), or to
    /// the survivors themselves when the kit frees the area (one the screen made).
    bool close() {
        return handle !is null && BK_area_close(handle) != 0;
    }

    /// `BK_AREA_CLOSE`: `area` is leaving its screen (closed, joined, docked away, a layout
    /// restored over it, or the user's drag), and its own handlers have run. The kit detaches a
    /// D-owned area: as `remove()` does, its subtree's handlers go to the owner it will have,
    /// itself, so no node inside (a close button) roots it through a closure. It frees one the
    /// screen made, whose D-owned nodes are detached and each takes its own subtree's handlers,
    /// while the entries of the freed nodes go, as when a D-owned node is freed. Walked now,
    /// before the kit removes it: a node a close handler freed is no longer in the tree, and
    /// freed pointers are compared, never read.
    ///
    /// The kit tells a screen's host, and so only a screen in a `Context`. With none, nothing
    /// says an area left; see the README.
    package static void areaLeaving(BKNode* area) {
        if (auto wrapper = cast(Node) BK_node_ref(area)) {
            wrapper.stashSubtreeHandlers();
            wrapper.rehomeSubtreeHandlers(wrapper);
            return;
        }
        auto holder = ownerOf(area);
        if (holder is null) {
            holder = wrapperAt(area); // a borrowed wrapper keeps its handlers while unowned
        }
        if (holder !is null && !holder.store_.empty) {
            partitionHandlers(area, &holder.store_);
        }
    }

    /// x, y, w, h in window pixels.
    int[4] rect() const {
        int[4] r;
        BK_node_rect(handle, r.ptr);
        return r;
    }

    /// The size the node wants (width, height) in pixels.
    int[2] natural() {
        int[2] s;
        BK_node_natural(handle, s.ptr);
        return s;
    }

    void invalidate() {
        BK_node_invalidate(handle);
    }

    void relayout() {
        BK_node_relayout(handle);
    }

    /* -- properties -------------------------------------------------------- */

    Node set(string key, double value) {
        BK_set_num(handle, cstr(key), value);
        return this;
    }

    Node set(string key, bool value) {
        BK_set_num(handle, cstr(key), value ? 1 : 0);
        return this;
    }

    Node set(string key, const(char)[] value) {
        BK_set_str(handle, cstr(key), cstr(value));
        return this;
    }

    Node set(string key, const float[4] rgba) {
        BK_set_color(handle, cstr(key), rgba.ptr);
        return this;
    }

    /// A string list property (`"items"`, `"headers"`, `"filters"`, ...).
    Node setStrs(string key, const(char)[][] values) {
        auto ptrs = new const(char)*[values.length];
        foreach (i, v; values) {
            ptrs[i] = cstr(v);
        }
        BK_set_strs(handle, cstr(key), ptrs.ptr, cast(int) values.length);
        return this;
    }

    double num(string key) const {
        return BK_get_num(handle, cstr(key));
    }

    const(char)[] str(string key) const {
        return cslice(BK_get_str(handle, cstr(key)));
    }

    bool color(string key, out float[4] rgba) const {
        return BK_get_color(handle, cstr(key), rgba.ptr) != 0;
    }

    /// A zero-copy view of a string list property.
    Strs strs(string key) const {
        return Strs(cast(Node) this, key);
    }

    /// Link number fields so Alt-dragging one edits them together.
    Node linkFields(Node[] fields) {
        auto ptrs = new BKNode*[fields.length];
        foreach (i, f; fields) {
            ptrs[i] = f.handle;
        }
        BK_link_fields(ptrs.ptr, cast(int) fields.length);
        return this;
    }

    /* -- geometry managers ------------------------------------------------- */

    Node geom(int manager) {
        BK_geom_set_manager(handle, manager);
        return this;
    }

    Node geom(string key, double value) {
        BK_geom_set(handle, cstr(key), value);
        return this;
    }

    double geom(string key) const {
        return BK_geom_get(handle, cstr(key));
    }

    /// Tk's packer: `pack("fill", 1)`.
    Node pack(string key, double value) {
        BK_geom_set_manager(handle, BK_GEOM_PACK);
        BK_geom_set(handle, cstr(key), value);
        return this;
    }

    /// Tk's grid: `grid("row", 0)`, `grid("column", 1)`, ...
    Node grid(string key, double value) {
        BK_geom_set_manager(handle, BK_GEOM_GRID);
        BK_geom_set(handle, cstr(key), value);
        return this;
    }

    /// Tk's place: `place("x", 10)`, `place("relwidth", 0.5)`.
    Node place(string key, double value) {
        BK_geom_set_manager(handle, BK_GEOM_PLACE);
        BK_geom_set(handle, cstr(key), value);
        return this;
    }

    /// A frame's grid column/row weight (`column_axis` 0 = column, 1 = row).
    Node frameGridWeight(int columnAxis, int index, double weight, int minsize = 0) {
        BK_frame_grid_weight(handle, columnAxis, index, weight, minsize);
        return this;
    }

    /* -- events ------------------------------------------------------------ */

    /// Add an event handler; all handlers see every event.
    Node on(NodeHandler handler) {
        if (handler !is null) {
            auto owner = handlerOwner();
            if (owner is null) {
                owner = this;
            }
            else if (owner !is this) {
                moveHandlersTo(owner);
            }
            owner.store_.add(handle, handler, handlerEpoch_);
            markHandlerAncestors();
        }
        return this;
    }

    /// Add a handler for one `BK_EV_*` kind.
    Node on(int kind, NodeHandler handler) {
        return on(delegate (NodeEvent e) {
            if (e.kind == kind) {
                handler(e);
            }
        });
    }

    Node onClick(NodeHandler handler) {
        return on(BK_EV_CLICK, handler);
    }

    Node onChange(NodeHandler handler) {
        return on(BK_EV_CHANGE, handler);
    }

    Node onSubmit(NodeHandler handler) {
        return on(BK_EV_SUBMIT, handler);
    }

    Node onActivate(NodeHandler handler) {
        return on(BK_EV_ACTIVATE, handler);
    }

    Node onToggle(NodeHandler handler) {
        return on(BK_EV_TOGGLE, handler);
    }

    Node onBrowse(NodeHandler handler) {
        return on(BK_EV_BROWSE, handler);
    }

    /// A screen's areas: `BK_AREA_NEW` on the screen (`a` = the new area's index), `BK_AREA_CLOSE`
    /// and `BK_AREA_WINDOW` on the area itself.
    Node onArea(NodeHandler handler) {
        return on(BK_EV_AREA, handler);
    }

    /// A panel dragged to a new place: `a` = old index, `b` = new index.
    Node onMove(NodeHandler handler) {
        return on(BK_EV_MOVE, handler);
    }

    /// A region resized, hidden or shown by the user: `a` = size, `b` = hidden.
    Node onResize(NodeHandler handler) {
        return on(BK_EV_RESIZE, handler);
    }

    /// The kit's `BKHost.emit` path: dispatch one event to this node's handlers.
    void dispatch(int kind, void* ref_, double a, double b) {
        NodeHandler[] handlers = handlersOf();
        if (handlers.length == 0) {
            return;
        }
        const(char)[] text;
        if ((kind >= BK_EV_PRESS && kind <= BK_EV_WHEEL) || kind == BK_EV_KEYRELEASE ||
            kind == BK_EV_GESTURE) {
            text = cslice(cast(const(char)*) ref_);
        }
        auto event = NodeEvent(this, kind, ref_, a, b, text);
        foreach (h; handlers) {
            h(event);
        }
    }

    /* -- menus ------------------------------------------------------------- */

    /// Fill a menu button; each row's `onClick` runs on `BK_EV_CALL`.
    Node setMenu(MenuItem[] items) {
        setMenuItems(handle, items);
        return this;
    }

    /* -- images and video -------------------------------------------------- */

    /// Straight RGBA pixels, copied by the kit.
    Node setImage(const(ubyte)[] rgba, int w, int h) {
        if (rgba.length < w * h * 4) {
            throw new BuiException("Node.setImage", "rgba is smaller than w * h * 4");
        }
        BK_node_set_image(handle, rgba.ptr, w, h);
        return this;
    }

    /// A decoded image; the node borrows it, so this keeps it alive.
    Node setImage(Image image) {
        keepImage = image;
        BK_node_set_imbuf(handle, image.handle);
        return this;
    }

    /// A file or URL decoded through the shared cache at the drawn size.
    Node setImageSource(string src, int fit = BK_FIT_CONTAIN) {
        BK_node_set_image_source(handle, cstr(src), fit);
        return this;
    }

    /// An animated source: 0 plays, n > 0 shows frame n - 1 (paused).
    Node setImageFrame(int frame) {
        BK_node_set_image_frame(handle, frame);
        return this;
    }

    /// A player on an `"image"` or `"video"` node; the node borrows it.
    Node setVideo(Video video, int fit = BK_FIT_CONTAIN) {
        keepVideo = video;
        BK_node_set_video(handle, video.handle, fit);
        return this;
    }

    /* -- color ramps, curves, histograms ----------------------------------- */

    int rampCount() {
        return BK_ramp_count(handle);
    }

    void rampGet(int i, out float pos, out float[4] rgba) {
        BK_ramp_get(handle, i, &pos, rgba.ptr);
    }

    void rampSet(const float[] pos, const float[] rgba) {
        if (rgba.length < pos.length * 4) {
            throw new BuiException("Node.rampSet", "rgba needs 4 values per stop");
        }
        BK_ramp_set(handle, pos.ptr, rgba.ptr, cast(int) pos.length);
    }

    int rampActive() {
        return BK_ramp_active(handle);
    }

    void rampEvaluate(float t, out float[4] rgba) {
        BK_ramp_evaluate(handle, t, rgba.ptr);
    }

    void rampSetActiveColor(const float[4] rgba) {
        BK_ramp_set_active_color(handle, rgba.ptr);
    }

    int curveCount(int channel) {
        return BK_curve_count(handle, channel);
    }

    void curveGet(int channel, int i, out float[2] xy) {
        BK_curve_get(handle, channel, i, xy.ptr);
    }

    void curveSet(int channel, const float[] xy) {
        if (xy.length % 2) {
            throw new BuiException("Node.curveSet", "xy needs x/y pairs");
        }
        BK_curve_set(handle, channel, xy.ptr, cast(int) (xy.length / 2));
    }

    float curveEvaluate(int channel, float x) {
        return BK_curve_evaluate(handle, channel, x);
    }

    void histogramSet(const float[] bins, int channels = 1) {
        BK_histogram_set(handle, bins.ptr, cast(int) bins.length, channels);
    }

    void gridviewSetColors(const float[] colors) {
        if (colors.length % 4) {
            throw new BuiException("Node.gridviewSetColors", "colors needs RGBA values");
        }
        BK_gridview_set_colors(handle, colors.ptr, cast(int) (colors.length / 4));
    }
}
