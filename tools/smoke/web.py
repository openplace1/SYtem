"""The test web server: pages, pictures, scripts, TLS and DNS the browser and the network tests load."""

from helpers import *  # noqa: F401,F403


TEST_HELLO = "Hello from the test server.\nZażółć gęślą jaźń\n".encode()
TEST_TEXT = "".join(f"Line {n}: the quick brown fox jumps over the lazy dog {n * n % 977}\n"
                    for n in range(3000)).encode()
TEST_BIG = random.Random(7).randbytes(1 << 20)
# The file of the Downloads test, sent in Range pieces
TEST_RANGED = random.Random(9).randbytes(2 << 20)
# Colors of the browser's test pages; the desktop itself has none of them.
PAGE_COLOR, LINK_COLOR, FIELD_COLOR, SECOND_COLOR, FOUND_COLOR = \
    0x6A4C93, 0xF25C05, 0xFFD23F, 0x1B998B, 0xE84855
PICTURE_PNG, PICTURE_GIF, PICTURE_JPEG = 0x2E86AB, 0xA23B72, 0x3BB174
# noscript of the test page, and the backgrounds of warnings and errors on about:console
NOSCRIPT_COLOR, CONSOLE_WARN, CONSOLE_ERROR = 0x5F0F40, 0xFFF8E1, 0xFDECEA
# A box the test page's script adds after DOMContentLoaded and a timer, and its color after a
# click on it
DOM_COLOR, CLICKED_COLOR = 0x0B6E4F, 0xC9184A
SVG_COLOR = 0x3A0CA3  # an inline SVG path, 60x20 user units drawn at 120x40
# The page of a frame from another origin, and a box that shows when the frame, a Worker and
# crypto.subtle.digest answered
FRAME_COLOR, FRAMES_COLOR = 0x8338EC, 0xFB5607
# A box that shows when module scripts, import(), a module Worker and a blob: Worker passed
MODULES_COLOR = 0x06D6A0
# A box centred by translateX(-50%) that grows in by @keyframes and changes its color on
# animationend, and a box centred by the layout to compare with
ANIM_COLOR, ANIM_DONE_COLOR, ANIM_REF_COLOR = 0x2A9D8F, 0xE76F51, 0x264653
# A box that shows when scrolling boxes, observers, picture and sheet events, all: unset,
# stacking contexts, column flex and inline rects passed
LAYOUT_COLOR = 0x9B5DE5
EMOJI_FIELD_COLOR = 0xF4D35E  # the field that the emoji panel types into
VIDEO_COLOR = 0x3A86FF        # the video played to its end with the right times and size
VIDEO_LAST = 0x1F5EBF         # the last picture of tools/smoke-video.mp4, as ffmpeg decodes it
MSE_COLOR = 0xFB5607          # the same video from fragments through MediaSource played to its end
PLAIN_VIDEO_COLOR = 0x3C7A21  # under the same video on a page without scripts
EMOJI_DONE_COLOR = 0x0D3B66
# A page that a script leaves while a sheet it added still comes: the next page runs its script
LEFT_COLOR = 0x7D4E1A
REFERRER_COLOR = 0x2E7D6B
# The test page's script: language and DOM checks that end in a warning when all pass
TEST_SCRIPT = r"""
"use strict";
const failures = [];
function check(name, got, want) { if (got !== want) failures.push(name + ": " + got); }
check("math", 0.1 + 0.2, 0.30000000000000004);
check("bigint", String(2n ** 70n), "1180591620717411303424");
check("regexp", "2026-10-23".replace(/(?<y>\d+)-(\d+)-(\d+)/u, "$3.$2.$<y>"), "23.10.2026");
check("unicode", "Stra\u00DFe".toUpperCase() + /\p{Lu}/u.test("\u00C9"), "STRASSEtrue");
check("json", JSON.stringify(JSON.parse('{"a":[1,{"b":null}]}')), '{"a":[1,{"b":null}]}');
check("class", new (class A { #x = 2; get x() { return this.#x * 21; } })().x, 42);
check("map", [...new Map([[1, "a"], [2, "b"]]).values()].join(), "a,b");
check("super", (() => { function B() {} class A extends B { constructor() { super(); this.f = () => this; } }
                        const a = new A(); return a.f() === a; })(), true);
check("date", new Date(Date.UTC(2020, 1, 29)).toISOString(), "2020-02-29T00:00:00.000Z");
// Bundles: thousands of names in one scope, regular expressions of thousands of choices, and a
// function as the body of if in sloppy code
check("many names", Function(Array.from({ length: 4000 }, (_, i) => "var v" + i + " = " + i + ";").join("") +
                             "return () => v0 + v3999;")()(), 3999);
check("many choices", new RegExp("&(?:" + Array.from({ length: 3000 }, (_, i) => "e" + i).join("|") + ");")
                          .test("a &e2999; b"), true);
check("if function", Function("if (true) function g() { return 7; } return g();")(), 7);
check("clock", Date.now() > Date.UTC(2020, 0, 1), true);
check("destructuring", (({ a, ...rest }) => a + Object.keys(rest).join())({ a: 1, b: 2, c: 3 }), "1b,c");
check("dom", document.querySelector("#next").textContent + document.forms.length + document.images.length,
      "Second page14");
check("computed", getComputedStyle(document.body).backgroundColor, "rgb(106, 76, 147)");
check("location", location.pathname + document.readyState, "/smoke.htmloading");
const box = document.createElement("div");
box.classList.add("made");
check("classList", box.outerHTML, '<div class="made"></div>');
const loaded = new Promise(resolve => document.addEventListener("DOMContentLoaded", resolve));
// Load events do not reach the window's capturing listeners; other events do
let seenLoad = 0, seenPing = 0;
const onLoad = () => ++seenLoad, onPing = () => ++seenPing;
addEventListener("load", onLoad, true);
addEventListener("smoke-ping", onPing, true);
document.dispatchEvent(new Event("load"));
document.dispatchEvent(new Event("smoke-ping"));
removeEventListener("load", onLoad, true);
removeEventListener("smoke-ping", onPing, true);
check("load path", seenLoad + "," + seenPing, "0,1");
// Many listeners on one target: added once for each phase, removed one by one
const hub = new EventTarget();
let calls = 0;
const handlers = Array.from({ length: 3000 }, () => () => ++calls);
for (const f of handlers) { hub.addEventListener("x", f); hub.addEventListener("x", f); hub.addEventListener("x", f, true); }
hub.removeEventListener("x", handlers[0], true);
hub.removeEventListener("x", handlers[1]);
hub.dispatchEvent(new Event("x"));
check("listeners", calls, 5998);
// Frames without an address: an empty src, one in a shadow root and one in another frame's
// document have windows; write goes to the frame's own document; load comes after insertion
const emptyFrame = document.createElement("iframe");
emptyFrame.src = "";
emptyFrame.style.display = "none";
document.body.appendChild(emptyFrame);
const frameDoc = emptyFrame.contentDocument;
frameDoc.open(); frameDoc.write("<p id=written>w</p>"); frameDoc.close();
const shadowHost = document.createElement("div");
shadowHost.style.display = "none";
document.body.appendChild(shadowHost);
const shadowFrame = shadowHost.attachShadow({ mode: "closed" }).appendChild(document.createElement("iframe"));
const innerFrame = frameDoc.body.appendChild(frameDoc.createElement("iframe"));
check("frames", [!!frameDoc, !!frameDoc.getElementById("written"), !!document.getElementById("written"),
                 shadowFrame.isConnected, !!shadowFrame.contentWindow, !!innerFrame.contentDocument].join(),
      "true,true,false,true,true,true");
// z-index up to 2147483647, as consent overlays use it
const raised = document.createElement("div");
raised.style.cssText = "position: relative; z-index: 2147483645";
document.body.appendChild(raised);
check("z-index", getComputedStyle(raised).zIndex, "2147483645");
// An empty :is() matches nothing
const emptyIs = document.createElement("style");
emptyIs.textContent = ":is(){position:relative;z-index:7}";
document.head.appendChild(emptyIs);
check("empty is", getComputedStyle(raised).zIndex + getComputedStyle(document.body).zIndex, "2147483645auto");
emptyIs.remove();
// Tailwind's escaped classes; SVG attributes keep their case from the page and from scripts
const tw = document.createElement("style");
tw.textContent = ".h-\\[22px\\]{height:22px}.s\\:flex{display:flex}";
document.head.appendChild(tw);
const twBox = document.createElement("div");
twBox.className = "h-[22px] s:flex";
document.body.appendChild(twBox);
check("escaped classes", getComputedStyle(twBox).height + getComputedStyle(twBox).display, "22pxflex");
twBox.innerHTML = "<svg viewBox='0 0 40 10' style='height:10px'></svg>";
const made = document.createElementNS("http://www.w3.org/2000/svg", "svg");
made.setAttribute("viewBox", "0 0 30 10");
made.style.height = "10px";
twBox.appendChild(made);
check("svg case", twBox.firstChild.getAttribute("viewBox") + "/" + Math.round(twBox.firstChild.getBoundingClientRect().width) + "/" + Math.round(made.getBoundingClientRect().width), "0 0 40 10/40/30");
twBox.remove();
tw.remove();
raised.remove();
// Shadow DOM: the shadow tree shows instead of the children, slots show them, the sheets of a
// tree are its own, with :host, ::slotted, ::part and adopted sheets; events seen from outside
// come from the host
const sh = document.createElement("div");
sh.innerHTML = "<span slot=a>A</span><b>B</b><i slot=none>I</i>";
document.body.appendChild(sh);
const sr = sh.attachShadow({ mode: "open" });
sr.innerHTML = "<style>:host{display:block;width:150px} p{margin:0;height:7px} ::slotted(span){font-size:21px} .in{width:33px}</style><p part=label class=in>x</p><slot name=a></slot><slot></slot>";
const outside = document.createElement("style");
outside.textContent = "p.in{height:99px} div::part(label){width:44px} x-y:not(:defined){color:rgb(9,9,9)}";
document.head.appendChild(outside);
const shP = sr.querySelector("p"), shA = sh.querySelector("span"), shI = sh.querySelector("i");
const adopted = new CSSStyleSheet();
adopted.replaceSync("p{color:rgb(1,2,3)}");
sr.adoptedStyleSheets = [adopted];
check("shadow style", [getComputedStyle(sh).width, getComputedStyle(shP).height, getComputedStyle(shP).width,
  getComputedStyle(shA).fontSize, getComputedStyle(shP).color, sr.querySelector("slot[name=a]").assignedNodes().length,
  shA.assignedSlot === sr.querySelector("slot[name=a]"), Math.round(shP.getBoundingClientRect().height),
  shI.getClientRects().length, sh.shadowRoot === sr].join(),
  "150px,7px,44px,21px,rgb(1, 2, 3),1,true,7,0,true");
// Trusted Types: a policy's values go where strings go, the factory tells them apart
const ttPolicy = trustedTypes.createPolicy("smoke", { createHTML: s => s.replace("x", "<b>y</b>"), createScriptURL: s => s + "?v=1" });
const ttDiv = document.createElement("div");
ttDiv.innerHTML = ttPolicy.createHTML("x");
check("trusted types", [ttDiv.firstChild.tagName, trustedTypes.isHTML(ttPolicy.createHTML("")), trustedTypes.isHTML("a"),
  String(ttPolicy.createScriptURL("a.js")), trustedTypes.emptyHTML instanceof TrustedHTML, ttPolicy.name,
  trustedTypes.getPropertyType("div", "innerHTML"), (() => { try { ttPolicy.createScript("1"); return "made"; } catch (e) { return e.name; } })(),
  (() => { try { new TrustedHTML(); return "made"; } catch (e) { return e.name; } })()].join(),
  "B,true,false,a.js?v=1,true,smoke,TrustedHTML,TypeError,TypeError");
let shSeen = "";
sh.addEventListener("click", e => { shSeen += (e.target === sh ? "host" : "inner") + (e.composedPath()[0] === shP ? "+path " : " "); });
sh.addEventListener("quiet", () => { shSeen += "quiet "; });
shP.click();
shP.dispatchEvent(new Event("quiet", { bubbles: true }));
check("shadow events", shSeen, "host+path ");
const dsd = document.createElement("div");
dsd.setHTMLUnsafe("<x-y><template shadowrootmode=open><em>shadow</em><slot></slot></template>light</x-y>");
document.body.appendChild(dsd);
const xy = dsd.firstChild, xyColor = getComputedStyle(xy).color;
customElements.define("x-y", class extends HTMLElement { });
check("declarative shadow", [xy.shadowRoot && xy.shadowRoot.firstChild.tagName, xy.childNodes.length, xyColor,
  getComputedStyle(xy).color !== xyColor, xy.getHTML({ serializableShadowRoots: false }), sr.getHTML().slice(0, 7)].join(),
  "EM,1,rgb(9, 9, 9),true,light,<style>");
dsd.remove();
// A variable that uses itself is invalid: var() takes its fallback (Wikipedia's icons)
const cyclic = document.createElement("div");
cyclic.style.cssText = "--q: var(--q, 3px); width: calc(var(--q, 7px) + 1px); height: 2px";
document.body.appendChild(cyclic);
check("var cycle", getComputedStyle(cyclic).width, "8px");
cyclic.remove();
const bogus = document.createElement("template");
bogus.innerHTML = "<p><?lit$1$>a<!x>b</ c>d</p>";
check("bogus comments", [].map.call(bogus.content.firstChild.childNodes, n => n.nodeType + (n.data || "")).join(),
  "8?lit$1$,3a,8x,3b,8 c,3d");
const shadowChange = new Promise(resolve => {
  sr.querySelector("slot[name=a]").addEventListener("slotchange", () => resolve("changed"));
  const more = document.createElement("span");
  more.slot = "a";
  sh.append(more);
  setTimeout(() => resolve("none"), 1000);
});
// One animation frame asks for the next one once, not twice (the frames doubled each time)
const animationFrames = new Promise(resolve => {
  const own = requestAnimationFrame;
  let asked = 0, most = 0, frames = 0;
  window.requestAnimationFrame = f => { if (f && f.name === "animationTick") ++asked; return own(f); };
  const box = document.createElement("div");
  document.body.appendChild(box);
  box.animate([{ opacity: 0 }, { opacity: 1 }], { duration: 2000 });
  const frame = () => { if (frames > 2) most = Math.max(most, asked); asked = 0; if (++frames < 12) own(frame); else { window.requestAnimationFrame = own; box.remove(); resolve(most); } };
  own(frame);
});
const frameLoaded = new Promise(resolve => { const f = document.createElement("iframe"); f.style.display = "none"; f.onload = () => resolve("load"); document.body.appendChild(f); setTimeout(() => resolve("none"), 3000); });
// The network: XMLHttpRequest with the cookie its answer sets, fetch of the same origin and of
// another one (another port) with CORS, and storage
function xhr(url) {
  return new Promise((resolve, reject) => {
    const x = new XMLHttpRequest();
    x.open("GET", url);
    x.responseType = "json";
    x.onload = () => resolve(x);
    x.onerror = () => reject(new Error("xhr failed"));
    x.send();
  });
}
async function network() {
  const x = await xhr("/api/data");
  check("xhr", x.status + " " + x.response.n + " " + x.getResponseHeader("content-type"), "200 42 application/json");
  check("cookie", document.cookie, "smoke=1");
  const echo = await fetch("/api/echo", { method: "POST", body: "a=1" }).then(r => r.text());
  check("fetch", echo, "POST a=1 smoke=1");
  const other = "http://" + location.hostname + ":%CROSS%";
  const cors = await fetch(other + "/api/cors", { method: "PUT", headers: { "X-Test": "1" } }).then(r => r.json());
  check("cors", cors.n, 42);
  check("blocked", await fetch(other + "/api/data").then(() => "read", e => e.name), "TypeError");
  sessionStorage.setItem("k", "v");
  check("storage", sessionStorage.getItem("k") + sessionStorage.length, "v1");
}
(async () => {
  const values = [];
  for await (const v of (async function* () { yield 1; await null; yield 2; })()) values.push(v);
  check("async", values.join(), "1,2");
  check("generator", [...(function* () { yield* [3, 4]; })()].join(), "3,4");
  // Media capabilities: H.264 up to 480p is smooth, 720p is supported but not, VP9 is not supported
  const mc = (w, h, codec) => navigator.mediaCapabilities.decodingInfo({ type: "media-source",
    video: { contentType: `video/mp4; codecs="${codec}"`, width: w, height: h, bitrate: 1e6, framerate: 30 } });
  const infos = await Promise.all([mc(854, 480, "avc1.4D401E"), mc(1280, 720, "avc1.4D401F"), mc(640, 360, "vp09.00.10.08")]);
  check("media capabilities", infos.map(i => +i.supported + "" + +i.smooth + +i.powerEfficient).join(), "110,100,000");
  check("playback quality", (() => { const v = document.createElement("video").getVideoPlaybackQuality();
    return [v instanceof VideoPlaybackQuality, v.totalVideoFrames, v.droppedVideoFrames].join(); })(), "true,0,0");
  try { await network(); } catch (e) { failures.push("network: " + e); }
  check("frame load", await frameLoaded, "load");
  check("slotchange", await shadowChange, "changed");
  check("animation frames", await animationFrames, 1);
  sh.remove();
  outside.remove();
  if (failures.length) console.error("JS checks failed: " + failures.join("; "));
  else console.warn("JS checks passed");
  await loaded;
  // Only a page whose checks passed gets the box the test waits for
  if (!failures.length) setTimeout(() => {
    box.style.cssText = "width: 300px; height: 40px; background: #%DOM%";
    box.addEventListener("click", () => { box.style.background = "#%CLICKED%"; });
    document.body.append(box);
  }, 20);
})();
""".replace("%DOM%", f"{DOM_COLOR:06X}").replace("%CLICKED%", f"{CLICKED_COLOR:06X}")


def png_picture(width, height, color):
    """A PNG of one color."""
    def chunk(kind, data):
        return (struct.pack(">I", len(data)) + kind + data +
                struct.pack(">I", zlib.crc32(kind + data)))
    rows = (b"\0" + color.to_bytes(3, "big") * width) * height
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def gif_picture(width, height, color):
    """A GIF of one color: 9-bit codes of single pixels, with a clear code before every 250 so
    that the codes stay 9 bits wide."""
    codes = []
    for start in range(0, width * height, 250):
        codes += [256] + [0] * min(250, width * height - start)
    codes.append(257)
    data, number, bits = bytearray(), 0, 0
    for code in codes:
        number |= code << bits
        bits += 9
        while bits >= 8:
            data.append(number & 255)
            number >>= 8
            bits -= 8
    if bits:
        data.append(number)
    blocks = b"".join(bytes([len(data[i:i + 255])]) + data[i:i + 255]
                      for i in range(0, len(data), 255))
    return (b"GIF89a" + struct.pack("<HHBBB", width, height, 0xF7, 0, 0) +
            color.to_bytes(3, "big") + bytes(3 * 255) + b"," +
            struct.pack("<HHHHB", 0, 0, width, height, 0) + b"\x08" + blocks + b"\x00;")


# A 40 by 20 JPEG of 3BB273, which decodes as 3BB174, as with libjpeg. Made with PIL:
# Image.new("RGB", (40, 20), (0x3B, 0xB2, 0x73)).save(name, quality=90, optimize=True)
TEST_JPEG = base64.b64decode(
    "/9j/4AAQSkZJRgABAQAAAQABAAD/2wBDAAMCAgMCAgMDAwMEAwMEBQgFBQQEBQoHBwYIDAoMDAsKCwsNDhIQDQ4RDgsLEBYQ"
    "ERMUFRUVDA8XGBYUGBIUFRT/2wBDAQMEBAUEBQkFBQkUDQsNFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQU"
    "FBQUFBQUFBQUFBQUFBT/wAARCAAUACgDASIAAhEBAxEB/8QAFQABAQAAAAAAAAAAAAAAAAAAAAX/xAAUEAEAAAAAAAAAAAAA"
    "AAAAAAAA/8QAFgEBAQEAAAAAAAAAAAAAAAAAAAUI/8QAFBEBAAAAAAAAAAAAAAAAAAAAAP/aAAwDAQACEQMRAD8ApgITN4AA"
    "AAAAAAAD/9k=")
# The PNG keeps the size its attributes give, the GIF has none and the JPEG is shown three times
# as large as it is.
TEST_PICTURES = {
    "/pic.png": ("image/png", png_picture(64, 48, PICTURE_PNG)),
    "/pic.gif": ("image/gif", gif_picture(80, 40, PICTURE_GIF)),
    "/pic.jpg": ("image/jpeg", TEST_JPEG),
    "/dot.png": ("image/png", png_picture(4, 4, 0x808080)),
    # Two seconds of H.264 (Main, B pictures), red then blue, 160x120, made with ffmpeg
    "/video.mp4": ("video/mp4", open(os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                                  "smoke-video.mp4"), "rb").read()),
    # The same in fragments (moof and mdat), as Media Source Extensions take it
    "/mse.mp4": ("video/mp4", open(os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                                "smoke-mse.mp4"), "rb").read()),
}
PICTURE_SIZES = ((PICTURE_PNG, 64, 48), (PICTURE_GIF, 80, 40), (PICTURE_JPEG, 120, 60),
                 (SVG_COLOR, 120, 40))
TEST_PAGES = {
    "/smoke.htm": ("text/html; charset=utf-8",
                   "<!DOCTYPE html><title>Smoke</title><link rel=stylesheet href=smoke.css>"
                   "<a id=next href=second.htm>Second page</a>"
                   "<form action=/find method=post><input name=q><button>Find</button></form>"
                   "<p><img src=pic.png width=64 height=48> <img src=pic.gif alt=GIF> "
                   "<img src=pic.jpg width=120 height=60> "
                   # a picture the server answers with 404 and a body: no picture, no fault
                   "<img src=gone.png style='position: absolute; left: 0; top: 0; width: 1px; height: 1px'>"
                   "<svg width=120 height=40 viewBox='0 0 60 20'><g transform='translate(30 0)'>"
                   f"<path d='M-30 0h60v20h-60z' fill='#{SVG_COLOR:06X}'/></g></svg>"
                   "<script src=smoke.js></script><script>notDefined()</script>"
                   f"<noscript><div style='height: 60px; background: #{NOSCRIPT_COLOR:06X}'>"
                   "No scripts</div></noscript>"),
    "/smoke.js": ("text/javascript", TEST_SCRIPT),
    "/smoke.css": ("text/css", f"body {{ margin: 0; background: #{PAGE_COLOR:06X} }}\n"
                               f"#next {{ display: block; width: 320px; height: 120px; "
                               f"background: #{LINK_COLOR:06X} }}\n"
                               f"input {{ display: block; width: 300px; height: 40px; margin: 20px 0; "
                               f"border: none; background: #{FIELD_COLOR:06X} }}\n"),
    "/second.htm": ("text/html", f"<body style='background: #{SECOND_COLOR:06X}'>Second</body>"),
    # onet.pl goes to itself while a sheet its scripts added still comes
    "/leave.htm": ("text/html",
                   "<!DOCTYPE html><body>Leaving<script>"
                   "const l = document.createElement('link'); l.rel = 'stylesheet'; l.href = 'slow.css';"
                   "document.head.append(l); setTimeout(() => location.href = 'left.htm', 500)"
                   "</script>"),
    "/left.htm": ("text/html",
                  "<!DOCTYPE html><link rel=stylesheet href=smoke.css><body>Left<script>"
                  f"document.body.style.background = '#{LEFT_COLOR:06X}'</script>"),
    # A frame of another origin gets the origin of its page as Referer and document.referrer,
    # as with strict-origin-when-cross-origin of other browsers (YouTube's embeds need it)
    "/referrer.htm": ("text/html",
                      "<!DOCTYPE html><body style='margin: 0'><script>"
                      "const f = document.createElement('iframe');"
                      "f.src = 'http://10.0.2.2:%CROSS%/refframe.htm?from=' + location.port;"
                      "f.style = 'border: 0; width: 100vw; height: 100vh; display: block';"
                      "document.body.append(f)</script>"),
    # A frame of another origin answers over a MessageChannel; a Worker loads a script with
    # importScripts and answers over a port it sends, also with 100 KB, more than one message
    "/frames.htm": ("text/html",
                    "<!DOCTYPE html><body style='margin: 0'>"
                    "<iframe id=f src='http://10.0.2.2:%CROSS%/framed.htm' width=320 height=80 "
                    "style='border: 0'></iframe><div id=r style='width: 320px; height: 80px'></div>"
                    "<script>const done = new Set();"
                    "function pass(what) { done.add(what); if (done.size === 4) "
                    f"document.getElementById('r').style.background = '#{FRAMES_COLOR:06X}'; }}"
                    "document.getElementById('f').addEventListener('load', function () {"
                    " const c = new MessageChannel();"
                    " c.port1.onmessage = e => { if (e.data === 'pong ' + location.origin) pass('frame'); };"
                    " this.contentWindow.postMessage('ping', '*', [c.port2]); });"
                    "const w = new Worker('worker.js');"
                    "w.onmessage = e => { const p = e.ports[0];"
                    " p.onmessage = m => { if (m.data === 42) pass('worker');"
                    " if (m.data.length === 100000) pass('big'); }; p.postMessage(6); };"
                    "crypto.subtle.digest('SHA-256', new TextEncoder().encode('abc')).then(b => {"
                    " const hex = Array.from(new Uint8Array(b).slice(0, 4), x => x.toString(16).padStart(2, '0'));"
                    " if (hex.join('') === 'ba7816bf') pass('digest'); });</script>"),
    "/framed.htm": ("text/html",
                    f"<body style='margin: 0; background: #{FRAME_COLOR:06X}'>Frame"
                    "<script>onmessage = e => e.ports[0].postMessage('pong ' + e.origin);</script>"),
    "/worker.js": ("text/javascript",
                   "importScripts('wlib.js'); const c = new MessageChannel();"
                   "c.port1.onmessage = e => { c.port1.postMessage(times7(e.data));"
                   " c.port1.postMessage('x'.repeat(100000)); };"
                   "postMessage('port', [c.port2]);"),
    "/wlib.js": ("text/javascript", "function times7(x) { return x * 7; }"),
    # Module scripts: an import map, a JSON module, a module of another origin with CORS, live
    # bindings, top-level await, import() (also of an address of 2400 bytes), a module Worker
    # and a Worker of a blob: address; the classic script with nomodule does not run
    "/anim.htm": ("text/html",
                  "<!DOCTYPE html><body style='margin: 0'><style>"
                  "@keyframes grow { from { opacity: 0; transform: translateX(-50%) scale(0.2) }"
                  " to { opacity: 1; transform: translateX(-50%) rotate(360deg) } }"
                  "#a { position: absolute; left: 50%; top: 40px; width: 200px; height: 80px;"
                  f" background: #{ANIM_COLOR:06X}; transform: translateX(-50%);"
                  " animation: grow .5s ease-out }"
                  "#r { margin: 160px auto 0; width: 200px; height: 40px;"
                  f" background: #{ANIM_REF_COLOR:06X} }}</style><div id=a></div><div id=r></div>"
                  "<script>document.getElementById('a').addEventListener('animationend', e => {"
                  " if (e.animationName === 'grow' && e.elapsedTime === 0.5)"
                  f" e.target.style.background = '#{ANIM_DONE_COLOR:06X}'; }});</script>"),
    "/layout.htm": ("text/html; charset=utf-8",
                    "<!DOCTYPE html><body style='margin: 0; font-size: 12px'>"
                    "<div id=s style='overflow: auto; height: 50px; width: 100px'>"
                    "<div style='height: 200px'></div><i id=t style='display: block; height: 5px'></i></div>"
                    "<h1 id=h style='all: unset'>h</h1>"
                    "<div style='position: relative; z-index: 1; height: 30px'>"
                    "<div id=low style='position: absolute; z-index: 99; inset: 0'></div></div>"
                    "<div id=high style='position: relative; z-index: 2; height: 30px; margin-top: -30px'></div>"
                    "<div id=col style='display: flex; flex-direction: column'>"
                    "<div style='flex: 1'><div style='height: 40px'></div></div></div>"
                    "<p style='margin-left: 50px'>x <b id=b>b</b></p>"
                    "<p style='font-size: 64px'><span id=e1>\U0001F600</span>"
                    "<span id=e2>\U0001F468\u200D\U0001F469\u200D\U0001F467</span>"
                    "<span id=e3>\U0001F44D\U0001F3FD</span></p>"
                    "<div id=r style='width: 320px; height: 80px'></div>"
                    "<script>"
                    "const $ = id => document.getElementById(id), bad = [], seen = new Set();"
                    "function check(name, ok) { if (!ok) bad.push(name); }"
                    "function done(name) { seen.add(name); if (seen.size < 4) return;"
                    " const s = $('s'); s.scrollTop = 60;"
                    " check('scrollTop', s.scrollTop === 60);"
                    " check('all', getComputedStyle($('h')).fontSize === '12px' && getComputedStyle($('h')).display === 'inline');"
                    " const top = $('high').getBoundingClientRect();"
                    " check('z', document.elementFromPoint(10, top.y + 10) === $('high'));"
                    " check('column', $('col').offsetHeight === 40);"
                    " check('inline', $('b').getBoundingClientRect().x > 50);"
                    " check('sheet', $('late').offsetWidth === 33);"
                    " const ew = $('e1').offsetWidth;"
                    " check('emoji ' + ew, ew >= 70 && ew <= 90 && $('e2').offsetWidth === ew && $('e3').offsetWidth === ew);"
                    " new IntersectionObserver(e => { if (e[0].isIntersecting) {"
                    "  if (bad.length) document.title = bad.join(); else"
                    f"  $('r').style.background = '#{LAYOUT_COLOR:06X}'; }} }}, {{ root: s }}).observe($('t'));"
                    " s.scrollTop = 200; }"
                    "const img = document.createElement('img'); img.onload = () => done('img'); img.src = '/dot.png';"
                    "document.body.append(img);"
                    "const link = document.createElement('link'); link.rel = 'stylesheet'; link.href = '/late.css';"
                    "link.onload = () => done('css'); document.head.append(link);"
                    "const late = document.createElement('div'); late.id = 'late'; document.body.append(late);"
                    "$('s').addEventListener('scroll', () => done('scroll'), { once: true });"
                    "new IntersectionObserver((e, o) => { if (e[0].isIntersecting) { o.disconnect(); done('io');"
                    " $('s').scrollTop = 10; } }).observe($('s'));"
                    "</script>"),
    "/late.css": ("text/css", "#late { width: 33px; height: 1px }"),
    "/video.htm": ("text/html",
                   "<!DOCTYPE html><body style='margin: 0'>"
                   "<video id=v src=/video.mp4 autoplay muted style='display: block; margin: 20px;"
                   " width: 320px; height: 240px'></video>"
                   "<div id=r style='width: 320px; height: 80px'></div>"
                   "<script>const v = document.getElementById('v'), seen = [];"
                   "for (const e of ['loadedmetadata', 'canplay', 'playing', 'ended'])"
                   " v.addEventListener(e, () => seen.push(e));"
                   "v.addEventListener('ended', () => {"
                   " const good = Math.abs(v.currentTime - 2) < 0.1 && Math.abs(v.duration - 2) < 0.1 &&"
                   "  v.videoWidth === 160 && v.videoHeight === 120 && v.paused && v.ended &&"
                   "  v.canPlayType('video/mp4; codecs=\"avc1.4d401e\"') === 'probably' &&"
                   "  v.canPlayType('video/webm') === '' && [...new Set(seen)].join() === 'loadedmetadata,canplay,playing,ended';"
                   f" if (good) document.getElementById('r').style.background = '#{VIDEO_COLOR:06X}';"
                   " else document.title = 'video ' + [v.currentTime, v.duration, v.videoWidth, seen];"
                   "});</script>"),
    # <video> plays through DOM.JS, which a page without scripts must get too
    "/plainvideo.htm": ("text/html",
                        "<!DOCTYPE html><body style='margin: 0'>"
                        "<video src=/video.mp4 autoplay muted style='display: block; margin: 20px;"
                        " width: 320px; height: 240px'></video>"
                        f"<div style='width: 320px; height: 80px; background: #{PLAIN_VIDEO_COLOR:06X}'></div>"),
    "/mse.htm": ("text/html",
                 "<!DOCTYPE html><body style='margin: 0'>"
                 "<video id=v muted style='display: block; margin: 20px; width: 320px; height: 240px'></video>"
                 "<div id=r style='width: 320px; height: 80px'></div>"
                 "<script>const v = document.getElementById('v'), bad = [];"
                 "const check = (what, ok) => { if (!ok) bad.push(what); };"
                 "const ranges = r => Array.from({ length: r.length }, (_, i) => [r.start(i), r.end(i)]);"
                 "check('types', MediaSource.isTypeSupported('video/mp4; codecs=\"avc1.4d401e\"') &&"
                 " MediaSource.isTypeSupported('audio/mp4; codecs=\"mp4a.40.2\"') &&"
                 " !MediaSource.isTypeSupported('video/webm; codecs=\"vp9\"'));"
                 "const ms = new MediaSource(); v.src = URL.createObjectURL(ms);"
                 "ms.addEventListener('sourceopen', async () => {"
                 " if (ms.sourceBuffers.length) return;"
                 " const b = ms.addSourceBuffer('video/mp4; codecs=\"avc1.4d401e\"');"
                 " const data = await fetch('/mse.mp4').then(r => r.arrayBuffer()), d = new DataView(data), parts = [];"
                 " for (let at = 0, start = 0; at < data.byteLength; ) {"
                 "  const size = d.getUint32(at), type = String.fromCharCode(...new Uint8Array(data, at + 4, 4));"
                 "  at += size; if (type === 'moov' || type === 'mdat') { parts.push(data.slice(start, at)); start = at; } }"
                 " check('parts ' + parts.length, parts.length === 3);"
                 " for (const p of parts) { b.appendBuffer(p); check('updating', b.updating);"
                 "  await new Promise(ok => b.addEventListener('updateend', ok, { once: true })); }"
                 " const r = ranges(b.buffered);"
                 " check('buffered ' + r, r.length === 1 && r[0][0] < 0.1 && Math.abs(r[0][1] - 2) < 0.15);"
                 " ms.endOfStream(); check('ended state', ms.readyState === 'ended');"
                 " v.addEventListener('ended', () => {"
                 "  check('end ' + v.currentTime + ' ' + v.duration, Math.abs(v.currentTime - v.duration) < 0.1 && v.duration > 1.9);"
                 f"  if (!bad.length) document.getElementById('r').style.background = '#{MSE_COLOR:06X}';"
                 "  else document.title = 'mse ' + bad; });"
                 " v.play(); });</script>"),
    "/emoji.htm": ("text/html; charset=utf-8",
                   "<!DOCTYPE html><body style='margin: 0'>"
                   f"<input id=i style='margin: 20px; width: 300px; height: 40px; background: #{EMOJI_FIELD_COLOR:06X}'>"
                   "<div id=r style='width: 320px; height: 80px'></div>"
                   "<script>const i = document.getElementById('i');"
                   "i.addEventListener('input', e => { if (e.data === i.value && i.value.codePointAt(0) >= 0x1F000)"
                   f" document.getElementById('r').style.background = '#{EMOJI_DONE_COLOR:06X}'; }});</script>"),
    "/modules.htm": ("text/html",
                     "<!DOCTYPE html><body style='margin: 0'>"
                     "<div id=r style='width: 320px; height: 80px'></div>"
                     "<script type=importmap>{\"imports\": {\"lib\": \"/lib.mjs\"}}</script>"
                     "<script type=module src=/main.mjs></script>"
                     "<script nomodule>document.title = 'nomodule';</script>"),
    "/main.mjs": ("text/javascript",
                  "import { n, add } from 'lib';"
                  "import data from './data.json' with { type: 'json' };"
                  "import { c } from 'http://10.0.2.2:%CROSS%/cross.mjs';"
                  "const done = new Set();"
                  "function pass(what) { done.add(what); if (done.size === 4) "
                  f"document.getElementById('r').style.background = '#{MODULES_COLOR:06X}'; }}"
                  "add(1);"
                  "if (n === 2 && data.n === 42 && c === 'cross' && document.title !== 'nomodule') pass('graph');"
                  "await null;"
                  "const d = await import('./dyn.mjs');"
                  # an address of over 2000 bytes, as reddit's script bundles have
                  "const l = await import('./long.mjs?' + 'chunk,'.repeat(400));"
                  "if (d.default === 'dyn' && l.default === 2400 && import.meta.url.endsWith('/main.mjs')) pass('import');"
                  "const w = new Worker('/mworker.mjs', { type: 'module' });"
                  "w.onmessage = e => { if (e.data === 'lib 2') pass('worker'); };"
                  "w.postMessage(1);"
                  "const b = new Worker(URL.createObjectURL(new Blob(['onmessage = e => postMessage(e.data * 7)'])));"
                  "b.onmessage = e => { if (e.data === 42) pass('blob'); };"
                  "b.postMessage(6);"),
    "/lib.mjs": ("text/javascript", "export let n = 1; export function add(x) { n += x; }"),
    "/data.json": ("application/json", '{"n": 42}'),
    "/dyn.mjs": ("text/javascript", "export default 'dyn';"),
    "/cross.mjs": ("text/javascript", "export const c = 'cross';"),
    "/mworker.mjs": ("text/javascript",
                     "import { n } from './lib.mjs'; onmessage = e => postMessage('lib ' + (n + e.data));"),
}


class TestWebHandler(http.server.BaseHTTPRequestHandler):
    """Answers of the test web server that QEMU's guests reach as 10.0.2.2."""
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def answer(self, status, body=b"", content_type="text/plain; charset=utf-8", headers=(),
               keep=False):
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        for name, value in headers:
            self.send_header(name, value)
        self.send_header("Content-Length", str(len(body)))
        if not keep:
            self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(body)

    seen = []  # paths, user agents and client ports of the requests, for the browser test
    cross_port = 0  # of the second server, another origin for the browser test
    ranges = []  # (first, last) byte of each Range request of the Downloads test

    def api(self):
        """Answers for the scripts of the browser test: JSON with a cookie, an echo of a POST
        with the cookies sent, and an answer for another origin that allows it with CORS."""
        if self.path == "/api/data":
            self.answer(200, b'{"n": 42}', "application/json",
                        headers=[("Set-Cookie", "smoke=1; Path=/")])
        elif self.path == "/api/cors":
            origin = self.headers.get("Origin") or ""
            allow = [("Access-Control-Allow-Origin", origin),
                     ("Access-Control-Allow-Methods", "PUT"),
                     ("Access-Control-Allow-Headers", "X-Test")]
            if self.command == "OPTIONS":
                self.answer(204, b"", headers=allow)
            else:
                self.answer(200, b'{"n": 42}', "application/json", headers=allow)
        else:
            return False
        return True

    def body(self):
        return self.rfile.read(int(self.headers.get("Content-Length") or 0)).decode("latin1")

    def do_OPTIONS(self):
        TestWebHandler.seen.append(("OPTIONS " + self.path, self.headers.get("User-Agent"),
                                    self.client_address[1]))
        if not self.api():
            self.answer(404, b"Not here.\n")

    def do_PUT(self):
        self.body()
        TestWebHandler.seen.append(("PUT " + self.path, self.headers.get("User-Agent"),
                                    self.client_address[1]))
        if not self.api():
            self.answer(404, b"Not here.\n")

    def do_POST(self):
        body = self.body()
        TestWebHandler.seen.append((f"POST {self.path} {body}", self.headers.get("User-Agent"),
                                    self.client_address[1]))
        if self.path == "/api/echo":
            self.answer(200, f"POST {body} {self.headers.get('Cookie')}".encode())
        elif self.path == "/find":
            self.answer(200, f"<body style='background: #{FOUND_COLOR:06X}'>Found</body>".encode(),
                        "text/html")
        else:
            self.answer(404, b"Not here.\n")

    def do_GET(self):
        TestWebHandler.seen.append((self.path, self.headers.get("User-Agent"),
                                    self.client_address[1]))
        redirects = {"/moved": (301, "/hello.txt"), "/dir/relative": (302, "../hello.txt"),
                     "/loop": (302, "/loop")}
        if self.api():
            pass
        elif self.path in TEST_PAGES:
            content_type, text = TEST_PAGES[self.path]
            text = text.replace("%CROSS%", str(TestWebHandler.cross_port))
            # The module of the other origin allows the test page's with CORS
            cors = [("Access-Control-Allow-Origin", "*")] if self.path == "/cross.mjs" else []
            self.answer(200, text.encode(), content_type, headers=cors)
        elif self.path in TEST_PICTURES:
            # Pictures come over a kept connection, but after the GIF the server closes it
            # without a word, as servers do with connections that wait: the next request goes
            # again on a new one.
            content_type, data = TEST_PICTURES[self.path]
            self.answer(200, data, content_type, keep=True)
            if self.path == "/pic.gif":
                self.close_connection = True
        elif self.path.startswith("/long.mjs?"):
            self.answer(200, f"export default {len(self.path) - len('/long.mjs?')};".encode(),
                        "text/javascript")
        elif self.path.startswith("/find?"):
            self.answer(200, f"<body style='background: #{FOUND_COLOR:06X}'>Found</body>".encode(),
                        "text/html")
        elif self.path == "/hello.txt":
            self.answer(200, TEST_HELLO)
        elif self.path.startswith("/refframe.htm?from="):
            # The frame's page: the Referer it came with, checked by its script
            sent = (self.headers.get("Referer") or "").replace("\\", "").replace("'", "")
            from_port = self.path.split("=", 1)[1]
            self.answer(200, ("<!DOCTYPE html><body><script>"
                              f"const sent = '{sent}', want = 'http://10.0.2.2:' + '{from_port}' + '/';"
                              "if (sent === want && document.referrer === want) "
                              f"document.body.style.background = '#{REFERRER_COLOR:06X}';"
                              "</script>").encode(), "text/html")
        elif self.path == "/slow.css":
            time.sleep(2)
            self.answer(200, b"p { color: red }", "text/css")
        elif self.path in redirects:
            status, location = redirects[self.path]
            self.answer(status, b"Moved.\n", headers=[("Location", location)])
        elif self.path == "/agent":
            self.answer(200, (f"Agent: {self.headers.get('User-Agent')}\n"
                              f"Encoding: {self.headers.get('Accept-Encoding')}\n"
                              f"Host: {self.headers.get('Host')}\n").encode())
        elif self.path == "/chunked":
            self.send_response(200)
            self.send_header("Content-Type", "text/plain")
            self.send_header("Transfer-Encoding", "chunked")
            self.send_header("Connection", "close")
            self.end_headers()
            for part in [b"Chunked ", b"answer ", b"in four ", b"parts\n"]:
                self.wfile.write(b"%x;note=1\r\n%s\r\n" % (len(part), part))
            self.wfile.write(b"0\r\nX-Trailer: yes\r\n\r\n")
        elif self.path in ("/small.gz", "/packed"):
            body = b"Packed hello\n" if self.path == "/small.gz" else TEST_TEXT
            self.answer(200, gzip.compress(body), headers=[("Content-Encoding", "gzip")])
        elif self.path == "/big.bin":
            self.answer(200, TEST_BIG, "application/octet-stream")
        elif self.path == "/ranged.bin":
            # Downloads asks for pieces with Range; each comes half a second later, so the test
            # can pause it between them
            wanted = re.fullmatch(r"bytes=(\d+)-(\d*)", self.headers.get("Range") or "")
            headers = [("Content-Disposition", 'attachment; filename="Report 2026.bin"'),
                       ("Accept-Ranges", "bytes")]
            last = len(TEST_RANGED) - 1
            if not wanted:
                self.answer(200, TEST_RANGED, "application/octet-stream", headers=headers)
            elif int(wanted.group(1)) > last:
                self.answer(416, b"", headers=[("Content-Range", f"bytes */{len(TEST_RANGED)}")])
            else:
                start = int(wanted.group(1))
                end = min(int(wanted.group(2) or last), last)
                TestWebHandler.ranges.append((start, end))
                time.sleep(0.5)
                self.answer(206, TEST_RANGED[start:end + 1], "application/octet-stream", keep=True,
                            headers=headers + [("Content-Range", f"bytes {start}-{end}/{len(TEST_RANGED)}")])
        else:
            self.answer(404, b"Not here.\n")


def dns_answer(query):
    """test.sytem, a.wild.sytem, b.a.wild.sytem and many.sytem have A records, alias.sytem is a
    CNAME of test.sytem; six.sytem has only an AAAA record (fec0::2, QEMU's host), dual.sytem
    both, and broken6.sytem an AAAA record nobody answers for besides an A record that works;
    other names do not exist."""
    end = 12
    labels = []
    while query[end]:
        labels.append(query[end + 1:end + 1 + query[end]].decode().lower())
        end += 1 + query[end]
    question = query[12:end + 5]
    name = ".".join(labels)
    asked = struct.unpack(">H", query[end + 1:end + 3])[0]

    def address(owner, text):
        if ":" in text:
            return owner + struct.pack(">HHIH", 28, 1, 60, 16) + socket.inet_pton(socket.AF_INET6, text)
        return owner + struct.pack(">HHIH", 1, 1, 60, 4) + socket.inet_aton(text)

    first = b"\xc0\x0c"
    code = 0
    sixes = {"six.sytem": ["fec0::2"], "dual.sytem": ["fec0::2"], "broken6.sytem": ["fec0::99"]}
    if asked == 28:
        if name in sixes:
            answers = [address(first, text) for text in sixes[name]]
        elif name in ("test.sytem", "a.wild.sytem", "b.a.wild.sytem", "many.sytem", "alias.sytem"):
            answers = []  # the name exists, without IPv6 addresses
        else:
            answers, code = [], 3
    elif name == "six.sytem":
        answers = []
    elif name in ("test.sytem", "dual.sytem", "broken6.sytem"):
        answers = [address(first, "10.0.2.2")]
    elif name in ("a.wild.sytem", "b.a.wild.sytem"):
        answers = [address(first, "10.0.2.2")]
    elif name == "many.sytem":
        answers = [address(first, text) for text in ("10.0.2.2", "10.0.2.20", "10.0.2.21")]
    elif name == "alias.sytem":
        target = b"\x04test\x05sytem\x00"
        alias = first + struct.pack(">HHIH", 5, 1, 60, len(target)) + target
        answers = [alias, address(struct.pack(">H", 0xC000 | (12 + len(question) + 12)), "10.0.2.2")]
    else:
        answers, code = [], 3
    return (query[:2] + struct.pack(">HHHHH", 0x8180 | code, 1, len(answers), 0, 0) + question +
            b"".join(answers))


class TestWebServer6(http.server.ThreadingHTTPServer):
    address_family = socket.AF_INET6


def bound_pair(make):
    """The same port on 127.0.0.1 and ::1: QEMU's host is 10.0.2.2 and fec0::2."""
    for _ in range(20):
        four = make(socket.AF_INET, ("127.0.0.1", 0))
        port = four[1]
        try:
            return four[0], make(socket.AF_INET6, ("::1", port))[0], port
        except OSError:
            four[0].server_close() if hasattr(four[0], "server_close") else four[0].close()
    raise AssertionError("No port free on both 127.0.0.1 and ::1")


def start_test_servers():
    """A web server and a DNS server on the host; the guest reaches both as 10.0.2.2 and as
    [fec0::2]."""
    def web_server(family, address):
        server = (TestWebServer6 if family == socket.AF_INET6 else http.server.ThreadingHTTPServer)(
            address, TestWebHandler)
        return server, server.server_address[1]

    def dns_socket(family, address):
        server = socket.socket(family, socket.SOCK_DGRAM)
        try:
            server.bind(address)
        except OSError:
            server.close()
            raise
        server.settimeout(0.2)
        return server, server.getsockname()[1]

    web, web6, web_port = bound_pair(web_server)
    for server in (web, web6):
        threading.Thread(target=server.serve_forever, daemon=True).start()
    dns, dns6, dns_port = bound_pair(dns_socket)
    running = [True]

    def serve_dns(server):
        while running[0]:
            try:
                query, sender = server.recvfrom(512)
                server.sendto(dns_answer(query), sender)
            except (socket.timeout, IndexError, UnicodeDecodeError, struct.error):
                continue

    dns_threads = [threading.Thread(target=serve_dns, args=(server,), daemon=True) for server in (dns, dns6)]
    for thread in dns_threads:
        thread.start()

    def stop():
        running[0] = False
        for server in (web, web6):
            server.shutdown()
            server.server_close()
        for thread in dns_threads:
            thread.join(timeout=5)
        dns.close()
        dns6.close()

    return web_port, dns_port, stop


TLS_CONFIG = """[req]
distinguished_name = name
prompt = no
[name]
CN = unused
[root]
basicConstraints = critical,CA:true
keyUsage = critical,keyCertSign,cRLSign
[intermediate]
basicConstraints = critical,CA:true,pathlen:0
keyUsage = critical,keyCertSign,cRLSign
extendedKeyUsage = serverAuth
[leaf]
basicConstraints = critical,CA:false
keyUsage = critical,digitalSignature
extendedKeyUsage = serverAuth
subjectAltName = DNS:test.sytem,DNS:*.wild.sytem
"""


def make_test_pki(directory):
    """Roots for /Drivers/ROOTS.PEM: P-384 with a P-256 intermediate above test.sytem, and
    RSA-3072 that signs an RSA-2048 server with RSA-PSS. Also an expired server certificate
    and a self-signed one. Returns the PEM text of the roots."""
    def openssl(*args):
        subprocess.run(["openssl", *args], cwd=directory, check=True, capture_output=True)

    Path(directory, "tls.cnf").write_text(TLS_CONFIG)
    for name, options in [("root", ["-algorithm", "EC", "-pkeyopt", "ec_paramgen_curve:P-384"]),
                          ("inter", ["-algorithm", "EC", "-pkeyopt", "ec_paramgen_curve:P-256"]),
                          ("leaf", ["-algorithm", "EC", "-pkeyopt", "ec_paramgen_curve:P-256"]),
                          ("self", ["-algorithm", "EC", "-pkeyopt", "ec_paramgen_curve:P-256"]),
                          ("rsaroot", ["-algorithm", "RSA", "-pkeyopt", "rsa_keygen_bits:3072"]),
                          ("rsaleaf", ["-algorithm", "RSA", "-pkeyopt", "rsa_keygen_bits:2048"])]:
        openssl("genpkey", *options, "-out", f"{name}.key")
    for name, subject in [("inter", "SYtem Test Intermediate"), ("leaf", "test.sytem"), ("rsaleaf", "test.sytem")]:
        openssl("req", "-new", "-config", "tls.cnf", "-key", f"{name}.key", "-subj", f"/CN={subject}",
                "-out", f"{name}.csr")
    for name, subject in [("root", "SYtem Test Root"), ("rsaroot", "SYtem Test RSA Root")]:
        openssl("req", "-x509", "-config", "tls.cnf", "-extensions", "root", "-key", f"{name}.key",
                "-subj", f"/CN={subject}", "-days", "3650", "-out", f"{name}.pem")
    openssl("req", "-x509", "-config", "tls.cnf", "-extensions", "leaf", "-key", "self.key",
            "-subj", "/CN=test.sytem", "-days", "365", "-out", "self.pem")

    def sign(csr, ca, out, extensions, *options):
        openssl("x509", "-req", "-in", csr, "-CA", f"{ca}.pem", "-CAkey", f"{ca}.key", "-set_serial",
                str(random.randrange(1, 1 << 60)), "-extfile", "tls.cnf", "-extensions", extensions,
                "-out", out, *options)

    sign("inter.csr", "root", "inter.pem", "intermediate", "-days", "3650", "-sha384")
    sign("leaf.csr", "inter", "leaf.pem", "leaf", "-days", "365", "-sha256")
    sign("leaf.csr", "inter", "expired.pem", "leaf", "-not_before", "20200101000000Z",
         "-not_after", "20210101000000Z", "-sha256")
    sign("rsaleaf.csr", "rsaroot", "rsaleaf.pem", "leaf", "-days", "365", "-sha256",
         "-sigopt", "rsa_padding_mode:pss", "-sigopt", "rsa_pss_saltlen:digest")
    return Path(directory, "root.pem").read_text() + Path(directory, "rsaroot.pem").read_text()


def free_port():
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]


def free_ports(count):
    """Different free ports: each probe stays open until all are found, as one closed at once
    could be handed out again (two servers on one port, and the second never starts)"""
    probes = []
    try:
        for _ in range(count):
            probe = socket.socket()
            probe.bind(("127.0.0.1", 0))
            probes.append(probe)
        return [probe.getsockname()[1] for probe in probes]
    finally:
        for probe in probes:
            probe.close()


def start_tls_servers(directory):
    """openssl s_server for each case; -WWW sends files of directory as HTTP/1.0 answers. The
    keyupdate server asks for new keys before it answers GET /keyupdate."""
    chain = ["-cert", "leaf.pem", "-key", "leaf.key", "-cert_chain", "inter.pem"]
    cases = {"valid": chain + ["-tls1_3"],
             "chacha": chain + ["-tls1_3", "-ciphersuites", "TLS_CHACHA20_POLY1305_SHA256", "-verify", "1"],
             "aes256": chain + ["-tls1_3", "-ciphersuites", "TLS_AES_256_GCM_SHA384"],
             "expired": ["-cert", "expired.pem", "-key", "leaf.key", "-cert_chain", "inter.pem", "-tls1_3"],
             "self": ["-cert", "self.pem", "-key", "self.key", "-tls1_3"],
             "rsa": ["-cert", "rsaleaf.pem", "-key", "rsaleaf.key", "-tls1_3"],
             "old": chain + ["-tls1_2"]}
    Path(directory, "hello.txt").write_bytes(TEST_HELLO)
    Path(directory, "big.bin").write_bytes(TEST_BIG)
    ports, servers = dict(zip([*cases, "keyupdate"], free_ports(len(cases) + 1))), []
    for name, options in cases.items():
        servers.append(subprocess.Popen(["openssl", "s_server", "-4", "-accept", str(ports[name]), "-WWW",
                                         "-quiet", *options], cwd=directory, stdin=subprocess.DEVNULL,
                                        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
    updater = subprocess.Popen(["openssl", "s_server", "-4", "-accept", str(ports["keyupdate"]), "-naccept", "1",
                                "-crlf", "-tls1_3", *chain], cwd=directory, stdin=subprocess.PIPE,
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    servers.append(updater)

    def answer_with_new_keys():
        seen = b""
        while b"GET /keyupdate" not in seen:
            line = updater.stdout.readline()
            if not line:
                return
            seen += line
        for text, pause in [(b"K\n", 0.5), (b"HTTP/1.0 200 OK\nContent-Length: 20\n\nKeys were updated.\n", 0)]:
            updater.stdin.write(text)
            updater.stdin.flush()
            time.sleep(pause)
        updater.stdout.read()

    threading.Thread(target=answer_with_new_keys, daemon=True).start()
    time.sleep(0.5)

    def stop():
        for server in servers:
            server.kill()
            server.wait(timeout=5)

    return ports, stop


def host_dns6():
    """QEMU's router advertises its IPv6 DNS server (fec0::3) only when the host has one in
    /etc/resolv.conf; CI containers often have none."""
    try:
        lines = Path("/etc/resolv.conf").read_text().splitlines()
    except OSError:
        return False
    return any(line.split()[:1] == ["nameserver"] and ":" in line for line in lines)


def routed6(process, text_before=""):
    """net once the IPv6 addresses from QEMU's router advertisement are in use"""
    for _ in range(30):
        text = type_line(process, "net")
        if "fec0::5054:ff:fe12:3456/64, from the router" in text and ", being checked" not in text:
            require(text, ["IPv6      fe80::5054:ff:fe12:3456/64, link-local", "Router6   fe80::2, ",
                           "DNS6      fec0::3" if host_dns6() else "DNS6      "])
            return text_before + text
        time.sleep(0.5)
    raise AssertionError(f"No IPv6 address from the router:\n{text_before}{text}")
