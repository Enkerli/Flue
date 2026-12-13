#!/usr/bin/env node
// Build Flue's panel: the music-suite Breath Router page (examples/breath-router) as one self-contained
// WebUI/index.html, for BinaryData.
//
//   node WebUI/build.mjs [path/to/the/suite]     (or set MTILT_SUITE; a sibling mtilt-suite or music-suite is found)
//
// The page's own build.mjs makes an ES-module page for browsers. A plugin WebView needs a classic script
// (enkerli-juce TESTING.md: WKWebView under JUCE's resource scheme does not run inline modules), so this bundles
// the same src/main.ts as an IIFE and inlines it into the same template, at the end of <body> (classic scripts
// aren't deferred). Then a real WKWebView renders the exact file before any host sees it.
import { execSync } from "node:child_process";
import { existsSync, readFileSync, writeFileSync } from "node:fs";
import { join, resolve } from "node:path";

const suite = (() => {
  const candidates = [
    process.argv[2],
    process.env.MTILT_SUITE,
    process.env.MUSIC_SUITE,
    resolve(import.meta.dirname, "../../mtilt-suite"),
    resolve(import.meta.dirname, "../../music-suite"),
  ].filter(Boolean).map((p) => resolve(p));
  const found = candidates.find((p) => existsSync(join(p, "examples/breath-router/src/plugin.ts")));
  if (!found) {
    console.error("build.mjs: no MTILT Suite checkout whose Breath Router has a plugin mode (src/plugin.ts). Tried:\n  "
      + candidates.join("\n  ") + "\nPass the path, or set MTILT_SUITE.");
    process.exit(1);
  }
  return found;
})();
const page = join(suite, "examples/breath-router");
const rev = (() => { try { return execSync("git rev-parse --short HEAD", { cwd: suite }).toString().trim(); } catch { return "?"; } })();
const dirty = (() => { try { return execSync("git status --porcelain -- examples/breath-router/src", { cwd: suite }).toString().trim() ? "+" : ""; } catch { return ""; } })();
console.log(`building ${page} (${rev}${dirty})`);

const { build } = await import(join(suite, "node_modules/esbuild/lib/main.js"));
const result = await build({
  entryPoints: [join(page, "src/main.ts")], bundle: true, format: "iife", target: "safari16",
  minify: true, write: false, logLevel: "warning",
});
const js = result.outputFiles[0].text.replace(/<\/script/gi, "<\\/script");
const tokens = readFileSync(join(suite, "packages/ui/tokens/tokens.css"), "utf8");
let html = readFileSync(join(page, "src/template.html"), "utf8");
if (!html.includes('<script type="module">\n/*__SCRIPT__*/')) throw new Error("template.html: the script slot moved; update WebUI/build.mjs");
html = html
  .replace("/*__TOKENS__*/", () => tokens)
  .replace('<script type="module">\n/*__SCRIPT__*/', () => `<script>\nwindow.__UI_BUILD_TAG__ = ${JSON.stringify(`${rev}${dirty} ${new Date().toISOString().slice(0, 16)}`)};\n${js}`);
if (/<script[^>]*type="module"/.test(html)) throw new Error("module script remains: WKWebView/custom-scheme hazard");

// Error overlay + console forwarding (a blank WebView must never be silent).
const prelude = `<script>
window.addEventListener("error", function (e) {
  var d = document.createElement("pre");
  d.style.cssText = "position:fixed;left:8px;right:8px;bottom:8px;max-height:40vh;z-index:99999;background:#300;color:#fcc;padding:12px;overflow:auto;font:12px monospace;white-space:pre-wrap;cursor:pointer";
  d.textContent = "UI error (click to close; the plugin keeps running): " + e.message + "\\n" + (e.filename || "") + ":" + (e.lineno || "") +
    (e.error && e.error.stack ? "\\n" + e.error.stack.slice(0, 600) : "");
  d.addEventListener("click", function () { d.remove(); });
  document.body ? document.body.appendChild(d) : addEventListener("DOMContentLoaded", function(){ document.body.appendChild(d); });
  try { window.__JUCE__ && window.__JUCE__.backend.emitEvent("log", { level: "error", msg: e.message }); } catch (_) {}
});
window.addEventListener("unhandledrejection", function (e) {
  try { window.__JUCE__ && window.__JUCE__.backend.emitEvent("log", { level: "error", msg: String(e.reason) }); } catch (_) {}
});
<\/script>`;
html = html.replace("<head>", () => "<head>" + prelude);

const out = join(import.meta.dirname, "index.html");
writeFileSync(out, html);
console.log(`wrote WebUI/index.html (${(html.length / 1024).toFixed(0)} KB)`);

// Smoke gate (macOS: WKWebView, the engine of every Apple host): the sliders must be built, no errors.
// FLUE_NO_SMOKE=1 skips it (for a quick look in a browser; never for a build that ships).
if (process.platform === "darwin" && !process.env.FLUE_NO_SMOKE) {
  execSync(`swift ${JSON.stringify(join(import.meta.dirname, "../enkerli-juce/tools/webview-smoke.swift"))} ${JSON.stringify(out)} "#sliders"`,
    { stdio: "inherit" });
} else {
  console.log(process.env.FLUE_NO_SMOKE ? "skipping the WKWebView smoke gate (FLUE_NO_SMOKE)"
    : `skipping the WKWebView smoke gate (macOS only) on ${process.platform}`);
}
