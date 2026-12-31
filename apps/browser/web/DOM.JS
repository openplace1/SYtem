// The DOM of a page for its scripts: window, document, nodes, events, timers and the other
// objects of browsers. The browser runs this file in the engine of each page before the page's
// scripts; it gives a function that gets the natives of apps/browser/dom.c, which only this
// file sees. Nodes are known by handles, numbers the natives give; each handle has one
// wrapper object here.
(function (n) {
"use strict";

const G = globalThis;
const HTML_NS = "http://www.w3.org/1999/xhtml";
const SVG_NS = "http://www.w3.org/2000/svg";
const MATH_NS = "http://www.w3.org/1998/Math/MathML";
const T_DOCUMENT = 0, T_ELEMENT = 1, T_TEXT = 2, T_COMMENT = 3, T_FRAGMENT = 4;

const handles = new WeakMap(); // wrapper -> handle
const wrappers = [];           // handle -> wrapper
const extras = new WeakMap();  // wrapper -> state of this file: listeners, started...
const defineProperty = Object.defineProperty;
const hidden = (o, name, value) =>
  defineProperty(o, name, { value, writable: true, configurable: true, enumerable: false });

function illegal() { throw new TypeError("Illegal constructor"); }
function handle(node) {
  const x = handles.get(node);
  if (x === undefined) throw new TypeError("The argument is not a Node");
  return x;
}
function extra(o) {
  let e = extras.get(o);
  if (!e) extras.set(o, e = {});
  return e;
}
function str(v) { return typeof v === "symbol" ? (() => { throw new TypeError("Cannot convert a Symbol to a string"); })() : String(v); }
function nullableStr(v) { return v === null ? "" : str(v); }

class DOMException extends Error {
  constructor(message = "", name = "Error") {
    super(message);
    hidden(this, "name", str(name));
  }
  get code() {
    const codes = { IndexSizeError: 1, HierarchyRequestError: 3, WrongDocumentError: 4,
      InvalidCharacterError: 5, NoModificationAllowedError: 7, NotFoundError: 8,
      NotSupportedError: 9, InvalidStateError: 11, SyntaxError: 12, InvalidModificationError: 13,
      NamespaceError: 14, InvalidAccessError: 15, TypeMismatchError: 17, SecurityError: 18,
      NetworkError: 19, AbortError: 20, URLMismatchError: 21, QuotaExceededError: 22,
      TimeoutError: 23, InvalidNodeTypeError: 24, DataCloneError: 25 };
    return codes[this.name] || 0;
  }
}
const domError = (name, message) => new DOMException(message, name);

// Errors that reach the top: an ErrorEvent on window, then the console unless canceled.
let reporting = false;
function report(error) {
  let text;
  try { text = n.describe(error); } catch (e) { text = "Error"; }
  if (!reporting) {
    reporting = true;
    try {
      const event = new ErrorEvent("error", { cancelable: true, message: text, error,
        filename: location.href });
      dispatchEvent.call(G, event);
      if (event.defaultPrevented) return;
    } catch (e) { /* the report itself failed */ } finally { reporting = false; }
  }
  n.report(3, "Uncaught " + text);
}

/* Events */

const eventState = new WeakMap();
const state = e => eventState.get(e);

class Event {
  constructor(type, init = {}) {
    if (arguments.length < 1) throw new TypeError("Event needs a type");
    eventState.set(this, { type: str(type), bubbles: !!init.bubbles, cancelable: !!init.cancelable,
      composed: !!init.composed, canceled: false, stop: false, immediate: false, target: null,
      current: null, phase: 0, trusted: false, dispatching: false, initialized: true,
      passive: false, time: n.now() - timeOrigin, path: [] });
  }
  get type() { return state(this).type; }
  get target() { return state(this).target; }
  get srcElement() { return state(this).target; }
  get currentTarget() { return state(this).current; }
  get eventPhase() { return state(this).phase; }
  get bubbles() { return state(this).bubbles; }
  get cancelable() { return state(this).cancelable; }
  get composed() { return state(this).composed; }
  get defaultPrevented() { return state(this).canceled; }
  get returnValue() { return !state(this).canceled; }
  set returnValue(v) { if (!v) this.preventDefault(); }
  get cancelBubble() { return state(this).stop; }
  set cancelBubble(v) { if (v) state(this).stop = true; }
  get isTrusted() { return state(this).trusted; }
  get timeStamp() { return state(this).time; }
  composedPath() {
    const s = state(this);
    if (!s.dispatching) return [];
    if (!s.shadowed) return s.path.slice();
    // nodes of closed shadow trees that do not hold the current target stay hidden
    const cx = s.current && s.current !== G ? handles.get(s.current) : undefined;
    return s.path.filter(p => {
      const px = p === G ? undefined : handles.get(p);
      for (let x = px, hops = 0; x !== undefined && x && hops < 256; ++hops) {
        const root = treeRootOf(x), info = rootInfo(root);
        if (!info) return true;
        if ((info[1] & SHADOW_CLOSED) && !(cx && shadowIncludes(root, cx))) return false;
        x = info[0];
      }
      return true;
    });
  }
  preventDefault() { const s = state(this); if (s.cancelable && !s.passive) s.canceled = true; }
  stopPropagation() { state(this).stop = true; }
  stopImmediatePropagation() { const s = state(this); s.stop = s.immediate = true; }
  initEvent(type, bubbles = false, cancelable = false) {
    const s = state(this);
    if (s.dispatching) return;
    Object.assign(s, { type: str(type), bubbles: !!bubbles, cancelable: !!cancelable,
      canceled: false, stop: false, immediate: false, target: null });
  }
}
for (const [name, value] of [["NONE", 0], ["CAPTURING_PHASE", 1], ["AT_TARGET", 2], ["BUBBLING_PHASE", 3]]) {
  defineProperty(Event, name, { value });
  defineProperty(Event.prototype, name, { value });
}

// Event classes with fields from their init dictionaries
function eventClass(name, parent, fields, methods = {}) {
  const C = class extends parent {
    constructor(type, init = {}) {
      super(type, init);
      const s = state(this);
      for (const [field, fallback] of fields)
        s[field] = init[field] !== undefined ? init[field] : fallback;
    }
  };
  defineProperty(C, "name", { value: name });
  for (const [field] of fields)
    defineProperty(C.prototype, field, { get() { return state(this)[field]; }, configurable: true });
  for (const key of Object.keys(methods))
    hidden(C.prototype, key, methods[key]);
  defineProperty(C.prototype, Symbol.toStringTag, { value: name, configurable: true });
  return C;
}
const modifiers = [["ctrlKey", false], ["shiftKey", false], ["altKey", false], ["metaKey", false]];
const getModifierState = function (key) {
  const s = state(this);
  return key === "Control" ? s.ctrlKey : key === "Shift" ? s.shiftKey : key === "Alt" ? s.altKey :
    key === "Meta" ? s.metaKey : false;
};
const CustomEvent = eventClass("CustomEvent", Event, [["detail", null]], {
  initCustomEvent(type, bubbles, cancelable, detail) { this.initEvent(type, bubbles, cancelable); state(this).detail = detail; }
});
const UIEvent = eventClass("UIEvent", Event, [["view", null], ["detail", 0], ["which", 0]], {
  initUIEvent(type, bubbles, cancelable, view, detail) { this.initEvent(type, bubbles, cancelable); Object.assign(state(this), { view, detail }); }
});
const MouseEvent = eventClass("MouseEvent", UIEvent, [["screenX", 0], ["screenY", 0],
  ["clientX", 0], ["clientY", 0], ...modifiers, ["button", 0], ["buttons", 0],
  ["relatedTarget", null], ["movementX", 0], ["movementY", 0]], {
  getModifierState,
  initMouseEvent(type, bubbles, cancelable, view, detail, sx, sy, cx, cy, ctrl, alt, shift, meta, button, related) {
    this.initEvent(type, bubbles, cancelable);
    Object.assign(state(this), { view, detail, screenX: sx, screenY: sy, clientX: cx, clientY: cy,
      ctrlKey: ctrl, altKey: alt, shiftKey: shift, metaKey: meta, button, relatedTarget: related });
  }
});
for (const [name, base] of [["pageX", "clientX"], ["pageY", "clientY"], ["x", "clientX"], ["y", "clientY"]])
  defineProperty(MouseEvent.prototype, name, { get() {
    return this[base] + (name.startsWith("page") ? (name === "pageX" ? G.scrollX : G.scrollY) : 0);
  }, configurable: true });
for (const axis of ["X", "Y"])
  defineProperty(MouseEvent.prototype, "offset" + axis, { get() {
    const t = this.target;
    if (!t || !t.getBoundingClientRect) return this["client" + axis];
    const r = t.getBoundingClientRect();
    return this["client" + axis] - (axis === "X" ? r.left : r.top);
  }, configurable: true });
const PointerEvent = eventClass("PointerEvent", MouseEvent, [["pointerId", 1], ["width", 1],
  ["height", 1], ["pressure", 0], ["tangentialPressure", 0], ["tiltX", 0], ["tiltY", 0],
  ["twist", 0], ["pointerType", "mouse"], ["isPrimary", true]], {
  getCoalescedEvents() { return []; }, getPredictedEvents() { return []; } });
const WheelEvent = eventClass("WheelEvent", MouseEvent, [["deltaX", 0], ["deltaY", 0], ["deltaZ", 0], ["deltaMode", 0]]);
const FocusEvent = eventClass("FocusEvent", UIEvent, [["relatedTarget", null]]);
const KeyboardEvent = eventClass("KeyboardEvent", UIEvent, [["key", ""], ["code", ""],
  ["location", 0], ...modifiers, ["repeat", false], ["isComposing", false], ["charCode", 0],
  ["keyCode", 0]], { getModifierState,
  initKeyboardEvent(type, bubbles, cancelable, view, key) { this.initEvent(type, bubbles, cancelable); Object.assign(state(this), { view, key }); } });
const InputEvent = eventClass("InputEvent", UIEvent, [["data", null], ["inputType", ""],
  ["isComposing", false], ["dataTransfer", null]], { getTargetRanges() { return []; } });
const CompositionEvent = eventClass("CompositionEvent", UIEvent, [["data", ""]]);
const ErrorEvent = eventClass("ErrorEvent", Event, [["message", ""], ["filename", ""],
  ["lineno", 0], ["colno", 0], ["error", undefined]]);
const PromiseRejectionEvent = eventClass("PromiseRejectionEvent", Event, [["promise", null], ["reason", undefined]]);
const MessageEvent = eventClass("MessageEvent", Event, [["data", null], ["origin", ""],
  ["lastEventId", ""], ["source", null], ["ports", []]]);
const HashChangeEvent = eventClass("HashChangeEvent", Event, [["oldURL", ""], ["newURL", ""]]);
const PopStateEvent = eventClass("PopStateEvent", Event, [["state", null], ["hasUAVisualTransition", false]]);
const PageTransitionEvent = eventClass("PageTransitionEvent", Event, [["persisted", false]]);
const ProgressEvent = eventClass("ProgressEvent", Event, [["lengthComputable", false], ["loaded", 0], ["total", 0]]);
const SubmitEvent = eventClass("SubmitEvent", Event, [["submitter", null]]);
const StorageEvent = eventClass("StorageEvent", Event, [["key", null], ["oldValue", null],
  ["newValue", null], ["url", ""], ["storageArea", null]]);
const AnimationEvent = eventClass("AnimationEvent", Event, [["animationName", ""], ["elapsedTime", 0], ["pseudoElement", ""]]);
const TransitionEvent = eventClass("TransitionEvent", Event, [["propertyName", ""], ["elapsedTime", 0], ["pseudoElement", ""]]);
const ClipboardEvent = eventClass("ClipboardEvent", Event, [["clipboardData", null]]);
const BeforeUnloadEvent = eventClass("BeforeUnloadEvent", Event, []);
const DragEvent = eventClass("DragEvent", MouseEvent, [["dataTransfer", null]]);

const listenerMap = new WeakMap(); // target -> Map(type -> [listener])
// list -> Map(callback -> 1 bubbling | 2 capturing): pages adding thousands of listeners to one
// target (wp.pl) made the duplicate search of each addEventListener take seconds
const listenerIndex = new WeakMap();

function flatten(options) {
  if (typeof options === "boolean") return { capture: options };
  if (options === null || typeof options !== "object") return { capture: false };
  return { capture: !!options.capture, once: !!options.once, passive: options.passive,
    signal: options.signal };
}

class EventTarget {
  constructor() { }
  addEventListener(type, callback, options) {
    if (callback === null || callback === undefined) return;
    const o = flatten(options), self = this === undefined || this === null ? G : this;
    if (o.signal && o.signal.aborted) return;
    let map = listenerMap.get(self);
    if (!map) listenerMap.set(self, map = new Map());
    type = str(type);
    let list = map.get(type);
    if (!list) map.set(type, list = []);
    let index = listenerIndex.get(list);
    if (!index) listenerIndex.set(list, index = new Map());
    const bit = o.capture ? 2 : 1, had = index.get(callback) || 0;
    if (had & bit) return;
    index.set(callback, had | bit);
    const listener = { callback, capture: o.capture, once: o.once, passive: !!o.passive, removed: false };
    list.push(listener);
    if (o.signal) o.signal.addEventListener("abort", () => self.removeEventListener(type, callback, o));
  }
  removeEventListener(type, callback, options) {
    const self = this === undefined || this === null ? G : this;
    const map = listenerMap.get(self), capture = flatten(options).capture;
    const list = map && map.get(str(type));
    if (!list) return;
    const index = listenerIndex.get(list), bit = capture ? 2 : 1, had = index ? index.get(callback) || 0 : 0;
    if (!(had & bit)) return;
    if (had & ~bit) index.set(callback, had & ~bit);
    else index.delete(callback);
    const i = list.findIndex(l => l.callback === callback && l.capture === capture);
    if (i >= 0) {
      list[i].removed = true;
      list.splice(i, 1);
    }
  }
  dispatchEvent(event) {
    const s = event instanceof Event ? state(event) : undefined;
    if (!s) throw new TypeError("dispatchEvent needs an Event");
    if (s.dispatching) throw domError("InvalidStateError", "The event is being dispatched");
    s.trusted = false;
    return dispatch(this === undefined || this === null ? G : this, event);
  }
}

// The parent in the path of events: nodes, then the document, then window
// The window is not on the path of load events (DOM: a document's parent is null for them):
// the load of each picture would reach the window's capturing load listeners, and pages adding
// one again until the document is complete (wp.pl) then doubled them at each picture
// The next target of an event: a slot for what it shows, a host for its shadow root (unless
// the event is not composed and began in that tree)
function eventParent(target, type, s) {
  if (target === G) return null;
  const x = handles.get(target);
  if (x === undefined) return null;
  const slot = n.shadow(4, x);
  if (slot) return wrap(slot);
  const parent = n.parent(x);
  if (parent) return wrap(parent);
  const host = hostOfRoot(x);
  if (host) return s && !s.composed && s.originRoot === x ? null : wrap(host);
  if ((n.type(x) & 15) === T_DOCUMENT && x === documentHandle && type !== "load") return G;
  return null;
}

const handlerNames = new Map(); // "click" -> "onclick" for handler properties
const handlerValues = new WeakMap(); // target -> Map("click" -> function)

function attributeHandler(target, type) {
  // <body onload> and its kind are handlers of window
  let element = target;
  if (target === G) {
    if (!windowEvents.has(type)) return null;
    element = document.body;
    if (!element) return null;
  }
  const x = handles.get(element);
  if (x === undefined || (n.type(x) & 15) !== T_ELEMENT) return null;
  const code = n.attr(x, "on" + type);
  if (code === null) return null;
  const e = extra(element);
  e.compiled = e.compiled || {};
  const cached = e.compiled[type];
  if (cached && cached.code === code) return cached.f;
  let f = null;
  try {
    f = new Function(type === "error" && target === G ? "event, source, lineno, colno, error" : "event", code);
  } catch (error) { report(error); }
  e.compiled[type] = { code, f };
  return f;
}

function callHandler(target, event, s) {
  const map = handlerValues.get(target);
  const f = (map && map.get(s.type)) || attributeHandler(target, s.type);
  if (typeof f !== "function") return;
  try {
    let result;
    if (s.type === "error" && target === G && event instanceof ErrorEvent)
      result = f.call(target, event.message, event.filename, event.lineno, event.colno, event.error);
    else
      result = f.call(target, event);
    if (s.type === "beforeunload" ? result !== undefined && result !== null : result === false ||
        (s.type === "error" && target === G && result === true))
      event.preventDefault();
  } catch (error) { report(error); }
}

function invoke(target, event, s, capture) {
  s.current = target;
  const map = listenerMap.get(target);
  const list = map && map.get(s.type);
  if (!capture || s.phase === 2) {
    if (s.phase !== 2 || !capture) callHandler(target, event, s);
  }
  if (list && list.length) {
    for (const l of list.slice()) {
      if (l.removed) continue;
      if (s.phase === 1 && !l.capture) continue;
      if (s.phase === 3 && l.capture) continue;
      if (s.phase === 2 && l.capture !== capture) continue;
      if (l.once) target.removeEventListener(s.type, l.callback, l.capture);
      s.passive = l.passive;
      try {
        const cb = l.callback;
        if (typeof cb === "function") cb.call(target, event);
        else if (cb && typeof cb.handleEvent === "function") cb.handleEvent(event);
      } catch (error) { report(error); }
      s.passive = false;
      if (s.immediate) break;
    }
  }
}

function dispatch(target, event) {
  const s = state(event);
  s.dispatching = true;
  s.target = target;
  const tx = target !== G ? handles.get(target) : undefined;
  s.originRoot = tx !== undefined ? treeRootOf(tx) : 0;
  s.shadowed = !!(s.originRoot && hostOfRoot(s.originRoot));
  const related = s.relatedTarget && s.relatedTarget !== G && handles.has(s.relatedTarget) ? s.relatedTarget : null;
  const relatedShadowed = !!related && !!hostOfRoot(treeRootOf(handles.get(related)));
  let path = [];
  for (let t = target; t; t = eventParent(t, s.type, s)) path.push(t);
  // What each target sees: event.target (and relatedTarget) of nodes in shadow trees become
  // their hosts outside them; where both become the same node the event does not go
  let targets = null, relateds = null;
  if (s.shadowed || relatedShadowed) {
    targets = path.map(p => s.shadowed ? retarget(target, p) : target);
    relateds = path.map(p => related ? retarget(related, p) : null);
    if (related) {
      const keep = path.map((p, i) => i === 0 || targets[i] !== relateds[i]);
      path = path.filter((p, i) => keep[i]);
      targets = targets.filter((p, i) => keep[i]);
      relateds = relateds.filter((p, i) => keep[i]);
    }
  }
  s.path = path;
  const saved = G.event;
  const adjust = i => {
    if (!targets) return;
    s.target = targets[i];
    if (related) s.relatedTarget = relateds[i];
  };
  const atTarget = i => targets ? targets[i] === path[i] : i === 0;
  try {
    for (let i = path.length - 1; i >= 0 && !s.stop; --i) {
      adjust(i);
      s.phase = atTarget(i) ? 2 : 1;
      G.event = event;
      invoke(path[i], event, s, true);
    }
    for (let i = 0; i < path.length && !s.stop; ++i) {
      adjust(i);
      if (atTarget(i)) s.phase = 2;
      else if (!s.bubbles) continue;
      else s.phase = 3;
      if (i === 0 && s.immediate) continue;
      invoke(path[i], event, s, false);
    }
  } finally {
    G.event = saved;
    s.dispatching = false;
    s.phase = 0;
    s.current = null;
    s.stop = s.immediate = false;
    // An event from inside a shadow tree does not tell who it was for afterwards
    if (s.shadowed) s.target = null;
    else s.target = target;
    if (related) s.relatedTarget = relatedShadowed ? null : related;
  }
  return !s.canceled;
}

// Events the browser itself fires on a target
function fire(target, type, init = {}, C = Event) {
  const event = new C(type, init);
  state(event).trusted = true;
  return dispatch(target, event);
}

const commonEvents = ["abort", "auxclick", "beforeinput", "beforetoggle", "blur", "cancel",
  "canplay", "canplaythrough", "change", "click", "close", "contextmenu", "copy", "cuechange",
  "cut", "dblclick", "drag", "dragend", "dragenter", "dragleave", "dragover", "dragstart", "drop",
  "durationchange", "emptied", "ended", "error", "focus", "focusin", "focusout", "formdata",
  "gotpointercapture", "input", "invalid", "keydown", "keypress", "keyup", "load", "loadeddata",
  "loadedmetadata", "loadstart", "lostpointercapture", "mousedown", "mouseenter", "mouseleave",
  "mousemove", "mouseout", "mouseover", "mouseup", "paste", "pause", "play", "playing",
  "pointercancel", "pointerdown", "pointerenter", "pointerleave", "pointermove", "pointerout",
  "pointerover", "pointerup", "progress", "ratechange", "reset", "resize", "scroll",
  "scrollend", "securitypolicyviolation", "seeked", "seeking", "select", "selectionchange",
  "selectstart", "slotchange", "stalled", "submit", "suspend", "timeupdate", "toggle",
  "touchcancel", "touchend", "touchmove", "touchstart", "transitioncancel", "transitionend",
  "transitionrun", "transitionstart", "animationstart", "animationend", "animationiteration",
  "volumechange", "waiting", "wheel"];
const windowEvents = new Set(["afterprint", "beforeprint", "beforeunload", "hashchange",
  "languagechange", "message", "messageerror", "offline", "online", "pagehide", "pageshow",
  "popstate", "rejectionhandled", "storage", "unhandledrejection", "unload", "load", "error",
  "focus", "blur", "resize", "scroll"]);

function defineHandlers(proto, names) {
  for (const type of names) {
    handlerNames.set(type, "on" + type);
    defineProperty(proto, "on" + type, {
      get() {
        const target = this === undefined ? G : this;
        const map = handlerValues.get(target);
        const f = map && map.get(type);
        return f !== undefined ? f : attributeHandler(target, type);
      },
      set(f) {
        const target = this === undefined ? G : this;
        let map = handlerValues.get(target);
        if (!map) handlerValues.set(target, map = new Map());
        map.set(type, typeof f === "function" || (f && typeof f === "object") ? f : null);
      },
      configurable: true, enumerable: true });
  }
}

/* Nodes */

let documentHandle = 0;
const protoByName = new Map(); // tag name -> prototype of its HTML class

function protoFor(x) {
  const type = n.type(x), kind = type & 15;
  if (kind === T_ELEMENT) {
    if (type & 16) {
      const name = n.name(x);
      return (name === "svg" ? SVGSVGElement : name === "math" ? MathMLElement :
        type & 16 && mathNames.has(name) ? MathMLElement : SVGElement).prototype;
    }
    // Custom elements get the prototype of their class when they are upgraded
    const name = n.name(x);
    return protoByName.get(name) || (name.includes("-") ? HTMLElement.prototype : HTMLUnknownElement.prototype);
  }
  if (kind === T_TEXT) return Text.prototype;
  if (kind === T_COMMENT) return Comment.prototype;
  if (kind === T_FRAGMENT) return hostOfRoot(x) ? ShadowRoot.prototype : DocumentFragment.prototype;
  return Document.prototype;
}

function wrap(x) {
  if (!x) return null;
  let w = wrappers[x];
  if (w) return w;
  w = Object.create(protoFor(x));
  handles.set(w, x);
  wrappers[x] = w;
  return w;
}

function isElement(x) { return (n.type(x) & 15) === T_ELEMENT; }
function isHTML(x) { return n.type(x) === T_ELEMENT; }
function nodeKind(x) { return n.type(x) & 15; }
const NODE_TYPES = [9, 1, 3, 8, 11];
// Shadow roots: the browser keeps them with their hosts. [host, flags] of a root, null for other
// nodes; a fragment never becomes a shadow root later, so the answer is kept.
const SHADOW_MANUAL = 1, SHADOW_CLOSED = 8, SHADOW_DELEGATES = 16, SHADOW_CLONABLE = 32, SHADOW_SERIALIZABLE = 64;
const shadowInfo = new Map();
function rootInfo(x) {
  if (nodeKind(x) !== T_FRAGMENT) return null;
  let info = shadowInfo.get(x);
  if (info === undefined) {
    const got = n.shadow(2, x);
    info = got.length ? got : null;
    shadowInfo.set(x, info);
  }
  return info;
}
function hostOfRoot(x) { const info = rootInfo(x); return info ? info[0] : 0; }
function treeRootOf(x) { for (let p = n.parent(x); p; p = n.parent(p)) x = p; return x; }
// The parent, or the host of a shadow root
function hostParent(x) { return n.parent(x) || hostOfRoot(x); }
// The root of a node through the hosts of shadow roots (DOM: the shadow-including root)
function shadowRootOf(x) {
  for (let hops = 0; hops < 256; ++hops) {
    const top = treeRootOf(x);
    const host = hostOfRoot(top);
    if (!host) return top;
    x = host;
  }
  return 0;
}
// Whether a is x or holds it, through shadow roots
function shadowIncludes(a, x) {
  for (; x; x = hostParent(x)) if (x === a) return true;
  return false;
}
// Elements that may have a shadow root: custom ones and some of HTML
const shadowHosts = new Set(["article", "aside", "blockquote", "body", "div", "footer", "h1", "h2", "h3",
  "h4", "h5", "h6", "header", "main", "nav", "p", "section", "span"]);
function canHostShadow(x) {
  if (!isHTML(x)) return false;
  const name = n.name(x);
  return shadowHosts.has(name) || /^[a-z][^A-Z]*-/.test(name);
}
function slotInShadow(x) { return isHTML(x) && n.name(x) === "slot" && !!hostOfRoot(treeRootOf(x)); }
// What a slot shows: what is assigned to it, or its own children; slots inside count for what
// they show
function flattenSlot(x, out, depth) {
  const assigned = n.shadow(3, x);
  const list = assigned.length ? assigned : childNodesOf(x).map(c => handle(c))
    .filter(c => nodeKind(c) === T_ELEMENT || nodeKind(c) === T_TEXT);
  for (const c of list)
    if (depth < 64 && slotInShadow(c)) flattenSlot(c, out, depth + 1);
    else out.push(wrap(c));
}
function assignedSlotOf(node) {
  const slot = n.shadow(4, handle(node));
  if (!slot) return null;
  const info = rootInfo(treeRootOf(slot));
  return info && !(info[1] & SHADOW_CLOSED) ? wrap(slot) : null;
}
// slotchange: after a change that may move what slots show, the hosts are looked at once the
// script is done, and slots that show other nodes now are told
const slotsTold = new Map(); // slot -> the handles it showed when last looked at
let slotHosts = null;
function slotsChanged(x) {
  if (!x || !n.shadow(7, 0)) return;
  const hosts = [];
  if (n.shadow(1, x)) hosts.push(x);
  const p = n.parent(x);
  if (p && n.shadow(1, p)) hosts.push(p);
  const h = hostOfRoot(treeRootOf(x));
  if (h) hosts.push(h);
  if (!hosts.length) return;
  if (!slotHosts) { slotHosts = new Set(); queueMicrotask(checkSlots); }
  for (const host of hosts) slotHosts.add(host);
}
function checkSlots() {
  const hosts = slotHosts;
  slotHosts = null;
  for (const h of hosts) {
    const r = n.shadow(1, h);
    if (!r || !connected(h)) continue;
    for (const slot of n.query(r, "slot", true)) {
      const now = n.shadow(3, slot).join(",");
      if (now === (slotsTold.get(slot) ?? "")) continue;
      slotsTold.set(slot, now);
      fire(wrap(slot), "slotchange", { bubbles: true });
    }
  }
}
// getHTML: the browser writes the HTML, with the shadow roots asked for as templates
function serializeHTML(node, outer, options) {
  const serializable = !!(options && options.serializableShadowRoots);
  const listed = options && options.shadowRoots ? Array.from(options.shadowRoots, r => handle(r)).filter(r => r) : [];
  return n.html(handle(node), outer, serializable, listed);
}
// DOM retargeting: a node of a shadow tree is seen from outside it as its host
function retarget(a, b) {
  for (let hops = 0; a && a !== G && hops < 256; ++hops) {
    const ax = handles.get(a);
    if (ax === undefined) return a;
    const root = treeRootOf(ax), host = hostOfRoot(root);
    if (!host) return a;
    const bx = b && b !== G ? handles.get(b) : undefined;
    if (bx !== undefined && shadowIncludes(root, bx)) return a;
    a = wrap(host);
  }
  return a;
}
// In the page's document
function connected(x) { return shadowRootOf(x) === documentHandle; }
// A node in a document belongs to it; what templates hold belongs to a document of their own,
// without custom elements; other nodes to the document that made them.
function ownerDocumentHandle(x) {
  let top = x;
  for (let p = n.parent(top); p; p = n.parent(p)) {
    if (isHTML(p) && n.name(p) === "template") return templateDocument();
    top = p;
  }
  if (nodeKind(top) === T_DOCUMENT) return top;
  if (templateContents.has(top)) return templateDocument();
  const e = extras.get(wrap(x));
  return e && e.document || documentHandle;
}
let inertDocument = 0;
function templateDocument() {
  if (!inertDocument) inertDocument = n.parseDocument("");
  return inertDocument;
}

// Live lists are recomputed when the DOM changed since they were last read. Indexes go to the
// item and length of the class, not to ones a page set on the list itself (Shady DOM sets an
// item that reads list[i]).
function listAt(target, i) { return Reflect.get(Object.getPrototypeOf(target), "item", target).call(target, i); }
function listLength(target) { return Reflect.get(Object.getPrototypeOf(target), "length", target); }
const listHandler = {
  get(target, key, receiver) {
    if (typeof key === "string") {
      const c = key.charCodeAt(0);
      if (c >= 48 && c <= 57 && String(key >>> 0) === key) return listAt(target, key >>> 0) ?? undefined;
      if (target.namedItem && !(key in target) && key !== "then") {
        const named = target.namedItem(key);
        if (named) return named;
      }
    }
    return Reflect.get(target, key, receiver === undefined ? target : target);
  },
  has(target, key) {
    if (typeof key === "string" && String(key >>> 0) === key) return (key >>> 0) < listLength(target);
    return Reflect.has(target, key);
  },
  ownKeys(target) {
    const keys = [];
    for (let i = 0, k = listLength(target); i < k; ++i) keys.push(String(i));
    return keys.concat(Reflect.ownKeys(target));
  },
  getOwnPropertyDescriptor(target, key) {
    if (typeof key === "string" && String(key >>> 0) === key && (key >>> 0) < listLength(target))
      return { value: listAt(target, key >>> 0), writable: false, enumerable: true, configurable: true };
    return Reflect.getOwnPropertyDescriptor(target, key);
  },
  set(target, key, value) {
    if (typeof key === "string" && String(key >>> 0) === key) return true;
    return Reflect.set(target, key, value);
  },
};
const listState = new WeakMap();
function liveList(proto, compute) {
  const target = Object.create(proto);
  listState.set(target, { compute, generation: -1, items: [] });
  return new Proxy(target, listHandler);
}
function listItems(list) {
  const s = listState.get(list) || listState.get(Object.getPrototypeOf(list) === null ? list : list);
  if (!s) return [];
  const g = n.generation();
  if (s.generation !== g || s.static === undefined && s.always) {
    s.items = s.compute();
    s.generation = g;
  }
  return s.items;
}
function staticList(proto, items) {
  const target = Object.create(proto);
  const s = { compute: () => items, generation: -2, items, fixed: true };
  const proxy = new Proxy(target, listHandler);
  listState.set(target, s);
  listState.set(proxy, s);
  proxyTargets.set(proxy, target);
  return proxy;
}
// Proxies hide the target, so the methods find their state through a lookup by the proxy.
const proxyTargets = new WeakMap();
function makeList(proto, compute, fixed) {
  const target = Object.create(proto);
  const s = { compute, generation: fixed ? -2 : -1, items: fixed ? compute() : [], fixed };
  const proxy = new Proxy(target, listHandler);
  listState.set(target, s);
  listState.set(proxy, s);
  proxyTargets.set(proxy, target);
  return proxy;
}
function items(list) {
  const s = listState.get(list);
  if (!s) throw new TypeError("Illegal invocation");
  if (!s.fixed) {
    const g = n.generation();
    if (s.generation !== g) {
      s.items = s.compute();
      s.generation = g;
    }
  }
  return s.items;
}

class StyleSheetList {
  constructor() { illegal(); }
  get length() { return ruleListCompute.get(this)().length; }
  item(i) { return ruleListCompute.get(this)()[i >>> 0] ?? null; }
  [Symbol.iterator]() { return ruleListCompute.get(this)().slice().values(); }
}

class NodeList {
  constructor() { illegal(); }
  get length() { return items(this).length; }
  item(i) { return items(this)[i >>> 0] ?? null; }
  forEach(f, self) { const list = items(this).slice(); for (let i = 0; i < list.length; ++i) f.call(self, list[i], i, this); }
  entries() { return items(this).slice().entries(); }
  keys() { return items(this).slice().keys(); }
  values() { return items(this).slice().values(); }
  [Symbol.iterator]() { return items(this).slice().values(); }
}
class HTMLCollection {
  constructor() { illegal(); }
  get length() { return items(this).length; }
  item(i) { return items(this)[i >>> 0] ?? null; }
  namedItem(name) {
    name = str(name);
    if (!name) return null;
    for (const e of items(this))
      if (e.id === name || (isHTML(handle(e)) && e.getAttribute("name") === name)) return e;
    return null;
  }
  [Symbol.iterator]() { return items(this).slice().values(); }
}
class HTMLFormControlsCollection extends HTMLCollection { }
class HTMLOptionsCollection extends HTMLCollection {
  get selectedIndex() { return extra(this).select.selectedIndex; }
  set selectedIndex(v) { extra(this).select.selectedIndex = v; }
  add(option, before) { extra(this).select.add(option, before); }
  remove(i) { extra(this).select.remove(i); }
}
class RadioNodeList extends NodeList {
  get value() { const r = items(this).find(e => e.checked); return r ? r.value : ""; }
}
class HTMLAllCollection extends HTMLCollection { }

function childNodesOf(x) { const out = []; for (let c = n.first(x); c; c = n.next(c)) out.push(wrap(c)); return out; }
function childElementsOf(x) { const out = []; for (let c = n.first(x); c; c = n.next(c)) if (isElement(c)) out.push(wrap(c)); return out; }
function descendants(x, test) {
  const out = [];
  for (let c = n.first(x); c;) {
    if (isElement(c) && test(c)) out.push(wrap(c));
    let next = n.first(c);
    if (!next) {
      let up = c;
      while (up && up !== x && !n.next(up)) up = n.parent(up);
      next = up && up !== x ? n.next(up) : 0;
    }
    c = next;
  }
  return out;
}

// Selectors: the browser's CSS engine, -1 for one that is not valid
function query(x, selector, all) {
  const r = n.query(x, str(selector), all);
  if (r === -1) throw domError("SyntaxError", `'${selector}' is not a valid selector`);
  return all ? r.map(wrap) : wrap(r);
}

/* Mutations */

const observers = [];
let mutationsMuted = false; // animations write inline styles without mutation records
const observedNodes = new Map(); // handle of a node -> how many observers watch it
let mutationQueued = false;
let noNodes = null; // the empty node list of records, shared: it does not change
function queueRecord(type, target, fields) {
  if (!observers.length || mutationsMuted) return;
  // Up from the target, only nodes some observer watches are looked at
  let done = null;
  for (let x = handles.get(target), depth = 0; x; x = n.parent(x), ++depth) {
    if (!observedNodes.has(x)) continue;
    const t = wrap(x);
    for (const o of observers) {
      if (done && done.has(o)) continue;
      for (const { node, options } of o.targets) {
        if (node !== t || (depth > 0 && !options.subtree)) continue;
        if (type === "attributes" && (!options.attributes ||
            (options.attributeFilter && !options.attributeFilter.includes(fields.attributeName)))) continue;
        if (type === "characterData" && !options.characterData) continue;
        if (type === "childList" && !options.childList) continue;
        noNodes ??= staticList(NodeList.prototype, []);
        const record = Object.assign(Object.create(MutationRecord.prototype), { type, target,
          addedNodes: noNodes, removedNodes: noNodes,
          previousSibling: null, nextSibling: null, attributeName: null, attributeNamespace: null,
          oldValue: null }, fields);
        if (type === "attributes" && !options.attributeOldValue) record.oldValue = null;
        if (type === "characterData" && !options.characterDataOldValue) record.oldValue = null;
        o.records.push(record);
        (done ??= new Set()).add(o);
        break;
      }
    }
  }
  if (!mutationQueued) {
    mutationQueued = true;
    queueMicrotask(() => {
      mutationQueued = false;
      for (const o of observers.slice()) {
        if (!o.records.length) continue;
        const records = o.records;
        o.records = [];
        try { o.callback.call(o.observer, records, o.observer); } catch (e) { report(e); }
      }
    });
  }
}
class MutationRecord { constructor() { illegal(); } }
const observerState = new WeakMap();
class MutationObserver {
  constructor(callback) {
    if (typeof callback !== "function") throw new TypeError("MutationObserver needs a function");
    observerState.set(this, { callback, observer: this, targets: [], records: [] });
  }
  observe(target, options = {}) {
    const s = observerState.get(this);
    handle(target);
    options = Object.assign({}, options);
    if (options.attributeOldValue || options.attributeFilter) options.attributes ??= true;
    if (options.characterDataOldValue) options.characterData ??= true;
    if (!options.childList && !options.attributes && !options.characterData)
      throw new TypeError("MutationObserver.observe needs childList, attributes or characterData");
    const old = s.targets.find(t => t.node === target);
    if (old) old.options = options;
    else {
      s.targets.push({ node: target, options });
      const x = handle(target);
      observedNodes.set(x, (observedNodes.get(x) || 0) + 1);
    }
    if (!observers.includes(s)) observers.push(s);
  }
  disconnect() {
    const s = observerState.get(this);
    for (const { node } of s.targets) {
      const x = handle(node), left = observedNodes.get(x) - 1;
      if (left > 0) observedNodes.set(x, left); else observedNodes.delete(x);
    }
    s.targets = [];
    s.records = [];
    const i = observers.indexOf(s);
    if (i >= 0) observers.splice(i, 1);
  }
  takeRecords() { const s = observerState.get(this); const r = s.records; s.records = []; return r; }
}

function insertCheck(parentX, nodeX, childX) {
  const pk = nodeKind(parentX), nk = nodeKind(nodeX);
  if (pk !== T_DOCUMENT && pk !== T_ELEMENT && pk !== T_FRAGMENT)
    throw domError("HierarchyRequestError", "This node cannot have children");
  for (let p = parentX; p; p = n.parent(p))
    if (p === nodeX) throw domError("HierarchyRequestError", "The new child contains the parent");
  if (childX && n.parent(childX) !== parentX)
    throw domError("NotFoundError", "The node before which the new node is to be inserted is not a child of this node");
  if (nk === T_DOCUMENT) throw domError("HierarchyRequestError", "A document cannot be inserted");
  if (pk === T_DOCUMENT && nk === T_TEXT) throw domError("HierarchyRequestError", "Text cannot be a child of a document");
}

// Inserts node before child (null: at the end), with the steps that follow insertion
function insert(parent, node, child) {
  const px = handle(parent), nx = handle(node), cx = child ? handle(child) : 0;
  insertCheck(px, nx, cx);
  if (cx === nx) return node;
  const moved = nodeKind(nx) === T_FRAGMENT ? childNodesOf(nx) : [node];
  const oldParent = nodeKind(nx) === T_FRAGMENT ? null : wrap(n.parent(nx));
  const was = oldParent && customRegistry.size && connected(handle(oldParent));
  if (oldParent) removed(oldParent, node);
  const previous = cx ? wrap(n.previous(cx)) : wrap(n.last(px));
  if (oldParent) slotsChanged(handle(oldParent));
  n.insert(px, nx, cx);
  slotsChanged(px);
  if (was) disconnected([node]);
  if (observers.length)
    queueRecord("childList", parent, { addedNodes: staticList(NodeList.prototype, moved),
      previousSibling: previous, nextSibling: child || null });
  if (connected(px)) for (const m of moved) inserted(m);
  return node;
}

function removed(parent, node) {
  if (observers.length)
    queueRecord("childList", parent, { removedNodes: staticList(NodeList.prototype, [node]),
      previousSibling: node.previousSibling, nextSibling: node.nextSibling });
  const x = handle(node);
  if (focusedWithin(x)) n.focus(0);
}
function focusedWithin(x) {
  for (let f = n.focused(); f; f = hostParent(f)) if (f === x) return true;
  return false;
}

function remove(node) {
  const x = handle(node), p = n.parent(x);
  if (!p) return node;
  const was = customRegistry.size && connected(p);
  removed(wrap(p), node);
  n.remove(x);
  slotsChanged(p);
  if (was) disconnected([node]);
  return node;
}

// Scripts that HTML of innerHTML and the like makes do not run, unlike those of document.write.
function parsedInert(x) {
  for (const s of n.byTag(x, "script", true)) extra(wrap(s)).started = true;
  return wrap(x);
}

// Scripts that became part of the document run; custom elements connect.
function inserted(node) {
  const x = handle(node);
  if (!isElement(x)) return;
  const list = [node, ...descendants(x, () => true)];
  for (const e of list) {
    const ex = handle(e);
    if (n.name(ex) === "script" && isHTML(ex)) prepareScript(e);
    if (n.name(ex) === "video" && isHTML(ex) && !player(e).loaded && (e.hasAttribute("src") || e.querySelector("source")))
      mediaLoad(e);
    // A frame without an address loads about:blank at once: its load event comes next
    if (n.name(ex) === "iframe" && isHTML(ex) && !frameIsRemote(e))
      setTimeout(() => { if (connected(ex)) fire(e, "load", {}); }, 0);
  }
  // Custom elements connect, or are upgraded when defined; not those inside templates
  if (!customRegistry.size) return;
  for (const c of n.dashed(x)) {
    const e = wrappers[c];
    if (e && customState.get(e) === "custom") customCall(e, "connectedCallback");
    else if (!(e && customState.has(e)) && customRegistry.has(n.name(c))) tryUpgrade(wrap(c));
  }
}

// Custom elements in a part of the document that left it
function disconnected(list) {
  for (const node of list) {
    const x = handle(node);
    if (!isElement(x)) continue;
    for (const c of n.dashed(x)) {
      const e = wrappers[c];
      if (e && customState.get(e) === "custom") customCall(e, "disconnectedCallback");
    }
  }
}

function asNode(v) {
  return v instanceof Node ? v : document.createTextNode(str(v));
}
function nodesToNode(nodes) {
  if (nodes.length === 1) return asNode(nodes[0]);
  const fragment = document.createDocumentFragment();
  for (const v of nodes) fragment.appendChild(asNode(v));
  return fragment;
}

class Node extends EventTarget {
  constructor() { illegal(); }
  get nodeType() { return NODE_TYPES[nodeKind(handle(this))]; }
  get nodeName() {
    const x = handle(this);
    switch (nodeKind(x)) {
      case T_ELEMENT: return this.tagName;
      case T_TEXT: return "#text";
      case T_COMMENT: return "#comment";
      case T_FRAGMENT: return "#document-fragment";
      default: return "#document";
    }
  }
  get nodeValue() { const k = nodeKind(handle(this)); return k === T_TEXT || k === T_COMMENT ? n.data(handle(this)) : null; }
  set nodeValue(v) { const k = nodeKind(handle(this)); if (k === T_TEXT || k === T_COMMENT) this.data = v; }
  get textContent() {
    const x = handle(this), k = nodeKind(x);
    if (k === T_TEXT || k === T_COMMENT) return n.data(x);
    if (k === T_DOCUMENT) return null;
    return n.text(x);
  }
  set textContent(v) {
    const x = handle(this), k = nodeKind(x);
    if (k === T_TEXT || k === T_COMMENT) { this.data = v; return; }
    if (k === T_DOCUMENT) return;
    replaceAll(this, v === null || v === "" ? null : document.createTextNode(str(v)));
  }
  get parentNode() { return wrap(n.parent(handle(this))); }
  get parentElement() { const p = n.parent(handle(this)); return p && isElement(p) ? wrap(p) : null; }
  get firstChild() { return wrap(n.first(handle(this))); }
  get lastChild() { return wrap(n.last(handle(this))); }
  get nextSibling() { return wrap(n.next(handle(this))); }
  get previousSibling() { return wrap(n.previous(handle(this))); }
  get childNodes() {
    const e = extra(this);
    if (!e.childNodes) { const x = handle(this); e.childNodes = makeList(NodeList.prototype, () => childNodesOf(x)); }
    return e.childNodes;
  }
  get ownerDocument() { const x = handle(this); return nodeKind(x) === T_DOCUMENT ? null : wrap(ownerDocumentHandle(x)); }
  get isConnected() { const top = shadowRootOf(handle(this)); return !!top && (n.type(top) & 15) === T_DOCUMENT; }
  get baseURI() { return documentBase(); }
  getRootNode(options) {
    const x = handle(this);
    return wrap(options && options.composed ? shadowRootOf(x) : treeRootOf(x));
  }
  hasChildNodes() { return n.first(handle(this)) !== 0; }
  contains(other) {
    if (other === null || other === undefined) return false;
    const target = handle(this);
    for (let x = handle(other); x; x = n.parent(x)) if (x === target) return true;
    return false;
  }
  compareDocumentPosition(other) {
    const a = handle(this), b = handle(other);
    if (a === b) return 0;
    const chain = x => { const c = []; for (; x; x = n.parent(x)) c.unshift(x); return c; };
    const ca = chain(a), cb = chain(b);
    if (ca[0] !== cb[0]) return 1 | 32 | (a < b ? 4 : 2);
    let i = 0;
    while (i < ca.length && i < cb.length && ca[i] === cb[i]) ++i;
    if (i === ca.length) return 16 | 4; // other is inside this
    if (i === cb.length) return 8 | 2;  // this is inside other
    for (let s = n.next(ca[i]); s; s = n.next(s)) if (s === cb[i]) return 4;
    return 2;
  }
  isSameNode(other) { return this === other; }
  isEqualNode(other) {
    if (!other || this.nodeType !== other.nodeType) return false;
    if (this.nodeName !== other.nodeName || this.nodeValue !== other.nodeValue) return false;
    if (this.nodeType === 1) {
      const a = this.getAttributeNames(), b = other.getAttributeNames();
      if (a.length !== b.length || a.some(name => this.getAttribute(name) !== other.getAttribute(name))) return false;
    }
    const ca = childNodesOf(handle(this)), cb = childNodesOf(handle(other));
    return ca.length === cb.length && ca.every((c, i) => c.isEqualNode(cb[i]));
  }
  appendChild(node) { return insert(this, node, null); }
  insertBefore(node, child) { return insert(this, node, child ?? null); }
  removeChild(child) {
    if (!child || n.parent(handle(child)) !== handle(this)) throw domError("NotFoundError", "The node to be removed is not a child of this node");
    return remove(child);
  }
  replaceChild(node, child) {
    if (!child || n.parent(handle(child)) !== handle(this)) throw domError("NotFoundError", "The node to be replaced is not a child of this node");
    if (node === child) return child;
    let next = child.nextSibling;
    if (next === node) next = node.nextSibling;
    insertCheck(handle(this), handle(node), 0);
    remove(child);
    insert(this, node, next);
    return child;
  }
  cloneNode(deep = false) {
    const x = handle(this);
    const copy = wrap(n.clone(x, !!deep));
    const e = extras.get(this);
    if (e && e.document) extra(copy).document = e.document;
    // Copies of defined elements are made by their constructors
    if (customRegistry.size && !insideTemplate(x)) upgradeAll(handle(copy));
    return copy;
  }
  normalize() {
    for (let c = n.first(handle(this)); c;) {
      const next = n.next(c);
      if (nodeKind(c) === T_TEXT) {
        let text = n.data(c);
        while (next && nodeKind(next) === T_TEXT) break;
        let m = n.next(c);
        while (m && nodeKind(m) === T_TEXT) {
          text += n.data(m);
          const after = n.next(m);
          n.remove(m);
          m = after;
        }
        if (text === "") n.remove(c); else n.setData(c, text);
        c = m;
        continue;
      }
      if (nodeKind(c) === T_ELEMENT) wrap(c).normalize();
      c = next;
    }
  }
  lookupNamespaceURI(prefix) { return prefix ? null : HTML_NS; }
  lookupPrefix() { return null; }
  isDefaultNamespace(ns) { return ns === HTML_NS; }
}
const nodeConstants = { ELEMENT_NODE: 1, ATTRIBUTE_NODE: 2, TEXT_NODE: 3, CDATA_SECTION_NODE: 4,
  ENTITY_REFERENCE_NODE: 5, ENTITY_NODE: 6, PROCESSING_INSTRUCTION_NODE: 7, COMMENT_NODE: 8,
  DOCUMENT_NODE: 9, DOCUMENT_TYPE_NODE: 10, DOCUMENT_FRAGMENT_NODE: 11, NOTATION_NODE: 12,
  DOCUMENT_POSITION_DISCONNECTED: 1, DOCUMENT_POSITION_PRECEDING: 2,
  DOCUMENT_POSITION_FOLLOWING: 4, DOCUMENT_POSITION_CONTAINS: 8,
  DOCUMENT_POSITION_CONTAINED_BY: 16, DOCUMENT_POSITION_IMPLEMENTATION_SPECIFIC: 32 };
for (const [name, value] of Object.entries(nodeConstants)) {
  defineProperty(Node, name, { value });
  defineProperty(Node.prototype, name, { value });
}

function replaceAll(parent, node) {
  const x = handle(parent);
  const old = childNodesOf(x);
  if (observers.length && old.length)
    queueRecord("childList", parent, { removedNodes: staticList(NodeList.prototype, old) });
  for (const c of old) {
    if (focusedWithin(handle(c))) n.focus(0);
    n.remove(handle(c));
  }
  if (old.length) slotsChanged(x);
  if (old.length && customRegistry.size && connected(x)) disconnected(old);
  if (node) insert(parent, node, null);
}

// ParentNode, ChildNode and NonDocumentTypeChildNode
const parentNode = {
  get children() {
    const e = extra(this);
    if (!e.children) { const x = handle(this); e.children = makeList(HTMLCollection.prototype, () => childElementsOf(x)); }
    return e.children;
  },
  get firstElementChild() { for (let c = n.first(handle(this)); c; c = n.next(c)) if (isElement(c)) return wrap(c); return null; },
  get lastElementChild() { for (let c = n.last(handle(this)); c; c = n.previous(c)) if (isElement(c)) return wrap(c); return null; },
  get childElementCount() { let k = 0; for (let c = n.first(handle(this)); c; c = n.next(c)) k += isElement(c); return k; },
  append(...nodes) { insert(this, nodesToNode(nodes), null); },
  prepend(...nodes) { insert(this, nodesToNode(nodes), this.firstChild); },
  replaceChildren(...nodes) { const node = nodes.length ? nodesToNode(nodes) : null; replaceAll(this, node); },
  querySelector(selector) { return query(handle(this), selector, false); },
  querySelectorAll(selector) { const list = query(handle(this), selector, true); return makeList(NodeList.prototype, () => list, true); },
  getElementsByTagName(name) {
    const x = handle(this), wanted = str(name);
    return makeList(HTMLCollection.prototype, () => n.byTag(x, wanted, true).map(wrap));
  },
  getElementsByTagNameNS(ns, name) { return this.getElementsByTagName(name); },
  getElementsByClassName(names) {
    const x = handle(this), wanted = str(names);
    return makeList(HTMLCollection.prototype, () => n.byClass(x, wanted, true).map(wrap));
  },
};
const childNode = {
  before(...nodes) { const p = this.parentNode; if (!p) return; let prev = this.previousSibling; while (prev && nodes.includes(prev)) prev = prev.previousSibling; insert(p, nodesToNode(nodes), prev ? prev.nextSibling : p.firstChild); },
  after(...nodes) { const p = this.parentNode; if (!p) return; let next = this.nextSibling; while (next && nodes.includes(next)) next = next.nextSibling; insert(p, nodesToNode(nodes), next); },
  replaceWith(...nodes) { const p = this.parentNode; if (!p) return; let next = this.nextSibling; while (next && nodes.includes(next)) next = next.nextSibling; const node = nodesToNode(nodes); if (this.parentNode === p) remove(this); insert(p, node, next); },
  remove() { remove(this); },
  get nextElementSibling() { for (let c = n.next(handle(this)); c; c = n.next(c)) if (isElement(c)) return wrap(c); return null; },
  get previousElementSibling() { for (let c = n.previous(handle(this)); c; c = n.previous(c)) if (isElement(c)) return wrap(c); return null; },
};
// Like Object.assign, but getters stay getters
function withAccessors(target, source) {
  for (const key of Reflect.ownKeys(source)) defineProperty(target, key, Object.getOwnPropertyDescriptor(source, key));
  return target;
}
function mixin(proto, source) {
  for (const key of Object.getOwnPropertyNames(source))
    defineProperty(proto, key, Object.assign(Object.getOwnPropertyDescriptor(source, key), { enumerable: false }));
}

class CharacterData extends Node {
  get data() { return n.data(handle(this)); }
  set data(v) {
    const x = handle(this), old = n.data(x);
    n.setData(x, nullableStr(v));
    if (observers.length) queueRecord("characterData", this, { oldValue: old });
  }
  get length() { return this.data.length; }
  substringData(offset, count) { return this.data.substr(offset, count); }
  appendData(text) { this.data += str(text); }
  insertData(offset, text) { const d = this.data; this.data = d.slice(0, offset) + str(text) + d.slice(offset); }
  deleteData(offset, count) { const d = this.data; this.data = d.slice(0, offset) + d.slice(offset + count); }
  replaceData(offset, count, text) { const d = this.data; this.data = d.slice(0, offset) + str(text) + d.slice(offset + count); }
}
mixin(CharacterData.prototype, childNode);
class Text extends CharacterData {
  constructor(data = "") { return wrap(n.create(T_TEXT, str(data))); }
  get wholeText() { return this.data; }
  splitText(offset) {
    const d = this.data;
    if (offset > d.length) throw domError("IndexSizeError", "The offset is past the end");
    const rest = document.createTextNode(d.slice(offset));
    this.data = d.slice(0, offset);
    if (this.parentNode) insert(this.parentNode, rest, this.nextSibling);
    return rest;
  }
  get assignedSlot() { return assignedSlotOf(this); }
}
class CDATASection extends Text { }
class Comment extends CharacterData {
  constructor(data = "") { return wrap(n.create(T_COMMENT, str(data))); }
}
class ProcessingInstruction extends CharacterData { }
class DocumentType extends Node {
  get name() { return "html"; }
  get publicId() { return ""; }
  get systemId() { return ""; }
}
class DocumentFragment extends Node {
  constructor() { return wrap(n.create(T_FRAGMENT, "")); }
  getElementById(id) { return wrap(n.byId(handle(this), str(id))); }
}
mixin(DocumentFragment.prototype, parentNode);
class ShadowRoot extends DocumentFragment {
  constructor() { illegal(); }
  get host() { return wrap(hostOfRoot(handle(this))); }
  get mode() { return rootInfo(handle(this))[1] & SHADOW_CLOSED ? "closed" : "open"; }
  get delegatesFocus() { return !!(rootInfo(handle(this))[1] & SHADOW_DELEGATES); }
  get clonable() { return !!(rootInfo(handle(this))[1] & SHADOW_CLONABLE); }
  get serializable() { return !!(rootInfo(handle(this))[1] & SHADOW_SERIALIZABLE); }
  get slotAssignment() { return rootInfo(handle(this))[1] & SHADOW_MANUAL ? "manual" : "named"; }
  get activeElement() {
    const f = n.focused();
    if (!f || !connected(f)) return null;
    const seen = retarget(wrap(f), this);
    return seen && seen !== G && treeRootOf(handle(seen)) === handle(this) ? seen : null;
  }
  get styleSheets() {
    const x = handle(this), e = extra(this);
    return e.styleSheets ??= liveList(StyleSheetList.prototype, () =>
      n.query(x, "style, link[rel~=stylesheet]", true).map(wrap).filter(e => e.sheet).map(e => e.sheet));
  }
  get adoptedStyleSheets() { return (extra(this).adopted || []).slice(); }
  set adoptedStyleSheets(v) { extra(this).adopted = adoptList(v); adoptedChanged(this); }
  get fullscreenElement() { return null; }
  get pictureInPictureElement() { return null; }
  get pointerLockElement() { return null; }
  elementFromPoint(x, y) { const e = wrap(n.hit(x | 0, y | 0)); return e && retarget(e, this); }
  elementsFromPoint(x, y) { const e = this.elementFromPoint(x, y); return e ? [e] : []; }
  getHTML(options) { return serializeHTML(this, false, options); }
  setHTMLUnsafe(html) { replaceAll(this, parsedInert(n.parse(handle(this.host), nullableStr(html), true))); }
  getAnimations() { return animationsOf(null, false).filter(a => this.contains(a._effect._target)); }
}

/* Attributes */

class Attr extends Node {
  get name() { return extra(this).name; }
  get localName() { return extra(this).name; }
  get nodeName() { return extra(this).name; }
  get namespaceURI() { return null; }
  get prefix() { return null; }
  get specified() { return true; }
  get ownerElement() { return extra(this).element || null; }
  get nodeType() { return 2; }
  get value() { const e = extra(this); return e.element ? e.element.getAttribute(e.name) ?? "" : e.value; }
  set value(v) { const e = extra(this); if (e.element) e.element.setAttribute(e.name, v); else e.value = str(v); }
  get nodeValue() { return this.value; }
  set nodeValue(v) { this.value = v; }
  get textContent() { return this.value; }
  set textContent(v) { this.value = v; }
  get parentNode() { return null; }
  get childNodes() { return makeList(NodeList.prototype, () => [], true); }
  get firstChild() { return null; }
  get ownerDocument() { return document; }
}
function attrNode(element, name, value) {
  const a = Object.create(Attr.prototype);
  Object.assign(extra(a), { element, name, value });
  return a;
}
class NamedNodeMap {
  constructor() { illegal(); }
  get length() { return n.attrs(handle(extra(this).element)).length / 2; }
  item(i) {
    const list = n.attrs(handle(extra(this).element));
    i >>>= 0;
    return i * 2 < list.length ? attrNode(extra(this).element, list[i * 2]) : null;
  }
  getNamedItem(name) { const e = extra(this).element; return e.hasAttribute(name) ? attrNode(e, lowerName(e, str(name))) : null; }
  getNamedItemNS(ns, name) { return this.getNamedItem(name); }
  setNamedItem(attr) { const e = extra(this).element, old = this.getNamedItem(attr.name); e.setAttribute(attr.name, attr.value); return old; }
  setNamedItemNS(attr) { return this.setNamedItem(attr); }
  removeNamedItem(name) { const old = this.getNamedItem(name); if (!old) throw domError("NotFoundError", "No such attribute"); extra(this).element.removeAttribute(name); return old; }
  removeNamedItemNS(ns, name) { return this.removeNamedItem(name); }
  [Symbol.iterator]() { const out = []; for (let i = 0; i < this.length; ++i) out.push(this.item(i)); return out.values(); }
}
const attributesHandler = {
  get(target, key, receiver) {
    if (typeof key === "string" && String(key >>> 0) === key) return target.item(key >>> 0) ?? undefined;
    if (typeof key === "string" && !(key in target)) { const a = target.getNamedItem(key); if (a) return a; }
    return Reflect.get(target, key, target);
  },
};

function lowerName(element, name) { return isHTML(handle(element)) ? name.toLowerCase() : name; }
function checkName(name) {
  if (!/^[A-Za-z_:\u00C0-\uFFFF][\w.:\-\u00B7\u00C0-\uFFFF]*$/.test(name))
    throw domError("InvalidCharacterError", `'${name}' is not a valid name`);
}

/* Elements */

const tokenState = new WeakMap();
function tokensOf(self) { const s = tokenState.get(self); return (s.element.getAttribute(s.attribute) || "").split(/[ \t\n\f\r]+/).filter(Boolean); }
function setTokens(self, tokens) { const s = tokenState.get(self); s.element.setAttribute(s.attribute, [...new Set(tokens)].join(" ")); }
class DOMTokenList {
  constructor() { illegal(); }
  get length() { return new Set(tokensOf(this)).size; }
  get value() { const s = tokenState.get(this); return s.element.getAttribute(s.attribute) || ""; }
  set value(v) { const s = tokenState.get(this); s.element.setAttribute(s.attribute, v); }
  item(i) { return [...new Set(tokensOf(this))][i >>> 0] ?? null; }
  contains(token) { return tokensOf(this).includes(str(token)); }
  add(...tokens) {
    for (const t of tokens) {
      if (t === "") throw domError("SyntaxError", "The token is empty");
      if (/\s/.test(t)) throw domError("InvalidCharacterError", "The token has a space");
    }
    const list = tokensOf(this);
    setTokens(this, list.concat(tokens.map(str)));
  }
  remove(...tokens) { const drop = tokens.map(str); setTokens(this, tokensOf(this).filter(t => !drop.includes(t))); }
  toggle(token, force) {
    token = str(token);
    const has = this.contains(token);
    if (has && force !== true) { this.remove(token); return false; }
    if (!has && force !== false) { this.add(token); return true; }
    return has;
  }
  replace(old, token) {
    const list = tokensOf(this);
    const i = list.indexOf(str(old));
    if (i < 0) return false;
    list[i] = str(token);
    setTokens(this, list);
    return true;
  }
  supports(token) {
    const s = tokenState.get(this);
    if (s.attribute !== "rel") return true;
    return ["preload", "prefetch", "stylesheet", "icon", "modulepreload", "preconnect", "dns-prefetch", "noopener", "noreferrer"].includes(str(token).toLowerCase());
  }
  toString() { return this.value; }
  forEach(f, self) { [...new Set(tokensOf(this))].forEach((t, i) => f.call(self, t, i, this)); }
  entries() { return [...new Set(tokensOf(this))].entries(); }
  keys() { return [...new Set(tokensOf(this))].keys(); }
  values() { return [...new Set(tokensOf(this))].values(); }
  [Symbol.iterator]() { return this.values(); }
}
function tokenList(element, attribute) {
  const e = extra(element);
  e.tokens = e.tokens || {};
  if (!e.tokens[attribute]) {
    const list = Object.create(DOMTokenList.prototype);
    tokenState.set(list, { element, attribute });
    e.tokens[attribute] = new Proxy(list, {
      get(target, key) {
        if (typeof key === "string" && String(key >>> 0) === key) return target.item(key >>> 0) ?? undefined;
        const v = Reflect.get(target, key, target);
        return typeof v === "function" ? v.bind(target) : v;
      },
    });
  }
  return e.tokens[attribute];
}

class DOMRectReadOnly {
  constructor(x = 0, y = 0, width = 0, height = 0) {
    hidden(this, "_r", [+x, +y, +width, +height]);
  }
  get x() { return this._r[0]; }
  get y() { return this._r[1]; }
  get width() { return this._r[2]; }
  get height() { return this._r[3]; }
  get left() { return Math.min(this._r[0], this._r[0] + this._r[2]); }
  get right() { return Math.max(this._r[0], this._r[0] + this._r[2]); }
  get top() { return Math.min(this._r[1], this._r[1] + this._r[3]); }
  get bottom() { return Math.max(this._r[1], this._r[1] + this._r[3]); }
  toJSON() { const { x, y, width, height, top, right, bottom, left } = this; return { x, y, width, height, top, right, bottom, left }; }
  static fromRect(r = {}) { return new this(r.x, r.y, r.width, r.height); }
}
class DOMRect extends DOMRectReadOnly {
  get x() { return this._r[0]; } set x(v) { this._r[0] = +v; }
  get y() { return this._r[1]; } set y(v) { this._r[1] = +v; }
  get width() { return this._r[2]; } set width(v) { this._r[2] = +v; }
  get height() { return this._r[3]; } set height(v) { this._r[3] = +v; }
}
class DOMRectList {
  constructor() { illegal(); }
}

function geometry(element) {
  return n.rect(handle(element)) || null;
}

class Element extends Node {
  constructor() { illegal(); }
  get namespaceURI() { const t = n.type(handle(this)); return t & 16 ? (mathNames.has(n.name(handle(this))) ? MATH_NS : SVG_NS) : HTML_NS; }
  get prefix() { return null; }
  get localName() { return n.name(handle(this)); }
  get tagName() { const x = handle(this), name = n.name(x); return isHTML(x) ? name.toUpperCase() : name; }
  get id() { return this.getAttribute("id") ?? ""; }
  set id(v) { this.setAttribute("id", v); }
  get className() { return this.getAttribute("class") ?? ""; }
  set className(v) { this.setAttribute("class", v); }
  get classList() { return tokenList(this, "class"); }
  set classList(v) { this.setAttribute("class", v); }
  get part() { return tokenList(this, "part"); }
  get slot() { return this.getAttribute("slot") ?? ""; }
  set slot(v) { this.setAttribute("slot", v); }
  get attributes() {
    const e = extra(this);
    if (!e.attributes) {
      const map = Object.create(NamedNodeMap.prototype);
      extra(map).element = this;
      e.attributes = new Proxy(map, attributesHandler);
      extras.set(e.attributes, extra(map)); // methods called through the proxy get it as this
    }
    return e.attributes;
  }
  hasAttributes() { return n.attrs(handle(this)).length > 0; }
  getAttributeNames() { return n.attrs(handle(this)).filter((v, i) => !(i & 1)); }
  getAttribute(name) { return n.attr(handle(this), lowerName(this, str(name))); }
  getAttributeNS(ns, name) { return this.getAttribute(name); }
  hasAttribute(name) { return this.getAttribute(name) !== null; }
  hasAttributeNS(ns, name) { return this.hasAttribute(name); }
  setAttribute(name, value) {
    name = str(name);
    checkName(name);
    name = lowerName(this, name);
    const x = handle(this), watched = customState.get(this) === "custom";
    const old = observers.length || watched ? n.attr(x, name) : null;
    value = str(value);
    n.setAttr(x, name, value);
    if (observers.length) queueRecord("attributes", this, { attributeName: name, oldValue: old });
    attributeChanged(this, name, value);
    if (watched && customDefinitionOf(this)?.observed.has(name))
      customCall(this, "attributeChangedCallback", name, old, value, null);
  }
  setAttributeNS(ns, name, value) { this.setAttribute(String(name).replace(/^[^:]*:/, ""), value); }
  removeAttribute(name) {
    name = lowerName(this, str(name));
    const x = handle(this), watched = customState.get(this) === "custom";
    const old = observers.length || watched ? n.attr(x, name) : null;
    if (n.removeAttr(x, name)) {
      if (observers.length) queueRecord("attributes", this, { attributeName: name, oldValue: old });
      attributeChanged(this, name, null);
      if (watched && customDefinitionOf(this)?.observed.has(name))
        customCall(this, "attributeChangedCallback", name, old, null, null);
    }
  }
  removeAttributeNS(ns, name) { this.removeAttribute(name); }
  toggleAttribute(name, force) {
    const has = this.hasAttribute(name);
    if (has && force !== true) { this.removeAttribute(name); return false; }
    if (!has && force !== false) { this.setAttribute(name, ""); return true; }
    return has;
  }
  getAttributeNode(name) { return this.hasAttribute(name) ? attrNode(this, lowerName(this, str(name))) : null; }
  getAttributeNodeNS(ns, name) { return this.getAttributeNode(name); }
  setAttributeNode(attr) { const old = this.getAttributeNode(attr.name); this.setAttribute(attr.name, attr.value); extra(attr).element = this; return old; }
  removeAttributeNode(attr) { this.removeAttribute(attr.name); return attr; }
  matches(selector) {
    const r = n.matches(handle(this), str(selector));
    if (r === -1) throw domError("SyntaxError", `'${selector}' is not a valid selector`);
    return r;
  }
  webkitMatchesSelector(selector) { return this.matches(selector); }
  closest(selector) {
    for (let x = handle(this); x && isElement(x); x = n.parent(x)) {
      const r = n.matches(x, str(selector));
      if (r === -1) throw domError("SyntaxError", `'${selector}' is not a valid selector`);
      if (r) return wrap(x);
    }
    return null;
  }
  get innerHTML() { return n.html(handle(this), false); }
  set innerHTML(html) {
    const x = handle(this);
    const name = n.name(x);
    if (rawTextNames.has(name)) { this.textContent = html; return; }
    const fragment = parsedInert(n.parse(name === "template" ? 0 : x, nullableStr(html)));
    replaceAll(name === "template" ? this.content : this, fragment);
  }
  get outerHTML() { return n.html(handle(this), true); }
  set outerHTML(html) {
    const parent = this.parentNode;
    if (!parent) return;
    if (nodeKind(handle(parent)) === T_DOCUMENT) throw domError("NoModificationAllowedError", "The element is the root");
    const fragment = parsedInert(n.parse(isElement(handle(parent)) ? handle(parent) : 0, nullableStr(html)));
    const next = this.nextSibling;
    remove(this);
    insert(parent, fragment, next);
  }
  getHTML() { return this.innerHTML; }
  setHTMLUnsafe(html) { this.innerHTML = html; }
  insertAdjacentHTML(where, html) {
    where = str(where).toLowerCase();
    const context = where === "beforebegin" || where === "afterend" ? this.parentNode : this;
    if (!context) throw domError("NoModificationAllowedError", "The element has no parent");
    const fragment = parsedInert(n.parse(isElement(handle(context)) ? handle(context) : 0, str(html)));
    adjacent(this, where, fragment);
  }
  insertAdjacentElement(where, element) { return adjacent(this, str(where).toLowerCase(), element); }
  insertAdjacentText(where, text) { adjacent(this, str(where).toLowerCase(), document.createTextNode(str(text))); }
  getBoundingClientRect() {
    const g = geometry(this);
    return g ? new DOMRect(g[0], g[1], g[2], g[3]) : new DOMRect(0, 0, 0, 0);
  }
  getClientRects() {
    const g = geometry(this);
    const list = g ? [new DOMRect(g[0], g[1], g[2], g[3])] : [];
    const out = Object.create(DOMRectList.prototype);
    list.forEach((r, i) => { out[i] = r; });
    defineProperty(out, "length", { value: list.length });
    out.item = i => list[i] ?? null;
    out[Symbol.iterator] = () => list.values();
    return out;
  }
  get clientWidth() { const g = geometry(this); if (isRoot(this)) return G.innerWidth; return g ? g[4] : 0; }
  get clientHeight() { const g = geometry(this); if (isRoot(this)) return G.innerHeight; return g ? g[5] : 0; }
  get clientLeft() { const g = geometry(this); return g ? g[8] : 0; }
  get clientTop() { const g = geometry(this); return g ? g[9] : 0; }
  get scrollWidth() { if (isRoot(this)) return n.view()[4]; const g = geometry(this); return g ? Math.max(g[4], g[6]) : 0; }
  get scrollHeight() { if (isRoot(this)) return n.view()[5]; const g = geometry(this); return g ? Math.max(g[5], g[7]) : 0; }
  get scrollTop() { if (isRoot(this)) return G.scrollY; const s = n.scrollOf(handle(this)); return s ? s[1] : 0; }
  set scrollTop(v) { if (isRoot(this)) G.scrollTo(G.scrollX, v); else scrollElement(this, undefined, Number(v) || 0); }
  get scrollLeft() { if (isRoot(this)) return G.scrollX; const s = n.scrollOf(handle(this)); return s ? s[0] : 0; }
  set scrollLeft(v) { if (isRoot(this)) G.scrollTo(v, G.scrollY); else scrollElement(this, Number(v) || 0, undefined); }
  scroll(x, y) { this.scrollTo(x, y); }
  scrollTo(x, y) {
    if (isRoot(this)) return G.scrollTo(x, y);
    if (x && typeof x === "object") { y = x.top; x = x.left; }
    scrollElement(this, x === undefined ? undefined : Number(x) || 0, y === undefined ? undefined : Number(y) || 0);
  }
  scrollBy(x, y) {
    if (isRoot(this)) return G.scrollBy(x, y);
    if (x && typeof x === "object") { y = x.top; x = x.left; }
    const s = n.scrollOf(handle(this));
    if (s) scrollElement(this, s[0] + (Number(x) || 0), s[1] + (Number(y) || 0));
  }
  scrollIntoView(arg) {
    const options = arg && typeof arg === "object" ? arg : {};
    const block = arg === false ? "end" : options.block || "start", inline = options.inline || "nearest";
    // Boxes around that scroll bring it into their view first, then the page
    for (let p = this.parentElement; p && !isRoot(p); p = p.parentElement) {
      const s = n.scrollOf(handle(p)), g = geometry(this), q = geometry(p);
      if (!s || !g || !q || (!s[2] && !s[3])) continue;
      const top = q[1] + q[9], left = q[0] + q[8];
      scrollElement(p, s[0] + alignBy(inline, g[0] - left, g[0] + g[2] - left - q[4], g[2], q[4]),
        s[1] + alignBy(block, g[1] - top, g[1] + g[3] - top - q[5], g[3], q[5]));
    }
    const g = geometry(this);
    if (!g) return;
    const view = n.view();
    G.scrollTo(view[2], view[3] + alignBy(block, g[1], g[1] + g[3] - view[1], g[3], view[1]));
  }
  scrollIntoViewIfNeeded() { const g = geometry(this); if (g && (g[1] < 0 || g[1] + g[3] > n.view()[1])) this.scrollIntoView(); }
  setPointerCapture() { }
  releasePointerCapture() { }
  hasPointerCapture() { return false; }
  requestFullscreen() { return Promise.reject(domError("NotSupportedError", "Full screen is not supported")); }
  requestPointerLock() { return Promise.reject(domError("NotSupportedError", "Pointer lock is not supported")); }
  attachShadow(init) {
    const x = handle(this);
    const mode = init && typeof init === "object" ? str(init.mode) : "";
    if (mode !== "open" && mode !== "closed")
      throw new TypeError("Failed to execute 'attachShadow' on 'Element': The provided value is not a valid enum value of type ShadowRootMode.");
    if (!canHostShadow(x))
      throw domError("NotSupportedError", "Failed to execute 'attachShadow' on 'Element': This element does not support attachShadow");
    const existing = n.shadow(1, x);
    if (existing) {
      // A root the parser made from a template is given to the first script that asks
      const r = wrap(existing), er = extra(r);
      if (!er.claimed && !er.attached && r.mode === mode) {
        er.claimed = true;
        replaceAll(r, null);
        return r;
      }
      throw domError("NotSupportedError", "Failed to execute 'attachShadow' on 'Element': Shadow root cannot be created on a host which already hosts a shadow tree.");
    }
    const flags = (mode === "closed" ? SHADOW_CLOSED : 0) | (init.delegatesFocus ? SHADOW_DELEGATES : 0) |
      (init.clonable ? SHADOW_CLONABLE : 0) | (init.serializable ? SHADOW_SERIALIZABLE : 0) |
      (init.slotAssignment === "manual" ? SHADOW_MANUAL : 0);
    const rx = n.shadow(0, x, flags);
    if (!rx) throw domError("NotSupportedError", "The element cannot have a shadow root");
    shadowInfo.set(rx, [x, flags]);
    const root = wrap(rx);
    extra(root).attached = true;
    slotsChanged(x);
    return root;
  }
  get shadowRoot() {
    const r = n.shadow(1, handle(this));
    return r && !(rootInfo(r)[1] & SHADOW_CLOSED) ? wrap(r) : null;
  }
  get assignedSlot() { return assignedSlotOf(this); }
  setHTMLUnsafe(html) {
    const x = handle(this);
    const target = n.name(x) === "template" && isHTML(x) ? this.content : this;
    replaceAll(target, parsedInert(n.parse(x, nullableStr(html), true)));
  }
  getHTML(options) { return serializeHTML(this, false, options); }
  animate(keyframes, options) {
    const a = new Animation(new KeyframeEffect(this, keyframes, options), documentTimeline);
    if (options && typeof options === "object" && options.id !== undefined) a.id = str(options.id);
    a.play();
    return a;
  }
  getAnimations(options) { return animationsOf(this, !!(options && options.subtree)); }
  checkVisibility() { const g = geometry(this); return !!g && (g[2] > 0 || g[3] > 0); }
  computedStyleMap() { return new Map(); }
}
mixin(Element.prototype, parentNode);
mixin(Element.prototype, childNode);
defineProperty(ShadowRoot.prototype, "innerHTML", {
  get() { return n.html(handle(this), false); },
  set(html) { replaceAll(this, parsedInert(n.parse(0, nullableStr(html)))); }, configurable: true });

// How far to scroll so that a part from start to end (from the start and end of the view)
// shows as block or inline say
function alignBy(kind, start, end, size, room) {
  if (kind === "end") return end;
  if (kind === "center") return start + size / 2 - room / 2;
  if (kind === "nearest") return start < 0 ? start : end > 0 ? Math.min(end, start) : 0;
  return start;
}
// An element scrolls its content; the scroll event comes after the script
const scrolledElements = new Set();
function scrollElement(element, x, y) {
  const h = handle(element), before = n.scrollOf(h);
  const after = before && n.scrollOf(h, x, y);
  if (!after || (after[0] === before[0] && after[1] === before[1])) return;
  if (!scrolledElements.size)
    setTimeout(() => {
      const list = [...scrolledElements];
      scrolledElements.clear();
      for (const e of list) e.dispatchEvent(new Event("scroll"));
    }, 0);
  scrolledElements.add(element);
  ++observerScrolls;
}
function isRoot(element) {
  const x = handle(element);
  return x === n.first(documentHandle) || (n.name(x) === "body" && n.parent(x) === n.first(documentHandle));
}
function adjacent(element, where, node) {
  switch (where) {
    case "beforebegin": if (!element.parentNode) return null; insert(element.parentNode, node, element); break;
    case "afterbegin": insert(element, node, element.firstChild); break;
    case "beforeend": insert(element, node, null); break;
    case "afterend": if (!element.parentNode) return null; insert(element.parentNode, node, element.nextSibling); break;
    default: throw domError("SyntaxError", `'${where}' is not a valid position`);
  }
  return node;
}
const rawTextNames = new Set(["script", "style", "xmp", "iframe", "noembed", "noframes", "plaintext", "textarea", "title"]);

// Attributes with effects beyond the tree
function attributeChanged(element, name, value) {
  const x = handle(element);
  if (name === "slot" || (name === "name" && n.name(x) === "slot")) slotsChanged(x);
  if (name === "src" && n.name(x) === "script" && isHTML(x) && value !== null && connected(x))
    prepareScript(element);
  if ((name === "src" || name === "srcset") && n.name(x) === "img" && isHTML(x)) extra(element).failed = false;
  if (name === "src" && (n.name(x) === "video" || n.name(x) === "audio") && isHTML(x))
    mediaLoad(element);
  if (name === "loop" && n.name(x) === "video" && player(element).opened)
    n.video(x, VIDEO.LOOP, value !== null ? 1 : 0);
  if (name === "style") {
    const e = extras.get(element);
    if (e && e.style && !e.style.updating) e.style.parsed = null;
  }
}

/* Styles */

const cssNames = ("accent-color align-content align-items align-self all animation animation-delay " +
  "animation-direction animation-duration animation-fill-mode animation-iteration-count animation-name " +
  "animation-play-state animation-timing-function appearance aspect-ratio backdrop-filter " +
  "backface-visibility background background-attachment background-blend-mode background-clip " +
  "background-color background-image background-origin background-position background-position-x " +
  "background-position-y background-repeat background-size block-size border border-block " +
  "border-block-end border-block-start border-bottom border-bottom-color border-bottom-left-radius " +
  "border-bottom-right-radius border-bottom-style border-bottom-width border-collapse border-color " +
  "border-image border-inline border-inline-end border-inline-start border-left border-left-color " +
  "border-left-style border-left-width border-radius border-right border-right-color border-right-style " +
  "border-right-width border-spacing border-style border-top border-top-color border-top-left-radius " +
  "border-top-right-radius border-top-style border-top-width border-width bottom box-shadow box-sizing " +
  "break-after break-before break-inside caption-side caret-color clear clip clip-path color " +
  "column-count column-gap column-rule column-width columns contain content content-visibility " +
  "counter-increment counter-reset cursor direction display empty-cells fill filter flex flex-basis " +
  "flex-direction flex-flow flex-grow flex-shrink flex-wrap float font font-family font-feature-settings " +
  "font-kerning font-size font-stretch font-style font-variant font-weight gap grid grid-area " +
  "grid-auto-columns grid-auto-flow grid-auto-rows grid-column grid-column-end grid-column-gap " +
  "grid-column-start grid-gap grid-row grid-row-end grid-row-gap grid-row-start grid-template " +
  "grid-template-areas grid-template-columns grid-template-rows height hyphens image-rendering " +
  "inline-size inset isolation justify-content justify-items justify-self left letter-spacing " +
  "line-break line-height list-style list-style-image list-style-position list-style-type margin " +
  "margin-block margin-block-end margin-block-start margin-bottom margin-inline margin-inline-end " +
  "margin-inline-start margin-left margin-right margin-top mask mask-image max-block-size max-height " +
  "max-inline-size max-width min-block-size min-height min-inline-size min-width mix-blend-mode " +
  "object-fit object-position opacity order outline outline-color outline-offset outline-style " +
  "outline-width overflow overflow-anchor overflow-wrap overflow-x overflow-y overscroll-behavior " +
  "padding padding-block padding-bottom padding-inline padding-left padding-right padding-top " +
  "page-break-after page-break-before page-break-inside perspective perspective-origin place-content " +
  "place-items place-self pointer-events position quotes resize right rotate row-gap scale " +
  "scroll-behavior scroll-margin scroll-padding scroll-snap-align scroll-snap-type scrollbar-color " +
  "scrollbar-gutter scrollbar-width shape-outside stroke stroke-width tab-size table-layout text-align " +
  "text-align-last text-decoration text-decoration-color text-decoration-line text-decoration-style " +
  "text-decoration-thickness text-indent text-overflow text-rendering text-shadow text-transform " +
  "text-underline-offset text-wrap top touch-action transform transform-origin transform-style " +
  "transition transition-delay transition-duration transition-property transition-timing-function " +
  "translate unicode-bidi user-select vertical-align visibility white-space widows width will-change " +
  "word-break word-spacing word-wrap writing-mode z-index zoom").split(" ");
const camel = name => name.replace(/-([a-z])/g, (m, c) => c.toUpperCase());
const dashed = name => name.replace(/[A-Z]/g, c => "-" + c.toLowerCase());

// Splits declarations at semicolons outside strings and brackets
function parseDeclarations(text) {
  const out = [];
  let depth = 0, quote = "", start = 0;
  const take = end => {
    const part = text.slice(start, end), colon = part.indexOf(":");
    if (colon > 0) {
      let name = part.slice(0, colon).trim();
      let value = part.slice(colon + 1).trim();
      let important = "";
      const m = /!\s*important\s*$/i.exec(value);
      if (m) { important = "important"; value = value.slice(0, m.index).trim(); }
      if (!name.startsWith("--")) name = name.toLowerCase();
      if (name && value !== "") {
        const i = out.findIndex(d => d.name === name);
        if (i >= 0) out.splice(i, 1);
        out.push({ name, value, important });
      }
    }
    start = end + 1;
  };
  for (let i = 0; i < text.length; ++i) {
    const c = text[i];
    if (quote) { if (c === "\\") ++i; else if (c === quote) quote = ""; }
    else if (c === "\"" || c === "'") quote = c;
    else if (c === "(") ++depth;
    else if (c === ")") depth = Math.max(0, depth - 1);
    else if (c === ";" && !depth) take(i);
  }
  take(text.length);
  return out;
}

const styleState = new WeakMap();
function declarationsOf(self) {
    const s = styleState.get(self);
    if (s.computed) return [];
    if (s.rule) return s.rule.decls;
    if (!s.parsed) s.parsed = parseDeclarations(s.element.getAttribute("style") || "");
    return s.parsed;
  }
function storeDeclarations(self, list) {
    const s = styleState.get(self);
    if (s.rule) { s.rule.decls = list; ruleChanged(s.rule); return; }
    s.parsed = list;
    s.updating = true;
    try { s.element.setAttribute("style", list.map(d => `${d.name}: ${d.value}${d.important ? " !important" : ""};`).join(" ")); }
    finally { s.updating = false; }
  }
class CSSStyleDeclaration {
  constructor() { illegal(); }
  get cssText() {
    if (styleState.get(this).computed) return "";
    return declarationsOf(this).map(d => `${d.name}: ${d.value}${d.important ? " !important" : ""};`).join(" ");
  }
  set cssText(text) { if (!styleState.get(this).computed) storeDeclarations(this, parseDeclarations(str(text))); }
  get length() { const s = styleState.get(this); return s.computed ? cssNames.length : declarationsOf(this).length; }
  item(i) { const s = styleState.get(this); return (s.computed ? cssNames[i >>> 0] : (declarationsOf(this)[i >>> 0] || {}).name) ?? ""; }
  getPropertyValue(name) {
    name = str(name);
    if (!name.startsWith("--")) name = name.toLowerCase();
    const s = styleState.get(this);
    if (s.computed) {
      const value = n.computed(handle(s.element), name);
      if (value) return value;
      const inline = s.element.style ? s.element.style.getPropertyValue(name) : "";
      return inline || computedFallback[name] || "";
    }
    const d = declarationsOf(this).find(d => d.name === name);
    if (d) return d.value;
    const parts = shorthandParts[name];
    if (parts) {
      const values = parts.map(p => this.getPropertyValue(p));
      if (values.every(v => v)) return values.every(v => v === values[0]) ? values[0] : values.join(" ");
    }
    return "";
  }
  getPropertyPriority(name) { const d = declarationsOf(this).find(d => d.name === str(name).toLowerCase()); return d ? d.important : ""; }
  setProperty(name, value, priority = "") {
    if (styleState.get(this).computed) throw domError("NoModificationAllowedError", "Computed styles are read only");
    name = str(name);
    if (!name.startsWith("--")) name = name.toLowerCase();
    value = value === null || value === undefined ? "" : str(value).trim();
    const list = declarationsOf(this).filter(d => d.name !== name);
    if (value !== "") {
      if (shorthandParts[name]) for (const p of shorthandParts[name]) {
        const i = list.findIndex(d => d.name === p);
        if (i >= 0) list.splice(i, 1);
      }
      list.push({ name, value, important: /^important$/i.test(priority) ? "important" : "" });
    }
    storeDeclarations(this, list);
  }
  removeProperty(name) {
    const old = this.getPropertyValue(name);
    name = str(name).toLowerCase();
    const drop = [name, ...(shorthandParts[name] || [])];
    storeDeclarations(this, declarationsOf(this).filter(d => !drop.includes(d.name)));
    return old;
  }
  get parentRule() { const s = styleState.get(this); return s.rule ? s.rule.object : null; }
  get cssFloat() { return this.getPropertyValue("float"); }
  set cssFloat(v) { this.setProperty("float", v); }
  [Symbol.iterator]() { const out = []; for (let i = 0; i < this.length; ++i) out.push(this.item(i)); return out.values(); }
}
const shorthandParts = {};
for (const box of ["margin", "padding", "inset"]) shorthandParts[box] = ["top", "right", "bottom", "left"].map(s => box === "inset" ? s : `${box}-${s}`);
shorthandParts["border-width"] = ["top", "right", "bottom", "left"].map(s => `border-${s}-width`);
shorthandParts["border-color"] = ["top", "right", "bottom", "left"].map(s => `border-${s}-color`);
shorthandParts["border-style"] = ["top", "right", "bottom", "left"].map(s => `border-${s}-style`);
const computedFallback = { "transition-duration": "0s", "animation-duration": "0s", "transition-delay": "0s",
  "animation-delay": "0s", "content": "normal", "cursor": "auto", "direction": "ltr", "white-space": "normal",
  "text-transform": "none", "text-decoration": "none", "box-shadow": "none", "filter": "none",
  "background-image": "none", "font-family": "sans-serif", "line-height": "normal", "flex-direction": "row",
  "max-width": "none", "max-height": "none", "min-width": "auto", "min-height": "auto", "transform": "none",
  "opacity": "1", "visibility": "visible", "position": "static", "float": "none", "z-index": "auto",
  "overflow": "visible", "overflow-x": "visible", "overflow-y": "visible", "box-sizing": "content-box" };
for (const name of cssNames) {
  const desc = { get() { return this.getPropertyValue(name); }, set(v) { this.setProperty(name, v); }, configurable: true, enumerable: true };
  defineProperty(CSSStyleDeclaration.prototype, camel(name), desc);
  if (name.includes("-")) defineProperty(CSSStyleDeclaration.prototype, name, desc);
  if (/^(transform|transition|animation|user-select|appearance|mask|backface-visibility)/.test(name)) {
    defineProperty(CSSStyleDeclaration.prototype, "webkit" + camel("-" + name), desc);
    defineProperty(CSSStyleDeclaration.prototype, "Webkit" + camel("-" + name), desc);
  }
}
function styleOf(element) {
  const e = extra(element);
  if (!e.style) {
    const style = Object.create(CSSStyleDeclaration.prototype);
    e.style = { element, parsed: null, updating: false };
    styleState.set(style, e.style);
    e.styleObject = style;
  }
  return e.styleObject;
}
function computedStyle(element) {
  const style = Object.create(CSSStyleDeclaration.prototype);
  styleState.set(style, { element, computed: true });
  return style;
}

/* HTML elements */

class HTMLElement extends Element {
  // new of a custom element class makes an element of its name; while an element is
  // upgraded, its constructor gets that element instead
  constructor() {
    const definition = customByClass.get(new.target);
    if (!definition) illegal();
    const stack = definition.stack;
    if (stack.length) {
      const e = stack[stack.length - 1];
      if (e === constructedMark) throw domError("InvalidStateError", "The element was already constructed");
      stack[stack.length - 1] = constructedMark;
      return e;
    }
    const w = wrap(n.create(T_ELEMENT, definition.name, false));
    Object.setPrototypeOf(w, new.target.prototype);
    customState.set(w, "custom");
    n.shadow(6, handle(w));
    return w;
  }
  get style() { return styleOf(this); }
  set style(v) { this.setAttribute("style", v); }
  get dataset() {
    const e = extra(this);
    if (!e.dataset) {
      const element = this;
      const toAttribute = key => "data-" + key.replace(/[A-Z]/g, c => "-" + c.toLowerCase());
      e.dataset = new Proxy(Object.create(DOMStringMap.prototype), {
        get(t, key) { if (typeof key !== "string") return t[key]; const v = element.getAttribute(toAttribute(key)); return v === null ? undefined : v; },
        set(t, key, v) { if (typeof key === "string") element.setAttribute(toAttribute(key), v); return true; },
        has(t, key) { return typeof key === "string" && element.hasAttribute(toAttribute(key)); },
        deleteProperty(t, key) { if (typeof key === "string") element.removeAttribute(toAttribute(key)); return true; },
        ownKeys() { return element.getAttributeNames().filter(a => a.startsWith("data-")).map(a => camel(a.slice(5))); },
        getOwnPropertyDescriptor(t, key) { const v = element.getAttribute(toAttribute(key)); return v === null ? undefined : { value: v, writable: true, enumerable: true, configurable: true }; },
      });
    }
    return e.dataset;
  }
  get innerText() { return this.textContent; }
  set innerText(v) {
    const text = str(v), lines = text.split("\n");
    const fragment = document.createDocumentFragment();
    lines.forEach((line, i) => { if (i) fragment.appendChild(document.createElement("br")); if (line) fragment.appendChild(document.createTextNode(line)); });
    replaceAll(this, fragment);
  }
  get outerText() { return this.textContent; }
  set outerText(v) { this.replaceWith(document.createTextNode(str(v))); }
  get offsetParent() {
    for (let p = this.parentElement; p; p = p.parentElement) {
      if (p.localName === "body") return p;
      const position = n.computed(handle(p), "position");
      if (position && position !== "static") return p;
    }
    return null;
  }
  get offsetWidth() { const g = geometry(this); return g ? Math.round(g[2]) : 0; }
  get offsetHeight() { const g = geometry(this); return g ? Math.round(g[3]) : 0; }
  get offsetLeft() {
    const g = geometry(this); if (!g) return 0;
    const p = this.offsetParent, pg = p && p.localName !== "body" ? geometry(p) : null;
    return Math.round(g[0] - (pg ? pg[0] + pg[8] : -G.scrollX));
  }
  get offsetTop() {
    const g = geometry(this); if (!g) return 0;
    const p = this.offsetParent, pg = p && p.localName !== "body" ? geometry(p) : null;
    return Math.round(g[1] - (pg ? pg[1] + pg[9] : -G.scrollY));
  }
  click() {
    const e = extra(this);
    if (e.clicking || this.disabled) return;
    e.clicking = true;
    try { activate(this, fire(this, "click", { bubbles: true, cancelable: true, composed: true, view: G, detail: 1 }, PointerEvent)); }
    finally { e.clicking = false; }
  }
  focus() {
    if (!connected(handle(this))) return;
    // A host whose shadow root delegates the focus gives it to the first element inside
    let target = this;
    if (!focusable(this)) {
      target = delegatedFocus(handle(this), 0);
      if (!target) return;
    }
    const f = n.focused(), old = f && connected(f) ? wrap(f) : null;
    if (old === target) return;
    n.focus(handle(target));
    focusEvents(old, target);
  }
  blur() {
    const f = n.focused();
    if (!f || (f !== handle(this) && retarget(wrap(f), document) !== this)) return;
    n.focus(0);
    focusEvents(wrap(f), null);
  }
  attachInternals() { return { setFormValue() { }, setValidity() { }, checkValidity: () => true, reportValidity: () => true, states: new Set(), form: null, labels: [] }; }
  showPopover() { this.setAttribute("data-popover-open", ""); }
  hidePopover() { this.removeAttribute("data-popover-open"); }
  togglePopover() { this.toggleAttribute("data-popover-open"); }
}
class DOMStringMap { constructor() { illegal(); } }
defineHandlers(HTMLElement.prototype, commonEvents);

function focusable(element) {
  const x = handle(element), name = n.name(x);
  if (element.disabled) return false;
  return ["input", "select", "textarea", "button", "iframe"].includes(name) ||
    (name === "a" && element.hasAttribute("href")) || element.hasAttribute("tabindex") ||
    element.hasAttribute("contenteditable") || name === "summary";
}
// The first focusable element of the shadow tree of a host that delegates the focus
function delegatedFocus(x, depth) {
  const r = n.shadow(1, x);
  if (!r || depth > 32 || !(rootInfo(r)[1] & SHADOW_DELEGATES)) return null;
  for (const c of descendants(r, () => true)) {
    if (!isElement(handle(c))) continue;
    if (focusable(c)) return c;
    const inner = delegatedFocus(handle(c), depth + 1);
    if (inner) return inner;
  }
  return null;
}
function focusEvents(from, to) {
  if (from && connected(handle(from))) {
    fire(from, "blur", { relatedTarget: to, view: G, composed: true }, FocusEvent);
    fire(from, "focusout", { bubbles: true, relatedTarget: to, view: G, composed: true }, FocusEvent);
  }
  if (to) {
    fire(to, "focus", { relatedTarget: from, view: G, composed: true }, FocusEvent);
    fire(to, "focusin", { bubbles: true, relatedTarget: from, view: G, composed: true }, FocusEvent);
  }
}

// The default actions of clicks that scripts make; clicks of the user get them from the browser
function activate(element, notCanceled) {
  if (!notCanceled) return;
  const x = handle(element), name = n.name(x);
  if (name === "input") {
    const type = element.type;
    if (type === "checkbox") { element.checked = !element.checked; fireChange(element); return; }
    if (type === "radio") { if (!element.checked) { element.checked = true; fireChange(element); } return; }
  }
  for (let e = element; e; e = e.parentElement) {
    const ex = handle(e), en = n.name(ex);
    if ((en === "a" || en === "area") && e.hasAttribute("href")) {
      const href = e.getAttribute("href").trim();
      if (/^javascript:/i.test(href)) {
        let code = href.slice(11);
        try { code = decodeURIComponent(code); } catch (error) { }
        setTimeout(() => runAddress(code), 0);
      } else n.activate(ex);
      return;
    }
    if ((en === "button" || (en === "input" && ["submit", "image", "reset"].includes(e.type))) && !e.disabled) {
      const form = e.form;
      if (!form) return;
      if (e.type === "reset") { form.reset(); return; }
      if (e.type === "submit" || e.type === "image") form.requestSubmit(e);
      return;
    }
    if (en === "label") { const c = e.control; if (c && c !== element) c.click(); return; }
    if (en === "summary") { const d = e.parentElement; if (d && d.localName === "details") d.open = !d.open; return; }
  }
}
function fireChange(element) {
  fire(element, "input", { bubbles: true, composed: true }, InputEvent);
  fire(element, "change", { bubbles: true });
}

// Reflected attributes: kind "s" string, "b" boolean, "i" integer, "u" URL, "e" enumerated
function reflect(C, list) {
  for (const spec of list) {
    const [prop, attribute = prop.toLowerCase(), kind = "s", fallback] = spec;
    let desc;
    if (kind === "b") desc = { get() { return this.hasAttribute(attribute); }, set(v) { this.toggleAttribute(attribute, !!v); } };
    else if (kind === "i") desc = {
      get() { const v = parseInt(this.getAttribute(attribute), 10); return isNaN(v) ? (fallback ?? 0) : v; },
      set(v) { this.setAttribute(attribute, String(v | 0)); } };
    else if (kind === "u") desc = {
      get() { const v = this.getAttribute(attribute); if (v === null) return ""; try { return new URL(v, documentBase()).href; } catch (e) { return v; } },
      set(v) { this.setAttribute(attribute, v); } };
    else if (kind === "e") desc = {
      get() { const v = (this.getAttribute(attribute) || "").toLowerCase(); return fallback.includes(v) ? v : fallback[0]; },
      set(v) { this.setAttribute(attribute, v); } };
    else desc = { get() { return this.getAttribute(attribute) ?? (fallback ?? ""); }, set(v) { this.setAttribute(attribute, v); } };
    defineProperty(C.prototype, prop, Object.assign(desc, { configurable: true, enumerable: true }));
  }
}
reflect(HTMLElement, [["title"], ["lang"], ["dir"], ["accessKey", "accesskey"], ["hidden", "hidden", "b"],
  ["inert", "inert", "b"], ["autofocus", "autofocus", "b"], ["nonce"], ["translate", "translate", "s", ""],
  ["contentEditable", "contenteditable", "s", "inherit"], ["enterKeyHint", "enterkeyhint"],
  ["inputMode", "inputmode"], ["popover"], ["autocapitalize"]]);
defineProperty(HTMLElement.prototype, "tabIndex", {
  get() { const v = parseInt(this.getAttribute("tabindex"), 10); return isNaN(v) ? (focusable(this) ? 0 : -1) : v; },
  set(v) { this.setAttribute("tabindex", String(v | 0)); }, configurable: true, enumerable: true });
defineProperty(HTMLElement.prototype, "draggable", {
  get() { const v = this.getAttribute("draggable"); return v === "true" || (v === null && (this.localName === "img" || (this.localName === "a" && this.hasAttribute("href")))); },
  set(v) { this.setAttribute("draggable", v ? "true" : "false"); }, configurable: true });
defineProperty(HTMLElement.prototype, "isContentEditable", { get() { return this.hasAttribute("contenteditable") && this.getAttribute("contenteditable") !== "false"; }, configurable: true });
defineProperty(HTMLElement.prototype, "spellcheck", { get() { return this.getAttribute("spellcheck") !== "false"; }, set(v) { this.setAttribute("spellcheck", v ? "true" : "false"); }, configurable: true });

// URL parts of a and area
const hyperlink = {};
for (const part of ["protocol", "username", "password", "host", "hostname", "port", "pathname", "search", "hash"]) {
  defineProperty(hyperlink, part, {
    get() { try { return new URL(this.getAttribute("href") ?? "", documentBase())[part]; } catch (e) { return ""; } },
    set(v) { try { const u = new URL(this.getAttribute("href") ?? "", documentBase()); u[part] = v; this.setAttribute("href", u.href); } catch (e) { } },
    configurable: true, enumerable: true });
}
defineProperty(hyperlink, "origin", { get() { try { return new URL(this.getAttribute("href") ?? "", documentBase()).origin; } catch (e) { return ""; } }, configurable: true });
defineProperty(hyperlink, "toString", { value() { return this.href; }, configurable: true, writable: true });

const htmlClasses = {};
function htmlClass(name, tags, parent = HTMLElement, body) {
  const C = body ? body(parent) : class extends parent { };
  defineProperty(C, "name", { value: name });
  defineProperty(C.prototype, Symbol.toStringTag, { value: name, configurable: true });
  htmlClasses[name] = C;
  for (const tag of tags) protoByName.set(tag, C.prototype);
  return C;
}

const HTMLUnknownElement = htmlClass("HTMLUnknownElement", []);
htmlClass("HTMLDivElement", ["div"]); reflect(htmlClasses.HTMLDivElement, [["align"]]);
htmlClass("HTMLSpanElement", ["span"]);
htmlClass("HTMLParagraphElement", ["p"]);
htmlClass("HTMLHeadingElement", ["h1", "h2", "h3", "h4", "h5", "h6"]);
htmlClass("HTMLHtmlElement", ["html"]); reflect(htmlClasses.HTMLHtmlElement, [["version"]]);
htmlClass("HTMLHeadElement", ["head"]);
htmlClass("HTMLBodyElement", ["body"]); reflect(htmlClasses.HTMLBodyElement, [["bgColor", "bgcolor"], ["background"], ["text"], ["link"], ["vLink", "vlink"], ["aLink", "alink"]]);
htmlClass("HTMLBRElement", ["br"]); htmlClass("HTMLHRElement", ["hr"]);
htmlClass("HTMLPreElement", ["pre", "listing", "xmp"]);
htmlClass("HTMLQuoteElement", ["blockquote", "q"]); reflect(htmlClasses.HTMLQuoteElement, [["cite", "cite", "u"]]);
htmlClass("HTMLUListElement", ["ul"]); htmlClass("HTMLOListElement", ["ol"]);
reflect(htmlClasses.HTMLOListElement, [["start", "start", "i", 1], ["reversed", "reversed", "b"], ["type"]]);
htmlClass("HTMLLIElement", ["li"]); reflect(htmlClasses.HTMLLIElement, [["value", "value", "i"]]);
htmlClass("HTMLDListElement", ["dl"]); htmlClass("HTMLMenuElement", ["menu"]);
htmlClass("HTMLDirectoryElement", ["dir"]);
for (const tag of ["article", "section", "nav", "aside", "header", "footer", "main", "address", "figure",
  "figcaption", "hgroup", "search", "b", "i", "u", "s", "em", "strong", "small", "mark", "abbr", "cite", "code",
  "kbd", "samp", "var", "sub", "sup", "dfn", "bdi", "bdo", "ruby", "rt", "rp", "wbr", "dd", "dt", "center",
  "noscript", "summary", "acronym", "big", "tt", "strike", "nobr", "noembed", "noframes", "plaintext"])
  protoByName.set(tag, HTMLElement.prototype);
htmlClass("HTMLAnchorElement", ["a"]);
mixin(htmlClasses.HTMLAnchorElement.prototype, hyperlink);
reflect(htmlClasses.HTMLAnchorElement, [["href", "href", "u"], ["target"], ["download"], ["rel"], ["hreflang"],
  ["type"], ["ping"], ["referrerPolicy", "referrerpolicy"], ["name"], ["charset"], ["coords"], ["shape"], ["rev"]]);
defineProperty(htmlClasses.HTMLAnchorElement.prototype, "text", { get() { return this.textContent; }, set(v) { this.textContent = v; }, configurable: true });
defineProperty(htmlClasses.HTMLAnchorElement.prototype, "relList", { get() { return tokenList(this, "rel"); }, configurable: true });
htmlClass("HTMLAreaElement", ["area"]);
mixin(htmlClasses.HTMLAreaElement.prototype, hyperlink);
reflect(htmlClasses.HTMLAreaElement, [["href", "href", "u"], ["target"], ["download"], ["rel"], ["alt"], ["coords"], ["shape"]]);
htmlClass("HTMLMapElement", ["map"]); reflect(htmlClasses.HTMLMapElement, [["name"]]);

htmlClass("HTMLImageElement", ["img"], HTMLElement, P => class extends P {
  get naturalWidth() { const p = n.picture(handle(this)); return p ? p[0] : 0; }
  get naturalHeight() { const p = n.picture(handle(this)); return p ? p[1] : 0; }
  get complete() { return !this.getAttribute("src") || !!n.picture(handle(this)) || !!extra(this).failed; }
  get currentSrc() { return this.src; }
  get width() { const g = geometry(this); if (g && g[2]) return Math.round(g[2]); const v = parseInt(this.getAttribute("width"), 10); return isNaN(v) ? this.naturalWidth : v; }
  set width(v) { this.setAttribute("width", String(v | 0)); }
  get height() { const g = geometry(this); if (g && g[3]) return Math.round(g[3]); const v = parseInt(this.getAttribute("height"), 10); return isNaN(v) ? this.naturalHeight : v; }
  set height(v) { this.setAttribute("height", String(v | 0)); }
  get x() { const g = geometry(this); return g ? g[0] + G.scrollX : 0; }
  get y() { const g = geometry(this); return g ? g[1] + G.scrollY : 0; }
  decode() { return Promise.resolve(); }
});
reflect(htmlClasses.HTMLImageElement, [["src", "src", "u"], ["alt"], ["srcset"], ["sizes"], ["useMap", "usemap"],
  ["isMap", "ismap", "b"], ["crossOrigin", "crossorigin"], ["referrerPolicy", "referrerpolicy"],
  ["decoding", "decoding", "e", ["auto", "sync", "async"]], ["loading", "loading", "e", ["eager", "lazy"]],
  ["fetchPriority", "fetchpriority", "e", ["auto", "high", "low"]], ["name"], ["align"], ["border"], ["longDesc", "longdesc", "u"]]);
htmlClass("HTMLPictureElement", ["picture"]);
htmlClass("HTMLSourceElement", ["source"]); reflect(htmlClasses.HTMLSourceElement, [["src", "src", "u"], ["srcset"], ["sizes"], ["media"], ["type"]]);

// Form controls
function formOf(element) {
  const id = element.getAttribute("form");
  if (id !== null) { const f = document.getElementById(id); return f && f.localName === "form" ? f : null; }
  return element.closest("form");
}
const controlNames = ["button", "fieldset", "input", "object", "output", "select", "textarea"];
const controlBase = P => class extends P {
  get form() { return formOf(this); }
  get labels() { const id = this.id; return makeList(NodeList.prototype, () => [...document.querySelectorAll("label")].filter(l => l.control === this), false); }
  get validity() { return { valid: true, valueMissing: false, typeMismatch: false, patternMismatch: false, tooLong: false, tooShort: false, rangeUnderflow: false, rangeOverflow: false, stepMismatch: false, badInput: false, customError: !!extra(this).customError }; }
  get validationMessage() { return extra(this).customError || ""; }
  get willValidate() { return true; }
  checkValidity() { return !extra(this).customError; }
  reportValidity() { return this.checkValidity(); }
  setCustomValidity(message) { extra(this).customError = str(message); }
};

function defaultValue(element) {
  const x = handle(element);
  if (n.name(x) === "textarea") return n.text(x).replace(/^\n/, "");
  return element.getAttribute("value") ?? "";
}

htmlClass("HTMLInputElement", ["input"], HTMLElement, P => class extends controlBase(P) {
  get type() {
    const t = (this.getAttribute("type") || "").toLowerCase();
    return ["hidden", "text", "search", "tel", "url", "email", "password", "date", "month", "week", "time",
      "datetime-local", "number", "range", "color", "checkbox", "radio", "file", "submit", "image", "reset", "button"].includes(t) ? t : "text";
  }
  set type(v) { this.setAttribute("type", v); }
  get value() {
    const t = this.type;
    if (t === "checkbox" || t === "radio") return this.getAttribute("value") ?? "on";
    if (t === "file") return "";
    const v = n.value(handle(this));
    return v !== null ? v : this.getAttribute("value") ?? "";
  }
  set value(v) {
    const t = this.type;
    if (t === "checkbox" || t === "radio" || t === "hidden" || t === "submit" || t === "button" || t === "reset" || t === "image") this.setAttribute("value", v);
    else n.setValue(handle(this), nullableStr(v).replace(/[\r\n]/g, ""));
  }
  get defaultValue() { return this.getAttribute("value") ?? ""; }
  set defaultValue(v) { this.setAttribute("value", v); }
  get checked() { return n.checked(handle(this)); }
  set checked(v) {
    const x = handle(this);
    n.setChecked(x, !!v);
    if (v && this.type === "radio" && this.name) {
      const form = this.form;
      for (const other of (form || document).querySelectorAll("input[type=radio]"))
        if (other !== this && other.name === this.name && other.form === form) n.setChecked(handle(other), false);
    }
  }
  get defaultChecked() { return this.hasAttribute("checked"); }
  set defaultChecked(v) { this.toggleAttribute("checked", !!v); }
  get indeterminate() { return !!extra(this).indeterminate; }
  set indeterminate(v) { extra(this).indeterminate = !!v; }
  get valueAsNumber() { const v = parseFloat(this.value); return isNaN(v) ? NaN : v; }
  set valueAsNumber(v) { this.value = String(v); }
  get valueAsDate() { const d = new Date(this.value); return isNaN(d) ? null : d; }
  set valueAsDate(d) { this.value = d ? d.toISOString().slice(0, 10) : ""; }
  get files() { return this.type === "file" ? Object.assign([], { item: () => null }) : null; }
  get list() { const id = this.getAttribute("list"); return id ? document.getElementById(id) : null; }
  get selectionStart() { return this.value.length; }
  set selectionStart(v) { }
  get selectionEnd() { return this.value.length; }
  set selectionEnd(v) { }
  get selectionDirection() { return "none"; }
  select() { this.focus(); fire(this, "select", { bubbles: true }); }
  setSelectionRange() { }
  setRangeText(text) { this.value = str(text); }
  stepUp(k = 1) { this.valueAsNumber = (this.valueAsNumber || 0) + k * (parseFloat(this.step) || 1); }
  stepDown(k = 1) { this.stepUp(-k); }
  showPicker() { }
});
reflect(htmlClasses.HTMLInputElement, [["name"], ["disabled", "disabled", "b"], ["readOnly", "readonly", "b"],
  ["required", "required", "b"], ["placeholder"], ["maxLength", "maxlength", "i", -1], ["minLength", "minlength", "i", -1],
  ["min"], ["max"], ["step"], ["pattern"], ["autocomplete"], ["size", "size", "i", 20], ["multiple", "multiple", "b"],
  ["accept"], ["alt"], ["src", "src", "u"], ["formAction", "formaction", "u"], ["formMethod", "formmethod"],
  ["formNoValidate", "formnovalidate", "b"], ["formTarget", "formtarget"], ["dirName", "dirname"],
  ["width", "width", "i"], ["height", "height", "i"], ["capture"]]);
htmlClass("HTMLTextAreaElement", ["textarea"], HTMLElement, P => class extends controlBase(P) {
  get type() { return "textarea"; }
  get value() { const v = n.value(handle(this)); return v !== null ? v : defaultValue(this); }
  set value(v) { n.setValue(handle(this), nullableStr(v)); }
  get defaultValue() { return defaultValue(this); }
  set defaultValue(v) { this.textContent = v; }
  get textLength() { return this.value.length; }
  get selectionStart() { return this.value.length; }
  set selectionStart(v) { }
  get selectionEnd() { return this.value.length; }
  set selectionEnd(v) { }
  select() { this.focus(); }
  setSelectionRange() { }
  setRangeText(text) { this.value = str(text); }
});
reflect(htmlClasses.HTMLTextAreaElement, [["name"], ["disabled", "disabled", "b"], ["readOnly", "readonly", "b"],
  ["required", "required", "b"], ["placeholder"], ["rows", "rows", "i", 2], ["cols", "cols", "i", 20],
  ["maxLength", "maxlength", "i", -1], ["minLength", "minlength", "i", -1], ["wrap"], ["autocomplete"], ["dirName", "dirname"]]);
htmlClass("HTMLButtonElement", ["button"], HTMLElement, P => class extends controlBase(P) {
  get type() { const t = (this.getAttribute("type") || "").toLowerCase(); return t === "button" || t === "reset" ? t : "submit"; }
  set type(v) { this.setAttribute("type", v); }
});
reflect(htmlClasses.HTMLButtonElement, [["name"], ["value"], ["disabled", "disabled", "b"], ["formAction", "formaction", "u"],
  ["formMethod", "formmethod"], ["formNoValidate", "formnovalidate", "b"], ["formTarget", "formtarget"],
  ["popoverTargetAction", "popovertargetaction"]]);

function optionsOf(select) { return descendants(handle(select), x => n.name(x) === "option" && isHTML(x)); }
htmlClass("HTMLSelectElement", ["select"], HTMLElement, P => class extends controlBase(P) {
  get type() { return this.multiple ? "select-multiple" : "select-one"; }
  get options() {
    const e = extra(this);
    if (!e.options) { e.options = makeList(HTMLOptionsCollection.prototype, () => optionsOf(this)); extra(proxyTargets.get(e.options)).select = this; extra(e.options).select = this; }
    return e.options;
  }
  get length() { return optionsOf(this).length; }
  set length(v) { const list = optionsOf(this); while (list.length > v) remove(list.pop()); while (list.length < v) { const o = document.createElement("option"); this.appendChild(o); list.push(o); } }
  item(i) { return optionsOf(this)[i] ?? null; }
  namedItem(name) { return optionsOf(this).find(o => o.id === name || o.getAttribute("name") === name) ?? null; }
  get selectedIndex() {
    const list = optionsOf(this);
    const i = list.findIndex(o => n.checked(handle(o)));
    return i >= 0 ? i : !this.multiple && list.length ? 0 : -1;
  }
  set selectedIndex(v) { optionsOf(this).forEach((o, i) => n.setChecked(handle(o), i === v)); }
  get selectedOptions() { return makeList(HTMLCollection.prototype, () => optionsOf(this).filter((o, i) => o.selected)); }
  get value() { const o = optionsOf(this)[this.selectedIndex]; return o ? o.value : ""; }
  set value(v) { v = str(v); let found = false; for (const o of optionsOf(this)) { const on = !found && o.value === v; found = found || on; n.setChecked(handle(o), on); } }
  add(option, before) { insert(this, option, typeof before === "number" ? this.item(before) : before ?? null); }
  remove(i) { if (arguments.length === 0) { remove(this); return; } const o = this.item(i); if (o) remove(o); }
  [Symbol.iterator]() { return optionsOf(this).values(); }
});
reflect(htmlClasses.HTMLSelectElement, [["name"], ["disabled", "disabled", "b"], ["required", "required", "b"],
  ["multiple", "multiple", "b"], ["size", "size", "i"], ["autocomplete"]]);
htmlClass("HTMLOptionElement", ["option"], HTMLElement, P => class extends P {
  get value() { return this.getAttribute("value") ?? this.text; }
  set value(v) { this.setAttribute("value", v); }
  get text() { return this.textContent.replace(/[ \t\n\f\r]+/g, " ").trim(); }
  set text(v) { this.textContent = v; }
  get label() { return this.getAttribute("label") ?? this.text; }
  set label(v) { this.setAttribute("label", v); }
  get selected() {
    if (n.checked(handle(this))) return true;
    const select = this.closest("select");
    return !!select && !select.multiple && select.selectedIndex === this.index;
  }
  set selected(v) {
    const select = this.closest("select");
    if (v && select && !select.multiple) for (const o of optionsOf(select)) n.setChecked(handle(o), false);
    n.setChecked(handle(this), !!v);
  }
  get defaultSelected() { return this.hasAttribute("selected"); }
  set defaultSelected(v) { this.toggleAttribute("selected", !!v); }
  get index() { const select = this.closest("select"); return select ? optionsOf(select).indexOf(this) : 0; }
  get form() { const select = this.closest("select"); return select ? select.form : null; }
});
reflect(htmlClasses.HTMLOptionElement, [["disabled", "disabled", "b"]]);
htmlClass("HTMLOptGroupElement", ["optgroup"]); reflect(htmlClasses.HTMLOptGroupElement, [["disabled", "disabled", "b"], ["label"]]);
htmlClass("HTMLDataListElement", ["datalist"], HTMLElement, P => class extends P {
  get options() { return makeList(HTMLCollection.prototype, () => optionsOf(this)); }
});
htmlClass("HTMLLabelElement", ["label"], HTMLElement, P => class extends P {
  get control() {
    const id = this.getAttribute("for");
    if (id !== null) { const e = document.getElementById(id); return e && ["input", "select", "textarea", "button"].includes(e.localName) ? e : null; }
    return this.querySelector("input, select, textarea, button");
  }
  get form() { const c = this.control; return c ? c.form : null; }
});
reflect(htmlClasses.HTMLLabelElement, [["htmlFor", "for"]]);
htmlClass("HTMLFieldSetElement", ["fieldset"], HTMLElement, P => class extends controlBase(P) {
  get type() { return "fieldset"; }
  get elements() { return makeList(HTMLCollection.prototype, () => descendants(handle(this), x => controlNames.includes(n.name(x)))); }
});
reflect(htmlClasses.HTMLFieldSetElement, [["disabled", "disabled", "b"], ["name"]]);
htmlClass("HTMLLegendElement", ["legend"]);
htmlClass("HTMLOutputElement", ["output"], HTMLElement, P => class extends controlBase(P) {
  get value() { return this.textContent; }
  set value(v) { this.textContent = v; }
  get type() { return "output"; }
});
htmlClass("HTMLProgressElement", ["progress"]); reflect(htmlClasses.HTMLProgressElement, [["value", "value", "i"], ["max", "max", "i", 1]]);
htmlClass("HTMLMeterElement", ["meter"]);

function formControls(form) {
  const all = descendants(handle(document), x => controlNames.includes(n.name(x)) && isHTML(x) &&
    !(n.name(x) === "input" && (n.attr(x, "type") || "").toLowerCase() === "image"));
  return all.filter(e => e.form === form);
}
htmlClass("HTMLFormElement", ["form"], HTMLElement, P => class extends P {
  get elements() {
    const e = extra(this);
    if (!e.elements) e.elements = makeList(HTMLFormControlsCollection.prototype, () => formControls(this));
    return e.elements;
  }
  get length() { return formControls(this).length; }
  get action() { const v = this.getAttribute("action"); if (!v) return location.href; try { return new URL(v, documentBase()).href; } catch (e) { return v; } }
  set action(v) { this.setAttribute("action", v); }
  get method() { return (this.getAttribute("method") || "").toLowerCase() === "post" ? "post" : (this.getAttribute("method") || "").toLowerCase() === "dialog" ? "dialog" : "get"; }
  set method(v) { this.setAttribute("method", v); }
  get enctype() { const v = (this.getAttribute("enctype") || "").toLowerCase(); return ["multipart/form-data", "text/plain"].includes(v) ? v : "application/x-www-form-urlencoded"; }
  set enctype(v) { this.setAttribute("enctype", v); }
  get encoding() { return this.enctype; }
  submit() { n.submit(handle(this), 0); }
  requestSubmit(submitter) {
    if (submitter && submitter.form !== this) throw domError("NotFoundError", "The submitter is not of this form");
    if (fire(this, "submit", { bubbles: true, cancelable: true, submitter: submitter || null }, SubmitEvent))
      n.submit(handle(this), submitter ? handle(submitter) : 0);
  }
  reset() {
    if (!fire(this, "reset", { bubbles: true, cancelable: true })) return;
    for (const c of formControls(this)) {
      const name = c.localName;
      if (name === "input" && (c.type === "checkbox" || c.type === "radio")) c.checked = c.defaultChecked;
      else if (name === "input" || name === "textarea") c.value = c.defaultValue;
      else if (name === "select") for (const o of optionsOf(c)) n.setChecked(handle(o), o.defaultSelected);
    }
  }
  checkValidity() { return true; }
  reportValidity() { return true; }
  get relList() { return tokenList(this, "rel"); }
});
reflect(htmlClasses.HTMLFormElement, [["name"], ["target"], ["acceptCharset", "accept-charset"],
  ["autocomplete"], ["noValidate", "novalidate", "b"], ["rel"]]);
// form.q and form["q"]: named controls
const formPrototype = htmlClasses.HTMLFormElement.prototype;

htmlClass("HTMLScriptElement", ["script"], HTMLElement, P => class extends P {
  get text() { return n.text(handle(this)); }
  set text(v) { this.textContent = v; }
  static supports(type) { return type === "classic" || type === "module" || type === "importmap"; }
});
reflect(htmlClasses.HTMLScriptElement, [["src", "src", "u"], ["type"], ["charset"], ["async", "async", "b"],
  ["defer", "defer", "b"], ["noModule", "nomodule", "b"], ["crossOrigin", "crossorigin"], ["integrity"],
  ["referrerPolicy", "referrerpolicy"], ["event"], ["htmlFor", "for"], ["fetchPriority", "fetchpriority"], ["blocking"]]);
/* CSSOM: the sheets of style and link elements and their rules. Rules are read from the
   sheet's text when scripts first ask; insertRule and the like change the rules, and the text
   made of them goes to the browser for a style element. Rules keep the text they came with
   until scripts change them. */
const ruleOf = new WeakMap();   // rule object -> its state
const sheetState = new WeakMap(); // sheet -> { node, rules, source, constructed, ... }
const declText = list => list.map(d => `${d.name}: ${d.value}${d.important ? " !important" : ""};`).join(" ");

function stripComments(text) {
  let out = "", quote = "", i = 0, from = 0;
  for (; i < text.length; ++i) {
    const c = text[i];
    if (quote) { if (c === "\\") ++i; else if (c === quote) quote = ""; }
    else if (c === "\"" || c === "'") quote = c;
    else if (c === "/" && text[i + 1] === "*") {
      out += text.slice(from, i);
      const end = text.indexOf("*/", i + 2);
      i = end < 0 ? text.length : end + 1;
      from = i + 1;
    }
  }
  return out + text.slice(from);
}
// The rules of a text, each as its text: up to its block or semicolon
function splitRules(text) {
  const out = [];
  let i = 0;
  while (i < text.length) {
    while (i < text.length && /[\s;}]/.test(text[i])) ++i;
    const start = i;
    let depth = 0, quote = "";
    for (; i < text.length; ++i) {
      const c = text[i];
      if (quote) { if (c === "\\") ++i; else if (c === quote) quote = ""; continue; }
      if (c === "\"" || c === "'") quote = c;
      else if (c === "{") ++depth;
      else if (c === "}") { if (--depth <= 0) { ++i; break; } }
      else if (c === ";" && !depth) { ++i; break; }
    }
    const part = text.slice(start, i).trim();
    if (part) out.push(part);
  }
  return out;
}
const ruleKinds = { media: 4, supports: 12, container: 0, layer: 0, document: 13, "-moz-document": 13,
  scope: 0, "starting-style": 0 };
function makeRule(text, sheet, parent) {
  const r = { text, sheet, parent, dirty: false, decls: null, children: null };
  let proto = CSSRule.prototype;
  const brace = text.indexOf("{"), body = brace >= 0 ? text.slice(brace + 1, text.lastIndexOf("}")) : "";
  const at = /^@([-\w]+)/.exec(text);
  if (!at) {
    if (brace <= 0) return null;
    r.kind = "style"; r.type = 1; r.selector = text.slice(0, brace).trim(); r.decls = parseDeclarations(body);
    proto = CSSStyleRule.prototype;
  } else {
    const name = at[1].toLowerCase();
    r.at = at[1];
    const prelude = (brace >= 0 ? text.slice(at[0].length, brace) : text.slice(at[0].length).replace(/;\s*$/, "")).trim();
    if (name in ruleKinds && brace >= 0) {
      r.kind = "group"; r.type = ruleKinds[name]; r.cond = prelude;
      proto = name === "media" ? CSSMediaRule.prototype : name === "supports" ? CSSSupportsRule.prototype : CSSGroupingRule.prototype;
      r.object = Object.create(proto);
      r.children = parseRules(body, sheet, r);
      ruleOf.set(r.object, r);
      return r;
    }
    if (name === "font-face" && brace >= 0) { r.kind = "font-face"; r.type = 5; r.decls = parseDeclarations(body); proto = CSSFontFaceRule.prototype; }
    else if (/^(-webkit-|-moz-)?keyframes$/.test(name) && brace >= 0) {
      r.kind = "keyframes"; r.type = 7; r.name = prelude.replace(/^["']|["']$/g, ""); proto = CSSKeyframesRule.prototype;
      r.object = Object.create(proto);
      r.children = splitRules(body).map(t => keyframeRule(t, sheet, r)).filter(Boolean);
      ruleOf.set(r.object, r);
      return r;
    }
    else if (name === "import") {
      r.kind = "import"; r.type = 3; proto = CSSImportRule.prototype;
      const m = /^(?:url\(\s*["']?([^"')]*)["']?\s*\)|["']([^"']*)["'])\s*(.*)$/i.exec(prelude);
      r.href = m ? (m[1] ?? m[2] ?? "") : ""; r.cond = m ? m[3].trim() : "";
    }
    else { r.kind = "other"; r.type = name === "charset" ? 2 : name === "namespace" ? 10 : name === "page" ? 6 : 0; }
  }
  r.object = Object.create(proto);
  ruleOf.set(r.object, r);
  return r;
}
function keyframeRule(text, sheet, parent) {
  const brace = text.indexOf("{");
  if (brace <= 0) return null;
  const r = { text, sheet, parent, dirty: false, kind: "keyframe", type: 8, keyText: text.slice(0, brace).trim(),
    decls: parseDeclarations(text.slice(brace + 1, text.lastIndexOf("}"))), children: null };
  r.object = Object.create(CSSKeyframeRule.prototype);
  ruleOf.set(r.object, r);
  return r;
}
function parseRules(text, sheet, parent) {
  const out = [];
  for (const part of splitRules(stripComments(text))) {
    const r = makeRule(part, sheet, parent);
    if (r) out.push(r);
  }
  return out;
}
function ruleText(r) {
  if (!r.dirty) return r.text;
  const inner = list => list.map(c => "  " + ruleText(c)).join("\n");
  switch (r.kind) {
    case "style": return `${r.selector} { ${declText(r.decls)} }`;
    case "font-face": return `@font-face { ${declText(r.decls)} }`;
    case "keyframe": return `${r.keyText} { ${declText(r.decls)} }`;
    case "group": return `@${r.at} ${r.cond} {\n${inner(r.children)}\n}`;
    case "keyframes": return `@${r.at} ${r.name} {\n${inner(r.children)}\n}`;
    default: return r.text;
  }
}
// A rule changed: those around it are made again from their rules, and the sheet with them
function ruleChanged(r) {
  for (let x = r; x; x = x.parent) x.dirty = true;
  if (r.sheet) sheetChanged(r.sheet);
}
function sheetChanged(sheet) {
  const st = sheetState.get(sheet);
  const text = st.rules.map(ruleText).join("\n");
  st.edited = true;
  if (st.node && st.node.localName === "style") {
    n.sheetText(handle(st.node), st.disabled ? "" : text);
    st.source = n.sheetText(handle(st.node));
  } else st.source = text;
  if (st.constructed) sendConstructed(sheet);
}
function sheetSource(st) {
  if (st.constructed) return st.source;
  const t = n.sheetText(handle(st.node));
  if (t !== null) return t;
  return st.node.localName === "style" ? st.node.textContent : "";
}
function sheetRules(sheet) {
  const st = sheetState.get(sheet);
  if (!st) throw new TypeError("Illegal invocation");
  if (st.constructed || (st.edited && st.node.localName !== "style")) return st.rules;
  const source = sheetSource(st);
  if (source !== st.source || !st.rules) {
    st.source = source;
    st.rules = st.disabled && st.edited ? st.rules : parseRules(source, sheet, null);
  }
  return st.rules;
}
function ruleIndexCheck(list, index, inserting) {
  index = index >>> 0;
  if (index > list.length || (!inserting && index === list.length))
    throw domError("IndexSizeError", `The index provided (${index}) is larger than the maximum index (${list.length}).`);
  return index;
}
function insertInto(list, rule, index, sheet, parent) {
  index = ruleIndexCheck(list, index, true);
  const parsed = parseRules(str(rule), sheet, parent);
  if (parsed.length !== 1) throw domError("SyntaxError", `Failed to parse the rule '${str(rule)}'.`);
  if (parsed[0].kind === "import" && (parent || list.some((r, i) => i < index && r.kind !== "import" && r.kind !== "other")))
    throw domError("HierarchyRequestError", "Failed to insert the rule.");
  list.splice(index, 0, parsed[0]);
  return index;
}

const ruleListCompute = new WeakMap();
class CSSRuleList {
  constructor() { illegal(); }
  get length() { return ruleListCompute.get(this)().length; }
  item(i) { return ruleListCompute.get(this)()[i >>> 0] ?? null; }
  [Symbol.iterator]() { return ruleListCompute.get(this)().slice().values(); }
}
const indexKey = k => typeof k === "string" && k !== "" && String(k >>> 0) === k;
function liveList(proto, compute) {
  const target = Object.create(proto);
  const proxy = new Proxy(target, {
    get(t, k) { return indexKey(k) ? compute()[k] : Reflect.get(t, k, proxy); },
    has(t, k) { return indexKey(k) ? (k >>> 0) < compute().length : Reflect.has(t, k); },
    ownKeys(t) { return [...compute().keys()].map(String).concat(Reflect.ownKeys(t)); },
    getOwnPropertyDescriptor(t, k) {
      if (!indexKey(k)) return Reflect.getOwnPropertyDescriptor(t, k);
      const v = compute()[k];
      return v === undefined ? undefined : { value: v, enumerable: true, configurable: true, writable: false };
    },
    set(t, k, v) { return indexKey(k) ? true : Reflect.set(t, k, v, proxy); },
  });
  ruleListCompute.set(proxy, compute);
  ruleListCompute.set(target, compute);
  return proxy;
}
const ruleObjects = list => list.map(r => r.object);
function ruleState(self) { const r = ruleOf.get(self); if (!r) throw new TypeError("Illegal invocation"); return r; }
function ruleStyle(r) {
  if (!r.styleObject) {
    r.styleObject = Object.create(CSSStyleDeclaration.prototype);
    styleState.set(r.styleObject, { rule: r });
  }
  return r.styleObject;
}

class CSSRule {
  constructor() { illegal(); }
  get cssText() { return ruleText(ruleState(this)); }
  set cssText(v) { }
  get type() { return ruleState(this).type; }
  get parentRule() { const r = ruleState(this); return r.parent ? r.parent.object : null; }
  get parentStyleSheet() { return ruleState(this).sheet; }
}
const ruleConstants = { STYLE_RULE: 1, CHARSET_RULE: 2, IMPORT_RULE: 3, MEDIA_RULE: 4, FONT_FACE_RULE: 5,
  PAGE_RULE: 6, KEYFRAMES_RULE: 7, KEYFRAME_RULE: 8, MARGIN_RULE: 9, NAMESPACE_RULE: 10,
  COUNTER_STYLE_RULE: 11, SUPPORTS_RULE: 12, DOCUMENT_RULE: 13, FONT_FEATURE_VALUES_RULE: 14 };
for (const [k, v] of Object.entries(ruleConstants)) {
  defineProperty(CSSRule, k, { value: v });
  defineProperty(CSSRule.prototype, k, { value: v });
}
class CSSStyleRule extends CSSRule {
  get selectorText() { return ruleState(this).selector; }
  set selectorText(v) { const r = ruleState(this); v = str(v).trim(); if (v) { r.selector = v; ruleChanged(r); } }
  get style() { return ruleStyle(ruleState(this)); }
  set style(v) { this.style.cssText = v; }
  get styleMap() { return undefined; }
}
class CSSGroupingRule extends CSSRule {
  get cssRules() { const r = ruleState(this); return r.list ??= liveList(CSSRuleList.prototype, () => ruleObjects(r.children)); }
  insertRule(rule, index = 0) {
    const r = ruleState(this);
    const at = insertInto(r.children, rule, index, r.sheet, r);
    ruleChanged(r);
    return at;
  }
  deleteRule(index) {
    const r = ruleState(this);
    r.children.splice(ruleIndexCheck(r.children, index, false), 1);
    ruleChanged(r);
  }
}
class CSSConditionRule extends CSSGroupingRule {
  get conditionText() { return ruleState(this).cond; }
}
class CSSMediaRule extends CSSConditionRule {
  get media() { const r = ruleState(this); return r.mediaList ??= mediaList(() => r.cond, v => { r.cond = v; ruleChanged(r); }); }
}
class CSSSupportsRule extends CSSConditionRule { }
class CSSImportRule extends CSSRule {
  get href() { return ruleState(this).href; }
  get media() { const r = ruleState(this); return r.mediaList ??= mediaList(() => r.cond, () => { }); }
  get styleSheet() { return null; }
  get layerName() { return null; }
}
class CSSFontFaceRule extends CSSRule {
  get style() { return ruleStyle(ruleState(this)); }
}
class CSSKeyframeRule extends CSSRule {
  get keyText() { return ruleState(this).keyText; }
  set keyText(v) { const r = ruleState(this); r.keyText = str(v); ruleChanged(r); }
  get style() { return ruleStyle(ruleState(this)); }
}
class CSSKeyframesRule extends CSSRule {
  get name() { return ruleState(this).name; }
  set name(v) { const r = ruleState(this); r.name = str(v); ruleChanged(r); }
  get cssRules() { const r = ruleState(this); return r.list ??= liveList(CSSRuleList.prototype, () => ruleObjects(r.children)); }
  get length() { return ruleState(this).children.length; }
  appendRule(text) {
    const r = ruleState(this), k = keyframeRule(str(text), r.sheet, r);
    if (!k) throw domError("SyntaxError", `Failed to parse the keyframe rule '${str(text)}'.`);
    r.children.push(k);
    ruleChanged(r);
  }
  deleteRule(key) {
    const r = ruleState(this), i = r.children.findIndex(c => c.keyText === str(key));
    if (i >= 0) { r.children.splice(i, 1); ruleChanged(r); }
  }
  findRule(key) { const c = ruleState(this).children.find(c => c.keyText === str(key)); return c ? c.object : null; }
}

const mediaState = new WeakMap();
class MediaList {
  constructor() { illegal(); }
  get mediaText() { return mediaState.get(this).get(); }
  set mediaText(v) { mediaState.get(this).set(v === null ? "" : str(v)); }
  get length() { const t = this.mediaText.trim(); return t ? t.split(",").length : 0; }
  item(i) { const t = this.mediaText.trim(); return (t ? t.split(",").map(x => x.trim()) : [])[i >>> 0] ?? null; }
  appendMedium(m) { const list = this.mediaText.trim() ? this.mediaText.split(",").map(x => x.trim()) : []; if (!list.includes(str(m))) list.push(str(m)); this.mediaText = list.join(", "); }
  deleteMedium(m) { const list = this.mediaText.split(",").map(x => x.trim()).filter(x => x && x !== str(m)); this.mediaText = list.join(", "); }
  toString() { return this.mediaText; }
  [Symbol.iterator]() { const t = this.mediaText.trim(); return (t ? t.split(",").map(x => x.trim()) : []).values(); }
}
function mediaList(get, set) {
  const list = Object.create(MediaList.prototype);
  mediaState.set(list, { get, set });
  return list;
}

class StyleSheet {
  constructor() { illegal(); }
  get type() { return "text/css"; }
  get href() { const st = sheetState.get(this); return st.node && st.node.localName === "link" ? st.node.href : null; }
  get ownerNode() { return sheetState.get(this).node; }
  get parentStyleSheet() { return null; }
  get title() { const st = sheetState.get(this); return st.node ? st.node.getAttribute("title") : null; }
  get media() {
    const st = sheetState.get(this);
    return st.mediaList ??= st.node
      ? mediaList(() => st.node.getAttribute("media") || "", v => st.node.setAttribute("media", v))
      : mediaList(() => st.media || "", v => { st.media = v; });
  }
  get disabled() { return !!sheetState.get(this).disabled; }
  set disabled(v) {
    const st = sheetState.get(this);
    v = !!v;
    if (v === !!st.disabled) return;
    sheetRules(this);
    st.disabled = v;
    if (st.node && st.node.localName === "style") sheetChanged(this);
    else if (st.node) { if (v) st.node.setAttribute("disabled", ""); else st.node.removeAttribute("disabled"); }
    else sendConstructed(this);
  }
}
class CSSStyleSheet extends StyleSheet {
  constructor(options = {}) {
    const sheet = Object.create(new.target.prototype);
    sheetState.set(sheet, { node: null, constructed: true, rules: [], source: "", media: options.media ? str(options.media) : "",
      disabled: !!options.disabled, id: ++constructedCount });
    return sheet;
  }
  get ownerRule() { return null; }
  get cssRules() { const st = sheetState.get(this); return st.list ??= liveList(CSSRuleList.prototype, () => ruleObjects(sheetRules(this))); }
  get rules() { return this.cssRules; }
  insertRule(rule, index = 0) {
    const at = insertInto(sheetRules(this), rule, index, this, null);
    sheetChanged(this);
    return at;
  }
  deleteRule(index) {
    const rules = sheetRules(this);
    rules.splice(ruleIndexCheck(rules, index, false), 1);
    sheetChanged(this);
  }
  addRule(selector = "undefined", style = "undefined", index) {
    const rules = sheetRules(this);
    this.insertRule(`${str(selector)} { ${str(style)} }`, index === undefined ? rules.length : index);
    return -1;
  }
  removeRule(index = 0) { this.deleteRule(index); }
  replaceSync(text) {
    const st = sheetState.get(this);
    if (!st.constructed) throw domError("NotAllowedError", "Can't call replaceSync on non-constructed CSSStyleSheets.");
    st.rules = parseRules(str(text), this, null).filter(r => r.kind !== "import");
    sheetChanged(this);
  }
  replace(text) {
    try { this.replaceSync(text); return Promise.resolve(this); }
    catch (e) { return Promise.reject(e); }
  }
}
function sheetOf(e) {
  const x = extra(e);
  if (!x.sheet) {
    const sheet = Object.create(CSSStyleSheet.prototype);
    sheetState.set(sheet, { node: e, constructed: false, rules: null, source: null });
    x.sheet = sheet;
  }
  return x.sheet;
}
// Sheets made by new CSSStyleSheet: the browser gets each one's text by its number, and the
// numbers of the sheets the document and each shadow root adopted, which come after the others
let adopted = [], constructedCount = 0;
function sendConstructed(sheet) {
  const st = sheetState.get(sheet);
  const t = st.disabled ? "" : st.rules.map(ruleText).join("\n");
  n.constructedText(st.id, st.media && t ? `@media ${st.media} {\n${t}\n}` : t);
}
function adoptList(v) {
  const list = Array.from(v);
  for (const s of list) {
    const st = sheetState.get(s);
    if (!st || !st.constructed) throw domError("NotAllowedError", "Can't adopt non-constructed stylesheets.");
  }
  return list;
}
function adoptedChanged(root) {
  const list = root ? extra(root).adopted || [] : adopted;
  n.adopt(root ? handle(root) : 0, list.map(s => sheetState.get(s).id));
}
htmlClass("HTMLLinkElement", ["link"], HTMLElement, P => class extends P {
  get relList() { return tokenList(this, "rel"); }
  get sheet() { return n.sheetLoaded(handle(this)) ? sheetOf(this) : null; }
});
reflect(htmlClasses.HTMLLinkElement, [["href", "href", "u"], ["rel"], ["as"], ["media"], ["type"], ["hreflang"],
  ["crossOrigin", "crossorigin"], ["integrity"], ["referrerPolicy", "referrerpolicy"], ["sizes"], ["imageSrcset", "imagesrcset"],
  ["imageSizes", "imagesizes"], ["disabled", "disabled", "b"], ["fetchPriority", "fetchpriority"], ["charset"]]);
htmlClass("HTMLStyleElement", ["style"], HTMLElement, P => class extends P {
  get sheet() { return connected(handle(this)) ? sheetOf(this) : null; }
});
reflect(htmlClasses.HTMLStyleElement, [["media"], ["type"], ["disabled", "disabled", "b"]]);
htmlClass("HTMLMetaElement", ["meta"]); reflect(htmlClasses.HTMLMetaElement, [["name"], ["content"], ["httpEquiv", "http-equiv"], ["charset"], ["media"]]);
htmlClass("HTMLBaseElement", ["base"]); reflect(htmlClasses.HTMLBaseElement, [["href", "href", "u"], ["target"]]);
htmlClass("HTMLTitleElement", ["title"], HTMLElement, P => class extends P {
  get text() { return this.textContent; }
  set text(v) { this.textContent = v; }
});
htmlClass("HTMLTemplateElement", ["template"], HTMLElement, P => class extends P {
  get content() {
    const e = extra(this);
    if (!e.content) {
      e.content = new DocumentFragment();
      templateContents.add(handle(e.content));
      extra(e.content).document = templateDocument();
      for (const c of childNodesOf(handle(this))) { n.remove(handle(c)); n.insert(handle(e.content), handle(c), 0); }
    }
    return e.content;
  }
});
htmlClass("HTMLIFrameElement", ["iframe"], HTMLElement, P => class extends P {
  get contentWindow() { return frameWindow(this); }
  get contentDocument() { const w = frameWindow(this); return w && blankWindows.get(this) === w ? w.document : null; }
  getSVGDocument() { return null; }
});
reflect(htmlClasses.HTMLIFrameElement, [["src", "src", "u"], ["srcdoc"], ["name"], ["width"], ["height"], ["allow"],
  ["allowFullscreen", "allowfullscreen", "b"], ["loading"], ["referrerPolicy", "referrerpolicy"], ["sandbox"], ["frameBorder", "frameborder"], ["scrolling"]]);
htmlClass("HTMLEmbedElement", ["embed"]); reflect(htmlClasses.HTMLEmbedElement, [["src", "src", "u"], ["type"], ["width"], ["height"]]);
htmlClass("HTMLObjectElement", ["object"]); reflect(htmlClasses.HTMLObjectElement, [["data", "data", "u"], ["type"], ["name"], ["width"], ["height"]]);
htmlClass("HTMLParamElement", ["param"]);
/* Canvas 2D: the context keeps its state and answers questions, but draws nothing, so the
   canvas stays transparent. */
class ImageData {
  constructor(a, b, c) {
    const data = a instanceof Uint8ClampedArray ? a : null;
    const width = data ? b >>> 0 : a >>> 0, height = data ? (c === undefined ? data.length / 4 / width : c >>> 0) : b >>> 0;
    if (!width || !height) throw domError("IndexSizeError", "The size is 0");
    hidden(this, "_w", width); hidden(this, "_h", height);
    hidden(this, "_d", data || new Uint8ClampedArray(width * height * 4));
  }
  get width() { return this._w; }
  get height() { return this._h; }
  get data() { return this._d; }
  get colorSpace() { return "srgb"; }
}
class CanvasGradient { constructor() { illegal(); } addColorStop() { } }
class CanvasPattern { constructor() { illegal(); } setTransform() { } }
class TextMetrics { constructor() { illegal(); } }
class Path2D {
  constructor() { }
  addPath() { } closePath() { } moveTo() { } lineTo() { } bezierCurveTo() { } quadraticCurveTo() { }
  arc() { } arcTo() { } ellipse() { } rect() { } roundRect() { }
}
const contextDefaults = {
  globalAlpha: 1, globalCompositeOperation: "source-over", fillStyle: "#000000", strokeStyle: "#000000",
  lineWidth: 1, lineCap: "butt", lineJoin: "miter", miterLimit: 10, lineDashOffset: 0, shadowOffsetX: 0,
  shadowOffsetY: 0, shadowBlur: 0, shadowColor: "rgba(0, 0, 0, 0)", font: "10px sans-serif", textAlign: "start",
  textBaseline: "alphabetic", direction: "inherit", letterSpacing: "0px", wordSpacing: "0px", fontKerning: "auto",
  imageSmoothingEnabled: true, imageSmoothingQuality: "low", filter: "none",
};
class CanvasRenderingContext2D {
  constructor() { illegal(); }
  get canvas() { return extra(this).canvas; }
  getContextAttributes() { return { alpha: true, colorSpace: "srgb", desynchronized: false, willReadFrequently: false }; }
  save() { const e = extra(this); e.stack.push([{ ...e.state }, e.matrix.slice(), e.dash.slice()]); }
  restore() { const e = extra(this), top = e.stack.pop(); if (top) [e.state, e.matrix, e.dash] = top; }
  reset() { const e = extra(this); Object.assign(e, { state: { ...contextDefaults }, matrix: [1, 0, 0, 1, 0, 0], dash: [], stack: [] }); }
  isContextLost() { return false; }
  scale(x, y) { this.transform(x, 0, 0, y, 0, 0); }
  rotate(a) { const c = Math.cos(a), s = Math.sin(a); this.transform(c, s, -s, c, 0, 0); }
  translate(x, y) { this.transform(1, 0, 0, 1, x, y); }
  transform(a, b, c, d, e, f) {
    const m = extra(this).matrix;
    extra(this).matrix = [m[0] * a + m[2] * b, m[1] * a + m[3] * b, m[0] * c + m[2] * d, m[1] * c + m[3] * d,
      m[0] * e + m[2] * f + m[4], m[1] * e + m[3] * f + m[5]].map(Number);
  }
  setTransform(a = 1, b = 0, c = 0, d = 1, e = 0, f = 0) {
    if (a && typeof a === "object") ({ a = 1, b = 0, c = 0, d = 1, e = 0, f = 0 } = a);
    extra(this).matrix = [a, b, c, d, e, f].map(Number);
  }
  resetTransform() { extra(this).matrix = [1, 0, 0, 1, 0, 0]; }
  getTransform() { const [a, b, c, d, e, f] = extra(this).matrix; return { a, b, c, d, e, f, m11: a, m12: b, m21: c, m22: d, m41: e, m42: f, is2D: true, isIdentity: a === 1 && !b && !c && d === 1 && !e && !f }; }
  setLineDash(list) { extra(this).dash = Array.from(list, Number); }
  getLineDash() { return extra(this).dash.slice(); }
  createLinearGradient() { return Object.create(CanvasGradient.prototype); }
  createRadialGradient() { return Object.create(CanvasGradient.prototype); }
  createConicGradient() { return Object.create(CanvasGradient.prototype); }
  createPattern() { return Object.create(CanvasPattern.prototype); }
  clearRect() { } fillRect() { } strokeRect() { } beginPath() { } closePath() { } moveTo() { } lineTo() { }
  bezierCurveTo() { } quadraticCurveTo() { } arc() { } arcTo() { } ellipse() { } rect() { } roundRect() { }
  fill() { } stroke() { } clip() { } fillText() { } strokeText() { } drawImage() { } drawFocusIfNeeded() { }
  isPointInPath() { return false; }
  isPointInStroke() { return false; }
  measureText(text) {
    const size = parseFloat((/(\d*\.?\d+)px/.exec(extra(this).state.font) || [0, 10])[1]);
    const width = str(text).length * size * 0.55;
    const m = Object.create(TextMetrics.prototype);
    return Object.assign(m, { width, actualBoundingBoxLeft: 0, actualBoundingBoxRight: width,
      actualBoundingBoxAscent: size * 0.8, actualBoundingBoxDescent: size * 0.2, fontBoundingBoxAscent: size * 0.9,
      fontBoundingBoxDescent: size * 0.25, emHeightAscent: size * 0.8, emHeightDescent: size * 0.2,
      alphabeticBaseline: 0, hangingBaseline: size * 0.8, ideographicBaseline: -size * 0.2 });
  }
  createImageData(w, h) { return w instanceof ImageData ? new ImageData(w.width, w.height) : new ImageData(Math.abs(w), Math.abs(h)); }
  getImageData(x, y, w, h) { return new ImageData(Math.abs(w), Math.abs(h)); }
  putImageData() { }
}
for (const name of Object.keys(contextDefaults))
  defineProperty(CanvasRenderingContext2D.prototype, name, {
    get() { return extra(this).state[name]; },
    set(v) { extra(this).state[name] = typeof contextDefaults[name] === "number" ? (isFinite(v) ? Number(v) : extra(this).state[name]) : typeof v === "string" ? v : v; },
    configurable: true, enumerable: true,
  });
function makeContext(canvas) {
  const c = Object.create(CanvasRenderingContext2D.prototype);
  extra(c).canvas = canvas;
  c.reset();
  return c;
}
htmlClass("HTMLCanvasElement", ["canvas"], HTMLElement, P => class extends P {
  get width() { const v = parseInt(this.getAttribute("width"), 10); return isNaN(v) ? 300 : v; }
  set width(v) { this.setAttribute("width", String(v | 0)); }
  get height() { const v = parseInt(this.getAttribute("height"), 10); return isNaN(v) ? 150 : v; }
  set height(v) { this.setAttribute("height", String(v | 0)); }
  getContext(kind) {
    if (str(kind) !== "2d") return null;
    const e = extra(this);
    if (!e.context) e.context = makeContext(this);
    return e.context;
  }
  toDataURL() { return "data:,"; }
  toBlob(callback) { setTimeout(() => callback(null), 0); }
  captureStream() { throw domError("NotSupportedError", "Canvas streams are not supported"); }
  transferControlToOffscreen() { throw domError("NotSupportedError", "OffscreenCanvas is not supported"); }
});
// Media: a <video> or <audio> plays MP4 with H.264 and AAC, or WAV, in a media process of its
// own (n.video; video.h); the sound goes to the sound driver and the pictures follow it.
const VIDEO = { OPEN: 0, DATA: 1, END: 2, PLAY: 3, SEEK: 4, LOOP: 5, CLOSE: 6, FAIL: 7, REMOVE: 8, ABORT: 9, SET_DURATION: 10, VOLUME: 11 };
const VIDEO_GET = { READY: 0, DURATION: 1, TIME: 2, WIDTH: 3, HEIGHT: 4, PAUSED: 5, ENDED: 6, ERROR: 7, BUFFERED: 8, SEEKING: 9, APPENDED: 10, DECODED: 11, DROPPED: 12 };
const mediaErrorMessages = ["", "The fetching was aborted", "A network error stopped the fetching",
  "The media could not be decoded", "The media is not supported"];
class MediaError {
  constructor() { illegal(); }
  get code() { return extra(this).code; }
  get message() { return mediaErrorMessages[extra(this).code] || ""; }
}
["MEDIA_ERR_ABORTED", "MEDIA_ERR_NETWORK", "MEDIA_ERR_DECODE", "MEDIA_ERR_SRC_NOT_SUPPORTED"].forEach((name, i) => {
  defineProperty(MediaError, name, { value: i + 1, enumerable: true });
  defineProperty(MediaError.prototype, name, { value: i + 1, enumerable: true });
});
function makeMediaError(code) { const e = Object.create(MediaError.prototype); extra(e).code = code; return e; }
class TimeRanges {
  constructor() { illegal(); }
  get length() { return extra(this).ranges.length; }
  start(i) { return rangeAt(this, i)[0]; }
  end(i) { return rangeAt(this, i)[1]; }
}
function rangeAt(ranges, i) {
  const list = extra(ranges).ranges;
  i = Number(i);
  if (!(i >= 0 && i < list.length)) throw domError("IndexSizeError", "There is no range " + i);
  return list[Math.floor(i)];
}
function makeTimeRanges(list) { const r = Object.create(TimeRanges.prototype); extra(r).ranges = list; return r; }
// What the decoder takes: H.264 of the Baseline and Main profiles (High only without 8x8
// transforms, so it is not promised) and AAC in MP4, and PCM in WAV, in <video> and <audio>.
const mp4Kinds = ["video/mp4", "video/x-m4v", "audio/mp4", "audio/x-m4a", "audio/m4a"];
const wavKinds = ["audio/wav", "audio/wave", "audio/x-wav", "audio/vnd.wave"];
function mediaCanPlay(type) {
  const m = /^\s*([a-z0-9.+-]+\/[a-z0-9.+-]+)\s*(?:;\s*codecs\s*=\s*"?([^"]*)"?\s*)?$/i.exec(str(type));
  if (!m) return "";
  const kind = m[1].toLowerCase(), wav = wavKinds.includes(kind);
  if (!wav && !mp4Kinds.includes(kind)) return "";
  if (m[2] === undefined) return "maybe";
  const codecs = m[2].split(",").map(c => c.trim()).filter(c => c);
  if (wav) return codecs.length && codecs.every(c => c === "1") ? "probably" : "";
  return codecs.length && codecs.every(c => /^avc[13]\.(42|4d|58)[0-9a-f]{4}$/i.test(c) || /^avc[13]$/i.test(c) ||
    /^mp4a\.40(\.(2|5|29))?$/i.test(c)) ? "probably" : "";
}
// What a SourceBuffer takes: MP4 with H.264 or AAC-LC
const mediaTypeSupported = type => {
  const t = str(type), m = /^\s*([a-z0-9.+-]+\/[a-z0-9.+-]+)/i.exec(t);
  return !!m && mp4Kinds.includes(m[1].toLowerCase()) && mediaCanPlay(t) !== "" && !/mp4a\.40\.(5|29)/i.test(t);
};
function player(element) {
  const e = extra(element);
  if (!e.player) e.player = { opened: false, error: 0, src: "", network: 0, token: null, volume: 1, rate: 1, muted: null };
  return e.player;
}
// The element's volume for its media process: 0 to 100, 0 when muted
function mediaVolume(element) {
  const p = player(element);
  if (p.opened) n.video(handle(element), VIDEO.VOLUME, element.muted ? 0 : Math.round(p.volume * 100));
}
function mediaSourceAddress(element) {
  const base = documentBase();
  const src = element.getAttribute("src");
  if (src !== null) return src.trim() === "" ? null : new URL(src, base).href;
  for (const s of childElementsOf(handle(element))) {
    if (s.localName !== "source") continue;
    const type = s.getAttribute("type");
    if (type && !mediaCanPlay(type)) continue;
    const address = s.getAttribute("src");
    if (address) return new URL(address, base).href;
  }
  return null;
}
function mediaFail(element, code) {
  const p = player(element);
  p.error = code;
  p.network = 3;
  n.video(handle(element), VIDEO.FAIL, code);
}
function mediaLoad(element) {
  const p = player(element), x = handle(element);
  p.token = {};
  p.error = 0;
  p.loaded = true;
  if (p.source) detachSource(p.source);
  if (p.opened) {
    n.video(x, VIDEO.CLOSE, 0);
    p.opened = false;
    fire(element, "emptied");
  }
  let address = null;
  try { address = mediaSourceAddress(element); } catch (error) { address = null; }
  const source = p.object instanceof MediaSource ? p.object : address && blobs.get(address);
  if (source instanceof MediaSource) { attachSource(element, source, p.object ? "" : address); return; }
  p.src = address || "";
  if (!address) { p.network = 3; return; }
  if (!n.video(x, VIDEO.OPEN, 0)) { p.network = 3; p.error = 4; setTimeout(() => fire(element, "error"), 0); return; }
  p.opened = true;
  p.network = 2;
  n.video(x, VIDEO.LOOP, element.hasAttribute("loop") ? 1 : 0);
  mediaVolume(element);
  const token = p.token;
  setTimeout(() => { if (p.token === token) fire(element, "loadstart"); }, 0);
  fetch(address).then(response => {
    if (!response.ok) throw new TypeError("HTTP " + response.status);
    return response.arrayBuffer();
  }).then(buffer => {
    if (p.token !== token) return;
    if (!n.video(x, VIDEO.DATA, 0, 0, buffer)) { mediaFail(element, 3); return; }
    n.video(x, VIDEO.END, 0);
    p.network = 1;
    fire(element, "suspend");
  }, () => { if (p.token === token) mediaFail(element, 2); });
  if (element.hasAttribute("autoplay")) element.play().catch(() => { });
}
function mediaStart(element) {
  const p = player(element);
  if (!p.loaded) mediaLoad(element);
}
const media = P => class extends P {
  get paused() { return !player(this).opened || !!n.videoGet(handle(this), VIDEO_GET.PAUSED); }
  get ended() { return !!n.videoGet(handle(this), VIDEO_GET.ENDED); }
  get currentTime() { return player(this).opened ? n.videoGet(handle(this), VIDEO_GET.TIME) / 1000 : 0; }
  set currentTime(v) {
    v = Number(v);
    if (!isFinite(v)) throw new TypeError("The time is not a finite number");
    if (!player(this).opened) return;
    n.video(handle(this), VIDEO.SEEK, Math.max(0, Math.round(v * 1000)));
    setTimeout(() => fire(this, "seeking"), 0);
  }
  fastSeek(v) { this.currentTime = v; }
  get duration() {
    if (player(this).source) return extra(player(this).source).duration;
    if (!player(this).opened || this.readyState < 1) return NaN;
    const d = n.videoGet(handle(this), VIDEO_GET.DURATION);
    return d < 0 ? Infinity : d / 1000;
  }
  get readyState() { return player(this).opened ? n.videoGet(handle(this), VIDEO_GET.READY) : 0; }
  get networkState() {
    const p = player(this);
    if (p.opened && n.videoGet(handle(this), VIDEO_GET.ERROR) === 4) return 3;
    return p.opened || p.error ? p.network : 0;
  }
  get seeking() { return !!n.videoGet(handle(this), VIDEO_GET.SEEKING); }
  get currentSrc() { return player(this).src; }
  get volume() { return player(this).volume; }
  set volume(v) {
    v = Number(v);
    if (!(v >= 0 && v <= 1)) throw domError("IndexSizeError", "The volume is not between 0 and 1");
    if (player(this).volume !== v) { player(this).volume = v; mediaVolume(this); setTimeout(() => fire(this, "volumechange"), 0); }
  }
  get muted() { const p = player(this); return p.muted === null ? this.hasAttribute("muted") : p.muted; }
  set muted(v) { if (this.muted !== !!v) { player(this).muted = !!v; mediaVolume(this); setTimeout(() => fire(this, "volumechange"), 0); } }
  get defaultMuted() { return this.hasAttribute("muted"); }
  set defaultMuted(v) { this.toggleAttribute("muted", !!v); }
  get playbackRate() { return player(this).rate; }
  set playbackRate(v) { player(this).rate = Number(v); setTimeout(() => fire(this, "ratechange"), 0); }
  get defaultPlaybackRate() { return 1; }
  set defaultPlaybackRate(v) { }
  get preservesPitch() { return true; }
  set preservesPitch(v) { }
  get srcObject() { return player(this).object || null; }
  set srcObject(v) { player(this).object = v || null; mediaLoad(this); }
  get buffered() {
    if (player(this).source) return makeTimeRanges(sourceBuffered(player(this).source));
    const end = player(this).opened ? n.videoGet(handle(this), VIDEO_GET.BUFFERED) : 0;
    return makeTimeRanges(end > 0 ? [[0, end / 1000]] : []);
  }
  get seekable() {
    const d = this.duration;
    if (d === Infinity) { const b = this.buffered; return makeTimeRanges(b.length ? [[0, b.end(b.length - 1)]] : []); }
    return makeTimeRanges(d > 0 && isFinite(d) ? [[0, d]] : []);
  }
  get played() { return makeTimeRanges([]); }
  get error() {
    const p = player(this);
    const code = p.error || (p.opened ? n.videoGet(handle(this), VIDEO_GET.ERROR) : 0);
    return code ? makeMediaError(code) : null;
  }
  play() {
    mediaStart(this);
    if (this.error) return Promise.reject(domError("NotSupportedError", "The media cannot be played"));
    const x = handle(this);
    if (n.videoGet(x, VIDEO_GET.PAUSED)) {
      n.video(x, VIDEO.PLAY, 1);
      setTimeout(() => fire(this, "play"), 0);
    }
    return Promise.resolve();
  }
  pause() {
    mediaStart(this);
    const x = handle(this);
    if (player(this).opened && !n.videoGet(x, VIDEO_GET.PAUSED)) {
      n.video(x, VIDEO.PLAY, 0);
      setTimeout(() => { fire(this, "timeupdate"); fire(this, "pause"); }, 0);
    }
  }
  load() { mediaLoad(this); }
  canPlayType(type) { return mediaCanPlay(type); }
  addTextTrack() { return {}; }
  get textTracks() { return []; }
  get audioTracks() { return []; }
  get videoTracks() { return []; }
  setMediaKeys() { return Promise.reject(domError("NotSupportedError", "Encrypted media is not supported")); }
  get mediaKeys() { return null; }
};

// Media Source Extensions: each SourceBuffer is a stream of the element's media process, which
// reads its segments; appends and removals finish when the process has read them.
const sourceToken = Symbol("source");
const rangesOf = (element, stream) => {
  const text = n.videoRanges(handle(element), stream);
  return text ? text.split(";").map(r => r.split(",").map(v => Number(v) / 1000)) : [];
};
function intersectRanges(a, b) {
  const out = [];
  for (const [s1, e1] of a) for (const [s2, e2] of b) {
    const s = Math.max(s1, s2), e = Math.min(e1, e2);
    if (s < e) out.push([s, e]);
  }
  return out.sort((x, y) => x[0] - y[0]);
}
function sourceBuffered(source) {
  const e = extra(source), list = extra(e.list).items;
  if (!e.element || !list.length) return [];
  let ranges = null;
  for (const b of list) {
    let r = rangesOf(e.element, extra(b).stream);
    // When the stream ended, the last range of each buffer reaches the end of all of them
    if (e.state === "ended" && r.length) {
      const ends = list.map(o => rangesOf(e.element, extra(o).stream)).filter(x => x.length).map(x => x[x.length - 1][1]);
      r[r.length - 1][1] = Math.max(...ends);
    }
    ranges = ranges === null ? r : intersectRanges(ranges, r);
  }
  return ranges || [];
}
class SourceBufferList extends EventTarget {
  constructor(token) { if (token !== sourceToken) illegal(); super(); extra(this).items = []; }
  get length() { return extra(this).items.length; }
}
defineHandlers(SourceBufferList.prototype, ["addsourcebuffer", "removesourcebuffer"]);
function setList(list, items) {
  const old = extra(list).items.length;
  extra(list).items = items;
  for (let i = 0; i < Math.max(old, items.length); i++)
    if (i < items.length) defineProperty(list, i, { value: items[i], configurable: true, enumerable: true });
    else delete list[i];
}
SourceBufferList.prototype[Symbol.iterator] = function* () { yield* extra(this).items; };
class MediaSource extends EventTarget {
  constructor() {
    super();
    Object.assign(extra(this), { state: "closed", duration: NaN, element: null,
      list: new SourceBufferList(sourceToken), active: new SourceBufferList(sourceToken) });
  }
  static isTypeSupported(type) { return mediaTypeSupported(type); }
  static get canConstructInDedicatedWorker() { return false; }
  get sourceBuffers() { return extra(this).list; }
  get activeSourceBuffers() { return extra(this).active; }
  get readyState() { return extra(this).state; }
  get duration() { return extra(this).duration; }
  set duration(v) {
    v = Number(v);
    if (isNaN(v) || v < 0) throw new TypeError("The duration is not valid");
    const e = extra(this);
    if (e.state !== "open") throw domError("InvalidStateError", "The MediaSource is not open");
    if (extra(e.list).items.some(b => extra(b).updating)) throw domError("InvalidStateError", "A SourceBuffer is updating");
    setSourceDuration(this, v);
  }
  addSourceBuffer(type) {
    type = str(type);
    if (type === "") throw new TypeError("The type is empty");
    if (!mediaTypeSupported(type)) throw domError("NotSupportedError", "The type " + type + " is not supported");
    const e = extra(this), items = extra(e.list).items;
    if (e.state !== "open") throw domError("InvalidStateError", "The MediaSource is not open");
    const used = new Set(items.map(b => extra(b).stream));
    const stream = [0, 1].find(i => !used.has(i));
    if (stream === undefined) throw domError("QuotaExceededError", "There is no room for another SourceBuffer");
    const buffer = new SourceBuffer(sourceToken, this, stream, type);
    setList(e.list, [...items, buffer]);
    setList(e.active, [...extra(e.active).items, buffer]);
    setTimeout(() => fire(e.list, "addsourcebuffer"), 0);
    return buffer;
  }
  removeSourceBuffer(buffer) {
    const e = extra(this), items = extra(e.list).items;
    if (!items.includes(buffer)) throw domError("NotFoundError", "The SourceBuffer is not of this MediaSource");
    const b = extra(buffer);
    if (b.updating) { b.updating = false; b.token = {}; fire(buffer, "abort"); fire(buffer, "updateend"); }
    if (e.element) n.video(handle(e.element), VIDEO.REMOVE, b.stream, 0, 0x7FFFFFFF);
    b.removed = true;
    setList(e.list, items.filter(o => o !== buffer));
    setList(e.active, extra(e.active).items.filter(o => o !== buffer));
    setTimeout(() => fire(e.list, "removesourcebuffer"), 0);
  }
  endOfStream(error) {
    const e = extra(this);
    if (e.state !== "open") throw domError("InvalidStateError", "The MediaSource is not open");
    if (extra(e.list).items.some(b => extra(b).updating)) throw domError("InvalidStateError", "A SourceBuffer is updating");
    if (error !== undefined && error !== "network" && error !== "decode") throw new TypeError("The error is not network or decode");
    e.state = "ended";
    setTimeout(() => fire(this, "sourceended"), 0);
    if (!e.element) return;
    if (error) { mediaFail(e.element, error === "network" ? 2 : 3); return; }
    let end = 0;
    for (const b of extra(e.list).items) for (const r of rangesOf(e.element, extra(b).stream)) end = Math.max(end, r[1]);
    if (end > 0 && (isNaN(e.duration) || end !== e.duration)) setSourceDuration(this, end);
    n.video(handle(e.element), VIDEO.END, 0);
  }
  setLiveSeekableRange(start, end) { }
  clearLiveSeekableRange() { }
}
defineHandlers(MediaSource.prototype, ["sourceopen", "sourceended", "sourceclose"]);
function setSourceDuration(source, v) {
  const e = extra(source);
  if (e.duration === v) return;
  e.duration = v;
  if (e.element) n.video(handle(e.element), VIDEO.SET_DURATION, isFinite(v) ? Math.round(v * 1000) : -1);
}
function attachSource(element, source, address) {
  const p = player(element), e = extra(source);
  p.src = address;
  if (e.state !== "closed") { mediaFail(element, 4); return; }
  if (!n.video(handle(element), VIDEO.OPEN, 0)) { p.network = 3; p.error = 4; setTimeout(() => fire(element, "error"), 0); return; }
  p.opened = true;
  p.source = source;
  p.network = 2;
  n.video(handle(element), VIDEO.LOOP, element.hasAttribute("loop") ? 1 : 0);
  mediaVolume(element);
  e.element = element;
  e.state = "open";
  const token = p.token;
  setTimeout(() => { if (p.token === token) { fire(element, "loadstart"); fire(source, "sourceopen"); } }, 0);
  if (element.hasAttribute("autoplay")) element.play().catch(() => { });
}
function detachSource(source) {
  const e = extra(source), element = e.element;
  if (element) player(element).source = null;
  e.element = null;
  e.state = "closed";
  e.duration = NaN;
  for (const b of extra(e.list).items) { extra(b).removed = true; extra(b).updating = false; extra(b).token = {}; }
  setList(e.list, []);
  setList(e.active, []);
  setTimeout(() => fire(source, "sourceclose"), 0);
}
function bufferUsable(buffer) {
  const b = extra(buffer), s = extra(b.source);
  if (b.removed || !s.element) throw domError("InvalidStateError", "The SourceBuffer was removed");
  if (b.updating) throw domError("InvalidStateError", "The SourceBuffer is updating");
  return b;
}
// Waits until the media process did the work with this number, then ends the update
function awaitBuffer(buffer, id) {
  const b = extra(buffer), s = extra(b.source), token = b.token = {};
  b.updating = true;
  setTimeout(() => fire(buffer, "updatestart"), 0);
  const check = () => {
    if (b.token !== token || !s.element) return;
    const element = s.element;
    if (id && n.videoGet(handle(element), VIDEO_GET.APPENDED, b.stream) < id && !element.error) { setTimeout(check, 4); return; }
    b.updating = false;
    if (!id || element.error) {
      fire(buffer, "error");
      fire(buffer, "updateend");
      if (s.state === "open") b.source.endOfStream("decode");
      return;
    }
    fire(buffer, "update");
    fire(buffer, "updateend");
  };
  setTimeout(check, 0);
}
class SourceBuffer extends EventTarget {
  constructor(token, source, stream, type) {
    if (token !== sourceToken) illegal();
    super();
    Object.assign(extra(this), { source, stream, type, updating: false, offset: 0, mode: "segments",
      windowStart: 0, windowEnd: Infinity, removed: false, token: null });
  }
  get mode() { return extra(this).mode; }
  set mode(v) {
    v = str(v);
    if (v !== "segments" && v !== "sequence") throw new TypeError("The mode is not segments or sequence");
    bufferUsable(this).mode = v;
  }
  get updating() { return extra(this).updating; }
  get buffered() {
    const b = extra(this), s = extra(b.source);
    if (b.removed) throw domError("InvalidStateError", "The SourceBuffer was removed");
    return makeTimeRanges(s.element ? rangesOf(s.element, b.stream) : []);
  }
  get timestampOffset() { return extra(this).offset; }
  set timestampOffset(v) { v = Number(v); bufferUsable(this).offset = isFinite(v) ? v : 0; }
  get appendWindowStart() { return extra(this).windowStart; }
  set appendWindowStart(v) { bufferUsable(this).windowStart = Number(v); }
  get appendWindowEnd() { return extra(this).windowEnd; }
  set appendWindowEnd(v) { bufferUsable(this).windowEnd = Number(v); }
  get audioTracks() { return []; }
  get videoTracks() { return []; }
  get textTracks() { return []; }
  appendBuffer(data) {
    const b = bufferUsable(this), s = extra(b.source);
    let buffer;
    if (data instanceof ArrayBuffer) buffer = data.slice(0);
    else if (ArrayBuffer.isView(data)) buffer = data.buffer.slice(data.byteOffset, data.byteOffset + data.byteLength);
    else throw new TypeError("appendBuffer takes an ArrayBuffer or a view of one");
    if (s.element.error) throw domError("InvalidStateError", "The media element has an error");
    if (s.state === "ended") { s.state = "open"; setTimeout(() => fire(b.source, "sourceopen"), 0); }
    const id = n.video(handle(s.element), VIDEO.DATA, b.stream, Math.round(b.offset * 1000), buffer);
    if (!id) throw domError("QuotaExceededError", "The media has no room for more data");
    awaitBuffer(this, id);
  }
  appendBufferAsync(data) { return new Promise((resolve, reject) => { this.appendBuffer(data); this.addEventListener("updateend", resolve, { once: true }); this.addEventListener("error", reject, { once: true }); }); }
  abort() {
    const b = extra(this), s = extra(b.source);
    if (b.removed || s.state !== "open") throw domError("InvalidStateError", "The MediaSource is not open");
    if (b.updating) { b.updating = false; b.token = {}; fire(this, "abort"); fire(this, "updateend"); }
    n.video(handle(s.element), VIDEO.ABORT, b.stream);
    b.windowStart = 0;
    b.windowEnd = Infinity;
  }
  remove(start, end) {
    const b = bufferUsable(this), s = extra(b.source);
    start = Number(start); end = Number(end);
    if (!(start >= 0) || !(end > start)) throw new TypeError("The range is not valid");
    if (s.state === "ended") { s.state = "open"; setTimeout(() => fire(b.source, "sourceopen"), 0); }
    const id = n.video(handle(s.element), VIDEO.REMOVE, b.stream, Math.round(start * 1000),
      isFinite(end) ? Math.min(0x7FFFFFFF, Math.round(end * 1000)) : 0x7FFFFFFF);
    awaitBuffer(this, id);
  }
  changeType(type) {
    if (!mediaTypeSupported(type)) throw domError("NotSupportedError", "The type " + type + " is not supported");
    bufferUsable(this).type = str(type);
  }
}
defineHandlers(SourceBuffer.prototype, ["updatestart", "update", "updateend", "error", "abort"]);
const qualityToken = {};
class VideoPlaybackQuality {
  #time; #total; #dropped;
  constructor(total, dropped, token) {
    if (token !== qualityToken) illegal();
    this.#time = performance.now(); this.#total = total; this.#dropped = dropped;
  }
  get creationTime() { return this.#time; }
  get totalVideoFrames() { return this.#total; }
  get droppedVideoFrames() { return this.#dropped; }
  get corruptedVideoFrames() { return 0; }
  get totalFrameDelay() { return 0; }
}
defineGlobal("VideoPlaybackQuality", VideoPlaybackQuality);
htmlClass("HTMLMediaElement", [], HTMLElement, media);
htmlClass("HTMLVideoElement", ["video"], htmlClasses.HTMLMediaElement, P => class extends P {
  get videoWidth() { return player(this).opened ? n.videoGet(handle(this), VIDEO_GET.WIDTH) : 0; }
  get videoHeight() { return player(this).opened ? n.videoGet(handle(this), VIDEO_GET.HEIGHT) : 0; }
  getVideoPlaybackQuality() {
    const opened = player(this).opened, h = handle(this);
    return new VideoPlaybackQuality(opened ? n.videoGet(h, VIDEO_GET.DECODED) : 0, opened ? n.videoGet(h, VIDEO_GET.DROPPED) : 0, qualityToken);
  }
});
for (const [name, value] of [["NETWORK_EMPTY", 0], ["NETWORK_IDLE", 1], ["NETWORK_LOADING", 2], ["NETWORK_NO_SOURCE", 3],
  ["HAVE_NOTHING", 0], ["HAVE_METADATA", 1], ["HAVE_CURRENT_DATA", 2], ["HAVE_FUTURE_DATA", 3], ["HAVE_ENOUGH_DATA", 4]]) {
  defineProperty(htmlClasses.HTMLMediaElement, name, { value, enumerable: true });
  defineProperty(htmlClasses.HTMLMediaElement.prototype, name, { value, enumerable: true });
}

htmlClass("HTMLAudioElement", ["audio"], htmlClasses.HTMLMediaElement);
for (const C of [htmlClasses.HTMLVideoElement, htmlClasses.HTMLAudioElement])
  reflect(C, [["src", "src", "u"], ["poster", "poster", "u"], ["autoplay", "autoplay", "b"], ["controls", "controls", "b"],
    ["loop", "loop", "b"], ["preload"], ["crossOrigin", "crossorigin"], ["playsInline", "playsinline", "b"], ["width", "width", "i"], ["height", "height", "i"]]);
htmlClass("HTMLTrackElement", ["track"]);
htmlClass("HTMLTableElement", ["table"], HTMLElement, P => class extends P {
  get rows() { return makeList(HTMLCollection.prototype, () => descendants(handle(this), x => n.name(x) === "tr").filter(r => r.closest("table") === this)); }
  get tBodies() { return makeList(HTMLCollection.prototype, () => childElementsOf(handle(this)).filter(e => e.localName === "tbody")); }
  get tHead() { return childElementsOf(handle(this)).find(e => e.localName === "thead") ?? null; }
  get tFoot() { return childElementsOf(handle(this)).find(e => e.localName === "tfoot") ?? null; }
  get caption() { return childElementsOf(handle(this)).find(e => e.localName === "caption") ?? null; }
  createTBody() { const b = document.createElement("tbody"); this.appendChild(b); return b; }
  createTHead() { return this.tHead || this.insertBefore(document.createElement("thead"), this.firstChild); }
  createTFoot() { return this.tFoot || this.appendChild(document.createElement("tfoot")); }
  createCaption() { return this.caption || this.insertBefore(document.createElement("caption"), this.firstChild); }
  deleteTHead() { const t = this.tHead; if (t) t.remove(); }
  deleteTFoot() { const t = this.tFoot; if (t) t.remove(); }
  deleteCaption() { const t = this.caption; if (t) t.remove(); }
  insertRow(i = -1) {
    const rows = [...this.rows], row = document.createElement("tr");
    if (i === -1 || i === rows.length) { (rows.length ? rows[rows.length - 1].parentNode : this.tBodies[0] || this.createTBody()).appendChild(row); }
    else if (i >= 0 && i < rows.length) rows[i].parentNode.insertBefore(row, rows[i]);
    else throw domError("IndexSizeError", "The index is out of range");
    return row;
  }
  deleteRow(i) { const rows = [...this.rows]; const row = rows[i === -1 ? rows.length - 1 : i]; if (row) row.remove(); }
});
reflect(htmlClasses.HTMLTableElement, [["border"], ["cellPadding", "cellpadding"], ["cellSpacing", "cellspacing"], ["width"], ["align"], ["bgColor", "bgcolor"], ["summary"], ["frame"], ["rules"]]);
htmlClass("HTMLTableSectionElement", ["thead", "tbody", "tfoot"], HTMLElement, P => class extends P {
  get rows() { return makeList(HTMLCollection.prototype, () => childElementsOf(handle(this)).filter(e => e.localName === "tr")); }
  insertRow(i = -1) { const row = document.createElement("tr"); const rows = [...this.rows]; insert(this, row, i === -1 || i >= rows.length ? null : rows[i]); return row; }
  deleteRow(i) { const rows = [...this.rows]; const row = rows[i === -1 ? rows.length - 1 : i]; if (row) row.remove(); }
});
htmlClass("HTMLTableRowElement", ["tr"], HTMLElement, P => class extends P {
  get cells() { return makeList(HTMLCollection.prototype, () => childElementsOf(handle(this)).filter(e => e.localName === "td" || e.localName === "th")); }
  get rowIndex() { const t = this.closest("table"); return t ? [...t.rows].indexOf(this) : -1; }
  get sectionRowIndex() { const p = this.parentElement; return p ? childElementsOf(handle(p)).filter(e => e.localName === "tr").indexOf(this) : -1; }
  insertCell(i = -1) { const cell = document.createElement("td"); const cells = [...this.cells]; insert(this, cell, i === -1 || i >= cells.length ? null : cells[i]); return cell; }
  deleteCell(i) { const cells = [...this.cells]; const c = cells[i === -1 ? cells.length - 1 : i]; if (c) c.remove(); }
});
reflect(htmlClasses.HTMLTableRowElement, [["align"], ["vAlign", "valign"], ["bgColor", "bgcolor"]]);
htmlClass("HTMLTableCellElement", ["td", "th"], HTMLElement, P => class extends P {
  get cellIndex() { const p = this.parentElement; return p ? childElementsOf(handle(p)).filter(e => e.localName === "td" || e.localName === "th").indexOf(this) : -1; }
});
reflect(htmlClasses.HTMLTableCellElement, [["colSpan", "colspan", "i", 1], ["rowSpan", "rowspan", "i", 1], ["headers"],
  ["scope"], ["abbr"], ["align"], ["vAlign", "valign"], ["width"], ["height"], ["noWrap", "nowrap", "b"], ["bgColor", "bgcolor"]]);
htmlClass("HTMLTableCaptionElement", ["caption"]);
htmlClass("HTMLTableColElement", ["col", "colgroup"]); reflect(htmlClasses.HTMLTableColElement, [["span", "span", "i", 1], ["width"]]);
htmlClass("HTMLDetailsElement", ["details"], HTMLElement, P => class extends P {
  get open() { return this.hasAttribute("open"); }
  set open(v) {
    if (this.open === !!v) return;
    this.toggleAttribute("open", !!v);
    setTimeout(() => fire(this, "toggle", {}), 0);
  }
});
reflect(htmlClasses.HTMLDetailsElement, [["name"]]);
htmlClass("HTMLDialogElement", ["dialog"], HTMLElement, P => class extends P {
  get open() { return this.hasAttribute("open"); }
  set open(v) { this.toggleAttribute("open", !!v); }
  show() { this.open = true; }
  showModal() { this.open = true; }
  close(value) { if (!this.open) return; if (value !== undefined) extra(this).returnValue = str(value); this.open = false; fire(this, "close", {}); }
  requestClose(value) { if (fire(this, "cancel", { cancelable: true })) this.close(value); }
  get returnValue() { return extra(this).returnValue || ""; }
  set returnValue(v) { extra(this).returnValue = str(v); }
});
htmlClass("HTMLSlotElement", ["slot"], HTMLElement, P => class extends P {
  assignedNodes(options) {
    const x = handle(this);
    if (!(options && options.flatten)) return n.shadow(3, x).map(wrap);
    const out = [];
    if (slotInShadow(x)) flattenSlot(x, out, 0);
    return out;
  }
  assignedElements(options) { return this.assignedNodes(options).filter(e => isElement(handle(e))); }
  assign(...nodes) {
    const x = handle(this);
    n.shadow(5, x, 0);
    for (const node of nodes) {
      const y = node && handles.get(node);
      if (y === undefined || (nodeKind(y) !== T_ELEMENT && nodeKind(y) !== T_TEXT))
        throw new TypeError("Failed to execute 'assign' on 'HTMLSlotElement': The provided value is not of type '(Element or Text)'.");
      n.shadow(5, x, y);
    }
    slotsChanged(x);
  }
});
reflect(htmlClasses.HTMLSlotElement, [["name"]]);
htmlClass("HTMLDataElement", ["data"]); reflect(htmlClasses.HTMLDataElement, [["value"]]);
htmlClass("HTMLTimeElement", ["time"]); reflect(htmlClasses.HTMLTimeElement, [["dateTime", "datetime"]]);
htmlClass("HTMLModElement", ["ins", "del"]); reflect(htmlClasses.HTMLModElement, [["cite", "cite", "u"], ["dateTime", "datetime"]]);
htmlClass("HTMLFontElement", ["font"]); reflect(htmlClasses.HTMLFontElement, [["color"], ["face"], ["size"]]);
htmlClass("HTMLMarqueeElement", ["marquee"], HTMLElement, P => class extends P { start() { } stop() { } });
htmlClass("HTMLFrameSetElement", ["frameset"]); htmlClass("HTMLFrameElement", ["frame"]);

class SVGElement extends Element {
  get style() { return styleOf(this); }
  set style(v) { this.setAttribute("style", v); }
  get dataset() { return Object.getOwnPropertyDescriptor(HTMLElement.prototype, "dataset").get.call(this); }
  get ownerSVGElement() { const s = this.parentElement && this.parentElement.closest("svg"); return s; }
  get viewportElement() { return this.ownerSVGElement; }
  get className() { const e = this; return { get baseVal() { return e.getAttribute("class") ?? ""; }, set baseVal(v) { e.setAttribute("class", v); }, get animVal() { return e.getAttribute("class") ?? ""; } }; }
  set className(v) { this.setAttribute("class", v); }
  get tabIndex() { return -1; }
  focus() { }
  blur() { }
  getBBox() { const g = geometry(this); return new DOMRect(0, 0, g ? g[2] : 0, g ? g[3] : 0); }
  getCTM() { return null; }
  getScreenCTM() { return null; }
}
defineHandlers(SVGElement.prototype, commonEvents);
class SVGGraphicsElement extends SVGElement { }
class SVGSVGElement extends SVGGraphicsElement {
  createSVGPoint() { return { x: 0, y: 0, matrixTransform() { return this; } }; }
  createSVGMatrix() { return { a: 1, b: 0, c: 0, d: 1, e: 0, f: 0 }; }
  get width() { return { baseVal: { value: this.getBoundingClientRect().width } }; }
  get height() { return { baseVal: { value: this.getBoundingClientRect().height } }; }
}
class MathMLElement extends Element {
  get style() { return styleOf(this); }
}
const mathNames = new Set(["math", "mi", "mn", "mo", "ms", "mtext", "mrow", "mfrac", "msqrt", "mroot", "msub", "msup", "msubsup", "mover", "munder", "munderover", "mtable", "mtr", "mtd", "mspace", "mstyle", "semantics", "annotation"]);

/* Custom elements */

// Definitions by name and by class: the class, the callbacks taken when it was defined, the
// attributes it observes, and the elements being upgraded
const customRegistry = new Map();
const customByClass = new Map();
const customWaiting = new Map();
// "custom" once the constructor ran, "failed" when it threw; elements without a state may
// still be upgraded
const customState = new WeakMap();
const templateContents = new Set(); // handles of the contents of templates
const constructedMark = {};

function customDefinitionOf(e) {
  const x = handle(e);
  if (!isHTML(x)) return null;
  return customRegistry.get(n.name(x)) || null;
}

function customCall(e, name, ...args) {
  const definition = customDefinitionOf(e);
  const f = definition && definition.callbacks[name];
  if (typeof f === "function") try { f.apply(e, args); } catch (error) { report(error); }
}

// Runs the constructor of the definition on an element that exists already
function upgrade(e, definition) {
  const state = customState.get(e);
  if (state === "custom" || state === "failed") return;
  definition.stack.push(e);
  Object.setPrototypeOf(e, definition.C.prototype);
  try {
    const result = Reflect.construct(definition.C, []);
    if (result !== e) throw domError("InvalidStateError", "The constructor of a custom element returned another object");
    customState.set(e, "custom");
    n.shadow(6, handle(e));
  } catch (error) {
    customState.set(e, "failed");
    report(error);
  } finally { definition.stack.pop(); }
  if (customState.get(e) !== "custom") return;
  for (const name of definition.observed) {
    const value = e.getAttribute(name);
    if (value !== null) customCall(e, "attributeChangedCallback", name, null, value, null);
  }
  if (connected(handle(e))) customCall(e, "connectedCallback");
}

function tryUpgrade(e) {
  if (customState.has(e)) return;
  const definition = customDefinitionOf(e);
  if (definition) upgrade(e, definition);
}

// The elements under x, in order, that are defined but have not run their constructors
function upgradeAll(x) {
  if (!x || !customRegistry.size) return;
  for (const c of n.dashed(x)) {
    if (!customRegistry.has(n.name(c))) continue;
    const e = wrap(c);
    if (!customState.has(e)) tryUpgrade(e);
  }
}
// Inside a template, or the content of one
function insideTemplate(x) {
  for (let p = n.parent(x); p; p = n.parent(p)) if (isHTML(p) && n.name(p) === "template") return true;
  let top = x;
  for (let p = n.parent(top); p; p = n.parent(p)) top = p;
  return templateContents.has(top);
}

class CustomElementRegistry {
  constructor() { illegal(); }
  define(name, C, options) {
    name = str(name);
    if (!/^[a-z][a-z0-9._\-\u00B7-\uFFFF]*-[a-z0-9._\-\u00B7-\uFFFF]*$/.test(name) ||
        ["annotation-xml", "color-profile", "font-face", "font-face-src", "font-face-uri", "font-face-format",
          "font-face-name", "missing-glyph"].includes(name))
      throw domError("SyntaxError", `'${name}' is not a valid custom element name`);
    if (customRegistry.has(name)) throw domError("NotSupportedError", `'${name}' has already been defined`);
    if (typeof C !== "function") throw new TypeError("The constructor is not a function");
    if (customByClass.has(C)) throw domError("NotSupportedError", "The constructor has already been used for another element");
    if (options && options.extends) return; // customized built-in elements are not supported
    const prototype = C.prototype;
    if (prototype === null || (typeof prototype !== "object" && typeof prototype !== "function"))
      throw new TypeError("The prototype of the constructor is not an object");
    const callbacks = {};
    for (const f of ["connectedCallback", "disconnectedCallback", "adoptedCallback", "attributeChangedCallback"]) {
      const v = prototype[f];
      if (v !== undefined && typeof v !== "function") throw new TypeError(`${f} is not a function`);
      callbacks[f] = v;
    }
    let observed = [];
    if (callbacks.attributeChangedCallback) {
      const list = C.observedAttributes;
      if (list !== undefined) observed = Array.from(list, String);
    }
    const definition = { name, C, callbacks, observed: new Set(observed), stack: [] };
    customRegistry.set(name, definition);
    customByClass.set(C, definition);
    // Elements of the document with this name are upgraded, in document order
    for (const x of n.dashed(documentHandle)) {
      if (n.name(x) !== name) continue;
      const e = wrap(x);
      if (!customState.has(e) && customDefinitionOf(e) === definition) upgrade(e, definition);
    }
    const waiting = customWaiting.get(name);
    if (waiting) { waiting.resolve(C); customWaiting.delete(name); }
  }
  get(name) { const d = customRegistry.get(str(name)); return d ? d.C : undefined; }
  getName(C) { const d = customByClass.get(C); return d ? d.name : null; }
  whenDefined(name) {
    name = str(name);
    if (!/^[a-z][a-z0-9._\-\u00B7-\uFFFF]*-[a-z0-9._\-\u00B7-\uFFFF]*$/.test(name))
      return Promise.reject(domError("SyntaxError", `'${name}' is not a valid custom element name`));
    const d = customRegistry.get(name);
    if (d) return Promise.resolve(d.C);
    let w = customWaiting.get(name);
    if (!w) { w = Promise.withResolvers(); customWaiting.set(name, w); }
    return w.promise;
  }
  upgrade(root) { upgradeAll(handle(root)); }
}

/* Documents */

const documentState = { readyState: "loading", title: null, written: null };

function documentBase() {
  const base = n.byTag(documentHandle, "base", true).map(wrap).find(b => b.hasAttribute("href"));
  if (base) { try { return new URL(base.getAttribute("href"), n.address()).href; } catch (e) { } }
  return n.address();
}

class Document extends Node {
  constructor() { return wrap(n.parseDocument("")); }
  get documentElement() { for (let c = n.first(handle(this)); c; c = n.next(c)) if (isElement(c)) return wrap(c); return null; }
  get head() { const html = this.documentElement; return html ? childElementsOf(handle(html)).find(e => e.localName === "head") ?? null : null; }
  get body() {
    const html = this.documentElement;
    if (html) for (let c = n.first(handle(html)); c; c = n.next(c))
      if (isElement(c)) { const name = n.name(c); if (name === "body" || name === "frameset") return wrap(c); }
    return null;
  }
  set body(v) { const old = this.body; if (old) old.replaceWith(v); else if (this.documentElement) this.documentElement.appendChild(v); }
  get title() { const t = n.byTag(handle(this), "title", false); return t ? n.text(t).replace(/[ \t\n\f\r]+/g, " ").trim() : ""; }
  set title(v) {
    let t = wrap(n.byTag(handle(this), "title", false));
    if (!t) { const head = this.head; if (!head) return; t = this.createElement("title"); head.appendChild(t); }
    t.textContent = v;
  }
  get URL() { return handle(this) === documentHandle ? n.address() : "about:blank"; }
  get documentURI() { return this.URL; }
  get baseURI() { return documentBase(); }
  get domain() { try { return new URL(n.address()).hostname; } catch (e) { return ""; } }
  set domain(v) { }
  get referrer() { return handle(this) === documentHandle ? n.referrer() : ""; }
  get cookie() { return cookies.get(); }
  set cookie(v) { cookies.set(str(v)); }
  get lastModified() {
    const d = new Date(), two = v => String(v).padStart(2, "0");
    return `${two(d.getMonth() + 1)}/${two(d.getDate())}/${d.getFullYear()} ${two(d.getHours())}:${two(d.getMinutes())}:${two(d.getSeconds())}`;
  }
  get readyState() { return handle(this) === documentHandle ? documentState.readyState : "complete"; }
  get characterSet() { return "UTF-8"; }
  get charset() { return "UTF-8"; }
  get inputEncoding() { return "UTF-8"; }
  get contentType() { return "text/html"; }
  get compatMode() { return "CSS1Compat"; }
  get designMode() { return "off"; }
  set designMode(v) { }
  get dir() { const html = this.documentElement; return html ? html.dir : ""; }
  set dir(v) { const html = this.documentElement; if (html) html.dir = v; }
  get hidden() { return false; }
  get visibilityState() { return "visible"; }
  get webkitVisibilityState() { return "visible"; }
  get prerendering() { return false; }
  get wasDiscarded() { return false; }
  get activeElement() { const f = n.focused(); return f && connected(f) ? retarget(wrap(f), this) : this.body; }
  hasFocus() { return true; }
  get forms() { return makeList(HTMLCollection.prototype, () => n.byTag(handle(this), "form", true).map(wrap)); }
  get images() { return makeList(HTMLCollection.prototype, () => n.byTag(handle(this), "img", true).map(wrap)); }
  get links() { return makeList(HTMLCollection.prototype, () => n.query(handle(this), "a[href], area[href]", true).map(wrap)); }
  get anchors() { return makeList(HTMLCollection.prototype, () => n.query(handle(this), "a[name]", true).map(wrap)); }
  get scripts() { return makeList(HTMLCollection.prototype, () => n.byTag(handle(this), "script", true).map(wrap)); }
  get embeds() { return makeList(HTMLCollection.prototype, () => n.byTag(handle(this), "embed", true).map(wrap)); }
  get plugins() { return this.embeds; }
  get styleSheets() {
    const doc = handle(this);
    const extraOf = extra(this);
    return extraOf.styleSheets ??= liveList(StyleSheetList.prototype, () =>
      n.query(doc, "style, link[rel~=stylesheet]", true).map(wrap).filter(e => e.sheet).map(e => e.sheet));
  }
  get adoptedStyleSheets() { return handle(this) === documentHandle ? adopted.slice() : []; }
  set adoptedStyleSheets(v) {
    if (handle(this) !== documentHandle) return;
    adopted = adoptList(v);
    adoptedChanged(null);
  }
  get defaultView() { return handle(this) === documentHandle ? G : null; }
  get location() { return handle(this) === documentHandle ? location : null; }
  set location(v) { location.href = v; }
  get currentScript() { return wrap(n.current()); }
  get doctype() { const d = Object.create(DocumentType.prototype); return d; }
  get implementation() { return implementation; }
  get scrollingElement() { return this.documentElement; }
  get fullscreenElement() { return null; }
  get fullscreenEnabled() { return false; }
  get pictureInPictureEnabled() { return false; }
  get pointerLockElement() { return null; }
  get fonts() { return fonts; }
  get timeline() { return documentTimeline; }
  get rootElement() { return null; }
  getElementById(id) { return wrap(n.byId(handle(this), str(id))); }
  getElementsByName(name) { const x = handle(this), wanted = str(name); return makeList(NodeList.prototype, () => descendants(x, e => n.attr(e, "name") === wanted)); }
  createElement(name, options) {
    name = str(name);
    checkName(name);
    const lower = name.toLowerCase();
    const definition = options && options.is ? null : customRegistry.get(lower);
    if (definition && this === document) {
      try {
        const e = new definition.C();
        if (handle(e) && n.name(handle(e)) === lower && !n.parent(handle(e))) return e;
        throw domError("NotSupportedError", "The constructor of a custom element made something else");
      } catch (error) {
        report(error);
        const e = wrap(n.create(T_ELEMENT, lower, false));
        customState.set(e, "failed");
        return e;
      }
    }
    const e = wrap(n.create(T_ELEMENT, lower, false));
    extra(e).document = handle(this);
    if (options && options.is) e.setAttribute("is", options.is);
    return e;
  }
  createElementNS(ns, name) {
    name = str(name).replace(/^[^:]*:/, "");
    if (ns === HTML_NS || ns === null || ns === undefined) return this.createElement(name);
    const e = wrap(n.create(T_ELEMENT, name, true));
    extra(e).document = handle(this);
    return e;
  }
  createTextNode(text) { const t = wrap(n.create(T_TEXT, str(text))); extra(t).document = handle(this); return t; }
  createComment(text) { return wrap(n.create(T_COMMENT, str(text))); }
  createCDATASection(text) { return this.createTextNode(text); }
  createProcessingInstruction(target, data) { return this.createComment(`?${target} ${data}?`); }
  createDocumentFragment() { return wrap(n.create(T_FRAGMENT, "")); }
  createAttribute(name) { return attrNode(null, str(name).toLowerCase(), ""); }
  createAttributeNS(ns, name) { return this.createAttribute(name); }
  createEvent(kind) {
    const classes = { event: Event, events: Event, htmlevents: Event, customevent: CustomEvent, uievent: UIEvent,
      uievents: UIEvent, mouseevent: MouseEvent, mouseevents: MouseEvent, keyboardevent: KeyboardEvent,
      keyevents: KeyboardEvent, focusevent: FocusEvent, messageevent: MessageEvent, hashchangeevent: HashChangeEvent,
      errorevent: ErrorEvent, storageevent: StorageEvent, compositionevent: CompositionEvent,
      pointerevent: PointerEvent, wheelevent: WheelEvent, inputevent: InputEvent, popstateevent: PopStateEvent,
      progressevent: ProgressEvent, dragevent: DragEvent, svgevents: Event, beforeunloadevent: BeforeUnloadEvent };
    const C = classes[str(kind).toLowerCase()];
    if (!C) throw domError("NotSupportedError", `'${kind}' is not a supported event interface`);
    const e = new C("");
    state(e).initialized = false;
    return e;
  }
  createRange() { return new Range(); }
  createTreeWalker(root, show = 0xFFFFFFFF, filter = null) { return new TreeWalker(root, show, filter); }
  createNodeIterator(root, show = 0xFFFFFFFF, filter = null) { return new NodeIterator(root, show, filter); }
  importNode(node, deep = false) {
    const copy = node.cloneNode(deep);
    if (customRegistry.size && this === document) upgradeAll(handle(copy));
    return copy;
  }
  adoptNode(node) { if (node.parentNode) remove(node); return node; }
  elementFromPoint(x, y) { return retarget(wrap(n.hit(x | 0, y | 0)), this); }
  elementsFromPoint(x, y) { const out = []; for (let e = this.elementFromPoint(x, y); e; e = e.parentElement) out.push(e); return out; }
  caretRangeFromPoint() { return null; }
  caretPositionFromPoint() { return null; }
  getSelection() { return selection; }
  write(...parts) { if (this === document) documentWrite(parts.join("")); else frameWrite(this, parts.join("")); }
  writeln(...parts) { this.write(parts.join("") + "\n"); }
  open() { if (this !== document) frameOpen(this); return this; }
  close() { if (this !== document) frameClose(this); }
  execCommand() { return false; }
  queryCommandSupported() { return false; }
  queryCommandEnabled() { return false; }
  queryCommandState() { return false; }
  queryCommandValue() { return ""; }
  exitFullscreen() { return Promise.resolve(); }
  exitPointerLock() { }
  hasStorageAccess() { return Promise.resolve(true); }
  requestStorageAccess() { return Promise.resolve(); }
  startViewTransition(callback) {
    const done = Promise.resolve(typeof callback === "function" ? callback() : undefined);
    return { finished: done, ready: done, updateCallbackDone: done, skipTransition() { } };
  }
  getAnimations() { return animationsOf(null, false); }
  // document.all: the elements of the document, falsy and of typeof "undefined" as in browsers,
  // which scripts use to tell "no value" from it
  get all() {
    let all = extra(this).all;
    if (!all) {
      const x = handle(this);
      all = extra(this).all = n.undetectable(makeList(HTMLAllCollection.prototype, () => n.byTag(x, "*", true).map(wrap)));
    }
    return all;
  }
}
mixin(Document.prototype, parentNode);
defineHandlers(Document.prototype, [...commonEvents, "readystatechange", "visibilitychange", "DOMContentLoaded", "pointerlockchange", "fullscreenchange"]);
class HTMLDocument extends Document { }
class XMLDocument extends Document { }

const implementation = {
  createHTMLDocument(title) {
    const d = wrap(n.parseDocument(title === undefined ? "" : "<title>" + str(title).replace(/[&<]/g, c => c === "&" ? "&amp;" : "&lt;") + "</title>"));
    return d;
  },
  createDocument() { return wrap(n.parseDocument("")); },
  createDocumentType(name) { return Object.create(DocumentType.prototype); },
  hasFeature() { return true; },
};

// document.write while the page loads puts the HTML after the script that writes it.
// write in the document of a frame without an address: what open began replaces its tree as it
// comes, and close ends it with the frame's load event. Its scripts do not run.
function frameOpen(doc) {
  const e = extra(doc);
  e.written = "";
  for (let c = doc.firstChild; c; c = doc.firstChild) doc.removeChild(c);
}
function frameWrite(doc, html) {
  const e = extra(doc);
  if (e.written === undefined) frameOpen(doc);
  e.written += html;
  const parsed = parsedInert(n.parseDocument(e.written));
  const fresh = parsed.documentElement;
  if (!fresh) return;
  for (let c = doc.firstChild; c; c = doc.firstChild) doc.removeChild(c);
  doc.appendChild(fresh);
}
function frameClose(doc) {
  const e = extra(doc);
  if (e.written === undefined) return;
  e.written = undefined;
  const frame = frameOfDocument.get(doc);
  if (frame) setTimeout(() => fire(frame, "load", {}), 0);
}

function documentWrite(html) {
  const script = wrap(n.current());
  const parent = script && script.parentNode ? script.parentNode : document.body;
  if (!parent) return;
  const fragment = wrap(n.parse(isElement(handle(parent)) ? handle(parent) : 0, html));
  let before = null;
  if (script && script.parentNode === parent) {
    const e = extra(script);
    before = e.writeAfter !== undefined ? e.writeAfter : script.nextSibling;
    const last = fragment.lastChild;
    insert(parent, fragment, before);
    e.writeAfter = last ? last.nextSibling : before;
  } else insert(parent, fragment, null);
}

class Range {
  constructor() { Object.assign(extra(this), { start: [document, 0], end: [document, 0] }); }
  get startContainer() { return extra(this).start[0]; }
  get startOffset() { return extra(this).start[1]; }
  get endContainer() { return extra(this).end[0]; }
  get endOffset() { return extra(this).end[1]; }
  get collapsed() { const e = extra(this); return e.start[0] === e.end[0] && e.start[1] === e.end[1]; }
  get commonAncestorContainer() { return extra(this).start[0]; }
  setStart(node, offset) { extra(this).start = [node, offset]; }
  setEnd(node, offset) { extra(this).end = [node, offset]; }
  setStartBefore(node) { this.setStart(node.parentNode, 0); }
  setStartAfter(node) { this.setStart(node.parentNode, 0); }
  setEndBefore(node) { this.setEnd(node.parentNode, 0); }
  setEndAfter(node) { this.setEnd(node.parentNode, 0); }
  selectNode(node) { this.setStart(node, 0); this.setEnd(node, 0); }
  selectNodeContents(node) { this.setStart(node, 0); this.setEnd(node, node.childNodes.length); }
  collapse(toStart) { const e = extra(this); if (toStart) e.end = e.start.slice(); else e.start = e.end.slice(); }
  cloneRange() { const r = new Range(); Object.assign(extra(r), { start: extra(this).start.slice(), end: extra(this).end.slice() }); return r; }
  detach() { }
  deleteContents() { }
  extractContents() { return document.createDocumentFragment(); }
  cloneContents() { return document.createDocumentFragment(); }
  insertNode(node) { const [c, o] = extra(this).start; if (c.nodeType === 1 || c.nodeType === 11) insert(c, node, c.childNodes[o] || null); }
  surroundContents(node) { this.insertNode(node); }
  createContextualFragment(html) { const c = extra(this).start[0]; return wrap(n.parse(c && c.nodeType === 1 ? handle(c) : 0, str(html))); }
  getBoundingClientRect() { const c = extra(this).start[0]; return c && c.getBoundingClientRect ? c.getBoundingClientRect() : new DOMRect(); }
  getClientRects() { return []; }
  toString() { return ""; }
  compareBoundaryPoints() { return 0; }
  comparePoint() { return 0; }
  isPointInRange() { return false; }
  intersectsNode() { return false; }
}
for (const [name, value] of [["START_TO_START", 0], ["START_TO_END", 1], ["END_TO_END", 2], ["END_TO_START", 3]]) defineProperty(Range, name, { value });
class StaticRange extends Range { }
const selection = {
  rangeCount: 0, isCollapsed: true, type: "None", anchorNode: null, anchorOffset: 0, focusNode: null, focusOffset: 0,
  addRange() { }, removeAllRanges() { }, removeRange() { }, empty() { }, collapse() { }, collapseToStart() { },
  collapseToEnd() { }, extend() { }, selectAllChildren() { }, setBaseAndExtent() { }, deleteFromDocument() { },
  containsNode() { return false; }, getRangeAt() { throw domError("IndexSizeError", "There is no range"); },
  modify() { }, toString() { return ""; },
};

class NodeFilter { }
for (const [name, value] of Object.entries({ FILTER_ACCEPT: 1, FILTER_REJECT: 2, FILTER_SKIP: 3, SHOW_ALL: 0xFFFFFFFF,
  SHOW_ELEMENT: 1, SHOW_ATTRIBUTE: 2, SHOW_TEXT: 4, SHOW_CDATA_SECTION: 8, SHOW_PROCESSING_INSTRUCTION: 64,
  SHOW_COMMENT: 128, SHOW_DOCUMENT: 256, SHOW_DOCUMENT_TYPE: 512, SHOW_DOCUMENT_FRAGMENT: 1024 })) defineProperty(NodeFilter, name, { value });
function filterNode(walker, node) {
  const e = extra(walker);
  if (!((e.show >>> (node.nodeType - 1)) & 1)) return 3;
  const f = e.filter;
  if (!f) return 1;
  return typeof f === "function" ? f(node) : f.acceptNode(node);
}
function following(node, root) {
  if (node.firstChild) return node.firstChild;
  for (let x = node; x && x !== root; x = x.parentNode) if (x.nextSibling) return x.nextSibling;
  return null;
}
function preceding(node, root) {
  if (node === root) return null;
  let p = node.previousSibling;
  if (!p) return node.parentNode;
  while (p.lastChild) p = p.lastChild;
  return p;
}
class TreeWalker {
  constructor(root, show, filter) { if (!(root instanceof Node)) illegal(); Object.assign(extra(this), { root, show: show >>> 0, filter }); this.currentNode = root; }
  get root() { return extra(this).root; }
  get whatToShow() { return extra(this).show; }
  get filter() { return extra(this).filter; }
  nextNode() { for (let x = following(this.currentNode, this.root); x; x = following(x, this.root)) if (filterNode(this, x) === 1) return this.currentNode = x; return null; }
  previousNode() { for (let x = preceding(this.currentNode, this.root); x; x = preceding(x, this.root)) if (filterNode(this, x) === 1) return this.currentNode = x; return null; }
  parentNode() { for (let x = this.currentNode; x && x !== this.root;) { x = x.parentNode; if (x && filterNode(this, x) === 1) return this.currentNode = x; } return null; }
  firstChild() { for (let x = this.currentNode.firstChild; x; x = x.nextSibling) if (filterNode(this, x) === 1) return this.currentNode = x; return null; }
  lastChild() { for (let x = this.currentNode.lastChild; x; x = x.previousSibling) if (filterNode(this, x) === 1) return this.currentNode = x; return null; }
  nextSibling() { for (let x = this.currentNode.nextSibling; x; x = x.nextSibling) if (filterNode(this, x) === 1) return this.currentNode = x; return null; }
  previousSibling() { for (let x = this.currentNode.previousSibling; x; x = x.previousSibling) if (filterNode(this, x) === 1) return this.currentNode = x; return null; }
}
class NodeIterator {
  constructor(root, show, filter) { if (!(root instanceof Node)) illegal(); Object.assign(extra(this), { root, show: show >>> 0, filter, at: null }); }
  get root() { return extra(this).root; }
  get referenceNode() { return extra(this).at || this.root; }
  get whatToShow() { return extra(this).show; }
  get filter() { return extra(this).filter; }
  nextNode() {
    const e = extra(this);
    for (let x = e.at ? following(e.at, e.root) : e.root; x; x = following(x, e.root)) { e.at = x; if (filterNode(this, x) === 1) return x; }
    return null;
  }
  previousNode() {
    const e = extra(this);
    for (let x = e.at ? preceding(e.at, e.root) : null; x; x = preceding(x, e.root)) { e.at = x; if (filterNode(this, x) === 1) return x; }
    return null;
  }
  detach() { }
}

const fonts = withAccessors(Object.create(EventTarget.prototype), {
  ready: Promise.resolve(), status: "loaded", size: 0,
  check() { return true; }, load() { return Promise.resolve([]); }, add() { }, delete() { return false; }, clear() { },
  forEach() { }, has() { return false }, [Symbol.iterator]() { return [].values(); },
});
fonts.ready = Promise.resolve(fonts);
class FontFace {
  constructor(family, source) { this.family = str(family); this.status = "unloaded"; this.loaded = Promise.resolve(this); }
  load() { this.status = "loaded"; return Promise.resolve(this); }
}

/* Scripts */

function scriptType(element) {
  const type = element.getAttribute("type"), language = element.getAttribute("language");
  if (type === null || type === "") return language === null || language === "" || /^javascript/i.test(language) ? "classic" : "";
  const t = type.trim().toLowerCase().replace(/;.*$/, "");
  if (["application/ecmascript", "application/javascript", "application/x-ecmascript", "application/x-javascript",
    "text/ecmascript", "text/javascript", "text/javascript1.0", "text/javascript1.1", "text/javascript1.2",
    "text/javascript1.3", "text/javascript1.4", "text/javascript1.5", "text/jscript", "text/livescript",
    "text/x-ecmascript", "text/x-javascript"].includes(t)) return "classic";
  if (t === "module") return "module";
  if (t === "importmap") return "importmap";
  return "";
}

function runScript(element, source, name) {
  const saved = n.current();
  n.current(handle(element));
  try {
    const [ok, error] = n.run(source, name, 1);
    if (!ok) report(error);
  } finally { n.current(saved); }
}

// A script that a script inserted: inline ones run at once, external ones when they come.
function prepareScript(element) {
  const e = extra(element);
  if (e.started) return;
  const type = scriptType(element);
  const src = element.getAttribute("src");
  if (type === "importmap") {
    e.started = true;
    if (src !== null) setTimeout(() => fire(element, "error", {}), 0);
    else addImportMap(element.textContent, documentBase());
    return;
  }
  if (type === "module") {
    if (src === null && !element.textContent) return;
    e.started = true;
    moduleScript(src, element.textContent).then(result => executeModule(element, result, src !== null));
    return;
  }
  if (type !== "classic" || element.hasAttribute("nomodule")) return;
  if (src === null && !element.textContent) return;
  e.started = true;
  if (src !== null) {
    let url;
    try { url = new URL(src, documentBase()).href; } catch (error) { url = null; }
    if (!url || !/^(https?|data|file):/i.test(url)) { setTimeout(() => fire(element, "error", {}), 0); return; }
    pendingScripts.add(element);
    n.load(handle(element), url);
    return;
  }
  runScript(element, element.textContent, n.address());
}
const pendingScripts = new Set();

/* Modules. The graph of a module script comes with fetch in CORS mode, like in browsers, each
   module once per address; import maps say what bare specifiers mean. The engine parses,
   links and evaluates them (n.module*). */
const moduleMap = new Map();      // address, with " json" for JSON -> promise of a record
const moduleURLs = new WeakMap(); // record -> the address its imports resolve against
const metaBases = new WeakMap();  // import.meta -> the same
const importMap = { imports: [], scopes: [] };
const fetchFailures = new WeakSet(); // errors of fetching: script elements get error events

function fetchFailure(message) {
  const error = new TypeError(message);
  fetchFailures.add(error);
  return error;
}
// "./x", "../x" and "/x" against the base; else an absolute address, or null
function specifierURL(specifier, base) {
  if (/^(\/|\.\/|\.\.\/)/.test(specifier)) { try { return new URL(specifier, base).href; } catch (e) { return null; } }
  try { return new URL(specifier).href; } catch (e) { return null; }
}
function mapMatch(normalized, asURL, entries) {
  for (const [key, value] of entries) {
    const prefix = key.endsWith("/") && normalized.startsWith(key) &&
      (asURL === null || /^(https?|file|ftp|wss?):/.test(asURL));
    if (key !== normalized && !prefix) continue;
    if (value === null) throw new TypeError(`The import map blocks "${normalized}"`);
    if (key === normalized) return value;
    let url = null;
    try { url = new URL(normalized.slice(key.length), value).href; } catch (e) { }
    if (url === null || !url.startsWith(value)) throw new TypeError(`The import map cannot resolve "${normalized}"`);
    return url;
  }
  return null;
}
function resolveModule(specifier, base) {
  const asURL = specifierURL(specifier, base);
  const normalized = asURL ?? specifier;
  for (const [prefix, entries] of importMap.scopes)
    if (prefix === base || (prefix.endsWith("/") && base.startsWith(prefix))) {
      const url = mapMatch(normalized, asURL, entries);
      if (url !== null) return url;
    }
  const url = mapMatch(normalized, asURL, importMap.imports);
  if (url !== null) return url;
  if (asURL !== null) return asURL;
  throw new TypeError(`Failed to resolve module specifier "${specifier}". Relative references must start with either "/", "./", or "../".`);
}
function specifierMap(object, base) {
  if (typeof object !== "object" || object === null || Array.isArray(object)) throw new TypeError("The imports of an import map must be an object");
  const out = [];
  for (const key of Object.keys(object)) {
    if (key === "") { n.report(2, "An import map has an empty specifier"); continue; }
    const value = object[key];
    let address = typeof value === "string" ? specifierURL(value, base) : null;
    if (address === null) n.report(2, `The import map cannot use the address of "${key}"`);
    else if (key.endsWith("/") && !address.endsWith("/")) {
      n.report(2, `The address of "${key}" in the import map must end with "/"`);
      address = null;
    }
    out.push([specifierURL(key, base) ?? key, address]);
  }
  return out;
}
const byKeyDescending = (a, b) => a[0] < b[0] ? 1 : a[0] > b[0] ? -1 : 0;
// Later maps add what earlier ones did not say
function addImportMap(text, base) {
  try {
    const json = JSON.parse(text);
    if (typeof json !== "object" || json === null || Array.isArray(json)) throw new TypeError("An import map must be a JSON object");
    const imports = json.imports === undefined ? [] : specifierMap(json.imports, base);
    const scopes = [];
    if (json.scopes !== undefined) {
      if (typeof json.scopes !== "object" || json.scopes === null || Array.isArray(json.scopes)) throw new TypeError("The scopes of an import map must be an object");
      for (const key of Object.keys(json.scopes)) {
        let prefix;
        try { prefix = new URL(key, base).href; } catch (e) { n.report(2, `The import map has a bad scope "${key}"`); continue; }
        scopes.push([prefix, specifierMap(json.scopes[key], base)]);
      }
    }
    for (const entry of imports) if (!importMap.imports.some(e => e[0] === entry[0])) importMap.imports.push(entry);
    for (const [prefix, entries] of scopes) {
      const old = importMap.scopes.find(e => e[0] === prefix);
      if (!old) importMap.scopes.push([prefix, entries]);
      else for (const entry of entries) if (!old[1].some(e => e[0] === entry[0])) old[1].push(entry);
    }
    importMap.imports.sort(byKeyDescending);
    importMap.scopes.sort(byKeyDescending);
    for (const scope of importMap.scopes) scope[1].sort(byKeyDescending);
  } catch (error) { report(error); }
}

async function moduleText(url) {
  if (url.startsWith("blob:")) {
    const blob = blobs.get(url);
    if (!blob) throw fetchFailure(`Failed to fetch the module ${url}`);
    return [new TextDecoder().decode(blobBytes(blob)), url];
  }
  let response;
  try { response = await fetch(url, { mode: "cors", credentials: "same-origin" }); }
  catch (e) { throw fetchFailure(`Failed to fetch the module ${url}`); }
  if (!response.ok) throw fetchFailure(`Failed to fetch the module ${url}: HTTP ${response.status}`);
  return [await response.text(), response.url || url];
}
function fetchModule(url, type) {
  const key = type === "json" ? url + " json" : url;
  let loading = moduleMap.get(key);
  if (!loading) {
    loading = moduleText(url).then(([text, address]) => {
      const record = type === "json" ? n.moduleSynthetic(JSON.parse(text), address) : n.moduleParse(text, address);
      moduleURLs.set(record, address);
      return record;
    });
    moduleMap.set(key, loading);
  }
  return loading;
}
// The modules a record imports, and theirs: a promise of the record once all came
function moduleGraph(root) {
  return new Promise((resolve, reject) => {
    const seen = new Set();
    let pending = 0, failed = false;
    const fail = error => { if (!failed) { failed = true; reject(error); } };
    const visit = record => {
      if (seen.has(record)) return;
      seen.add(record);
      const base = moduleURLs.get(record);
      const requests = n.moduleRequests(record);
      for (let i = 0; i < requests.length && !failed; ++i) {
        const [specifier, type] = requests[i];
        let url;
        try {
          if (type !== undefined && type !== "json") throw new TypeError(`The module type "${type}" is not supported`);
          url = resolveModule(specifier, base);
        } catch (error) { fail(error); return; }
        ++pending;
        fetchModule(url, type).then(child => {
          if (failed) return;
          n.moduleSet(record, i, child);
          visit(child);
          if (--pending === 0) resolve(root);
        }, fail);
      }
    };
    visit(root);
    if (pending === 0) resolve(root);
  });
}
const loadModule = (url, type) => fetchModule(url, type).then(moduleGraph);

// A module script: a promise of { record } or { error }
function moduleScript(src, text) {
  const base = documentBase();
  if (src !== null) {
    let url;
    try { url = new URL(src, base).href; } catch (e) { return Promise.resolve({ error: fetchFailure(`Bad address of a module: ${src}`) }); }
    return loadModule(url).then(record => ({ record }), error => ({ error }));
  }
  let record;
  try { record = n.moduleParse(text, n.address()); } catch (error) { return Promise.resolve({ error }); }
  moduleURLs.set(record, base);
  return moduleGraph(record).then(record => ({ record }), error => ({ error }));
}
// As in browsers, a graph that did not come gives the element an error event; errors of
// parsing, resolving, linking and evaluating go to window, and an external script still loaded
function executeModule(element, result, external) {
  if (fetchFailures.has(result.error)) { n.report(2, result.error.message); fire(element, "error", {}); return; }
  if (result.error !== undefined) report(result.error);
  else try {
    n.moduleLink(result.record);
    n.moduleEvaluate(result.record).then(undefined, report);
  } catch (error) { report(error); }
  if (external) fire(element, "load", {});
}
// The module scripts of the page, in order, async ones as they come. DOMContentLoaded waits
// for those in order, the load event for all.
function startModules(list) {
  const ordered = [], waits = [];
  for (const [x, src, text, async] of list) {
    const element = wrap(x);
    extra(element).started = true;
    const loading = moduleScript(src, text);
    if (async) waits.push(loading.then(result => executeModule(element, result, src !== null)));
    else ordered.push([element, loading, src !== null]);
  }
  const inOrder = (async () => {
    for (const [element, loading, external] of ordered) executeModule(element, await loading, external);
  })().finally(() => n.modulesDone(false));
  Promise.allSettled([inOrder, ...waits]).then(() => n.modulesDone(true));
  return true;
}
// import(): from a module its import.meta comes along, from scripts nothing
async function importModule(specifier, referrer, options) {
  const base = referrer !== undefined ? metaBases.get(referrer) ?? documentBase() : documentBase();
  const url = resolveModule(str(specifier), base);
  let type;
  if (options !== undefined) {
    if (typeof options !== "object" || options === null) throw new TypeError("The options of import() must be an object");
    const attributes = options.with;
    if (attributes !== undefined) {
      if (typeof attributes !== "object" || attributes === null) throw new TypeError("The with option of import() must be an object");
      for (const key of Object.keys(attributes))
        if (typeof attributes[key] !== "string") throw new TypeError("Import attributes must be strings");
      type = attributes.type;
      if (type !== undefined && type !== "json") throw new TypeError(`The module type "${type}" is not supported`);
    }
  }
  const record = await loadModule(url, type);
  n.moduleLink(record);
  await n.moduleEvaluate(record);
  return n.moduleNamespace(record);
}
n.moduleHooks(importModule, (meta, url) => {
  metaBases.set(meta, url);
  meta.resolve = specifier => resolveModule(str(specifier), url);
});

/* Timers */

const timeOrigin = n.now();
const timers = new Map();
let timerSerial = 0, frameSerial = 0;
let frames = new Map();
let lastFrame = 0;
let ticking = false;

function addTimer(f, delay, args, repeat) {
  if (typeof f !== "function") {
    const code = str(f);
    f = () => { const [ok, error] = n.run(code, n.address(), 1); if (!ok) report(error); };
  }
  delay = Math.max(0, Number(delay) || 0);
  const id = ++timerSerial;
  timers.set(id, { f, args, at: n.now() + delay, delay: repeat ? Math.max(delay, 4) : 0, repeat });
  if (!ticking) wake();
  return id;
}
function wake() {
  let next = Infinity;
  const now = n.now();
  for (const t of timers.values()) if (t.at < next) next = t.at;
  if (frames.size) next = Math.min(next, lastFrame + 16);
  n.wake(next === Infinity ? -1 : Math.max(0, Math.ceil(next - now)));
}
function tick() {
  ticking = true;
  try {
    const now = n.now();
    const due = [...timers].filter(([, t]) => t.at <= now).sort((a, b) => a[1].at - b[1].at || a[0] - b[0]);
    for (const [id, t] of due) {
      if (!timers.has(id)) continue;
      if (t.repeat) t.at = Math.max(now, t.at) + t.delay; else timers.delete(id);
      try { t.f.apply(G, t.args); } catch (error) { report(error); }
    }
    if (frames.size && n.now() >= lastFrame + 16) {
      lastFrame = n.now();
      const list = frames;
      frames = new Map();
      const time = lastFrame - timeOrigin;
      for (const f of list.values()) try { f(time); } catch (error) { report(error); }
    }
  } finally {
    ticking = false;
    wake();
  }
}

function queueMicrotask(f) {
  if (typeof f !== "function") throw new TypeError("queueMicrotask needs a function");
  Promise.resolve().then(() => { try { f(); } catch (error) { report(error); } });
}

/* Addresses */

const special = { "ftp:": 21, "file:": null, "http:": 80, "https:": 443, "ws:": 80, "wss:": 443 };
const urlState = new WeakMap();
function percentEncode(text, keep) {
  let out = "";
  for (const ch of text) {
    const c = ch.codePointAt(0);
    if (c > 0x20 && c < 0x7F && !keep.includes(ch)) out += ch;
    else for (const b of utf8(ch)) out += "%" + b.toString(16).toUpperCase().padStart(2, "0");
  }
  return out;
}
function utf8(text) { return new TextEncoder().encode(text); }
const pathKeep = " \"#<>?`{}", queryKeep = " \"#<>", specialQueryKeep = " \"#<>'", fragmentKeep = " \"<>`", userKeep = " \"#<>?`{}/:;=@[\\]^|";

function parseHost(input, isSpecial) {
  if (input.startsWith("[")) {
    if (!input.endsWith("]")) return null;
    return input.toLowerCase();
  }
  if (!isSpecial) return percentEncode(input, " #/<>?@[\\]^|");
  let host;
  try { host = decodeURIComponent(input); } catch (e) { host = input; }
  host = host.toLowerCase();
  if (/[\u0000\t\n\r #%/:<>?@[\\\]^|]/.test(host) || host === "") return null;
  // Dotted numbers become IPv4 addresses.
  const parts = host.split(".");
  if (parts[parts.length - 1] === "") parts.pop();
  const isNumber = p => /^(0x[0-9a-f]*|[0-9]+)$/i.test(p);
  if (parts.length && isNumber(parts[parts.length - 1])) {
    if (parts.length > 4 || !parts.every(isNumber)) return null;
    const values = parts.map(p => /^0x/i.test(p) ? parseInt(p.slice(2) || "0", 16) : /^0[0-7]+$/.test(p) ? parseInt(p, 8) : parseInt(p, 10));
    let address = values[values.length - 1];
    if (address >= 256 ** (5 - values.length)) return null;
    for (let i = 0; i < values.length - 1; ++i) { if (values[i] > 255) return null; address += values[i] * 256 ** (3 - i); }
    return [address >>> 24, (address >>> 16) & 255, (address >>> 8) & 255, address & 255].join(".");
  }
  if (/[^\x00-\x7F]/.test(host)) host = toPunycode(host);
  return host;
}
function toPunycode(host) {
  return host.split(".").map(label => {
    if (!/[^\x00-\x7F]/.test(label)) return label;
    const input = [...label].map(c => c.codePointAt(0));
    let output = input.filter(c => c < 128).map(c => String.fromCharCode(c)).join("");
    const basic = output.length;
    let h = basic, nn = 128, delta = 0, bias = 72;
    if (basic) output += "-";
    const digit = d => String.fromCharCode(d < 26 ? d + 97 : d + 22);
    const adapt = (delta, count, first) => {
      delta = first ? Math.floor(delta / 700) : delta >> 1;
      delta += Math.floor(delta / count);
      let k = 0;
      for (; delta > 455; k += 36) delta = Math.floor(delta / 35);
      return k + Math.floor(36 * delta / (delta + 38));
    };
    while (h < input.length) {
      const m = Math.min(...input.filter(c => c >= nn));
      delta += (m - nn) * (h + 1);
      nn = m;
      for (const c of input) {
        if (c < nn) ++delta;
        if (c === nn) {
          let q = delta;
          for (let k = 36; ; k += 36) {
            const t = k <= bias ? 1 : k >= bias + 26 ? 26 : k - bias;
            if (q < t) break;
            output += digit(t + (q - t) % (36 - t));
            q = Math.floor((q - t) / (36 - t));
          }
          output += digit(q);
          bias = adapt(delta, h + 1, h === basic);
          delta = 0;
          ++h;
        }
      }
      ++delta;
      ++nn;
    }
    return "xn--" + output;
  }).join(".");
}

function normalizePath(segments) {
  const out = [];
  for (const s of segments) {
    const lower = s.toLowerCase();
    if (s === ".." || lower === ".%2e" || lower === "%2e." || lower === "%2e%2e") { out.pop(); }
    else if (s !== "." && lower !== "%2e") out.push(s);
  }
  const last = segments[segments.length - 1];
  if (last === "." || last === ".." || (last && /^(\.|%2e)(\.|%2e)?$/i.test(last))) out.push("");
  return out;
}

// The parts of an address, after the WHATWG URL standard; null when it is not valid
function parseURL(input, base) {
  input = str(input).replace(/^[\u0000-\u0020]+|[\u0000-\u0020]+$/g, "").replace(/[\t\n\r]/g, "");
  const r = { protocol: "", username: "", password: "", hostname: null, port: "", path: [], opaque: null, query: null, fragment: null };
  let rest = input;
  const m = /^([A-Za-z][A-Za-z0-9+\-.]*):/.exec(rest);
  if (m) {
    r.protocol = m[1].toLowerCase() + ":";
    rest = rest.slice(m[0].length);
  } else {
    if (!base) return null;
    if (base.opaque !== null) {
      if (!rest.startsWith("#")) return null;
      Object.assign(r, base, { fragment: percentEncode(rest.slice(1), fragmentKeep) });
      return r;
    }
    r.protocol = base.protocol;
  }
  const isSpecial = r.protocol in special;
  const takeFragment = () => {
    const i = rest.indexOf("#");
    if (i >= 0) { r.fragment = percentEncode(rest.slice(i + 1), fragmentKeep); rest = rest.slice(0, i); }
  };
  const takeQuery = () => {
    const i = rest.indexOf("?");
    if (i >= 0) { r.query = percentEncode(rest.slice(i + 1), isSpecial ? specialQueryKeep : queryKeep); rest = rest.slice(0, i); }
  };
  takeFragment();
  takeQuery();
  if (isSpecial) rest = rest.replace(/\\/g, "/");
  const sameScheme = base && base.protocol === r.protocol;
  if (rest.startsWith("//") || (isSpecial && !sameScheme && m)) {
    rest = rest.replace(/^\/*/, isSpecial ? "" : rest.startsWith("//") ? "" : "");
    if (!isSpecial) rest = rest.slice(0);
    let end = rest.search(/[\/]/);
    if (end < 0) end = rest.length;
    let authority = rest.slice(0, end);
    rest = rest.slice(end);
    const at = authority.lastIndexOf("@");
    if (at >= 0) {
      const user = authority.slice(0, at);
      authority = authority.slice(at + 1);
      const colon = user.indexOf(":");
      r.username = percentEncode(colon >= 0 ? user.slice(0, colon) : user, userKeep);
      r.password = colon >= 0 ? percentEncode(user.slice(colon + 1), userKeep) : "";
    }
    const portMatch = /:([0-9]*)$/.exec(authority.startsWith("[") ? authority.slice(authority.indexOf("]") + 1) : authority);
    let host = authority;
    if (portMatch) {
      host = authority.slice(0, authority.length - portMatch[0].length);
      const port = portMatch[1];
      if (port !== "") {
        const value = parseInt(port, 10);
        if (value > 65535) return null;
        r.port = special[r.protocol] === value ? "" : String(value);
      }
    } else if (/:/.test(authority.startsWith("[") ? authority.slice(authority.indexOf("]") + 1) : authority)) return null;
    if (r.protocol === "file:") host = host === "localhost" ? "" : host;
    r.hostname = host === "" && r.protocol === "file:" ? "" : parseHost(host, isSpecial);
    if (r.hostname === null || (isSpecial && r.hostname === "" && r.protocol !== "file:")) return null;
    r.path = rest === "" ? (isSpecial ? [""] : []) : normalizePath(rest.slice(1).split("/").map(s => percentEncode(s, pathKeep)));
    return r;
  }
  if (!isSpecial && !rest.startsWith("/") && m) {
    r.opaque = percentEncode(rest, "");
    return r;
  }
  if (!m || sameScheme) {
    if (!base || base.opaque !== null) return null;
    r.username = base.username; r.password = base.password; r.hostname = base.hostname; r.port = base.port;
    if (rest === "") {
      r.path = base.path.slice();
      if (r.query === null && !input.includes("?")) r.query = base.query;
      return r;
    }
    const segments = rest.split("/").map(s => percentEncode(s, pathKeep));
    if (rest.startsWith("/")) r.path = normalizePath(segments.slice(1));
    else r.path = normalizePath(base.path.slice(0, -1).concat(segments));
    return r;
  }
  r.path = normalizePath(rest.replace(/^\//, "").split("/").map(s => percentEncode(s, pathKeep)));
  return r;
}
function serializeURL(r, noFragment) {
  let out = r.protocol;
  if (r.hostname !== null) {
    out += "//";
    if (r.username || r.password) out += r.username + (r.password ? ":" + r.password : "") + "@";
    out += r.hostname + (r.port ? ":" + r.port : "");
  }
  out += r.opaque !== null ? r.opaque : (r.path.length || r.hostname !== null ? "/" + r.path.join("/") : "");
  if (r.query !== null) out += "?" + r.query;
  if (r.fragment !== null && !noFragment) out += "#" + r.fragment;
  return out;
}

class URL {
  constructor(url, base) {
    let b = null;
    if (base !== undefined) {
      b = parseURL(str(base), null);
      if (!b) throw new TypeError(`Invalid base URL: ${base}`);
    }
    const r = parseURL(url, b);
    if (!r) throw new TypeError(`Invalid URL: ${url}`);
    urlState.set(this, r);
  }
  static canParse(url, base) { try { new URL(url, base); return true; } catch (e) { return false; } }
  static parse(url, base) { try { return new URL(url, base); } catch (e) { return null; } }
  static createObjectURL(blob) { const id = "blob:" + location.origin + "/" + crypto.randomUUID(); blobs.set(id, blob); return id; }
  static revokeObjectURL(id) { blobs.delete(str(id)); }
  get href() { return serializeURL(urlState.get(this)); }
  set href(v) { const r = parseURL(v, null); if (!r) throw new TypeError(`Invalid URL: ${v}`); urlState.set(this, r); const s = extras.get(this); if (s && s.params) s.params._update(); }
  get origin() {
    const r = urlState.get(this);
    if (r.protocol === "blob:") { try { return new URL(r.opaque).origin; } catch (e) { return "null"; } }
    return r.protocol in special && r.protocol !== "file:" ? r.protocol + "//" + r.hostname + (r.port ? ":" + r.port : "") : "null";
  }
  get protocol() { return urlState.get(this).protocol; }
  set protocol(v) { const p = str(v).replace(/:.*$/, "").toLowerCase() + ":"; if (/^[a-z][a-z0-9+\-.]*:$/.test(p) && (p in special) === (this.protocol in special)) urlState.get(this).protocol = p; }
  get username() { return urlState.get(this).username; }
  set username(v) { urlState.get(this).username = percentEncode(str(v), userKeep); }
  get password() { return urlState.get(this).password; }
  set password(v) { urlState.get(this).password = percentEncode(str(v), userKeep); }
  get host() { const r = urlState.get(this); return r.hostname === null ? "" : r.hostname + (r.port ? ":" + r.port : ""); }
  set host(v) { const r = parseURL(this.protocol + "//" + str(v), null); if (r) { const s = urlState.get(this); s.hostname = r.hostname; s.port = r.port; } }
  get hostname() { return urlState.get(this).hostname ?? ""; }
  set hostname(v) { const r = parseURL(this.protocol + "//" + str(v), null); if (r) urlState.get(this).hostname = r.hostname; }
  get port() { return urlState.get(this).port; }
  set port(v) { const s = urlState.get(this), p = str(v); if (p === "") s.port = ""; else { const value = parseInt(p, 10); if (value >= 0 && value <= 65535) s.port = special[s.protocol] === value ? "" : String(value); } }
  get pathname() { const r = urlState.get(this); return r.opaque !== null ? r.opaque : r.path.length || r.hostname !== null ? "/" + r.path.join("/") : ""; }
  set pathname(v) { const s = urlState.get(this); if (s.opaque !== null) return; const p = str(v); s.path = normalizePath(p.replace(/^\//, "").split("/").map(x => percentEncode(x, pathKeep))); }
  get search() { const q = urlState.get(this).query; return q ? "?" + q : ""; }
  set search(v) { const s = urlState.get(this), q = str(v).replace(/^\?/, ""); s.query = q === "" ? null : percentEncode(q, this.protocol in special ? specialQueryKeep : queryKeep); const e = extras.get(this); if (e && e.params) e.params._update(); }
  get searchParams() {
    const e = extra(this);
    if (!e.params) {
      e.params = new URLSearchParams(this.search);
      const url = this;
      hidden(e.params, "_owner", url);
      hidden(e.params, "_update", () => { const list = new URLSearchParams(url.search); paramsState.set(e.params, paramsState.get(list)); });
    }
    return e.params;
  }
  get hash() { const f = urlState.get(this).fragment; return f ? "#" + f : ""; }
  set hash(v) { const f = str(v).replace(/^#/, ""); urlState.get(this).fragment = f === "" ? null : percentEncode(f, fragmentKeep); }
  toString() { return this.href; }
  toJSON() { return this.href; }
}
const blobs = new Map();

const paramsState = new WeakMap();
function formDecode(text) { try { return decodeURIComponent(text.replace(/\+/g, " ")); } catch (e) { return unescape(text.replace(/\+/g, " ")); } }
function formEncode(text) {
  let out = "";
  for (const b of utf8(str(text))) {
    const c = String.fromCharCode(b);
    out += /[A-Za-z0-9*\-._]/.test(c) ? c : b === 32 ? "+" : "%" + b.toString(16).toUpperCase().padStart(2, "0");
  }
  return out;
}
class URLSearchParams {
  constructor(init = "") {
    let list = [];
    if (init instanceof URLSearchParams) list = paramsState.get(init).map(p => p.slice());
    else if (init && typeof init === "object") {
      if (typeof init[Symbol.iterator] === "function") for (const pair of init) { const p = [...pair]; if (p.length !== 2) throw new TypeError("Each pair needs a name and a value"); list.push([str(p[0]), str(p[1])]); }
      else for (const key of Object.keys(init)) list.push([key, str(init[key])]);
    } else {
      const text = str(init).replace(/^\?/, "");
      for (const part of text.split("&")) {
        if (!part) continue;
        const i = part.indexOf("=");
        list.push(i >= 0 ? [formDecode(part.slice(0, i)), formDecode(part.slice(i + 1))] : [formDecode(part), ""]);
      }
    }
    paramsState.set(this, list);
  }
  _changed() { if (this._owner) { const q = this.toString(); urlState.get(this._owner).query = q === "" ? null : q; } }
  get size() { return paramsState.get(this).length; }
  append(name, value) { paramsState.get(this).push([str(name), str(value)]); this._changed(); }
  delete(name, value) { const list = paramsState.get(this); name = str(name); paramsState.set(this, list.filter(p => p[0] !== name || (value !== undefined && p[1] !== str(value)))); this._changed(); }
  get(name) { const p = paramsState.get(this).find(p => p[0] === str(name)); return p ? p[1] : null; }
  getAll(name) { return paramsState.get(this).filter(p => p[0] === str(name)).map(p => p[1]); }
  has(name, value) { return paramsState.get(this).some(p => p[0] === str(name) && (value === undefined || p[1] === str(value))); }
  set(name, value) {
    name = str(name);
    const list = paramsState.get(this), i = list.findIndex(p => p[0] === name);
    if (i < 0) list.push([name, str(value)]);
    else { list[i][1] = str(value); paramsState.set(this, list.filter((p, k) => k <= i || p[0] !== name)); }
    this._changed();
  }
  sort() { const list = paramsState.get(this); list.sort((a, b) => a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0); this._changed(); }
  forEach(f, self) { for (const [k, v] of paramsState.get(this).slice()) f.call(self, v, k, this); }
  keys() { return paramsState.get(this).map(p => p[0]).values(); }
  values() { return paramsState.get(this).map(p => p[1]).values(); }
  entries() { return paramsState.get(this).map(p => p.slice()).values(); }
  [Symbol.iterator]() { return this.entries(); }
  toString() { return paramsState.get(this).map(([k, v]) => formEncode(k) + "=" + formEncode(v)).join("&"); }
}

/* Location and history */

function currentURL() { return new URL(n.address()); }
class Location {
  constructor() { illegal(); }
  get href() { return n.address(); }
  set href(v) { navigateTo(str(v), false); }
  get origin() { return currentURL().origin; }
  get protocol() { return currentURL().protocol; }
  set protocol(v) { const u = currentURL(); u.protocol = v; navigateTo(u.href, false); }
  get host() { return currentURL().host; }
  set host(v) { const u = currentURL(); u.host = v; navigateTo(u.href, false); }
  get hostname() { return currentURL().hostname; }
  set hostname(v) { const u = currentURL(); u.hostname = v; navigateTo(u.href, false); }
  get port() { return currentURL().port; }
  set port(v) { const u = currentURL(); u.port = v; navigateTo(u.href, false); }
  get pathname() { return currentURL().pathname; }
  set pathname(v) { const u = currentURL(); u.pathname = v; navigateTo(u.href, false); }
  get search() { return currentURL().search; }
  set search(v) { const u = currentURL(); u.search = v; navigateTo(u.href, false); }
  get hash() { return currentURL().hash; }
  set hash(v) { const u = currentURL(); u.hash = v; navigateTo(u.href, false); }
  get ancestorOrigins() { return Object.assign([], { item: () => null, contains: () => false }); }
  assign(url) { navigateTo(str(url), false); }
  replace(url) { navigateTo(str(url), true); }
  reload() { n.reload(); }
  toString() { return n.address(); }
  valueOf() { return this; }
}
const location = Object.create(Location.prototype);

function navigateTo(url, replace) {
  let target;
  try { target = new URL(url, documentBase()); } catch (e) { throw new TypeError(`Invalid URL: ${url}`); }
  if (target.protocol === "javascript:") {
    const code = decodeURIComponent(target.href.slice(11));
    setTimeout(() => runAddress(code), 0);
    return;
  }
  const here = currentURL();
  if (target.hash && serializeURL(urlState.get(target), true) === serializeURL(urlState.get(here), true)) {
    const old = here.href;
    n.state(target.href, replace);
    scrollToFragment(target.hash.slice(1));
    setTimeout(() => fire(G, "hashchange", { oldURL: old, newURL: target.href }, HashChangeEvent), 0);
    return;
  }
  n.navigate(target.href, replace);
}
function scrollToFragment(fragment) {
  let id = fragment;
  try { id = decodeURIComponent(fragment); } catch (e) { }
  const e = id ? document.getElementById(id) || document.querySelector(`a[name="${id.replace(/["\\]/g, "\\$&")}"]`) : null;
  if (e) e.scrollIntoView();
  else if (!id || id.toLowerCase() === "top") G.scrollTo(0, 0);
}
function runAddress(code) {
  const [ok, result] = n.run(code, n.address(), 1);
  if (!ok) { report(result); return; }
  if (typeof result === "string") documentWrite(result);
}

let historyState = null;
class History {
  constructor() { illegal(); }
  get length() { return n.historyLength(); }
  get state() { return historyState; }
  get scrollRestoration() { return "auto"; }
  set scrollRestoration(v) { }
  pushState(state, title, url) { changeState(state, url, false); }
  replaceState(state, title, url) { changeState(state, url, true); }
  back() { n.go(-1); }
  forward() { n.go(1); }
  go(delta = 0) { if (!delta) n.reload(); else n.go(delta | 0); }
}
function changeState(state, url, replace) {
  let target = currentURL();
  if (url !== undefined && url !== null) {
    try { target = new URL(str(url), documentBase()); } catch (e) { throw domError("SecurityError", `Invalid URL: ${url}`); }
    if (target.origin !== currentURL().origin) throw domError("SecurityError", "The URL is of another origin");
  }
  historyState = structuredClone(state);
  n.state(target.href, replace);
}
const history = Object.create(History.prototype);

/* Navigator and screen */

class Navigator { constructor() { illegal(); } }
const agent = n.agent();
const navigatorValues = {
  userAgent: agent, appVersion: agent.replace(/^Mozilla\//, ""), appName: "Netscape", appCodeName: "Mozilla",
  product: "Gecko", productSub: "20030107", vendor: "", vendorSub: "", platform: "SYtem", oscpu: "SYtem",
  language: "en-US", languages: Object.freeze(["en-US", "en"]), onLine: true, cookieEnabled: true,
  doNotTrack: null, hardwareConcurrency: 1, maxTouchPoints: 0, webdriver: false, pdfViewerEnabled: false,
  plugins: Object.assign([], { item: () => null, namedItem: () => null, refresh() { } }),
  mimeTypes: Object.assign([], { item: () => null, namedItem: () => null }),
};
for (const [key, value] of Object.entries(navigatorValues))
  defineProperty(Navigator.prototype, key, { get() { return value; }, configurable: true, enumerable: true });
Object.assign(Navigator.prototype, {
  javaEnabled() { return false; },
  sendBeacon(url, data) { return beacon(url, data); },
  vibrate() { return false; },
  registerProtocolHandler() { },
});
const navigator = Object.create(Navigator.prototype);

// What the media of a page can be: supported by the types MediaSource takes, smooth while the
// decoder in the processor keeps up (up to 854x480 at 30 frames a second), never power-efficient
class MediaCapabilities {
  constructor() { illegal(); }
  decodingInfo(config) { return mediaInfo(config, true); }
  encodingInfo(config) { return mediaInfo(config, false); }
}
const SMOOTH_PIXELS = 854 * 480 * 30;
function mediaInfo(config, decoding) {
  if (!config || typeof config !== "object" || (!config.video && !config.audio) || !config.type)
    return Promise.reject(new TypeError("The configuration needs a type and audio or video"));
  const v = config.video, a = config.audio;
  if ((v && !v.contentType) || (a && !a.contentType))
    return Promise.reject(new TypeError("The configuration needs a contentType"));
  const playable = type => decoding && ["media-source", "file", "webrtc"].includes(str(config.type)) && mediaTypeSupported(str(type));
  const supported = (!v || playable(v.contentType)) && (!a || playable(a.contentType)) && !config.keySystemConfiguration;
  const rate = v ? Number(v.framerate) || 30 : 0;
  const smooth = supported && (!v || (Number(v.width) || 0) * (Number(v.height) || 0) * rate <= SMOOTH_PIXELS);
  return Promise.resolve({ supported, smooth, powerEfficient: false, keySystemAccess: null, configuration: config });
}
const mediaCapabilities = Object.create(MediaCapabilities.prototype);
defineProperty(Navigator.prototype, "mediaCapabilities", { get() { return mediaCapabilities; }, configurable: true, enumerable: true });

class Screen { constructor() { illegal(); } }
for (const [key, f] of Object.entries({
  width: () => n.view()[0], height: () => n.view()[1] + 120, availWidth: () => n.view()[0],
  availHeight: () => n.view()[1] + 90, availLeft: () => 0, availTop: () => 0, colorDepth: () => 24, pixelDepth: () => 24,
  orientation: () => ({ type: "landscape-primary", angle: 0, addEventListener() { }, removeEventListener() { }, onchange: null }),
  isExtended: () => false,
})) defineProperty(Screen.prototype, key, { get: f, configurable: true, enumerable: true });
const screen = Object.create(Screen.prototype);

/* Other objects of browsers */

const mediaLists = [];
class MediaQueryList extends EventTarget {
  constructor() { super(); illegal(); }
  get media() { return extra(this).media; }
  get matches() { return n.media(extra(this).media); }
  addListener(f) { this.addEventListener("change", f); }
  removeListener(f) { this.removeEventListener("change", f); }
}
defineHandlers(MediaQueryList.prototype, ["change"]);
function matchMedia(query) {
  const list = Object.create(MediaQueryList.prototype);
  extra(list).media = str(query);
  extra(list).last = n.media(str(query));
  mediaLists.push(new WeakRef(list));
  return list;
}

function atob(data) {
  const text = str(data).replace(/[\t\n\f\r ]/g, "");
  if (text.length % 4 === 1 || /[^A-Za-z0-9+/=]/.test(text) || /=[^=]/.test(text) || /={3,}$/.test(text))
    throw domError("InvalidCharacterError", "The string is not correctly encoded");
  const chars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  let out = "", bits = 0, value = 0;
  for (const c of text.replace(/=+$/, "")) {
    value = (value << 6) | chars.indexOf(c);
    bits += 6;
    if (bits >= 8) { bits -= 8; out += String.fromCharCode((value >> bits) & 255); }
  }
  return out;
}
function btoa(data) {
  const text = str(data);
  if (/[^\u0000-\u00FF]/.test(text)) throw domError("InvalidCharacterError", "The string has characters outside of Latin1");
  const chars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  let out = "";
  for (let i = 0; i < text.length; i += 3) {
    const a = text.charCodeAt(i), b = text.charCodeAt(i + 1), c = text.charCodeAt(i + 2);
    out += chars[a >> 2] + chars[((a & 3) << 4) | (b >> 4 || 0)] +
      (i + 1 < text.length ? chars[((b & 15) << 2) | (c >> 6 || 0)] : "=") + (i + 2 < text.length ? chars[c & 63] : "=");
  }
  return out;
}

class TextEncoder {
  get encoding() { return "utf-8"; }
  encode(text = "") { return new Uint8Array(n.encode(str(text))); }
  encodeInto(text, target) { const bytes = this.encode(text); const k = Math.min(bytes.length, target.length); target.set(bytes.subarray(0, k)); return { read: str(text).length, written: k }; }
}
class TextDecoder {
  constructor(label = "utf-8", options = {}) {
    const l = str(label).trim().toLowerCase();
    const known = { "utf-8": "utf-8", "utf8": "utf-8", "unicode-1-1-utf-8": "utf-8", "latin1": "windows-1252", "iso-8859-1": "windows-1252", "ascii": "windows-1252", "windows-1252": "windows-1252", "us-ascii": "windows-1252", "utf-16le": "utf-16le", "utf-16": "utf-16le" };
    if (!known[l]) throw new RangeError(`The encoding '${label}' is not supported`);
    hidden(this, "_e", known[l]);
    hidden(this, "_fatal", !!options.fatal);
    hidden(this, "_bom", !!options.ignoreBOM);
  }
  get encoding() { return this._e; }
  get fatal() { return this._fatal; }
  get ignoreBOM() { return this._bom; }
  decode(input, options) {
    if (input === undefined) return "";
    const bytes = input instanceof ArrayBuffer ? new Uint8Array(input) : ArrayBuffer.isView(input) ? new Uint8Array(input.buffer, input.byteOffset, input.byteLength) : null;
    if (!bytes) throw new TypeError("decode needs a buffer");
    if (this._e === "windows-1252") { let s = ""; for (const b of bytes) s += String.fromCharCode(b); return s; }
    if (this._e === "utf-16le") { let s = ""; for (let i = 0; i + 1 < bytes.length; i += 2) s += String.fromCharCode(bytes[i] | (bytes[i + 1] << 8)); return s; }
    let out = "", i = 0;
    if (!this._bom && bytes[0] === 0xEF && bytes[1] === 0xBB && bytes[2] === 0xBF) i = 3;
    const bad = () => { if (this._fatal) throw new TypeError("The data is not valid UTF-8"); out += "\uFFFD"; };
    while (i < bytes.length) {
      const b = bytes[i];
      let need = 0, c = 0, min = 0;
      if (b < 0x80) { out += String.fromCharCode(b); ++i; continue; }
      else if (b >= 0xC2 && b < 0xE0) { need = 1; c = b & 31; min = 0x80; }
      else if (b >= 0xE0 && b < 0xF0) { need = 2; c = b & 15; min = 0x800; }
      else if (b >= 0xF0 && b < 0xF5) { need = 3; c = b & 7; min = 0x10000; }
      else { bad(); ++i; continue; }
      let k = 1;
      for (; k <= need; ++k) {
        const next = bytes[i + k];
        if (next === undefined || (next & 0xC0) !== 0x80) break;
        c = (c << 6) | (next & 63);
      }
      if (k <= need || c < min || c > 0x10FFFF || (c >= 0xD800 && c < 0xE000)) { bad(); i += Math.max(1, k); continue; }
      out += String.fromCodePoint(c);
      i += need + 1;
    }
    return out;
  }
}

function structuredClone(value, seen = new Map()) {
  if (value === null || typeof value !== "object") {
    if (typeof value === "function" || typeof value === "symbol") throw domError("DataCloneError", `${String(value)} could not be cloned`);
    return value;
  }
  if (seen.has(value)) return seen.get(value);
  let copy;
  if (value instanceof Date) copy = new Date(value.getTime());
  else if (value instanceof RegExp) copy = new RegExp(value.source, value.flags);
  else if (value instanceof ArrayBuffer) copy = value.slice(0);
  else if (ArrayBuffer.isView(value)) copy = new value.constructor(value);
  else if (value instanceof Map) { copy = new Map(); seen.set(value, copy); for (const [k, v] of value) copy.set(structuredClone(k, seen), structuredClone(v, seen)); return copy; }
  else if (value instanceof Set) { copy = new Set(); seen.set(value, copy); for (const v of value) copy.add(structuredClone(v, seen)); return copy; }
  else if (value instanceof Error) { copy = new (G[value.name] || Error)(value.message); }
  else if (value instanceof Boolean || value instanceof Number || value instanceof String) copy = Object(value.valueOf());
  else if (value instanceof Node || value instanceof EventTarget) throw domError("DataCloneError", "The object could not be cloned");
  else {
    copy = Array.isArray(value) ? new Array(value.length) : {};
    seen.set(value, copy);
    for (const key of Object.keys(value)) {
      const v = value[key];
      if (typeof v === "function") throw domError("DataCloneError", `${v} could not be cloned`);
      copy[key] = structuredClone(v, seen);
    }
    return copy;
  }
  seen.set(value, copy);
  return copy;
}

/* Messages between windows: postMessage, MessageChannel and the windows of frames. Other
   windows run in other copies of the browser, so a message goes to them as text: a structured
   clone written as JSON, with MessagePorts by their ids. */

const ports = new Map(); // id -> MessagePort of this window that another window may reach
function portId() { return Array.from(n.random(12), b => (b & 15).toString(16) + (b >> 4).toString(16)).join(""); }

function encodeClone(value, transfer) {
  const seen = new Map();
  let count = 0;
  const transferred = new Set(transfer || []);
  function out(v) {
    switch (typeof v) {
      case "undefined": return ["u"];
      case "boolean": return ["b", v];
      case "string": return ["s", v];
      case "bigint": return ["g", v.toString()];
      case "number": return Number.isFinite(v) && !Object.is(v, -0) ? ["n", v] : ["N", String(v === 0 ? "-0" : v)];
      case "function": case "symbol": throw domError("DataCloneError", `${String(v)} could not be cloned`);
    }
    if (v === null) return ["z"];
    if (seen.has(v)) return ["R", seen.get(v)];
    const id = count++;
    seen.set(v, id);
    if (v instanceof MessagePort) {
      if (!transferred.has(v)) throw domError("DataCloneError", "A MessagePort must be in the transfer list");
      return ["P", ...sendPort(v)];
    }
    if (v instanceof Date) return ["d", id, v.getTime()];
    if (v instanceof RegExp) return ["x", id, v.source, v.flags];
    if (v instanceof ArrayBuffer) return ["A", id, Array.from(new Uint8Array(v))];
    if (ArrayBuffer.isView(v)) return ["T", id, v.constructor.name, out(v.buffer), v.byteOffset, v instanceof DataView ? v.byteLength : v.length];
    if (v instanceof Map) return ["m", id, [...v].map(([k, x]) => [out(k), out(x)])];
    if (v instanceof Set) return ["S", id, [...v].map(out)];
    if (v instanceof Error) return ["e", id, v.name, v.message];
    if (v instanceof Boolean || v instanceof Number || v instanceof String || v instanceof BigInt) return ["w", id, out(v.valueOf())];
    if (v instanceof Blob) return ["L", id, v.type, Array.from(extra(v).bytes || [])];
    if (v instanceof Node || v instanceof EventTarget || v === G) throw domError("DataCloneError", "The object could not be cloned");
    if (Array.isArray(v)) return ["a", id, v.length, Object.keys(v).map(k => [k, out(v[k])])];
    return ["o", id, Object.keys(v).map(k => [k, out(v[k])])];
  }
  // The ports of the transfer list come too, as event.ports.
  const value_ = out(value);
  const moved = [...transferred].filter(p => p instanceof MessagePort).map(out);
  return JSON.stringify(["C", value_, moved]);
}

function decodeClone(text, link) {
  const objects = [];
  const got = [];
  function back(t) {
    switch (t[0]) {
      case "u": return undefined;
      case "b": case "s": case "n": return t[1];
      case "g": return BigInt(t[1]);
      case "N": return t[1] === "-0" ? -0 : Number(t[1]);
      case "z": return null;
      case "R": return objects[t[1]];
      case "P": { const p = receivePort(t[1], t[2], link); got.push(p); return p; }
      case "d": return objects[t[1]] = new Date(t[2]);
      case "x": return objects[t[1]] = new RegExp(t[2], t[3]);
      case "A": return objects[t[1]] = new Uint8Array(t[2]).buffer;
      case "T": { const buffer = back(t[3]); const C = G[t[2]] || Uint8Array; return objects[t[1]] = new C(buffer, t[4], t[5]); }
      case "m": { const m = objects[t[1]] = new Map(); for (const [k, x] of t[2]) m.set(back(k), back(x)); return m; }
      case "S": { const s = objects[t[1]] = new Set(); for (const x of t[2]) s.add(back(x)); return s; }
      case "e": { const e = objects[t[1]] = new (G[t[2]] || Error)(t[3]); return e; }
      case "w": return objects[t[1]] = Object(back(t[2]));
      case "L": return objects[t[1]] = new Blob([new Uint8Array(t[3])], { type: t[2] });
      case "a": { const a = objects[t[1]] = new Array(t[2]); for (const [k, x] of t[3]) a[k] = back(x); return a; }
      case "o": { const o = objects[t[1]] = {}; for (const [k, x] of t[2]) o[k] = back(x); return o; }
    }
    return undefined;
  }
  const t = JSON.parse(text);
  if (t[0] !== "C") return { value: back(t), ports: got };
  const value = back(t[1]);
  return { value, ports: t[2].map(back) };
}

/* MessagePort: its peer is a port of this window, or one of another window reached by a link,
   the way messages go there: [kind, frame handle] as for n.post. */
class MessagePort extends EventTarget {
  constructor() { super(); illegal(); }
  postMessage(message, transfer) {
    const s = portState(this);
    if (transfer && !Array.isArray(transfer)) transfer = transfer.transfer;
    if (s.closed || !s.peer) return;
    if (s.peer.local) {
      const data = structuredClone(message);
      const peer = s.peer.local;
      const moved = (transfer || []).filter(p => p instanceof MessagePort);
      setTimeout(() => portDeliver(peer, data, moved), 0);
    } else {
      sentPorts = [];
      const text = JSON.stringify({ p: s.peer.id, d: encodeClone(message, transfer) });
      for (const f of sentPorts) f(s.peer.link);
      sentPorts = [];
      n.post(s.peer.link[0], s.peer.link[1], text, "*");
    }
  }
  start() { const s = portState(this); if (s.started) return; s.started = true; flushPort(this); }
  close() { const s = portState(this); s.closed = true; ports.delete(s.id); }
}
defineHandlers(MessagePort.prototype, ["message", "messageerror"]);
const portStates = new WeakMap();
function portState(p) { return portStates.get(p); }
function makePort() {
  const p = Object.create(MessagePort.prototype);
  portStates.set(p, { id: portId(), peer: null, queue: [], started: false, closed: false });
  // Setting onmessage starts the port, as in browsers.
  const d = Object.getOwnPropertyDescriptor(MessagePort.prototype, "onmessage");
  defineProperty(p, "onmessage", { get: d.get, set(f) { d.set.call(this, f); this.start(); }, configurable: true });
  return p;
}
function portDeliver(port, data, moved) {
  const s = portState(port);
  if (s.closed) return;
  s.queue.push([data, moved]);
  if (s.started) flushPort(port);
}
function flushPort(port) {
  const s = portState(port);
  while (s.queue.length) {
    const [data, moved] = s.queue.shift();
    fire(port, "message", { data, origin: "", source: null, ports: moved }, MessageEvent);
  }
}
// A port that goes to another window: its peer here now sends there.
function sendPort(port) {
  const s = portState(port);
  const peer = s.peer && s.peer.local;
  s.closed = true;
  ports.delete(s.id);
  if (!peer) {
    // Its peer is in a third window: this one passes the messages of both on.
    if (s.peer && s.peer.link) relayPort(s.id, s.peer.id, s.peer.link);
    return [s.id, s.peer ? s.peer.id : ""];
  }
  const ps = portState(peer);
  ps.peer = { id: s.id, link: null }; // the link is set when the message goes
  ports.set(ps.id, peer);
  sentPorts.push(link => { ps.peer.link = link; });
  return [s.id, ps.id];
}
// Functions that get the link of the window the ports of a message go to
let sentPorts = [];
/* Relays: a port that came here and went on while its peer is elsewhere. Messages for it, or
   for its peer, come here and go on unchanged: id -> link. */
const relays = new Map();
function relayPort(id, peerId, peerLink) {
  relays.set(peerId, peerLink);
  sentPorts.push(link => relays.set(id, link));
}
// Passes on a message for a relayed port; the ports it carries are relayed too.
function relayMessage(envelope, text, from) {
  const to = relays.get(envelope.p);
  let clone;
  try { clone = JSON.parse(envelope.d); } catch (e) { return; }
  (function walk(t) {
    if (!Array.isArray(t)) return;
    switch (t[0]) {
      case "C": walk(t[1]); t[2].forEach(walk); break;
      case "P": relays.set(t[1], to); if (t[2]) relays.set(t[2], from); break;
      case "T": walk(t[3]); break;
      case "w": walk(t[2]); break;
      case "S": t[2].forEach(walk); break;
      case "m": for (const [k, x] of t[2]) { walk(k); walk(x); } break;
      case "a": case "o": for (const [, x] of t[t[0] === "a" ? 3 : 2]) walk(x); break;
    }
  })(clone);
  n.post(to[0], to[1], text, "*");
}
function receivePort(id, peerId, link) {
  const p = makePort();
  const s = portState(p);
  s.id = id;
  s.peer = peerId ? { id: peerId, link } : null;
  ports.set(id, p);
  return p;
}
class MessageChannel {
  constructor() {
    const a = makePort(), b = makePort();
    portState(a).peer = { local: b };
    portState(b).peer = { local: a };
    defineProperty(this, "port1", { value: a, enumerable: true });
    defineProperty(this, "port2", { value: b, enumerable: true });
  }
}
class BroadcastChannel extends EventTarget {
  constructor(name) { super(); hidden(this, "name", str(name)); }
  postMessage() { } close() { }
}
defineHandlers(BroadcastChannel.prototype, ["message", "messageerror"]);

// Posts to another window: link is [kind, frame handle] as for n.post.
function postTo(link, message, options, transfer) {
  let targetOrigin = options;
  if (options && typeof options === "object") { targetOrigin = options.targetOrigin ?? "/"; transfer = options.transfer; }
  targetOrigin = targetOrigin === undefined ? "/" : str(targetOrigin);
  if (targetOrigin !== "*" && targetOrigin !== "/") {
    try { targetOrigin = new URL(targetOrigin).origin; } catch (e) { throw domError("SyntaxError", `Invalid target origin '${targetOrigin}'`); }
  }
  sentPorts = [];
  const text = JSON.stringify({ d: encodeClone(message, transfer) });
  for (const f of sentPorts) f(link);
  sentPorts = [];
  n.post(link[0], link[1], text, targetOrigin);
}

// The windows of frames and the windows above this one, as other windows see them
const remoteWindows = new Map(); // key -> proxy
function remoteWindow(key, link, element) {
  if (remoteWindows.has(key)) return remoteWindows.get(key);
  const w = Object.create(Window.prototype);
  const location = Object.create(null);
  defineProperty(location, "href", { set(v) { if (element) element.src = str(v); }, configurable: true });
  location.replace = v => { if (element) element.src = str(v); };
  location.assign = location.replace;
  const values = {
    postMessage(message, options, transfer) { postTo(link, message, options, transfer); },
    focus() { }, blur() { }, close() { },
    closed: false, length: 0, opener: null, location,
  };
  for (const [name, value] of Object.entries(values)) defineProperty(w, name, { value, configurable: true });
  for (const name of ["window", "self", "frames"]) defineProperty(w, name, { get() { return w; }, configurable: true });
  const sibling = typeof key === "string" && key.startsWith("sibling:");
  defineProperty(w, "parent", { get() { return element ? G : sibling ? parentWindow() : (n.embedded() > 1 ? topWindow() : w); }, configurable: true });
  if (key === "parent") {
    // parent.frames["name"]: another frame of the parent, reached through it
    const frames = new Proxy(w, {
      get(target, k, receiver) {
        if (typeof k === "string" && !(k in target) && !/^\d+$/.test(k)) return siblingWindow(k);
        return Reflect.get(target, k, receiver);
      },
    });
    defineProperty(w, "frames", { get() { return frames; }, configurable: true });
  }
  defineProperty(w, "top", { get() { return element ? G.top : topWindow(); }, configurable: true });
  remoteWindows.set(key, w);
  return w;
}
function parentWindow() { return n.embedded() ? remoteWindow("parent", [1, 0], null) : G; }
function siblingWindow(name) { return remoteWindow("sibling:" + name, [4, name], null); }
function topWindow() { const d = n.embedded(); return d === 0 ? G : d === 1 ? parentWindow() : remoteWindow("top", [2, 0], null); }
// As in HTML, a frame with srcdoc, or an empty src (which src reads as the page's address),
// shows about:blank; others with an http(s) address load in a process of their own
function frameIsRemote(element) {
  const src = (element.getAttribute("src") || "").trim();
  return !element.hasAttribute("srcdoc") && src !== "" && /^https?:/i.test(element.src);
}
// Documents of frames without an address: frames in them have windows too
const blankDocuments = new WeakSet();
const frameOfDocument = new WeakMap(); // their document -> the iframe element
function frameWindow(element) {
  const top = shadowRootOf(handle(element));
  if (top !== documentHandle && !blankDocuments.has(wrap(top))) return null;
  return frameIsRemote(element) ? remoteWindow(element, [0, handle(element)], element) : blankWindow(element);
}
// A frame without an address (about:blank, srcdoc) has the page's origin: its window is reached
// at once, with a document of its own and the page's globals (String, Array...)
const blankWindows = new WeakMap();
function blankWindow(element) {
  let w = blankWindows.get(element);
  if (w) return w;
  w = Object.create(G);
  const doc = implementation.createHTMLDocument("");
  blankDocuments.add(doc);
  frameOfDocument.set(doc, element);
  const location = Object.create(null);
  const values = { href: "about:blank", protocol: "about:", host: "", hostname: "", port: "", pathname: "blank",
    search: "", hash: "", origin: G.location.origin, ancestorOrigins: [] };
  for (const [name, value] of Object.entries(values)) defineProperty(location, name, { value, enumerable: true });
  location.toString = () => "about:blank";
  location.replace = location.assign = v => { element.src = str(v); };
  location.reload = () => { };
  const own = {
    document: doc, location, frameElement: element, opener: null, closed: false, length: 0,
    name: element.getAttribute("name") || "",
    postMessage(message, targetOrigin) {
      const data = structuredClone(message);
      setTimeout(() => w.dispatchEvent(new MessageEvent("message", { data, origin: G.location.origin, source: G })), 0);
    },
    focus() { }, blur() { }, close() { },
  };
  for (const [name, value] of Object.entries(own)) defineProperty(w, name, { value, writable: true, configurable: true });
  for (const name of ["window", "self", "frames", "globalThis"]) defineProperty(w, name, { get() { return w; }, configurable: true });
  defineProperty(w, "parent", { get() { return G; }, configurable: true });
  defineProperty(w, "top", { get() { return G.top; }, configurable: true });
  blankWindows.set(element, w);
  return w;
}

/* Workers: each runs in a copy of the browser of its own, as a frame nobody sees. In that copy
   postMessage goes to the Worker object of the page and its messages come to the global. */
const inWorker = n.worker();
const [workerModule, workerSource] = inWorker ? n.workerScript() : [false, null];
const workers = new Map(); // id -> Worker
class Worker extends EventTarget {
  constructor(url, options = {}) {
    super();
    if (url === undefined) throw new TypeError("Failed to construct 'Worker': 1 argument required, but only 0 present.");
    let href;
    try { href = new URL(str(url), documentBase()).href; }
    catch (e) { throw domError("SyntaxError", `Failed to construct 'Worker': The URL '${url}' is invalid.`); }
    const type = options?.type ?? "classic";
    if (type !== "classic" && type !== "module")
      throw new TypeError(`Failed to construct 'Worker': The provided value '${type}' is not a valid enum value of type WorkerType.`);
    // Scripts of the page's own origin, or blob: addresses it made
    let id = 0;
    if (/^(https?|blob):/i.test(href)) {
      if (new URL(href).origin !== location.origin)
        throw domError("SecurityError", `Failed to construct 'Worker': Script at '${href}' cannot be accessed from origin '${location.origin}'.`);
      const blob = href.startsWith("blob:") ? blobs.get(href) : null;
      const source = blob ? new TextDecoder().decode(blobBytes(blob)) : null;
      if (blob || !href.startsWith("blob:")) id = n.worker(href, type, source);
    }
    hidden(this, "_id", id);
    if (id) workers.set(id, this);
    else setTimeout(() => fire(this, "error", { message: `The worker ${href} could not start` }, ErrorEvent), 0);
  }
  postMessage(message, transfer) {
    if (transfer && !Array.isArray(transfer)) transfer = transfer.transfer;
    if (this._id) postTo([3, this._id], message, { targetOrigin: "*", transfer });
  }
  terminate() {
    if (!this._id) return;
    n.worker(this._id, true);
    workers.delete(this._id);
    hidden(this, "_id", 0);
  }
}
defineHandlers(Worker.prototype, ["message", "messageerror", "error"]);
function importScripts(...urls) {
  if (workerModule) throw new TypeError("Module scripts don't support importScripts().");
  for (const url of urls) {
    const href = new URL(str(url), location.href).href;
    const source = n.loadSync(href);
    if (source === null) throw domError("NetworkError", `The script ${href} could not be loaded`);
    const [ok, error] = n.run(source, href, 1);
    if (!ok) throw new Error(error);
  }
}

function receiveMessage(text, origin, kind, x) {
  let envelope;
  try { envelope = JSON.parse(text); } catch (e) { return; }
  const element = kind === 0 ? wrap(x) : null;
  const link = kind === 0 ? [0, x] : kind === 1 ? [1, 0] : kind === 3 ? [3, x] : kind === 5 ? [4, x] : [2, 0];
  if (envelope.p && !ports.has(envelope.p) && relays.has(envelope.p)) return relayMessage(envelope, text, link);
  let decoded;
  try { decoded = decodeClone(envelope.d, link); }
  catch (e) { fire(G, "messageerror", { data: null, origin, source: null }, MessageEvent); return; }
  if (envelope.p) {
    const port = ports.get(envelope.p);
    if (port) portDeliver(port, decoded.value, decoded.ports);
    return;
  }
  if (kind === 3) {
    const worker = workers.get(x);
    if (worker) fire(worker, "message", { data: decoded.value, origin: "", source: null, ports: decoded.ports }, MessageEvent);
    return;
  }
  if (inWorker) {
    fire(G, "message", { data: decoded.value, origin: "", source: null, ports: decoded.ports }, MessageEvent);
    return;
  }
  const source = kind === 0 ? (element && frameWindow(element)) : kind === 1 ? parentWindow() : kind === 5 ? siblingWindow(x) : null;
  fire(G, "message", { data: decoded.value, origin, source, ports: decoded.ports }, MessageEvent);
}

const crypto = {
  getRandomValues(array) {
    if (!ArrayBuffer.isView(array) || array instanceof Float32Array || array instanceof Float64Array || array instanceof DataView)
      throw domError("TypeMismatchError", "getRandomValues needs an integer array");
    if (array.byteLength > 65536) throw domError("QuotaExceededError", "More than 65536 bytes were asked for");
    const bytes = new Uint8Array(array.buffer, array.byteOffset, array.byteLength);
    bytes.set(n.random(array.byteLength));
    return array;
  },
  randomUUID() {
    const b = n.random(16);
    b[6] = (b[6] & 15) | 64;
    b[8] = (b[8] & 63) | 128;
    const hex = b.map(x => x.toString(16).padStart(2, "0")).join("");
    return `${hex.slice(0, 8)}-${hex.slice(8, 12)}-${hex.slice(12, 16)}-${hex.slice(16, 20)}-${hex.slice(20)}`;
  },
};
class Crypto { constructor() { illegal(); } }
Object.setPrototypeOf(crypto, Crypto.prototype);
// SubtleCrypto: digest only, worked out at once by the browser
class SubtleCrypto {
  constructor() { illegal(); }
  digest(algorithm, data) {
    return new Promise((resolve, reject) => {
      const name = str(algorithm && typeof algorithm === "object" ? algorithm.name : algorithm).toUpperCase();
      let bytes;
      if (data instanceof ArrayBuffer) bytes = data;
      else if (ArrayBuffer.isView(data)) bytes = data.buffer.slice(data.byteOffset, data.byteOffset + data.byteLength);
      else { reject(new TypeError("digest needs an ArrayBuffer or a view of one")); return; }
      const result = n.digest(name, bytes);
      if (result === undefined) reject(domError("NotSupportedError", `The algorithm ${name} is not supported`));
      else resolve(result);
    });
  }
}
defineProperty(crypto, "subtle", { value: Object.create(SubtleCrypto.prototype), enumerable: true, configurable: true });

class AbortSignal extends EventTarget {
  constructor() { super(); illegal(); }
  get aborted() { return !!extra(this).aborted; }
  get reason() { return extra(this).reason; }
  throwIfAborted() { if (this.aborted) throw this.reason; }
  static abort(reason) { const s = newSignal(); abortSignal(s, reason); return s; }
  static timeout(ms) { const s = newSignal(); setTimeout(() => abortSignal(s, domError("TimeoutError", "The operation timed out")), ms); return s; }
  static any(signals) {
    const s = newSignal();
    for (const other of signals) {
      if (other.aborted) { abortSignal(s, other.reason); break; }
      other.addEventListener("abort", () => abortSignal(s, other.reason));
    }
    return s;
  }
}
defineHandlers(AbortSignal.prototype, ["abort"]);
function newSignal() { return Object.create(AbortSignal.prototype); }
function abortSignal(signal, reason) {
  const e = extra(signal);
  if (e.aborted) return;
  e.aborted = true;
  e.reason = reason === undefined ? domError("AbortError", "This operation was aborted") : reason;
  fire(signal, "abort", {});
}
class AbortController {
  constructor() { hidden(this, "_signal", newSignal()); }
  get signal() { return this._signal; }
  abort(reason) { abortSignal(this._signal, reason); }
}

class Blob {
  constructor(parts = [], options = {}) {
    const chunks = [];
    for (const p of parts) {
      if (p instanceof Blob) chunks.push(blobBytes(p));
      else if (p instanceof ArrayBuffer) chunks.push(new Uint8Array(p));
      else if (ArrayBuffer.isView(p)) chunks.push(new Uint8Array(p.buffer, p.byteOffset, p.byteLength));
      else chunks.push(new TextEncoder().encode(str(p)));
    }
    const size = chunks.reduce((s, c) => s + c.length, 0);
    const bytes = new Uint8Array(size);
    let at = 0;
    for (const c of chunks) { bytes.set(c, at); at += c.length; }
    hidden(this, "_bytes", bytes);
    hidden(this, "_type", /^[\x20-\x7E]*$/.test(str(options.type ?? "")) ? str(options.type ?? "").toLowerCase() : "");
  }
  get size() { return this._bytes.length; }
  get type() { return this._type; }
  slice(start = 0, end = this.size, type = "") { const b = new Blob([], { type }); hidden(b, "_bytes", this._bytes.slice(start, end)); return b; }
  text() { return Promise.resolve(new TextDecoder().decode(this._bytes)); }
  arrayBuffer() { return Promise.resolve(this._bytes.slice().buffer); }
  bytes() { return Promise.resolve(this._bytes.slice()); }
  stream() { throw domError("NotSupportedError", "Streams are not supported"); }
}
function blobBytes(blob) { return blob._bytes; }
class File extends Blob {
  constructor(parts, name, options = {}) { super(parts, options); hidden(this, "_name", str(name)); hidden(this, "_modified", options.lastModified ?? Date.now()); }
  get name() { return this._name; }
  get lastModified() { return this._modified; }
}
class FileReader extends EventTarget {
  constructor() { super(); this.readyState = 0; this.result = null; this.error = null; }
  #read(blob, how) {
    this.readyState = 1;
    setTimeout(() => {
      const bytes = blobBytes(blob);
      this.result = how === "text" ? new TextDecoder().decode(bytes) : how === "buffer" ? bytes.slice().buffer :
        how === "url" ? `data:${blob.type || "application/octet-stream"};base64,` + btoa(String.fromCharCode(...bytes)) : String.fromCharCode(...bytes);
      this.readyState = 2;
      fire(this, "load", {}, ProgressEvent);
      fire(this, "loadend", {}, ProgressEvent);
    }, 0);
  }
  readAsText(blob) { this.#read(blob, "text"); }
  readAsArrayBuffer(blob) { this.#read(blob, "buffer"); }
  readAsDataURL(blob) { this.#read(blob, "url"); }
  readAsBinaryString(blob) { this.#read(blob, "binary"); }
  abort() { }
}
defineHandlers(FileReader.prototype, ["load", "loadend", "loadstart", "progress", "error", "abort"]);

class FormData {
  constructor(form, submitter) {
    const list = [];
    if (form !== undefined) {
      if (!(form instanceof htmlClasses.HTMLFormElement)) throw new TypeError("FormData needs a form");
      for (const [k, v] of formEntries(form, submitter)) list.push([k, v]);
    }
    hidden(this, "_list", list);
  }
  append(name, value, filename) { this._list.push([str(name), formValue(value, filename)]); }
  delete(name) { this._list.splice(0, this._list.length, ...this._list.filter(p => p[0] !== str(name))); }
  get(name) { const p = this._list.find(p => p[0] === str(name)); return p ? p[1] : null; }
  getAll(name) { return this._list.filter(p => p[0] === str(name)).map(p => p[1]); }
  has(name) { return this._list.some(p => p[0] === str(name)); }
  set(name, value, filename) { name = str(name); const i = this._list.findIndex(p => p[0] === name); this.delete(name); this._list.splice(i < 0 ? this._list.length : i, 0, [name, formValue(value, filename)]); }
  forEach(f, self) { for (const [k, v] of this._list.slice()) f.call(self, v, k, this); }
  keys() { return this._list.map(p => p[0]).values(); }
  values() { return this._list.map(p => p[1]).values(); }
  entries() { return this._list.map(p => p.slice()).values(); }
  [Symbol.iterator]() { return this.entries(); }
}
function formValue(value, filename) {
  if (!(value instanceof Blob)) return str(value);
  if (value instanceof File && filename === undefined) return value;
  return new File([value], filename === undefined ? "blob" : str(filename), { type: value.type });
}
function formEntries(form, submitter) {
  const out = [];
  for (const c of formControls(form)) {
    const name = c.getAttribute("name");
    if (!name || c.disabled || c.closest("datalist")) continue;
    const t = c.localName === "input" ? c.type : c.localName;
    if (t === "checkbox" || t === "radio") { if (c.checked) out.push([name, c.value]); }
    else if (t === "submit" || t === "button" || t === "reset" || t === "image") { if (c === submitter && t !== "button" && t !== "reset") out.push([name, c.value]); }
    else if (t === "select") { for (const o of optionsOf(c)) if (o.selected && !o.disabled) out.push([name, o.value]); }
    else if (t === "file") out.push([name, new File([], "")]);
    else if (t !== "object" && t !== "fieldset" && t !== "output") out.push([name, c.value]);
  }
  return out;
}

// Observers look again when the page may have changed: after scrolling, changes of the DOM or
// of the page size, at most every 100 ms
const watchedObservers = new Set();
let observerTimer = 0, observerScrolls = 0, observerSeen = "";
function watchObservers() {
  if (observerTimer || !watchedObservers.size) return;
  observerTimer = setTimeout(() => {
    observerTimer = 0;
    const v = n.view(), now = [v[0], v[1], v[2], v[3], v[4], v[5], n.generation(), observerScrolls].join();
    if (now !== observerSeen) {
      observerSeen = now;
      // As in other browsers: all observers look at one layout of the page, then their
      // callbacks run (a callback that changes the page would lay it out again for the next)
      const observers = [...watchedObservers];
      for (const o of observers) o._gather();
      for (const o of observers) o._deliver();
    }
    watchObservers();
  }, 100);
}
function lookAgain() { observerSeen = ""; watchObservers(); }
function marginOf(text, width, height) {
  const parts = str(text).trim().split(/\s+/).map((p, i) => {
    const v = parseFloat(p) || 0;
    return p.endsWith("%") ? v / 100 * (i % 2 ? width : height) : v;
  });
  const [t = 0, r = t, b = t, l = r] = parts;
  return [t, r, b, l];
}
// Entries are of their class, so pages see that observers are there and do not replace them
// with scripts that watch every change of the document
class IntersectionObserverEntry {
  constructor(init = {}) {
    hidden(this, "_e", { time: init.time ?? 0, target: init.target ?? null, rootBounds: init.rootBounds ?? null,
      boundingClientRect: init.boundingClientRect ?? new DOMRect(), intersectionRect: init.intersectionRect ?? new DOMRect(),
      isIntersecting: !!init.isIntersecting, intersectionRatio: init.intersectionRatio ?? 0 });
  }
  get time() { return this._e.time; }
  get target() { return this._e.target; }
  get rootBounds() { return this._e.rootBounds; }
  get boundingClientRect() { return this._e.boundingClientRect; }
  get intersectionRect() { return this._e.intersectionRect; }
  get isIntersecting() { return this._e.isIntersecting; }
  get intersectionRatio() { return this._e.intersectionRatio; }
}
class ResizeObserverEntry { constructor() { illegal(); } }
class IntersectionObserver {
  constructor(callback, options = {}) {
    if (typeof callback !== "function") throw new TypeError("The callback is not a function");
    hidden(this, "_f", callback);
    hidden(this, "_targets", new Map()); // target -> the count of thresholds it passed, -1 when out
    hidden(this, "_records", []);
    defineProperty(this, "root", { value: options.root ?? null, enumerable: true });
    defineProperty(this, "rootMargin", { value: str(options.rootMargin ?? "0px"), enumerable: true });
    const thresholds = [].concat(options.threshold ?? 0).map(Number).sort((a, b) => a - b);
    if (thresholds.some(t => !(t >= 0 && t <= 1))) throw new RangeError("Thresholds must be between 0 and 1");
    defineProperty(this, "thresholds", { value: Object.freeze(thresholds), enumerable: true });
  }
  observe(target) {
    handle(target);
    if (this._targets.has(target)) return;
    this._targets.set(target, null);
    watchedObservers.add(this);
    lookAgain();
  }
  unobserve(target) { this._targets.delete(target); if (!this._targets.size) watchedObservers.delete(this); }
  disconnect() { this._targets.clear(); watchedObservers.delete(this); }
  takeRecords() { const r = this._records; this._records = []; return r; }
  _gather() {
    const view = n.view();
    let root = new DOMRect(0, 0, view[0], view[1]);
    if (this.root && this.root.nodeType === 1) {
      const g = geometry(this.root);
      root = g ? new DOMRect(g[0] + g[8], g[1] + g[9], g[4], g[5]) : new DOMRect();
    }
    const [mt, mr, mb, ml] = marginOf(this.rootMargin, root.width, root.height);
    const bounds = new DOMRect(root.x - ml, root.y - mt, root.width + ml + mr, root.height + mt + mb);
    const bl = bounds.left, bt = bounds.top, br = bounds.right, bb = bounds.bottom;
    for (const [target, before] of this._targets) {
      // The rectangle as numbers: a DOMRect only for an entry (geometry is null outside the document)
      const g = geometry(target);
      const left = g ? g[0] : 0, top = g ? g[1] : 0, width = g ? g[2] : 0, height = g ? g[3] : 0;
      const x0 = Math.max(Math.min(left, left + width), bl), y0 = Math.max(Math.min(top, top + height), bt);
      const x1 = Math.min(Math.max(left, left + width), br), y1 = Math.min(Math.max(top, top + height), bb);
      const meets = !!g && x1 >= x0 && y1 >= y0 && (x1 > x0 || y1 > y0 || width === 0 || height === 0);
      const area = width * height;
      const ratio = !meets ? 0 : area ? (x1 - x0) * (y1 - y0) / area : 1;
      let state = meets ? 0 : -1;
      if (meets) for (const t of this.thresholds) if (ratio >= t) ++state;
      if (state === before) continue;
      this._targets.set(target, state);
      this._records.push(new IntersectionObserverEntry({ target, isIntersecting: meets, intersectionRatio: ratio,
        boundingClientRect: new DOMRect(left, top, width, height),
        intersectionRect: meets ? new DOMRect(x0, y0, x1 - x0, y1 - y0) : new DOMRect(),
        rootBounds: bounds, time: n.now() - timeOrigin }));
    }
  }
  _deliver() {
    const records = this.takeRecords();
    if (records.length) try { this._f(records, this); } catch (error) { report(error); }
  }
}
class ResizeObserver {
  constructor(callback) {
    if (typeof callback !== "function") throw new TypeError("The callback is not a function");
    hidden(this, "_f", callback);
    hidden(this, "_targets", new Map()); // target -> "width height" it had
  }
  observe(target) {
    handle(target);
    if (this._targets.has(target)) return;
    this._targets.set(target, null);
    watchedObservers.add(this);
    lookAgain();
  }
  unobserve(target) { this._targets.delete(target); if (!this._targets.size) watchedObservers.delete(this); }
  disconnect() { this._targets.clear(); watchedObservers.delete(this); }
  _gather() {
    const entries = this._entries || [];
    hidden(this, "_entries", entries);
    for (const [target, before] of this._targets) {
      const g = connected(handle(target)) ? geometry(target) : null;
      const width = g ? g[4] : 0, height = g ? g[5] : 0, now = width + " " + height;
      if (now === before) continue;
      this._targets.set(target, now);
      const size = [{ inlineSize: width, blockSize: height }];
      entries.push(Object.assign(Object.create(ResizeObserverEntry.prototype), { target,
        contentRect: new DOMRect(0, 0, width, height), borderBoxSize: g ? [{ inlineSize: g[2], blockSize: g[3] }] : size,
        contentBoxSize: size, devicePixelContentBoxSize: size }));
    }
  }
  _deliver() {
    const entries = this._entries;
    if (!entries || !entries.length) return;
    hidden(this, "_entries", []);
    try { this._f(entries, this); } catch (error) { report(error); }
  }
}
// Web Animations: element.animate() and Animation objects. Each frame the values of running
// animations go into the element's inline style (without mutation records); numbers in values
// of the same shape are interpolated, other values change halfway.
class AnimationTimeline {
  constructor() { illegal(); }
  get currentTime() { return n.now() - timeOrigin; }
  get duration() { return null; }
}
class DocumentTimeline extends AnimationTimeline {
  constructor(options = {}) { const t = Object.create(DocumentTimeline.prototype); hidden(t, "_origin", Number(options.originTime) || 0); return t; }
  get currentTime() { return n.now() - timeOrigin - (this._origin || 0); }
}
const documentTimeline = Object.create(DocumentTimeline.prototype);
hidden(documentTimeline, "_origin", 0);

function cubicBezier(x1, y1, x2, y2) {
  const at = (a, b, t) => ((1 - 3 * b + 3 * a) * t + (3 * b - 6 * a)) * t * t + 3 * a * t;
  return x => {
    if (x <= 0 || x >= 1) return x <= 0 ? (x1 > 0 ? y1 / x1 * x : 0) : (x2 < 1 ? 1 + (y2 - 1) / (x2 - 1) * (x - 1) : 1);
    let lo = 0, hi = 1, t = x;
    for (let i = 0; i < 30; ++i) { const v = at(x1, x2, t); if (Math.abs(v - x) < 1e-6) break; if (v < x) lo = t; else hi = t; t = (lo + hi) / 2; }
    return at(y1, y2, t);
  };
}
const namedEasings = { linear: x => x, ease: cubicBezier(0.25, 0.1, 0.25, 1), "ease-in": cubicBezier(0.42, 0, 1, 1),
  "ease-out": cubicBezier(0, 0, 0.58, 1), "ease-in-out": cubicBezier(0.42, 0, 0.58, 1),
  "step-start": x => x > 0 ? 1 : 0, "step-end": x => x >= 1 ? 1 : 0 };
function easingOf(text) {
  text = str(text ?? "linear").trim();
  if (namedEasings[text]) return namedEasings[text];
  let m = /^cubic-bezier\(([^)]*)\)$/.exec(text);
  if (m) { const p = m[1].split(",").map(Number); if (p.length === 4 && p.every(Number.isFinite)) return cubicBezier(...p); }
  m = /^steps\(\s*(\d+)\s*(?:,\s*([a-z-]+))?\s*\)$/.exec(text);
  if (m) {
    const k = Math.max(1, +m[1]), pos = m[2] || "end";
    return x => { let s = Math.floor(x * k); if (pos === "start" || pos === "jump-start" || pos === "jump-both") ++s;
      const total = pos === "jump-both" ? k + 1 : pos === "jump-none" ? k - 1 || 1 : k; return Math.min(Math.max(s / total, 0), 1); };
  }
  if (/^linear\(/.test(text)) return x => x;
  throw new TypeError(`'${text}' is not a valid value for easing`);
}

const cssName = name => name === "cssFloat" ? "float" : name.startsWith("--") ? name : name.replace(/[A-Z]/g, c => "-" + c.toLowerCase());
const frameKeys = new Set(["offset", "easing", "composite"]);
function normalizeKeyframes(keyframes) {
  if (keyframes == null) return [];
  let frames;
  if (Array.isArray(keyframes) || typeof keyframes[Symbol.iterator] === "function") frames = [...keyframes].map(k => ({ ...k }));
  else {
    // Property-indexed: { opacity: [0, 1] }; each list spreads over 0..1, one value is the end
    const at = new Map();
    const frameAt = offset => { if (!at.has(offset)) at.set(offset, { offset }); return at.get(offset); };
    const easings = keyframes.easing === undefined ? [] : [].concat(keyframes.easing);
    for (const [k, v] of Object.entries(keyframes)) {
      if (frameKeys.has(k)) continue;
      const list = Array.isArray(v) ? v : [v];
      list.forEach((value, i) => {
        const f = frameAt(list.length === 1 ? 1 : i / (list.length - 1));
        f[k] = value;
        if (easings.length && list.length > 1) f.easing = easings[i % easings.length];
      });
    }
    frames = [...at.values()].sort((a, b) => a.offset - b.offset);
  }
  const out = frames.map(f => {
    const props = {};
    for (const [k, v] of Object.entries(f)) if (!frameKeys.has(k) && v !== undefined) props[cssName(k)] = str(v);
    return { offset: f.offset == null ? null : Number(f.offset), easing: str(f.easing ?? "linear"), composite: f.composite ?? "auto", props };
  });
  // Offsets that are missing are spread evenly between the known ones
  if (out.length) {
    if (out.length === 1 && out[0].offset == null) out[0].offset = 1;
    if (out[0].offset == null) out[0].offset = 0;
    if (out[out.length - 1].offset == null) out[out.length - 1].offset = 1;
    for (let i = 1; i < out.length; ++i) if (out[i].offset == null) {
      let j = i; while (out[j].offset == null) ++j;
      const a = out[i - 1].offset, b = out[j].offset;
      for (let k = i; k < j; ++k) out[k].offset = a + (b - a) * (k - i + 1) / (j - i + 1);
    }
  }
  return out;
}
function timingOf(options) {
  const o = typeof options === "number" ? { duration: options } : options && typeof options === "object" ? options : {};
  const t = { delay: Number(o.delay) || 0, endDelay: Number(o.endDelay) || 0, fill: o.fill ?? "auto",
    iterationStart: Number(o.iterationStart) || 0, iterations: o.iterations === undefined ? 1 : Number(o.iterations),
    duration: o.duration === undefined || o.duration === "auto" ? "auto" : Number(o.duration),
    direction: o.direction ?? "normal", easing: str(o.easing ?? "linear") };
  if (t.iterations < 0 || Number.isNaN(t.iterations)) throw new TypeError("iterations must not be negative");
  if (t.duration !== "auto" && (t.duration < 0 || Number.isNaN(t.duration))) throw new TypeError("duration must not be negative");
  easingOf(t.easing);
  return t;
}

// Values: numbers (with units) in the same template interpolate
function splitValue(v) {
  const nums = [], units = [];
  const template = v.replace(/(-?(?:\d+\.?\d*|\.\d+)(?:e[+-]?\d+)?)([a-z%]*)/gi, (_, num, unit) => { nums.push(parseFloat(num)); units.push(unit); return "\u0001"; });
  return { template, nums, units };
}
function mixValues(a, b, p) {
  if (a === b) return a;
  const x = splitValue(a), y = splitValue(b);
  if (x.template !== y.template || x.nums.length !== y.nums.length) return p < 0.5 ? a : b;
  let i = 0;
  for (let k = 0; k < x.nums.length; ++k) {
    if (x.units[k] !== y.units[k] && x.nums[k] !== 0 && y.nums[k] !== 0) return p < 0.5 ? a : b;
  }
  return x.template.replace(/\u0001/g, () => {
    const k = i++, unit = x.units[k] || y.units[k];
    let v = x.nums[k] + (y.nums[k] - x.nums[k]) * p;
    if (/^(?:rgba?|hsla?)\(/i.test(a) && k < 3 && /^rgb/i.test(a)) v = Math.round(v);
    return +v.toFixed(4) + unit;
  });
}

class AnimationEffect {
  constructor() { illegal(); }
  getTiming() { return { ...this._timing }; }
  getComputedTiming() {
    const t = this._timing, duration = t.duration === "auto" ? 0 : t.duration;
    const active = duration * t.iterations;
    const a = this._animation, local = a ? a.currentTime : null;
    const out = { ...t, duration, activeDuration: active, endTime: Math.max(t.delay + active + t.endDelay, 0),
      localTime: local, progress: null, currentIteration: null, fill: t.fill === "auto" ? "none" : t.fill };
    const s = local == null ? null : effectState(this, local);
    if (s) { out.progress = s.progress; out.currentIteration = s.iteration; }
    return out;
  }
  updateTiming(timing = {}) { this._timing = timingOf({ ...this._timing, ...timing }); this._easing = easingOf(this._timing.easing); if (this._animation) this._animation._update(); }
}
// The progress of an effect at a local time, or null when it does not apply
function effectState(effect, local) {
  const t = effect._timing, duration = t.duration === "auto" ? 0 : t.duration;
  const active = duration * t.iterations, fill = t.fill === "auto" ? "none" : t.fill;
  let iterTime;
  if (local < t.delay) {
    if (fill !== "backwards" && fill !== "both") return null;
    iterTime = t.iterationStart;
  } else if (local >= t.delay + active) {
    if (fill !== "forwards" && fill !== "both") return null;
    iterTime = t.iterationStart + t.iterations;
    if (iterTime % 1 === 0 && iterTime > 0 && t.iterations > 0) iterTime -= 1e-9;
  } else iterTime = t.iterationStart + (duration ? (local - t.delay) / duration : 0);
  if (!Number.isFinite(iterTime)) iterTime = t.iterationStart;
  const iteration = Math.floor(iterTime);
  let progress = iterTime - iteration;
  if (local >= t.delay + active && progress > 1 - 1e-6) progress = 1;
  const reverse = t.direction === "reverse" || (t.direction === "alternate" && iteration % 2) ||
    (t.direction === "alternate-reverse" && !(iteration % 2));
  if (reverse) progress = 1 - progress;
  return { progress: effect._easing(progress), iteration };
}
class KeyframeEffect extends AnimationEffect {
  constructor(target, keyframes, options) {
    const e = Object.create(new.target ? new.target.prototype : KeyframeEffect.prototype);
    if (target instanceof KeyframeEffect) {
      hidden(e, "_target", target._target); hidden(e, "_frames", target._frames.map(f => ({ ...f, props: { ...f.props } })));
      hidden(e, "_timing", { ...target._timing });
    } else {
      hidden(e, "_target", target ?? null); hidden(e, "_frames", normalizeKeyframes(keyframes)); hidden(e, "_timing", timingOf(options));
    }
    hidden(e, "_easing", easingOf(e._timing.easing));
    hidden(e, "_animation", null);
    hidden(e, "_base", {});
    hidden(e, "pseudoElement", options && options.pseudoElement || null);
    hidden(e, "composite", options && options.composite || "replace");
    return e;
  }
  get target() { return this._target; }
  set target(v) { this._animation && this._animation._clear(); this._target = v ?? null; }
  getKeyframes() {
    return this._frames.map(f => {
      const o = { offset: f.offset, computedOffset: f.offset, easing: f.easing, composite: f.composite };
      for (const [k, v] of Object.entries(f.props)) o[k.startsWith("--") ? k : k.replace(/-([a-z])/g, (_, c) => c.toUpperCase())] = v;
      return o;
    });
  }
  setKeyframes(k) { this._frames = normalizeKeyframes(k); if (this._animation) this._animation._update(); }
  // The values of the properties at progress p
  _values(p) {
    const frames = this._frames, out = {};
    if (!frames.length) return out;
    const names = new Set(frames.flatMap(f => Object.keys(f.props)));
    for (const name of names) {
      const list = frames.filter(f => name in f.props);
      const target = this._target;
      // The value under the animation, taken once before it writes its own
      const base = () => {
        if (name in this._base) return this._base[name];
        const saved = target && target.nodeType === 1 ? inlineBefore(target).get(name) : "";
        return this._base[name] = saved || (target && target.nodeType === 1 ? G.getComputedStyle(target).getPropertyValue(name) : "");
      };
      // Missing ends take the value without the animation
      const ends = [...list];
      if (ends[0].offset !== 0) ends.unshift({ offset: 0, easing: "linear", props: { [name]: base() } });
      if (ends[ends.length - 1].offset !== 1) ends.push({ offset: 1, easing: "linear", props: { [name]: base() } });
      let i = 0;
      while (i < ends.length - 2 && p >= ends[i + 1].offset) ++i;
      const a = ends[i], b = ends[i + 1];
      const span = b.offset - a.offset;
      let local = span > 0 ? (p - a.offset) / span : 1;
      try { local = easingOf(a.easing)(local); } catch (e) { }
      out[name] = mixValues(a.props[name], b.props[name], local);
    }
    return out;
  }
}

// The inline values elements had before animations wrote theirs, by property
const inlineSaved = new WeakMap();
function inlineBefore(element) {
  let m = inlineSaved.get(element);
  if (!m) inlineSaved.set(element, m = new Map());
  return m;
}
function writeStyle(element, name, value) {
  const style = element.style;
  const m = inlineBefore(element);
  if (!m.has(name)) m.set(name, style.getPropertyValue(name));
  if (style.getPropertyValue(name) === value) return;
  mutationsMuted = true;
  try { style.setProperty(name, value); } finally { mutationsMuted = false; }
}
function restoreStyle(element, name) {
  const m = inlineBefore(element);
  if (!m.has(name)) return;
  // Another animation of the element may still hold the property
  for (const a of runningAnimations) if (a._writes.has(name) && a.effect && a.effect._target === element) return;
  const old = m.get(name);
  m.delete(name);
  mutationsMuted = true;
  try { if (old) element.style.setProperty(name, old); else element.style.removeProperty(name); } finally { mutationsMuted = false; }
}

const runningAnimations = new Set();
let animationFrame = 0;
function animationTick() {
  animationFrame = 0;
  for (const a of [...runningAnimations]) a._update();
  // _update wakes the next frame itself; asking here as well would double the frames each time
  if ([...runningAnimations].some(a => a.playState === "running")) wakeAnimations();
}
function wakeAnimations() { if (!animationFrame) animationFrame = G.requestAnimationFrame(animationTick); }
let animationSerial = 0;
const AnimationPlaybackEvent = eventClass("AnimationPlaybackEvent", Event, [["currentTime", null], ["timelineTime", null]]);

class Animation extends EventTarget {
  constructor(effect = null, timeline = documentTimeline) {
    super();
    hidden(this, "_effect", null);
    hidden(this, "_timeline", timeline);
    hidden(this, "_start", null);      // start time on the timeline while playing
    hidden(this, "_hold", null);       // current time while paused or idle
    hidden(this, "_rate", 1);
    hidden(this, "_state", "idle");
    hidden(this, "_writes", new Set());
    hidden(this, "_finishedDone", false);
    hidden(this, "_serial", ++animationSerial);
    this.id = "";
    this._newPromises();
    this.effect = effect;
  }
  _newPromises() {
    let ok, no;
    const p = new Promise((a, b) => { ok = a; no = b; });
    p.catch(() => { });
    hidden(this, "_finished", { promise: p, ok, no });
    if (!this._ready || this._ready.done) {
      let r, j;
      const q = new Promise((a, b) => { r = a; j = b; });
      q.catch(() => { });
      hidden(this, "_ready", { promise: q, ok: r, no: j, done: false });
    }
  }
  get effect() { return this._effect; }
  set effect(e) {
    if (this._effect) { this._clear(); this._effect._animation = null; }
    this._effect = e ?? null;
    if (e) { if (e._animation && e._animation !== this) e._animation.effect = null; e._animation = this; }
    this._update();
  }
  get timeline() { return this._timeline; }
  set timeline(t) { const time = this.currentTime; this._timeline = t; if (time != null) this.currentTime = time; }
  _now() { return this._timeline ? this._timeline.currentTime : null; }
  get startTime() { return this._start; }
  set startTime(v) {
    if (v == null) { this._hold = this.currentTime; this._start = null; }
    else { this._start = Number(v); this._hold = null; this._state = "running"; runningAnimations.add(this); wakeAnimations(); }
    this._update();
  }
  get currentTime() {
    if (this._hold != null) return this._hold;
    if (this._start == null) return null;
    const now = this._now();
    return now == null ? null : (now - this._start) * this._rate;
  }
  set currentTime(v) {
    v = Number(v);
    if (this._start != null && this._state === "running" && this._rate) this._start = this._now() - v / this._rate;
    else this._hold = v;
    this._finishedDone = false;
    this._update();
  }
  get playbackRate() { return this._rate; }
  set playbackRate(r) { const t = this.currentTime; this._rate = Number(r); if (t != null) this.currentTime = t; }
  updatePlaybackRate(r) { this.playbackRate = r; }
  get pending() { return false; }
  get replaceState() { return "active"; }
  get ready() { return this._ready.promise; }
  get finished() { return this._finished.promise; }
  _end() { const e = this._effect; return e ? e.getComputedTiming().endTime : 0; }
  get playState() {
    if (this._state === "idle") return "idle";
    if (this._state === "paused") return "paused";
    const t = this.currentTime;
    if (t != null && ((this._rate > 0 && t >= this._end()) || (this._rate < 0 && t <= 0))) return "finished";
    return "running";
  }
  play() {
    const end = this._end();
    let t = this.currentTime;
    if (this._rate > 0 && (t == null || t < 0 || t >= end)) t = 0;
    else if (this._rate < 0 && (t == null || t <= 0 || t > end)) {
      if (end === Infinity) throw domError("InvalidStateError", "The animation has no end to play back from");
      t = end;
    } else if (t == null) t = 0;
    if (this.playState === "finished" || this._finishedDone) { this._finishedDone = false; this._newPromises(); }
    this._state = "running";
    this._hold = null;
    this._start = this._now() - t / (this._rate || 1);
    runningAnimations.add(this);
    this._readyNow();
    this._update();
    wakeAnimations();
  }
  pause() {
    if (this._state === "paused") return;
    const t = this.currentTime ?? (this._rate < 0 ? this._end() : 0);
    this._state = "paused";
    this._hold = t;
    this._start = null;
    runningAnimations.add(this);
    this._readyNow();
    this._update();
  }
  _readyNow() {
    const r = this._ready;
    if (!r.done) { r.done = true; queueMicrotask(() => r.ok(this)); }
  }
  finish() {
    if (!this._rate || (this._rate > 0 && this._end() === Infinity)) throw domError("InvalidStateError", "The animation cannot finish");
    const t = this._rate > 0 ? this._end() : 0;
    this._hold = null;
    this._state = "running";
    this._start = this._now() - t / this._rate;
    runningAnimations.add(this);
    this._readyNow();
    this._update();
  }
  cancel() {
    if (this._state !== "idle") {
      this._clear();
      if (!this._ready.done) this._ready.no(domError("AbortError", "The animation was canceled"));
      this._ready.done = true;
      if (!this._finishedDone) this._finished.no(domError("AbortError", "The animation was canceled"));
      this._newPromises();
      this._state = "idle";
      this._start = this._hold = null;
      runningAnimations.delete(this);
      const event = new AnimationPlaybackEvent("cancel", { currentTime: null, timelineTime: this._now() });
      queueMicrotask(() => this.dispatchEvent(event));
    }
  }
  reverse() { this._rate = -this._rate; this.play(); }
  persist() { }
  commitStyles() {
    const e = this._effect;
    if (!e || !e._target) return;
    const values = this._values();
    for (const name of Object.keys(values)) { const m = inlineBefore(e._target); m.delete(name); e._target.style.setProperty(name, values[name]); }
  }
  _values() {
    const e = this._effect, t = this.currentTime;
    if (!e || t == null || this._state === "idle") return null;
    const s = effectState(e, t);
    return s ? e._values(s.progress) : null;
  }
  _clear() {
    const e = this._effect;
    const writes = [...this._writes];
    this._writes.clear();
    if (e) e._base = {};
    if (e && e._target && e._target.nodeType === 1) for (const name of writes) restoreStyle(e._target, name);
  }
  _update() {
    const e = this._effect;
    if (this._state === "idle") return;
    const values = this._values();
    if (e && e._target && e._target.nodeType === 1) {
      if (values) {
        for (const [name, value] of Object.entries(values)) { this._writes.add(name); writeStyle(e._target, name, value); }
      } else this._clear();
    }
    if (this.playState === "finished" && !this._finishedDone) {
      this._finishedDone = true;
      if (!values) runningAnimations.delete(this);
      const fin = this._finished;
      const event = new AnimationPlaybackEvent("finish", { currentTime: this.currentTime, timelineTime: this._now() });
      queueMicrotask(() => { fin.ok(this); this.dispatchEvent(event); });
    }
    if (this._state === "running" && this.playState === "running") wakeAnimations();
  }
}
defineHandlers(Animation.prototype, ["finish", "cancel", "remove"]);
function animationsOf(element, subtree) {
  return [...runningAnimations].filter(a => a._effect && a._effect._target && a.playState !== "idle" &&
    (a.playState !== "finished" || a._writes.size) &&
    (element === null || a._effect._target === element || (subtree && element.contains(a._effect._target))))
    .sort((a, b) => a._serial - b._serial);
}

// Intl comes from INTL.JS when a script first reaches it, as few pages use it
let intlObject;
function intl() {
  if (!intlObject) {
    const source = n.webFile("INTL.JS");
    intlObject = source ? new Function("navigator", "zone", source + "\nreturn Intl;")(G.navigator, n.zone) : {};
  }
  return intlObject;
}

class PerformanceObserver {
  constructor(callback) { hidden(this, "_f", callback); }
  observe() { }
  disconnect() { }
  takeRecords() { return []; }
  static get supportedEntryTypes() { return ["mark", "measure", "navigation", "resource"]; }
}

// Storage: sessionStorage while the window is open, localStorage on the disk, by origin
class Storage {
  constructor() { illegal(); }
  get length() { return storageCall(this, 0); }
  key(i) { return storageCall(this, 1, Number(i) >>> 0); }
  getItem(key) { return storageCall(this, 2, str(key)); }
  setItem(key, value) {
    if (!storageCall(this, 3, str(key), str(value)))
      throw domError("QuotaExceededError", `Setting the value of '${key}' exceeded the quota.`);
  }
  removeItem(key) { storageCall(this, 4, str(key)); }
  clear() { storageCall(this, 5); }
}
function storageCall(storage, op, a, b) {
  const r = n.storage(extra(storage).kind, op, a, b);
  if (r === undefined && op <= 3) throw domError("SecurityError", "Storage is not available for this document");
  return r;
}
function storageKeys(storage) {
  const out = [], count = storageCall(storage, 0);
  for (let i = 0; i < count; ++i) out.push(storageCall(storage, 1, i));
  return out;
}
function makeStorage(kind) {
  const s = Object.create(Storage.prototype);
  extra(s).kind = kind;
  return new Proxy(s, {
    get(t, key) { if (typeof key === "string" && !(key in t)) return t.getItem(key) ?? undefined; const v = Reflect.get(t, key, t); return typeof v === "function" ? v.bind(t) : v; },
    set(t, key, value) { if (typeof key === "string") t.setItem(key, value); return true; },
    has(t, key) { return typeof key === "string" ? t.getItem(key) !== null || key in t : key in t; },
    deleteProperty(t, key) { if (typeof key === "string") t.removeItem(key); return true; },
    ownKeys(t) { return storageKeys(t); },
    getOwnPropertyDescriptor(t, key) { const v = typeof key === "string" ? t.getItem(key) : null; return v === null ? undefined : { value: v, writable: true, enumerable: true, configurable: true }; },
  });
}
const sessionStorage = makeStorage(0), localStorage = makeStorage(1);

const cookies = { get() { return n.cookie(); }, set(v) { n.cookie(v); } };

/* The network: XMLHttpRequest, fetch and sendBeacon go to the browser's queue (n.fetch), which
   applies CORS and cookies and answers through the fetched hook. */

const fetches = new Map(); // id -> callback
let fetchSerial = 0;
const MODES = { cors: 0, "no-cors": 1, "same-origin": 2, navigate: 0 };
const CREDENTIALS = { omit: 0, "same-origin": 1, include: 2 };

// Sends a request; done gets { status, url, headers, buffer, type } or { error }. The id, or 0.
function sendRequest(o, done) {
  const id = ++fetchSerial;
  const flags = (MODES[o.mode] ?? 0) | ((CREDENTIALS[o.credentials] ?? 1) << 2) | (o.redirect === "manual" ? 16 : 0);
  const headers = o.headers.map(([k, v]) => `${k}: ${v}\r\n`).join("");
  const r = n.fetch(done ? id : 0, o.method, o.url, headers, o.body ?? null, flags);
  if (r !== 0) {
    if (done) setTimeout(() => done({ error: str(r) }), 0);
    return 0;
  }
  if (done) fetches.set(id, done);
  return id;
}
function fetched(id, status, url, headers, buffer, type, error) {
  const done = fetches.get(id);
  if (!done) return;
  fetches.delete(id);
  done(error !== undefined ? { error } : { status, url, headers, buffer, type });
}
// The status text and the headers of the lines of an answer
function parseHeaders(text) {
  const lines = str(text ?? "").split("\r\n");
  const first = lines.shift() || "";
  const m = /^HTTP\/[\d.]+ \d+ ?(.*)$/.exec(first);
  const list = [];
  for (const line of lines) {
    const i = line.indexOf(":");
    if (i > 0) list.push([line.slice(0, i).trim().toLowerCase(), line.slice(i + 1).trim()]);
  }
  return { statusText: m ? m[1] : "", list };
}
function mimeCharset(type) { const m = /;\s*charset\s*=\s*"?([^";\s]+)/i.exec(type || ""); return m ? m[1] : ""; }
function bufferOf(view) { return view.buffer.slice(view.byteOffset, view.byteOffset + view.byteLength); }

// A body for sending: { data: string, ArrayBuffer or null, type }
function extractBody(body) {
  if (body === null || body === undefined) return { data: null, type: null };
  if (typeof body === "string") return { data: body, type: "text/plain;charset=UTF-8" };
  if (body instanceof URLSearchParams) return { data: body.toString(), type: "application/x-www-form-urlencoded;charset=UTF-8" };
  if (body instanceof Blob) return { data: bufferOf(blobBytes(body)), type: body.type || null };
  if (body instanceof ArrayBuffer) return { data: body.slice(0), type: null };
  if (ArrayBuffer.isView(body)) return { data: bufferOf(body), type: null };
  if (body instanceof FormData) {
    const boundary = "----SYtemFormBoundary" + Math.random().toString(16).slice(2, 14);
    const encoder = new TextEncoder(), parts = [];
    const quote = s => str(s).replace(/"/g, "%22").replace(/\r/g, "%0D").replace(/\n/g, "%0A");
    for (const [name, value] of body) {
      if (value instanceof Blob) {
        parts.push(encoder.encode(`--${boundary}\r\nContent-Disposition: form-data; name="${quote(name)}"; filename="${quote(value.name ?? "blob")}"\r\nContent-Type: ${value.type || "application/octet-stream"}\r\n\r\n`));
        parts.push(blobBytes(value));
        parts.push(encoder.encode("\r\n"));
      } else
        parts.push(encoder.encode(`--${boundary}\r\nContent-Disposition: form-data; name="${quote(name)}"\r\n\r\n${str(value).replace(/\r?\n|\r/g, "\r\n")}\r\n`));
    }
    parts.push(encoder.encode(`--${boundary}--\r\n`));
    return { data: new Blob(parts)._bytes.slice().buffer, type: `multipart/form-data; boundary=${boundary}` };
  }
  if (body instanceof Document) return { data: body.documentElement ? body.documentElement.outerHTML : "", type: "text/html;charset=UTF-8" };
  return { data: str(body), type: "text/plain;charset=UTF-8" };
}

const forbiddenMethods = ["CONNECT", "TRACE", "TRACK"];
function normalMethod(method) {
  method = str(method);
  if (!/^[!#$%&'*+.^_`|~0-9A-Za-z-]+$/.test(method)) throw new TypeError(`'${method}' is not a valid HTTP method.`);
  const upper = method.toUpperCase();
  if (forbiddenMethods.includes(upper)) throw new TypeError(`'${method}' HTTP method is unsupported.`);
  return ["DELETE", "GET", "HEAD", "OPTIONS", "POST", "PUT", "PATCH"].includes(upper) ? upper : method;
}
function checkHeader(name, value) {
  name = str(name);
  if (!/^[!#$%&'*+.^_`|~0-9A-Za-z-]+$/.test(name)) throw new TypeError(`'${name}' is not a valid HTTP header field name.`);
  value = str(value).replace(/^[ \t\r\n]+|[ \t\r\n]+$/g, "");
  if (/[\0\r\n]/.test(value)) throw new TypeError(`'${value}' is not a valid HTTP header field value.`);
  return [name, value];
}

class XMLHttpRequestEventTarget extends EventTarget { constructor() { super(); if (new.target === XMLHttpRequestEventTarget) illegal(); } }
defineHandlers(XMLHttpRequestEventTarget.prototype, ["loadstart", "progress", "abort", "error", "load", "timeout", "loadend"]);
class XMLHttpRequestUpload extends XMLHttpRequestEventTarget { }

function xhrState(x) { const s = extra(x).xhr; if (!s) throw new TypeError("Illegal invocation"); return s; }
function xhrSetState(x, ready) { const s = xhrState(x); s.readyState = ready; fire(x, "readystatechange", {}); }
function xhrProgress(x, type, loaded, total) { fire(x, type, { lengthComputable: total > 0, loaded, total }, ProgressEvent); }
function xhrEnd(x, type, error) {
  const s = xhrState(x);
  clearTimeout(s.timer);
  s.send = false;
  s.id = 0;
  s.status = 0; s.statusText = ""; s.headers = []; s.buffer = null; s.cached = undefined;
  if (error) s.failed = true;
  xhrSetState(x, 4);
  if (s.uploading) { s.uploading = false; xhrProgress(s.upload, type, 0, 0); xhrProgress(s.upload, "loadend", 0, 0); }
  xhrProgress(x, type, 0, 0);
  xhrProgress(x, "loadend", 0, 0);
}

class XMLHttpRequest extends XMLHttpRequestEventTarget {
  constructor() {
    super();
    extra(this).xhr = { readyState: 0, method: "GET", url: "", async: true, requestHeaders: [], status: 0, statusText: "",
      url2: "", headers: [], buffer: null, responseType: "", timeout: 0, credentials: false, id: 0, send: false,
      failed: false, upload: new XMLHttpRequestUpload(), mime: null, timer: 0, cached: undefined, uploading: false };
  }
  get readyState() { return xhrState(this).readyState; }
  get upload() { return xhrState(this).upload; }
  get status() { return xhrState(this).status; }
  get statusText() { return xhrState(this).statusText; }
  get responseURL() { return xhrState(this).url2; }
  get timeout() { return xhrState(this).timeout; }
  set timeout(v) { xhrState(this).timeout = Number(v) >>> 0; }
  get withCredentials() { return xhrState(this).credentials; }
  set withCredentials(v) {
    const s = xhrState(this);
    if (s.readyState > 1 || s.send) throw domError("InvalidStateError", "The value may only be set before send()");
    s.credentials = !!v;
  }
  get responseType() { return xhrState(this).responseType; }
  set responseType(v) {
    const s = xhrState(this);
    if (s.readyState >= 3) throw domError("InvalidStateError", "The response type cannot be set while loading or done");
    if (["", "arraybuffer", "blob", "document", "json", "text"].includes(str(v))) s.responseType = str(v);
  }
  open(method, url, async = true, user, password) {
    const s = xhrState(this);
    method = normalMethod(method);
    let href;
    try { href = new URL(str(url), documentBase()).href; } catch (e) { throw domError("SyntaxError", `Failed to execute 'open': Invalid URL`); }
    if (s.id) n.fetchCancel(s.id);
    clearTimeout(s.timer);
    Object.assign(s, { method, url: href, async: !!async, requestHeaders: [], send: false, status: 0, statusText: "",
      url2: "", headers: [], buffer: null, id: 0, failed: false, cached: undefined });
    if (s.readyState !== 1) xhrSetState(this, 1);
  }
  setRequestHeader(name, value) {
    const s = xhrState(this);
    if (s.readyState !== 1 || s.send) throw domError("InvalidStateError", "The object's state must be OPENED.");
    const [k, v] = checkHeader(name, value);
    const old = s.requestHeaders.find(h => h[0].toLowerCase() === k.toLowerCase());
    if (old) old[1] += ", " + v; else s.requestHeaders.push([k, v]);
  }
  send(body = null) {
    const s = xhrState(this);
    if (s.readyState !== 1 || s.send) throw domError("InvalidStateError", "The object's state must be OPENED.");
    if (!s.async) throw domError("NetworkError", "Synchronous XMLHttpRequest is not supported by this browser.");
    if (s.method === "GET" || s.method === "HEAD") body = null;
    const { data, type } = extractBody(body);
    const headers = s.requestHeaders.slice();
    if (type && !headers.some(h => h[0].toLowerCase() === "content-type")) headers.push(["Content-Type", type]);
    if (!headers.some(h => h[0].toLowerCase() === "accept")) headers.push(["Accept", "*/*"]);
    s.send = true;
    s.failed = false;
    s.uploading = data !== null;
    xhrProgress(this, "loadstart", 0, 0);
    if (s.uploading) xhrProgress(s.upload, "loadstart", 0, 0);
    if (s.url.startsWith("data:")) {
      const url = s.url;
      setTimeout(() => { if (s.send) xhrAnswer(this, dataAnswer(url)); }, 0);
      return;
    }
    s.id = sendRequest({ method: s.method, url: s.url, headers, body: data, mode: "cors",
      credentials: s.credentials ? "include" : "same-origin" }, a => xhrAnswer(this, a));
    if (s.timeout) s.timer = setTimeout(() => {
      if (!s.send) return;
      n.fetchCancel(s.id);
      xhrEnd(this, "timeout", true);
    }, s.timeout);
  }
  abort() {
    const s = xhrState(this);
    if (s.send) { n.fetchCancel(s.id); xhrEnd(this, "abort", true); }
    if (s.readyState === 4) s.readyState = 0;
  }
  getResponseHeader(name) {
    const s = xhrState(this), key = str(name).toLowerCase();
    const values = s.headers.filter(h => h[0] === key).map(h => h[1]);
    return values.length ? values.join(", ") : null;
  }
  getAllResponseHeaders() {
    const s = xhrState(this), joined = new Map();
    for (const [k, v] of s.headers) joined.set(k, joined.has(k) ? joined.get(k) + ", " + v : v);
    return [...joined].sort((a, b) => a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0).map(([k, v]) => `${k}: ${v}\r\n`).join("");
  }
  overrideMimeType(mime) {
    const s = xhrState(this);
    if (s.readyState >= 3) throw domError("InvalidStateError", "The MIME type cannot be overridden while loading or done");
    s.mime = str(mime);
  }
  get responseText() {
    const s = xhrState(this);
    if (s.responseType !== "" && s.responseType !== "text") throw domError("InvalidStateError", `The value is only accessible if the object's 'responseType' is '' or 'text' (was '${s.responseType}').`);
    if (s.readyState < 3 || !s.buffer) return "";
    if (s.text === undefined) s.text = n.decode(s.buffer, mimeCharset(s.mime ?? this.getResponseHeader("content-type")));
    return s.text;
  }
  get responseXML() {
    const s = xhrState(this);
    if (s.responseType !== "" && s.responseType !== "document") throw domError("InvalidStateError", "The value is only accessible if the object's 'responseType' is '' or 'document'.");
    if (s.readyState !== 4 || !s.buffer) return null;
    return xhrDocument(this, s.responseType === "document");
  }
  get response() {
    const s = xhrState(this), t = s.responseType;
    if (t === "" || t === "text") return this.responseText;
    if (s.readyState !== 4 || !s.buffer) return null;
    if (s.cached !== undefined) return s.cached;
    const mime = s.mime ?? this.getResponseHeader("content-type") ?? "";
    if (t === "arraybuffer") s.cached = s.buffer;
    else if (t === "blob") s.cached = new Blob([s.buffer], { type: mime.split(";")[0] });
    else if (t === "document") s.cached = xhrDocument(this, true);
    else { try { s.cached = JSON.parse(n.decode(s.buffer, "")); } catch (e) { s.cached = null; } }
    return s.cached;
  }
}
for (const [i, name] of ["UNSENT", "OPENED", "HEADERS_RECEIVED", "LOADING", "DONE"].entries()) {
  defineProperty(XMLHttpRequest, name, { value: i, enumerable: true });
  defineProperty(XMLHttpRequest.prototype, name, { value: i, enumerable: true });
}
defineHandlers(XMLHttpRequest.prototype, ["readystatechange"]);

function xhrDocument(x, any) {
  const s = xhrState(x);
  if (s.document !== undefined) return s.document;
  const mime = (s.mime ?? x.getResponseHeader("content-type") ?? "").split(";")[0].trim().toLowerCase();
  const html = mime === "text/html", xml = mime === "text/xml" || mime === "application/xml" || mime.endsWith("+xml");
  s.document = (html && any) || xml ? new DOMParser().parseFromString(n.decode(s.buffer, mimeCharset(s.mime ?? x.getResponseHeader("content-type"))), html ? "text/html" : "application/xml") : null;
  return s.document;
}

function xhrAnswer(x, a) {
  const s = xhrState(x);
  if (!s.send) return;
  if (a.error !== undefined || a.type >= 2) { xhrEnd(x, "error", true); return; }
  const { statusText, list } = parseHeaders(a.headers);
  clearTimeout(s.timer);
  s.status = a.status;
  s.statusText = statusText;
  s.url2 = a.url ?? "";
  s.headers = list;
  s.buffer = a.buffer;
  s.text = undefined;
  s.document = undefined;
  s.cached = undefined;
  const size = a.buffer ? a.buffer.byteLength : 0;
  if (s.uploading) { s.uploading = false; xhrProgress(s.upload, "progress", 0, 0); xhrProgress(s.upload, "load", 0, 0); xhrProgress(s.upload, "loadend", 0, 0); }
  xhrSetState(x, 2);
  if (!s.send) return;
  xhrSetState(x, 3);
  if (!s.send) return;
  xhrProgress(x, "progress", size, size);
  s.send = false;
  s.id = 0;
  xhrSetState(x, 4);
  xhrProgress(x, "load", size, size);
  xhrProgress(x, "loadend", size, size);
}

// data: addresses answer at once, without the network
function dataAnswer(url) {
  const m = /^data:([^,]*?)(;base64)?,(.*)$/is.exec(url);
  if (!m) return { error: "bad data: address" };
  let bytes;
  try {
    if (m[2]) { const b = atob(decodeURIComponent(m[3]).replace(/\s/g, "")); bytes = new Uint8Array(b.length); for (let i = 0; i < b.length; ++i) bytes[i] = b.charCodeAt(i); }
    else bytes = new TextEncoder().encode(decodeURIComponent(m[3]));
  } catch (e) { return { error: "bad data: address" }; }
  const type = m[1] || "text/plain;charset=US-ASCII";
  return { status: 200, url, headers: `HTTP/1.1 200 OK\r\nContent-Type: ${type}\r\n`, buffer: bytes.buffer, type: 0 };
}

const headersGuard = new WeakMap();
class Headers {
  constructor(init) {
    hidden(this, "_list", []);
    if (init === undefined || init === null) return;
    if (init instanceof Headers) { for (const [k, v] of init._list) this._list.push([k, v]); return; }
    if (typeof init === "object" && typeof init[Symbol.iterator] === "function") {
      for (const pair of init) {
        const p = [...pair];
        if (p.length !== 2) throw new TypeError("Each header pair must have a name and a value");
        this.append(p[0], p[1]);
      }
    } else if (typeof init === "object") for (const k of Object.keys(init)) this.append(k, init[k]);
    else throw new TypeError("The headers are not a sequence or a record");
  }
  append(name, value) {
    if (headersGuard.get(this) === "immutable") throw new TypeError("Headers are immutable");
    const [k, v] = checkHeader(name, value);
    this._list.push([k.toLowerCase(), v]);
  }
  delete(name) {
    if (headersGuard.get(this) === "immutable") throw new TypeError("Headers are immutable");
    const k = str(name).toLowerCase();
    this._list.splice(0, this._list.length, ...this._list.filter(p => p[0] !== k));
  }
  get(name) {
    const k = str(name).toLowerCase(), values = this._list.filter(p => p[0] === k).map(p => p[1]);
    return values.length ? values.join(", ") : null;
  }
  getSetCookie() { return []; }
  has(name) { const k = str(name).toLowerCase(); return this._list.some(p => p[0] === k); }
  set(name, value) {
    if (headersGuard.get(this) === "immutable") throw new TypeError("Headers are immutable");
    const [k, v] = checkHeader(name, value), key = k.toLowerCase();
    const i = this._list.findIndex(p => p[0] === key);
    this.delete(key);
    this._list.splice(i < 0 ? this._list.length : i, 0, [key, v]);
  }
  forEach(f, self) { for (const [k, v] of this.entries()) f.call(self, v, k, this); }
  *entries() {
    const names = [...new Set(this._list.map(p => p[0]))].sort();
    for (const k of names) yield [k, this.get(k)];
  }
  *keys() { for (const [k] of this.entries()) yield k; }
  *values() { for (const [, v] of this.entries()) yield v; }
  [Symbol.iterator]() { return this.entries(); }
}

// Body of Request and Response: bytes in an ArrayBuffer, or null
function bodyState(o) { const b = extra(o).body; if (!b) throw new TypeError("Illegal invocation"); return b; }
function consume(o) {
  const b = bodyState(o);
  if (b.used) return Promise.reject(new TypeError("Body has already been consumed."));
  b.used = true;
  return Promise.resolve(b.buffer ? b.buffer : new ArrayBuffer(0));
}
const bodyMethods = {
  get body() { const b = bodyState(this); return b.buffer === null ? null : { locked: b.used, getReader() { throw domError("NotSupportedError", "Streams are not supported"); } }; },
  get bodyUsed() { return bodyState(this).used; },
  arrayBuffer() { return consume(this); },
  bytes() { return consume(this).then(b => new Uint8Array(b)); },
  blob() { const type = (this.headers.get("content-type") || "").split(";")[0]; return consume(this).then(b => new Blob([b], { type })); },
  text() { return consume(this).then(b => n.decode(b, "")); },
  json() { return this.text().then(t => JSON.parse(t)); },
  formData() {
    const type = this.headers.get("content-type") || "";
    return this.text().then(t => {
      const form = new FormData();
      if (/^application\/x-www-form-urlencoded/i.test(type)) { for (const [k, v] of new URLSearchParams(t)) form.append(k, v); return form; }
      const m = /boundary="?([^";]+)/i.exec(type);
      if (!m) throw new TypeError("Could not parse content as FormData.");
      for (const part of t.split("--" + m[1]).slice(1, -1)) {
        const [head, ...rest] = part.replace(/^\r\n/, "").split("\r\n\r\n");
        const name = /name="([^"]*)"/i.exec(head);
        if (name) form.append(name[1], rest.join("\r\n\r\n").replace(/\r\n$/, ""));
      }
      return form;
    });
  },
};
function setBody(o, data) {
  extra(o).body = { buffer: data === null ? null : typeof data === "string" ? bufferOf(new TextEncoder().encode(data)) : data, used: false };
}

class Request {
  constructor(input, init = {}) {
    let base = null;
    if (input instanceof Request) base = input;
    const url = base ? base.url : new URL(str(input), documentBase()).href;
    if (/^[a-z][a-z0-9+.-]*:\/\/[^/]*@/i.test(url)) throw new TypeError("Request cannot be constructed from a URL that includes credentials");
    const method = init.method !== undefined ? normalMethod(init.method) : base ? base.method : "GET";
    const headers = new Headers(init.headers !== undefined ? init.headers : base ? base.headers : undefined);
    let data = null;
    if (init.body !== undefined && init.body !== null) {
      if (method === "GET" || method === "HEAD") throw new TypeError("Request with GET/HEAD method cannot have body.");
      const b = extractBody(init.body);
      data = b.data;
      if (b.type && !headers.has("content-type")) headers.append("Content-Type", b.type);
    } else if (base) data = bodyState(base).buffer;
    hidden(this, "_r", {
      url, method, headers,
      mode: init.mode ?? (base ? base.mode : "cors"),
      credentials: init.credentials ?? (base ? base.credentials : "same-origin"),
      cache: init.cache ?? (base ? base.cache : "default"),
      redirect: init.redirect ?? (base ? base.redirect : "follow"),
      referrer: init.referrer ?? "about:client", referrerPolicy: init.referrerPolicy ?? "",
      integrity: init.integrity ?? "", keepalive: !!init.keepalive,
      signal: init.signal ?? (base ? base.signal : new AbortController().signal),
    });
    setBody(this, data);
  }
  get url() { return this._r.url; }
  get method() { return this._r.method; }
  get headers() { return this._r.headers; }
  get mode() { return this._r.mode; }
  get credentials() { return this._r.credentials; }
  get cache() { return this._r.cache; }
  get redirect() { return this._r.redirect; }
  get referrer() { return this._r.referrer; }
  get referrerPolicy() { return this._r.referrerPolicy; }
  get integrity() { return this._r.integrity; }
  get keepalive() { return this._r.keepalive; }
  get signal() { return this._r.signal; }
  get destination() { return ""; }
  clone() { if (this.bodyUsed) throw new TypeError("Request body is already used"); return new Request(this); }
}
Object.defineProperties(Request.prototype, Object.getOwnPropertyDescriptors(bodyMethods));

class Response {
  constructor(body = null, init = {}) {
    const status = init.status === undefined ? 200 : Number(init.status);
    if (!(status >= 200 && status <= 599)) throw new RangeError(`The status provided (${status}) is outside the range [200, 599].`);
    const headers = new Headers(init.headers);
    const b = extractBody(body);
    if (b.type && !headers.has("content-type")) headers.append("Content-Type", b.type);
    hidden(this, "_r", { status, statusText: init.statusText === undefined ? "" : str(init.statusText), headers, url: "", type: "default", redirected: false });
    setBody(this, b.data);
  }
  static error() { const r = new Response(); Object.assign(r._r, { status: 0, type: "error" }); headersGuard.set(r._r.headers, "immutable"); return r; }
  static json(data, init = {}) { const h = new Headers(init.headers); if (!h.has("content-type")) h.set("Content-Type", "application/json"); return new Response(JSON.stringify(data), { ...init, headers: h }); }
  static redirect(url, status = 302) {
    if (![301, 302, 303, 307, 308].includes(status)) throw new RangeError("Invalid status code");
    return new Response(null, { status, headers: { Location: new URL(str(url), documentBase()).href } });
  }
  get status() { return this._r.status; }
  get ok() { return this._r.status >= 200 && this._r.status <= 299; }
  get statusText() { return this._r.statusText; }
  get headers() { return this._r.headers; }
  get url() { return this._r.url; }
  get type() { return this._r.type; }
  get redirected() { return this._r.redirected; }
  clone() {
    if (this.bodyUsed) throw new TypeError("Response body is already used");
    const r = new Response(null, { status: 200 });
    Object.assign(r._r, this._r, { headers: new Headers(this._r.headers) });
    setBody(r, bodyState(this).buffer);
    return r;
  }
}
Object.defineProperties(Response.prototype, Object.getOwnPropertyDescriptors(bodyMethods));

function responseOf(a, request) {
  const r = Object.create(Response.prototype);
  const { statusText, list } = parseHeaders(a.headers);
  const headers = new Headers();
  for (const [k, v] of list) headers._list.push([k, v]);
  headersGuard.set(headers, "immutable");
  const type = ["basic", "cors", "opaque", "opaqueredirect"][a.type] ?? "basic";
  hidden(r, "_r", { status: a.status, statusText, headers, url: a.type >= 2 ? "" : a.url ?? "", type,
    redirected: a.type < 2 && (a.url ?? "") !== request.url });
  setBody(r, a.type >= 2 || request.method === "HEAD" ? null : a.buffer);
  return r;
}

function fetch(input, init = {}) {
  let request;
  try { request = new Request(input, init); } catch (error) { return Promise.reject(error); }
  return new Promise((resolve, reject) => {
    const signal = request.signal;
    if (signal.aborted) { reject(signal.reason); return; }
    let id = 0, done = false;
    const answer = a => {
      if (done) return;
      done = true;
      if (a.error !== undefined) reject(new TypeError("Failed to fetch"));
      else if (a.status === 0 && a.type < 2) reject(new TypeError("Failed to fetch"));
      else resolve(responseOf(a, request));
    };
    signal.addEventListener("abort", () => { if (done) return; done = true; n.fetchCancel(id); reject(signal.reason); });
    if (request.url.startsWith("data:")) { setTimeout(() => answer(dataAnswer(request.url)), 0); return; }
    if (!/^https?:|^file:/i.test(request.url)) { setTimeout(() => answer({ error: "scheme" }), 0); return; }
    const headers = [...request.headers._list];
    if (!headers.some(h => h[0] === "accept")) headers.push(["accept", "*/*"]);
    id = sendRequest({ method: request.method, url: request.url, headers, body: bodyState(request).buffer,
      mode: request.mode, credentials: request.credentials, redirect: request.redirect }, answer);
  });
}

function beacon(url, data) {
  let href;
  try { href = new URL(str(url), documentBase()).href; } catch (e) { throw new TypeError(`Failed to execute 'sendBeacon': Invalid URL`); }
  if (!/^https?:/i.test(href)) throw new TypeError("Beacons go only to http and https");
  const b = extractBody(data ?? null);
  const headers = b.type ? [["Content-Type", b.type]] : [];
  return sendRequest({ method: "POST", url: href, headers, body: b.data, mode: "no-cors", credentials: "include" }, null) !== 0;
}

/* window */

class Window extends EventTarget { constructor() { super(); illegal(); } }
defineHandlers(Window.prototype, [...commonEvents, ...windowEvents]);
Object.setPrototypeOf(G, Window.prototype);
defineProperty(Window.prototype, Symbol.toStringTag, { value: "Window", configurable: true });

const performanceEntries = [];
const startDate = Date.now();
const performance = withAccessors(Object.create(EventTarget.prototype), {
  now() { return n.now() - timeOrigin; },
  get timeOrigin() { return startDate; },
  toJSON() { return { timeOrigin: startDate, timing: this.timing, navigation: this.navigation }; },
  mark(name, options) { const e = { name: str(name), entryType: "mark", startTime: this.now(), duration: 0, detail: options ? options.detail ?? null : null }; performanceEntries.push(e); return e; },
  measure(name, start, end) {
    const find = m => typeof m === "string" ? (performanceEntries.find(e => e.name === m) || { startTime: 0 }).startTime : 0;
    const s = typeof start === "string" ? find(start) : 0, f = typeof end === "string" ? find(end) : this.now();
    const e = { name: str(name), entryType: "measure", startTime: s, duration: f - s };
    performanceEntries.push(e);
    return e;
  },
  clearMarks(name) { for (let i = performanceEntries.length - 1; i >= 0; --i) if (performanceEntries[i].entryType === "mark" && (name === undefined || performanceEntries[i].name === name)) performanceEntries.splice(i, 1); },
  clearMeasures(name) { for (let i = performanceEntries.length - 1; i >= 0; --i) if (performanceEntries[i].entryType === "measure" && (name === undefined || performanceEntries[i].name === name)) performanceEntries.splice(i, 1); },
  clearResourceTimings() { },
  setResourceTimingBufferSize() { },
  getEntries() { return [navigationEntry(), ...performanceEntries]; },
  getEntriesByType(type) { return type === "navigation" ? [navigationEntry()] : performanceEntries.filter(e => e.entryType === type); },
  getEntriesByName(name, type) { return this.getEntries().filter(e => e.name === name && (type === undefined || e.entryType === type)); },
  navigation: { type: 0, redirectCount: 0, TYPE_NAVIGATE: 0, TYPE_RELOAD: 1, TYPE_BACK_FORWARD: 2 },
});
const timing = {};
for (const name of ["navigationStart", "unloadEventStart", "unloadEventEnd", "redirectStart", "redirectEnd", "fetchStart",
  "domainLookupStart", "domainLookupEnd", "connectStart", "connectEnd", "secureConnectionStart", "requestStart",
  "responseStart", "responseEnd", "domLoading", "domInteractive", "domContentLoadedEventStart",
  "domContentLoadedEventEnd", "domComplete", "loadEventStart", "loadEventEnd"]) timing[name] = 0;
timing.navigationStart = timing.fetchStart = timing.requestStart = timing.responseStart = timing.responseEnd = timing.domLoading = startDate;
performance.timing = timing;
function navigationEntry() {
  const at = name => timing[name] ? timing[name] - startDate : 0;
  return { name: n.address(), entryType: "navigation", startTime: 0, duration: at("loadEventEnd"), initiatorType: "navigation",
    nextHopProtocol: "http/1.1", workerStart: 0, redirectStart: 0, redirectEnd: 0, fetchStart: 0, domainLookupStart: 0,
    domainLookupEnd: 0, connectStart: 0, connectEnd: 0, secureConnectionStart: 0, requestStart: 0, responseStart: 0,
    responseEnd: 0, transferSize: 0, encodedBodySize: 0, decodedBodySize: 0, serverTiming: [], unloadEventStart: 0,
    unloadEventEnd: 0, domInteractive: at("domInteractive"), domContentLoadedEventStart: at("domContentLoadedEventStart"),
    domContentLoadedEventEnd: at("domContentLoadedEventEnd"), domComplete: at("domComplete"),
    loadEventStart: at("loadEventStart"), loadEventEnd: at("loadEventEnd"), type: "navigate", redirectCount: 0,
    activationStart: 0, notRestoredReasons: null, deliveryType: "", renderBlockingStatus: "non-blocking", responseStatus: 200,
    toJSON() { return Object.assign({}, this); } };
}

const visualViewport = withAccessors(Object.create(EventTarget.prototype), {
  get width() { return n.view()[0]; }, get height() { return n.view()[1]; }, offsetLeft: 0, offsetTop: 0,
  get pageLeft() { return n.view()[2]; }, get pageTop() { return n.view()[3]; }, scale: 1,
});

function dialog(kind, message, initial) { return n.dialog(kind, message === undefined ? "" : str(message), initial === undefined ? "" : str(initial)); }

const windowValues = {
  window: G, self: G, frames: G, globalThis: G,
  document: null, location, history, navigator, clientInformation: navigator, screen, performance, visualViewport,
  crypto, sessionStorage, localStorage, customElements: Object.create(CustomElementRegistry.prototype),
  opener: null, frameElement: null, closed: false, name: "", status: "", origin: null,
  isSecureContext: null, crossOriginIsolated: false, event: undefined, external: { AddSearchProvider() { }, IsSearchProviderInstalled() { } },
  locationbar: { visible: true }, menubar: { visible: true }, personalbar: { visible: true }, scrollbars: { visible: true },
  statusbar: { visible: true }, toolbar: { visible: true },
};
function defineGlobal(name, value) { hidden(G, name, value); }
for (const [name, value] of Object.entries(windowValues)) defineGlobal(name, value);
if (n.embedded()) G.name = n.embedded(true);
for (const [name, get] of Object.entries({
  parent: parentWindow, top: topWindow,
  length: () => n.byTag(documentHandle, "iframe", true).length,
  innerWidth: () => n.view()[0], innerHeight: () => n.view()[1], outerWidth: () => n.view()[0],
  outerHeight: () => n.view()[1] + 90, scrollX: () => n.view()[2], scrollY: () => n.view()[3],
  pageXOffset: () => n.view()[2], pageYOffset: () => n.view()[3], screenX: () => 0, screenY: () => 0,
  screenLeft: () => 0, screenTop: () => 0, devicePixelRatio: () => n.view()[6] / 100,
})) defineProperty(G, name, { get, set(v) { defineProperty(G, name, { value: v, writable: true, configurable: true }); }, configurable: true, enumerable: true });
defineProperty(G, "location", { get() { return location; }, set(v) { location.href = v; }, configurable: false });

const windowFunctions = {
  alert(message) { dialog(0, message); },
  confirm(message) { return dialog(1, message); },
  prompt(message, initial) { return dialog(2, message, initial); },
  print() { }, stop() { }, focus() { }, blur() { }, close() { }, find() { return false; },
  open(url = "", target = "_blank") {
    if (url === "" || url === "about:blank") return null;
    let href;
    try { href = new URL(str(url), documentBase()).href; } catch (e) { throw domError("SyntaxError", `Invalid URL: ${url}`); }
    if (target === "_self" || target === "_top" || target === "_parent") { navigateTo(href, false); return G; }
    n.open(href);
    return null;
  },
  getComputedStyle(element) { handle(element); return computedStyle(element); },
  matchMedia,
  fetch,
  getSelection() { return selection; },
  scrollTo(x, y) {
    if (x && typeof x === "object") { y = x.top ?? n.view()[3]; x = x.left ?? n.view()[2]; }
    n.scroll(Number(x) || 0, Number(y) || 0);
  },
  scrollBy(x, y) {
    if (x && typeof x === "object") { y = x.top ?? 0; x = x.left ?? 0; }
    const v = n.view();
    n.scroll(v[2] + (Number(x) || 0), v[3] + (Number(y) || 0));
  },
  setTimeout(f, delay, ...args) { return addTimer(f, delay, args, false); },
  setInterval(f, delay, ...args) { return addTimer(f, delay, args, true); },
  clearTimeout(id) { timers.delete(Number(id)); },
  clearInterval(id) { timers.delete(Number(id)); },
  requestAnimationFrame(f) { if (typeof f !== "function") throw new TypeError("requestAnimationFrame needs a function"); const id = ++frameSerial; frames.set(id, f); if (!ticking) wake(); return id; },
  cancelAnimationFrame(id) { frames.delete(Number(id)); },
  requestIdleCallback(f, options) {
    return addTimer(() => f({ didTimeout: false, timeRemaining: () => 50 }), options && options.timeout ? Math.min(options.timeout, 50) : 1, [], false);
  },
  cancelIdleCallback(id) { timers.delete(Number(id)); },
  queueMicrotask, structuredClone, atob, btoa,
  reportError(error) { report(error); },
  postMessage(message, targetOrigin, transfer) {
    if (inWorker) {
      // The global of a Worker: postMessage(message, transfer) to its Worker object
      if (targetOrigin && !Array.isArray(targetOrigin)) targetOrigin = targetOrigin.transfer;
      postTo([1, 0], message, { targetOrigin: "*", transfer: targetOrigin });
      return;
    }
    const data = structuredClone(message);
    setTimeout(() => fire(G, "message", { data, origin: location.origin, source: G }, MessageEvent), 0);
  },
  addEventListener: EventTarget.prototype.addEventListener,
  removeEventListener: EventTarget.prototype.removeEventListener,
  dispatchEvent: EventTarget.prototype.dispatchEvent,
  moveTo() { }, moveBy() { }, resizeTo() { }, resizeBy() { },
  captureEvents() { }, releaseEvents() { },
  showModalDialog() { return undefined; },
};
for (const [name, f] of Object.entries(windowFunctions)) defineGlobal(name, f);
if (inWorker) defineGlobal("importScripts", importScripts);
// The script of a Worker from a blob: address of its page comes with it
if (inWorker && workerSource !== null) blobs.set(n.address(), new Blob([workerSource], { type: "text/javascript" }));
const dispatchEvent = EventTarget.prototype.dispatchEvent;

const classes = { DOMException, Event, CustomEvent, UIEvent, MouseEvent, PointerEvent, WheelEvent, FocusEvent,
  KeyboardEvent, InputEvent, CompositionEvent, ErrorEvent, PromiseRejectionEvent, MessageEvent, HashChangeEvent,
  PopStateEvent, PageTransitionEvent, ProgressEvent, SubmitEvent, StorageEvent, AnimationEvent, TransitionEvent,
  ClipboardEvent, BeforeUnloadEvent, DragEvent, EventTarget, Node, NodeList, HTMLCollection,
  HTMLFormControlsCollection, HTMLOptionsCollection, RadioNodeList, HTMLAllCollection, CharacterData, Text,
  CDATASection, Comment, ProcessingInstruction, DocumentType, DocumentFragment, ShadowRoot, Attr, NamedNodeMap,
  DOMTokenList, DOMRectReadOnly, DOMRect, DOMRectList, Element, HTMLElement, DOMStringMap, CSSStyleDeclaration,
  StyleSheet, CSSStyleSheet, StyleSheetList, CSSRuleList, MediaList, CSSRule, CSSStyleRule, CSSGroupingRule,
  CSSConditionRule, CSSMediaRule, CSSSupportsRule, CSSImportRule, CSSFontFaceRule, CSSKeyframeRule,
  CSSKeyframesRule,
  SVGElement, SVGGraphicsElement, SVGSVGElement, MathMLElement, CustomElementRegistry, Document, HTMLDocument,
  XMLDocument, Range, StaticRange, NodeFilter, TreeWalker, NodeIterator, FontFace, MutationObserver, MutationRecord,
  MessageChannel, MessagePort, BroadcastChannel, Worker, URL, URLSearchParams, Location, History, Navigator, MediaCapabilities, Screen, MediaQueryList, TextEncoder, TextDecoder, Crypto, SubtleCrypto,
  AbortSignal, AbortController, Blob, File, FileReader, FormData, Animation, AnimationEffect, KeyframeEffect, AnimationTimeline, DocumentTimeline,
  AnimationPlaybackEvent, IntersectionObserver, IntersectionObserverEntry, ResizeObserver, ResizeObserverEntry,
  PerformanceObserver, Storage, Window, XMLHttpRequestEventTarget, XMLHttpRequestUpload, XMLHttpRequest,
  Headers, Request, Response, ImageData, CanvasGradient, CanvasPattern, TextMetrics, Path2D,
  CanvasRenderingContext2D, MediaError, TimeRanges, MediaSource, SourceBuffer, SourceBufferList, ...htmlClasses };
for (const [name, C] of Object.entries(classes)) {
  defineGlobal(name, C);
  if (!Object.getOwnPropertyDescriptor(C.prototype, Symbol.toStringTag))
    defineProperty(C.prototype, Symbol.toStringTag, { value: name, configurable: true });
}
defineGlobal("webkitURL", URL);
defineGlobal("Image", function Image(width, height) {
  const img = document.createElement("img");
  if (width !== undefined) img.width = width;
  if (height !== undefined) img.height = height;
  return img;
});
defineGlobal("Audio", function Audio(src) { const a = document.createElement("audio"); if (src !== undefined) a.src = src; return a; });
defineGlobal("Option", function Option(text = "", value, defaultSelected = false, selected = false) {
  const o = document.createElement("option");
  if (text !== "") o.text = text;
  if (value !== undefined) o.value = value;
  if (defaultSelected) o.defaultSelected = true;
  if (selected) o.selected = true;
  return o;
});
defineGlobal("DOMParser", class DOMParser {
  parseFromString(text, type) {
    const d = parsedInert(n.parseDocument(str(text)));
    return d;
  }
});
defineGlobal("XMLSerializer", class XMLSerializer { serializeToString(node) { return node.nodeType === 1 ? node.outerHTML : node.nodeType === 9 ? node.documentElement.outerHTML : node.textContent; } });
// Date's toLocale*String follow the locale and the time zone through Intl, as in other browsers
{
  const dateFields = ["weekday", "year", "month", "day", "dateStyle"];
  const timeFields = ["dayPeriod", "hour", "minute", "second", "fractionalSecondDigits", "timeStyle"];
  const withDefaults = (options, date, time) => {
    const o = options === undefined ? {} : Object(options);
    const has = list => list.some(f => o[f] !== undefined);
    if (has(dateFields) || has(timeFields)) return o;
    const out = { ...o };
    if (date) Object.assign(out, { year: "numeric", month: "numeric", day: "numeric" });
    if (time) Object.assign(out, { hour: "numeric", minute: "2-digit", second: "2-digit" });
    return out;
  };
  const local = (name, date, time) => {
    const f = {
      [name](locales, options) {
        if (!(this instanceof Date)) throw new TypeError("this is not a Date object.");
        if (isNaN(this.valueOf())) return "Invalid Date";
        return new (intl().DateTimeFormat)(locales, withDefaults(options, date, time)).format(this);
      },
    }[name];
    defineProperty(Date.prototype, name, { value: f, writable: true, configurable: true });
  };
  local("toLocaleString", true, true);
  local("toLocaleDateString", true, false);
  local("toLocaleTimeString", false, true);
}
defineProperty(G, "Intl", { get() { const v = intl(); defineProperty(G, "Intl", { value: v, writable: true, configurable: true }); return v; },
  set(v) { defineProperty(G, "Intl", { value: v, writable: true, configurable: true }); }, configurable: true });
defineGlobal("CSS", { supports(name, value) { return true; }, escape(text) { return str(text).replace(/([^\w-])/g, "\\$1").replace(/^(\d)/, "\\3$1 "); } });

// Trusted Types, as in Chrome and Firefox: policies make TrustedHTML, TrustedScript and
// TrustedScriptURL; without a CSP that asks for them the places that take strings take these too
{
  const trustedValues = new WeakMap(), trustedToken = {};
  const trusted = (C, value, token) => { if (token !== trustedToken) illegal(); const t = Object.create(C.prototype); trustedValues.set(t, str(value)); return t; };
  const valueOf = t => { if (!trustedValues.has(t)) throw new TypeError("Illegal invocation"); return trustedValues.get(t); };
  class TrustedHTML { constructor() { illegal(); } toString() { return valueOf(this); } toJSON() { return valueOf(this); } static fromLiteral(s) { return trusted(TrustedHTML, s && s.raw ? s.raw.join("") : s, trustedToken); } }
  class TrustedScript { constructor() { illegal(); } toString() { return valueOf(this); } toJSON() { return valueOf(this); } static fromLiteral(s) { return trusted(TrustedScript, s && s.raw ? s.raw.join("") : s, trustedToken); } }
  class TrustedScriptURL { constructor() { illegal(); } toString() { return valueOf(this); } toJSON() { return valueOf(this); } static fromLiteral(s) { return trusted(TrustedScriptURL, s && s.raw ? s.raw.join("") : s, trustedToken); } }
  const policyRules = new WeakMap(), policyNames = new WeakMap();
  const make = (policy, C, rule, input, args) => {
    const f = policyRules.get(policy)?.[rule];
    if (typeof f !== "function") throw new TypeError(`Policy ${policyNames.get(policy)}'s TrustedTypePolicyOptions did not specify a '${rule}' member.`);
    const v = f(str(input), ...args);
    return trusted(C, v === undefined || v === null ? "" : v, trustedToken);
  };
  class TrustedTypePolicy {
    constructor() { illegal(); }
    get name() { return policyNames.get(this); }
    createHTML(input, ...args) { return make(this, TrustedHTML, "createHTML", input, args); }
    createScript(input, ...args) { return make(this, TrustedScript, "createScript", input, args); }
    createScriptURL(input, ...args) { return make(this, TrustedScriptURL, "createScriptURL", input, args); }
  }
  let defaultPolicy = null;
  const sinks = { "script|src": "TrustedScriptURL", "embed|src": "TrustedScriptURL", "object|data": "TrustedScriptURL", "object|codebase": "TrustedScriptURL", "iframe|srcdoc": "TrustedHTML" };
  class TrustedTypePolicyFactory {
    constructor() { illegal(); }
    createPolicy(name, options = {}) {
      name = str(name);
      const policy = Object.create(TrustedTypePolicy.prototype);
      policyRules.set(policy, { createHTML: options.createHTML, createScript: options.createScript, createScriptURL: options.createScriptURL });
      policyNames.set(policy, name);
      if (name === "default") { if (defaultPolicy) throw new TypeError("A default policy already exists"); defaultPolicy = policy; }
      return policy;
    }
    isHTML(v) { return v instanceof TrustedHTML && trustedValues.has(v); }
    isScript(v) { return v instanceof TrustedScript && trustedValues.has(v); }
    isScriptURL(v) { return v instanceof TrustedScriptURL && trustedValues.has(v); }
    get emptyHTML() { return trusted(TrustedHTML, "", trustedToken); }
    get emptyScript() { return trusted(TrustedScript, "", trustedToken); }
    get defaultPolicy() { return defaultPolicy; }
    getAttributeType(tag, attribute, elementNs, attrNs) {
      const a = str(attribute).toLowerCase();
      if (a.startsWith("on")) return "TrustedScript";
      return sinks[str(tag).toLowerCase() + "|" + a] ?? null;
    }
    getPropertyType(tag, property) {
      const p = str(property), t = str(tag).toLowerCase();
      if (p === "innerHTML" || p === "outerHTML") return "TrustedHTML";
      if (t === "script" && (p === "text" || p === "textContent" || p === "innerText")) return "TrustedScript";
      return sinks[t + "|" + p.toLowerCase()] ?? null;
    }
  }
  for (const C of [TrustedHTML, TrustedScript, TrustedScriptURL, TrustedTypePolicy, TrustedTypePolicyFactory])
    defineGlobal(C.name, C);
  defineGlobal("trustedTypes", Object.create(TrustedTypePolicyFactory.prototype));
}

// window.foo for elements with id="foo", when nothing else has that name
const namedHandler = {
  get(target, key, receiver) {
    if (typeof key === "string" && documentHandle) {
      const e = n.byId(documentHandle, key);
      if (e) return wrap(e);
    }
    return undefined;
  },
};
// The global object's prototype chain ends in a proxy that finds elements by id.
Object.setPrototypeOf(EventTarget.prototype, new Proxy(Object.create(Object.prototype), namedHandler));
// Only globals: other EventTargets should not see elements, so the lookup checks the receiver.
namedHandler.get = function (target, key, receiver) {
  if (receiver === G && typeof key === "string" && documentHandle && !(key in Object.prototype)) {
    const e = n.byId(documentHandle, key);
    if (e) return wrap(e);
  }
  return Reflect.get(Object.prototype, key, receiver);
};

/* The hooks of the browser */

documentHandle = n.document();
const document = wrap(documentHandle);
// The browser runs the scripts of the page itself.
for (const x of n.byTag(documentHandle, "script", true)) extra(wrap(x)).started = true;
defineGlobal("document", document);
defineProperty(G, "origin", { get() { return location.origin; }, configurable: true });
defineProperty(G, "isSecureContext", { get() { return location.protocol === "https:" || location.hostname === "localhost"; }, configurable: true });

// form.name and form.elements.name, as in browsers
const formNamed = {
  get(target, key, receiver) {
    return Reflect.get(target, key, receiver);
  },
};
void formNamed;
defineProperty(formPrototype, Symbol.for("named"), { value: true });

const keyNames = { 8: ["Backspace", "Backspace", 8], 9: ["Tab", "Tab", 9], 10: ["Enter", "Enter", 13], 13: ["Enter", "Enter", 13],
  27: ["Escape", "Escape", 27], 32: [" ", "Space", 32], 127: ["Delete", "Delete", 46],
  0x80: ["ArrowUp", "ArrowUp", 38], 0x81: ["ArrowDown", "ArrowDown", 40], 0x82: ["ArrowLeft", "ArrowLeft", 37],
  0x83: ["ArrowRight", "ArrowRight", 39], 0x84: ["PageUp", "PageUp", 33], 0x85: ["PageDown", "PageDown", 34],
  0x86: ["Home", "Home", 36], 0x87: ["End", "End", 35], 0x88: ["ContextMenu", "ContextMenu", 93],
  0x89: ["Delete", "Delete", 46], 0x8A: ["Insert", "Insert", 45] };
function keyInfo(code) {
  if (keyNames[code]) return keyNames[code];
  if (code >= 0x8B && code <= 0x96) { const f = "F" + (code - 0x8A); return [f, f, 111 + code - 0x8A]; }
  const ch = String.fromCharCode(code);
  if (/[a-z]/i.test(ch)) return [ch, "Key" + ch.toUpperCase(), ch.toUpperCase().charCodeAt(0)];
  if (/[0-9]/.test(ch)) return [ch, "Digit" + ch, code];
  return [ch, "", code];
}

const mouseTypes = new Set(["click", "dblclick", "mousedown", "mouseup", "mousemove", "mouseover", "mouseout",
  "mouseenter", "mouseleave", "contextmenu", "auxclick"]);
const pointerTypes = new Set(["pointerdown", "pointerup", "pointermove", "pointerover", "pointerout", "pointerenter", "pointerleave"]);

function userEvent(x, type, cx, cy, button, buttons, mods, key, code, keyCode, related) {
  if (type === "scroll") ++observerScrolls;
  const target = type === "resize" || (type === "scroll" && x === documentHandle) ? (type === "resize" ? G : document) : wrap(x);
  if (!target) return true;
  // A picture that failed is complete too; one that loads again is not
  if ((type === "error" || type === "load") && target instanceof htmlClasses.HTMLImageElement)
    extra(target).failed = type === "error";
  const modifierState = { ctrlKey: !!(mods & 2), shiftKey: !!(mods & 1), altKey: !!(mods & 4), metaKey: !!(mods & 8) };
  const noBubble = new Set(["mouseenter", "mouseleave", "pointerenter", "pointerleave", "focus", "blur", "load", "error", "resize"]);
  const base = { bubbles: !noBubble.has(type) && (type !== "scroll" || target === document), cancelable: !["mouseenter", "mouseleave", "scroll", "resize", "focus", "blur", "input"].includes(type), composed: true, view: G };
  let C = Event, init = base;
  if (mouseTypes.has(type) || pointerTypes.has(type)) {
    C = pointerTypes.has(type) || type === "click" || type === "contextmenu" || type === "auxclick" ? PointerEvent : MouseEvent;
    init = Object.assign(base, modifierState, { clientX: cx, clientY: cy, screenX: cx, screenY: cy + 60, button, buttons,
      detail: type === "dblclick" ? 2 : type.includes("click") || type.endsWith("down") || type.endsWith("up") ? 1 : 0,
      relatedTarget: wrap(related), pointerId: 1, pointerType: "mouse", isPrimary: true, which: button + 1 });
  } else if (type.startsWith("key")) {
    const [k, c, kc] = keyInfo(keyCode);
    C = KeyboardEvent;
    init = Object.assign(base, modifierState, { key: key ?? k, code: code ?? c, keyCode: type === "keypress" ? k.length === 1 ? k.charCodeAt(0) : kc : kc,
      charCode: type === "keypress" && k.length === 1 ? k.charCodeAt(0) : 0, which: kc });
  } else if (type === "wheel") {
    C = WheelEvent;
    init = Object.assign(base, modifierState, { clientX: cx, clientY: cy, deltaY: button === 4 ? -100 : 100 });
  } else if (["focus", "blur", "focusin", "focusout"].includes(type)) {
    C = FocusEvent;
    init = Object.assign(base, { relatedTarget: wrap(related) });
  } else if (type === "input" || type === "beforeinput") {
    C = InputEvent;
    init = Object.assign(base, { data: key ?? null, inputType: keyCode === 8 ? "deleteContentBackward" : "insertText" });
  } else if (type === "submit") {
    C = SubmitEvent;
    init = Object.assign(base, { submitter: wrap(related) });
  } else if (type.startsWith("animation") || type.startsWith("transition")) {
    const animation = type.startsWith("animation");
    C = animation ? AnimationEvent : TransitionEvent;
    init = Object.assign(base, { cancelable: false, elapsedTime: keyCode / 1000 },
      animation ? { animationName: key } : { propertyName: key });
  }
  const notCanceled = fire(target, type, init, C);
  if (type === "click" && notCanceled && target instanceof htmlClasses.HTMLMediaElement && target.hasAttribute("controls")) {
    // The controls: the bar at the bottom (all of an <audio>) seeks, the rest plays and pauses
    const r = target.getBoundingClientRect();
    if ((target.localName === "audio" || cy >= r.bottom - 20) && cx >= r.left + 26 && target.duration > 0)
      target.currentTime = Math.min(1, (cx - r.left - 26) / Math.max(1, r.width - 34)) * target.duration;
    else if (target.paused) target.play().catch(() => { });
    else target.pause();
  }
  if (type === "resize")
    for (const ref of mediaLists.slice()) {
      const list = ref.deref();
      if (!list) continue;
      const now = n.media(extra(list).media);
      if (now !== extra(list).last) { extra(list).last = now; fire(list, "change", { matches: now, media: extra(list).media }); }
    }
  return notCanceled;
}

function changeDocumentState(stage) {
  upgradeAll(documentHandle);
  if (stage === 1) {
    for (const v of document.getElementsByTagName("video"))
      if (!player(v).loaded && (v.hasAttribute("src") || v.querySelector("source"))) mediaLoad(v);
    documentState.readyState = "interactive";
    timing.domInteractive = timing.domContentLoadedEventStart = Date.now();
    fire(document, "readystatechange", {});
    fire(document, "DOMContentLoaded", { bubbles: true });
    timing.domContentLoadedEventEnd = Date.now();
  } else if (stage === 2) {
    documentState.readyState = "complete";
    timing.domComplete = timing.loadEventStart = Date.now();
    fire(document, "readystatechange", {});
    const event = new Event("load");
    state(event).trusted = true;
    // load goes to window with the document as its target.
    const s = state(event);
    s.dispatching = true;
    s.target = document;
    s.path = [G];
    s.phase = 2;
    try { invoke(G, event, s, true); invoke(G, event, s, false); }
    finally { s.dispatching = false; s.phase = 0; s.current = null; }
    timing.loadEventEnd = Date.now();
    fire(G, "pageshow", { persisted: false }, PageTransitionEvent);
  } else if (stage === 3) {
    fire(G, "pagehide", { persisted: false }, PageTransitionEvent);
    fire(G, "unload", {});
  }
}

n.hooks({
  dispatch: userEvent,
  tick,
  // After a run the time limit stopped: its finally blocks did not run
  recover() { mutationQueued = false; ticking = false; wake(); },
  loaded(x, text) {
    upgradeAll(documentHandle);
    const element = wrap(x);
    pendingScripts.delete(element);
    if (text === null) { fire(element, "error", {}); return; }
    let url = element.getAttribute("src") || n.address();
    try { url = new URL(url, documentBase()).href; } catch (e) { }
    runScript(element, text, url);
    fire(element, "load", {});
  },
  modules: startModules,
  importMap(text) { addImportMap(text, documentBase()); },
  parsed(x, text, name) {
    upgradeAll(documentHandle);
    const element = wrap(x);
    extra(element).started = true;
    runScript(element, text, name);
    if (element.hasAttribute("src")) fire(element, "load", {});
  },
  state: changeDocumentState,
  message: receiveMessage,
  address: runAddress,
  fetched,
});
})
