// SPDX-License-Identifier: MIT
import { invoke, preview } from "./ipc.js";
import { el, button, icon, scope, viewRoot } from "./ui.js";
import { mount as home } from "./home_view.js";
import { mount as vehicles } from "./vehicles_view.js";
import { mount as animations } from "./anim_view.js";
import { mount as models } from "./models_view.js";
import { mount as textures } from "./textures_view.js";
import { mount as archives } from "./archives_view.js";
import { mount as staged } from "./staged_view.js";
import { mount as scripts } from "./luau_editor_view.js";
const $ = (s) => document.querySelector(s);
const state = {
  view: "home",
  booting: true,
  bootstrap: {
    runners: [],
    ttpfPools: [],
    rpfArchives: [],
    featuredModels: [],
  },
  staged: [],
  runnerId: localStorage.getItem("vise.runner") || "",
  modelCount: null,
};
let current,
  navigation = 0,
  toastTimer;
const destinations = [
  ["home", "Home", "folder"],
  ["models", "Models", "model"],
  ["animations", "Animations", "anim"],
  ["textures", "Textures", "texture"],
  ["archives", "Archives", "archive"],
  ["addons", "Add-ons", "addons"],
  ["staged", "Staged Mod", "staged"],
];
function addons(ctx, options) {
  const stage = viewRoot("addons"),
    life = scope(stage);
  ctx.stage.append(stage);
  stage.append(el("div", "empty", "Loading Add-ons…"));
  let child;
  life.add(() => child?.dispose?.());
  life.ready = ctx.run(async () => {
    let module;
    try {
      module = await import("./addons_view.js");
    } catch {
      if (life.alive) {
        stage.replaceChildren(
          el("div", "empty", "The Add-ons workspace is unavailable in this build."),
        );
      }
      return;
    }
    if (!life.alive) return;
    stage.replaceChildren();
    child = await module.mount(stage, { ...ctx, stage }, options);
    if (!life.alive) child?.dispose?.();
    else await child?.ready;
  });
  return life;
}
const MAX_CONSOLE_LINES = 400;
function log(message) {
  const line = String(message?.message || message);
  $("#status-text").textContent = line;
  const logEl = $("#console-log");
  logEl.append(el("div", "", line));
  while (logEl.childElementCount > MAX_CONSOLE_LINES) {
    logEl.firstElementChild.remove();
  }
}
function toast(message) {
  $("#toast").textContent = message;
  $("#toast").hidden = false;
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => ($("#toast").hidden = true), 4500);
  log(message);
}
async function run(fn) {
  try {
    return await fn();
  } catch (e) {
    toast(String(e?.message || e));
  }
}
function runner() {
  return state.bootstrap.runners?.find((r) => r.id === state.runnerId) || null;
}
function nav() {
  $("#destinations").replaceChildren();
  for (const [id, label, kind] of destinations) {
    const b = button("", () => show(id), "nav-item");
    b.dataset.nav = id;
    b.setAttribute("aria-current", id === state.view ? "page" : "false");
    b.append(icon(kind), el("span", "", label));
    const count =
      id === "staged"
        ? state.staged.length
        : id === "models"
          ? state.modelCount
          : id === "textures"
            ? state.bootstrap.ttpfCount
            : id === "archives"
              ? state.bootstrap.rpfCount
              : null;
    if (count) {
      b.append(
        el(
          "small",
          "badge " + (id === "staged" ? "pink" : ""),
          count.toLocaleString(),
        ),
      );
    }
    $("#destinations").append(b);
  }
}
function inspect(title, facts, actions = []) {
  const node = $("#inspector");
  node.replaceChildren();
  node.hidden = !title;
  if (!title) return;
  node.append(
    el("div", "eyebrow", "ASSET INSPECTOR"),
    el("h2", "inspector-name", title),
  );
  const dl = el("dl", "inspector-facts");
  for (const [k, v] of Object.entries(facts)) {
    dl.append(
      el("dt", "", k),
      el("dd", "", Array.isArray(v) ? v.join(" \u00b7 ") : (v ?? "--")),
    );
  }
  node.append(dl);
  const a = el("div", "inspector-actions");
  actions.forEach(([text, fn]) =>
    a.append(
      button(text, () => run(fn), text.startsWith("Export") ? "accent" : ""),
    ),
  );
  node.append(a);
}
async function refreshStaged() {
  state.staged = await invoke("studio_list_staged");
  nav();
}
async function pickFolder() {
  const path = await invoke("pick_folder");
  if (!path) return;
  await bootstrap(await invoke("set_game_folder", { path }));
  await show("home");
}
async function pickModel() {
  const path = await invoke("pick_file", {
    title: "Open local 3D model",
    extensions: ["glb", "obj"],
  });
  if (path) await show("models", { external: path });
}
async function bootstrap(data) {
  state.bootstrap = {
    runners: [],
    ttpfPools: [],
    rpfArchives: [],
    featuredModels: [],
    ...data,
  };
  state.bootstrap.rpfArchives = state.bootstrap.rpfArchives.filter((a) =>
    /\.rpf$/i.test(a.name),
  );
  state.bootstrap.ttpfPools = state.bootstrap.ttpfPools.filter((a) =>
    /\.ttpf$/i.test(a.name),
  );
  const unlocked = data.exeFound && data.rpfUnlocked;
  $("#runtime").textContent = unlocked ? "RPF9 Unlocked" : "Select Game Folder";
  $("#runtime").className = unlocked ? "runtime-ok" : "runtime-cta";
  $("#runtime").onclick = () => run(pickFolder);
  const saved = localStorage.getItem("vise.runnerPath");
  const runners = state.bootstrap.runners;
  for (const r of runners) {
    if (runners.some((other) => other !== r && other.id === r.id)) r.id = r.path;
  }
  const target = saved ? runners.find((r) => r.path === saved) : runner();
  renderRunners();
  if ((!preview || window.__VISE_MOCK__) && (target || saved || runners.length)) {
    try {
      await selectRunner(target?.path || saved || state.bootstrap.runners[0].path);
    } catch (error) {
      log(error);
      const fallback = runners[0]?.path;
      if (fallback && fallback !== (target?.path || saved)) {
        await run(() => selectRunner(fallback));
      } else {
        setRunner(null);
      }
    }
  } else {
    setRunner(target || state.bootstrap.runners[0]);
  }
  nav();
}
async function show(view = "home", options = {}) {
  const id = ++navigation;
  current?.dispose();
  current = null;
  $("#stage").replaceChildren();
  inspect(null);
  state.view = view === "vehicles" ? "models" : view;
  nav();
  const ctx = {
    state,
    invoke,
    run,
    log,
    toast,
    inspect,
    show,
    go: show,
    runner,
    refreshStaged,
    pickModel,
    pickFolder,
    stage: $("#stage"),
    preview,
    updateCounts: () => nav(),
  };
  const life = (
    { home, vehicles, models, animations, textures, archives, addons, staged, scripts }[view] ||
    home
  )(ctx, options);
  current = life;
  window.__VISE_STUDIO__.current = life;
  await life.ready;
  if (id === navigation && !state.booting) {
    const viewLabel =
      view === "vehicles"
        ? "Vehicles"
        : view === "scripts"
          ? "Luau Editor"
          : destinations.find((d) => d[0] === state.view)?.[1] || state.view;
    log(
      preview
        ? "Browser preview \u00b7 Synthetic assets \u00b7 " + viewLabel
        : "Ready \u00b7 " + viewLabel,
    );
  }
}
function palette(open) {
  $("#palette").hidden = !open;
  if (open) {
    $("#palette input").value = "";
    renderCommands("");
    $("#palette input").focus();
  }
}
const commands = [
  ...destinations.map(([id, name]) => [name, () => show(id)]),
  ["Vehicles", () => show("vehicles")],
  ["Luau Script Editor", () => show("scripts")],
  ["Open Local Model", pickModel],
  ["Select Game Folder", pickFolder],
  ["Select Runner Folder", () => selectRunner(null)],
  ["Open vise.log Viewer", () => openPanel("viselog")],
  ["Run Pre-Launch Diagnostics", () => openPanel("diagnostics")],
  ["Hot-Reload Scripts & VFS", hotReloadAndRescan],
  ["Reload DevBridge", reloadScripts],
  ["Toggle Theme", () => $("#theme").click()],
  ["Toggle Console", toggleConsole],
];
let selected = 0;
function highlight(index) {
  const items = $("#palette-results").children;
  if (!items.length) return;
  selected = (index + items.length) % items.length;
  Array.from(items).forEach((item, i) =>
    item.setAttribute("aria-selected", String(i === selected)),
  );
  items[selected].scrollIntoView({ block: "nearest" });
}
function renderCommands(q) {
  const results = $("#palette-results");
  results.replaceChildren();
  for (const [label, action] of commands) {
    if (!label.toLowerCase().includes(q.trim().toLowerCase())) continue;
    results.append(button(label, () => {
      palette(false);
      run(action);
    }, destinations.some(([, name]) => name === label) ? "palette-command" : "palette-action"));
  }
  highlight(0);
}
$("#palette input").oninput = (e) => renderCommands(e.target.value);
$("#palette-close").onclick = () => palette(false);
$("#palette").onclick = (e) => {
  if (e.target === $("#palette")) palette(false);
};
$("#commands").onclick = () => palette(true);
document.addEventListener("keydown", (e) => {
  if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === "k") {
    e.preventDefault();
    palette($("#palette").hidden);
    return;
  }
  if ($("#palette").hidden) return;
  if (e.key === "Escape") palette(false);
  if (e.key === "ArrowDown" || e.key === "ArrowUp") {
    e.preventDefault();
    highlight(selected + (e.key === "ArrowDown" ? 1 : -1));
  }
  if (e.key === "Enter" && e.target === $("#palette input")) {
    e.preventDefault();
    $("#palette-results").children[selected]?.click();
  }
});

function applyTheme(theme) {
  document.documentElement.dataset.theme = theme;
  localStorage.setItem("vise.theme", theme);
  $("#theme").textContent = theme === "dark" ? "Light mode" : "Dark mode";
  $("#theme").setAttribute("aria-pressed", String(theme === "light"));
}
applyTheme(localStorage.getItem("vise.theme") === "light" ? "light" : "dark");
$("#theme").onclick = () =>
  applyTheme(document.documentElement.dataset.theme === "light" ? "dark" : "light");

let pingId = 0;
async function ping() {
  const id = ++pingId;
  const bridge = $("#bridge");
  bridge.textContent = "DevBridge \u00b7 Checking...";
  try {
    const status = await invoke("devbridge_ping");
    if (id !== pingId) return;
    bridge.textContent = status.connected ? "DevBridge \u00b7 Live" : "DevBridge \u00b7 Offline";
    bridge.title = [status.endpoint, status.detail].filter(Boolean).join(" \u00b7 ");
  } catch (error) {
    if (id !== pingId) return;
    bridge.textContent = "DevBridge \u00b7 Offline";
    bridge.title = String(error);
  }
}
$("#bridge").onclick = ping;

function renderRunners() {
  const select = $("#runner");
  select.replaceChildren();
  if (!runner()) select.append(new Option("No runner", ""));
  for (const r of state.bootstrap.runners) {
    const option = new Option(r.label, r.id);
    option.title = r.path;
    select.append(option);
  }
  select.append(new Option("Browse Runner Folder...", "browse"));
  select.value = state.runnerId;
}
function setRunner(next) {
  state.runnerId = next?.id || "";
  if (next) {
    localStorage.setItem("vise.runner", next.id);
    localStorage.setItem("vise.runnerPath", next.path);
  }
  renderRunners();
  const homeStatus = $('[data-view="home"] .home-status');
  if (homeStatus) {
    homeStatus.textContent = homeStatus.textContent.replace(/Runner: .*$/, () =>
      "Runner: " + (next?.label || "None selected"));
  }
  if (typeof current?.onRunnerChanged === "function") {
    current.onRunnerChanged(next);
  } else {
    const target = $(".runner-target");
    if (target) {
      target.textContent = "Target VISE Runner: " + (next?.label || "Choose a runner in the top bar");
      $(".mod-form input")?.dispatchEvent(new Event("input"));
    }
  }
  ping();
  if (!$("#console").hidden) openPanel(panel === "reload" ? "studio" : panel);
}
async function selectRunner(path) {
  const select = $("#runner");
  select.disabled = true;
  try {
    const demo = preview && !window.__VISE_MOCK__ && path;
    const next = demo
      ? state.bootstrap.runners.find((r) => r.path === path)
      : await invoke("studio_select_runner_folder", { path });
    if (!next) return;
    const list = state.bootstrap.runners;
    const known = list.find((r) => r.path === next.path);
    if (known) Object.assign(known, next, { id: known.id });
    else {
      if (list.some((r) => r.id === next.id)) next.id = next.path;
      list.push(next);
    }
    setRunner(known || next);
  } finally {
    select.value = state.runnerId;
    select.disabled = false;
  }
}
$("#runner").onchange = () => {
  const value = $("#runner").value;
  if (value === "browse") return run(() => selectRunner(null));
  const next = state.bootstrap.runners.find((r) => r.id === value);
  if (next) return run(() => selectRunner(next.path));
};
$("#runner-mods").onclick = () => show("staged", { installed: true });

let panel = "studio", request = 0, viseLogTimer = 0, lastLogPath = null;
function stopViseLogTail() {
  clearInterval(viseLogTimer);
  viseLogTimer = 0;
}
function toggleConsole() {
  $("#console").hidden = !$("#console").hidden;
  if (!$("#console").hidden) openPanel(panel);
  else stopViseLogTail();
}
async function loadViseLog(silent = false) {
  const id = ++request;
  const list = $("#viselog-list");
  const stats = $("#viselog-stats");
  if (!silent) stats.textContent = "Reading vise.log...";
  try {
    const res = await invoke("studio_read_vise_log", {
      runnerRoot: runner()?.path || null,
      level: $("#viselog-level").value,
      subsystem: $("#viselog-sub").value,
      query: $("#viselog-query").value || null,
      limit: 300,
    });
    if (id !== request || panel !== "viselog") return;
    lastLogPath = res.path || null;
    $("#viselog-open").disabled = !lastLogPath;
    const subSelect = $("#viselog-sub");
    const prevSub = subSelect.value;
    const known = new Set(["all", ...(res.subsystems || [])]);
    if (subSelect.options.length !== known.size) {
      subSelect.replaceChildren(new Option("All subsystems", "all"));
      for (const s of res.subsystems || []) subSelect.append(new Option(s, s));
      if (known.has(prevSub)) subSelect.value = prevSub;
    }
    if (!res.found) {
      stats.textContent = "No vise.log found";
      list.replaceChildren(
        el("div", "muted", "No vise.log found in the active runner folder yet. Launch the game once to generate it."),
      );
      return;
    }
    stats.textContent = `${res.matchedLines}/${res.totalLines} lines · ${res.errorCount} err · ${res.warnCount} warn${res.truncated ? " (tail)" : ""}`;
    const frag = document.createDocumentFragment();
    if (!res.entries?.length) {
      frag.append(el("div", "muted", "No log lines match the current filters."));
    } else {
      for (const entry of res.entries) {
        const row = el(
          "div",
          "log-line" +
            (entry.level === "error" ? " is-error" : entry.level === "warn" ? " is-warn" : ""),
        );
        row.append(
          el("span", "log-sub", `[${entry.subsystem}]`),
          el("span", "", " " + entry.message),
        );
        frag.append(row);
      }
    }
    const prevScrollTop = list.scrollTop;
    const nearBottom =
      list.childElementCount === 0 ||
      list.scrollHeight - list.scrollTop - list.clientHeight <= 40;
    list.replaceChildren(frag);
    if (!silent || nearBottom) {
      list.scrollTop = list.scrollHeight;
    } else {
      list.scrollTop = prevScrollTop;
    }
  } catch (error) {
    if (id === request) {
      stats.textContent = "Unavailable";
      list.replaceChildren(el("div", "log-line is-error", String(error.message || error)));
    }
  }
}
async function loadDiagnostics() {
  const id = ++request;
  const host = $("#diag-panel");
  host.replaceChildren(el("div", "muted", "Running VISE 1.4 pre-launch diagnostics..."));
  try {
    const res = await invoke("studio_runner_diagnostics", {
      runnerRoot: runner()?.path || null,
    });
    if (id !== request || panel !== "diagnostics") return;
    host.replaceChildren();
    const head = el("div", "diag-head");
    head.append(
      el("strong", res.ok ? "is-ok" : "is-error", res.summary),
      button("Re-run Checks", () => loadDiagnostics()),
      button("Hot-Reload & Rescan", () => hotReloadAndRescan()),
    );
    host.append(head);
    for (const c of res.checks || []) {
      const cls =
        c.severity === "error"
          ? "is-error"
          : c.severity === "warn"
            ? "is-warn"
            : c.severity === "ok"
              ? "is-ok"
              : "is-info";
      const row = el("div", "finding " + cls);
      row.append(
        el("strong", "", `[${c.category}] ${c.title}`),
        el("span", "muted", c.detail ? " — " + c.detail : ""),
      );
      host.append(row);
    }
  } catch (error) {
    if (id === request) {
      host.replaceChildren(el("div", "finding is-error", String(error.message || error)));
    }
  }
}
async function bridgeAction(command, args = {}) {
  const id = ++request;
  const output = $("#bridge-output");
  output.textContent = "Waiting for DevBridge...";
  try {
    const result = await invoke(command, args);
    if (id !== request) return;
    output.textContent = result.entries?.map?.((entry) =>
      "[" + entry.level + "] " + entry.message).join("\n") ||
      (result.entries?.length === 0 ? "No game logs." :
        typeof result === "string" ? result : JSON.stringify(result, null, 2));
  } catch (error) {
    if (id === request) output.textContent = String(error.message || error);
  } finally {
    if (id === request) ping();
  }
}
function openPanel(name) {
  panel = name;
  ++request;
  stopViseLogTail();
  $("#console").hidden = false;
  $("#console-log").hidden = name !== "studio";
  $("#viselog-bar").hidden = name !== "viselog";
  $("#viselog-list").hidden = name !== "viselog";
  $("#diag-panel").hidden = name !== "diagnostics";
  $("#repl").hidden = name !== "eval";
  $("#bridge-output").hidden =
    name === "studio" || name === "viselog" || name === "diagnostics";
  $("#bridge-output").textContent = "";
  for (const tab of document.querySelectorAll("[data-panel]"))
    tab.setAttribute("aria-pressed", String(tab.dataset.panel === name));
  if (name === "viselog") {
    loadViseLog();
    if ($("#viselog-tail").checked) {
      viseLogTimer = setInterval(() => {
        if (!$("#console").hidden && panel === "viselog" && $("#viselog-tail").checked) {
          loadViseLog(true);
        }
      }, 1500);
    }
  }
  if (name === "diagnostics") loadDiagnostics();
  if (name === "logs") bridgeAction("studio_devbridge_logs", { limit: 200 });
  if (name === "perf") bridgeAction("studio_devbridge_perf");
  if (name === "eval") $("#repl-code").focus();
}
function reloadScripts() {
  openPanel("reload");
  return bridgeAction("devbridge_reload");
}
async function hotReloadAndRescan() {
  openPanel("reload");
  const id = ++request;
  const output = $("#bridge-output");
  output.textContent = "Reloading scripts & triggering VFS rescan...";
  try {
    const res = await invoke("studio_devbridge_hot_reload", {
      runnerRoot: runner()?.path || null,
      rescanVfs: true,
    });
    if (id !== request) return;
    output.textContent = `${res.ok ? "OK" : "FAILED"} (${res.endpoint}): ${res.detail}`;
    toast(res.ok ? "Hot-reload complete" : res.detail);
  } catch (error) {
    if (id === request) output.textContent = String(error.message || error);
  } finally {
    if (id === request) ping();
  }
}
for (const tab of document.querySelectorAll("[data-panel]"))
  tab.onclick = () => openPanel(tab.dataset.panel);
$("#viselog-level").onchange = () => loadViseLog();
$("#viselog-sub").onchange = () => loadViseLog();
$("#viselog-query").oninput = () => loadViseLog();
$("#viselog-refresh").onclick = () => loadViseLog();
$("#viselog-open").onclick = () => {
  if (lastLogPath) run(() => invoke("reveal_in_explorer", { path: lastLogPath }));
};
$("#viselog-tail").onchange = () => {
  stopViseLogTail();
  if ($("#viselog-tail").checked && panel === "viselog" && !$("#console").hidden) {
    viseLogTimer = setInterval(() => loadViseLog(true), 1500);
  }
};
$("#console-expand").onclick = () => {
  const expanded = $("#console").classList.toggle("is-expanded");
  $("#console-expand").textContent = expanded ? "Compact" : "Expand";
  $("#console-expand").setAttribute("aria-pressed", String(expanded));
};
$("#repl").onsubmit = (event) => {
  event.preventDefault();
  const code = $("#repl-code").value;
  if (code.trim()) bridgeAction("studio_devbridge_eval", { code });
};
$("#bridge-reload").onclick = reloadScripts;
$("#console-toggle").onclick = toggleConsole;
$("#console-close").onclick = toggleConsole;
window.__VISE_STUDIO__ = { state, show, current: null, refreshStaged };
const loading = {
  dispose: () => $("#stage").removeAttribute("aria-busy"),
};
current = window.__VISE_STUDIO__.current = loading;
nav();
try {
  await bootstrap(await invoke("studio_bootstrap"));
} catch (e) {
  await bootstrap({});
  toast(String(e.message || e));
}
await run(refreshStaged);
state.booting = false;
$("#stage").removeAttribute("aria-busy");
if (current === loading) await show("home");
else if (current) log("Game data loaded");
