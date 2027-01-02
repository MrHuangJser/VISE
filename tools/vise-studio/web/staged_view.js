// SPDX-License-Identifier: MIT
import { el, button, scope, viewRoot, bytes } from "./ui.js";

function kindChip(c) {
  if (c.kind === "anim") return /\.mrf$/i.test(c.target) ? "MRF ADD-ON" : "ZCD ADD-ON";
  if (c.kind === "labels") return "LABELS";
  if (c.kind === "modshop") return "MODSHOP";
  if (c.kind === "audio") return "AUDIO";
  if (c.kind === "override") return "VFS";
  if (c.kind === "weapon") return "WEAPON";
  if (c.kind === "timecycle") return "TIMECYCLE";
  if (c.kind === "prop") return "PROP";
  if (c.kind === "script") return "LUAU";
  if (c.kind === "config") return "JSON";
  if (c.kind === "texture") return "DGTEX";
  if (c.kind === "model") return "MODEL";
  return "XML";
}

function conflictCategoryLabel(cat) {
  switch (String(cat || "").toLowerCase()) {
    case "stream":
      return "STREAM";
    case "overrides":
      return "OVERRIDE";
    case "patches":
      return "VPATCH";
    case "textures":
      return "TEXTURE";
    case "labels":
      return "LABELS";
    case "audio":
      return "AUDIO";
    case "engine_aliases":
      return "ENGINE ALIAS";
    case "boot_storage":
      return "BOOT STORAGE";
    case "modshop":
      return "MODSHOP";
    case "plugins":
      return "PLUGIN";
    default:
      return String(cat || "CONFLICT").toUpperCase();
  }
}

function editableScriptRelPath(c) {
  const target = String(c.target || "").replace(/\\/g, "/");
  const title = String(c.title || "");
  if (/^settings\.json$/i.test(target) || /^settings\.json$/i.test(title)) {
    return "settings.json";
  }
  if (/^scripts\/.+\.luau$/i.test(target)) return target;
  if (c.kind === "script" && /\.luau$/i.test(title)) return "scripts/" + title;
  return null;
}

function meter(label, used, limit, formatUsed, formatLimit) {
  const pct = limit > 0 ? Math.min(100, Math.round((used / limit) * 100)) : 0;
  const box = el("div", "budget-meter");
  const head = el("div", "budget-head");
  head.append(
    el("span", "", label),
    el("span", "mono muted", `${formatUsed} / ${formatLimit}`),
  );
  const track = el("div", "budget-track");
  const fill = el("div", "budget-fill" + (used > limit ? " is-over" : pct >= 85 ? " is-warn" : ""));
  fill.style.width = `${pct}%`;
  track.append(fill);
  box.append(head, track);
  return box;
}

export function mount(ctx, options = {}) {
  const root = viewRoot("staged"),
    life = scope(root);
  root.classList.add("pane-scroll");
  const content = el("div", "staged-content"),
    name = el("input"),
    displayName = el("input"),
    version = el("input"),
    author = el("input"),
    loadOrder = el("input"),
    preflight = el("section", "preflight-card"),
    changes = el("div", "staged-changes"),
    conflictCard = el("section", "conflict-card"),
    feedback = el("div", "inline-feedback"),
    installed = el("section", "installed-mods"),
    actions = el("div", "build-actions");

  name.value = localStorage.getItem("vise.modName") || "my-vise-mod";
  name.setAttribute("aria-label", "Mod Name");
  displayName.value = localStorage.getItem("vise.modDisplayName") || "";
  displayName.placeholder = "Optional display name";
  displayName.setAttribute("aria-label", "Display Name");
  version.value = localStorage.getItem("vise.modVersion") || "1.0.0";
  version.setAttribute("aria-label", "Mod Version");
  author.value = localStorage.getItem("vise.modAuthor") || "";
  author.placeholder = "Optional author";
  author.setAttribute("aria-label", "Mod Author");
  loadOrder.type = "number";
  loadOrder.value = localStorage.getItem("vise.modLoadOrder") || "0";
  loadOrder.setAttribute("aria-label", "Load Order");

  const metaPayload = () => ({
    name: displayName.value.trim() || null,
    version: version.value.trim() || "1.0.0",
    author: author.value.trim() || null,
    loadOrder: Number.parseInt(loadOrder.value, 10) || 0,
  });

  let validateTimer = 0;
  let validateSeq = 0;
  let conflictSeq = 0;
  const scheduleValidate = () => {
    clearTimeout(validateTimer);
    validateTimer = setTimeout(() => {
      runValidation();
      runConflictPreview();
    }, 160);
  };

  name.oninput = () => {
    localStorage.setItem("vise.modName", name.value);
    update();
    scheduleValidate();
  };
  displayName.oninput = () => {
    localStorage.setItem("vise.modDisplayName", displayName.value);
    scheduleValidate();
  };
  version.oninput = () => {
    localStorage.setItem("vise.modVersion", version.value);
    scheduleValidate();
  };
  author.oninput = () => {
    localStorage.setItem("vise.modAuthor", author.value);
    scheduleValidate();
  };
  loadOrder.oninput = () => {
    localStorage.setItem("vise.modLoadOrder", loadOrder.value);
    scheduleValidate();
  };

  content.append(
    el("div", "eyebrow", "MOD BUILDER · VISE 1.4"),
    el("h1", "", "Package your VISE mod."),
    el(
      "p",
      "home-status",
      "Your edits stay staged until you install or export them. Pre-flight checks enforce VISE 1.4 caps (512 MiB core / 2 GiB assets / 512 scripts).",
    ),
  );
  const form = el("div", "mod-form");
  const field = (caption, inputEl) => {
    const l = el("label", "", caption);
    l.append(inputEl);
    return l;
  };
  const runnerTargetEl = el(
    "div",
    "runner-target",
    "Target VISE Runner: " +
      (ctx.runner()?.label || "Choose a runner in the top bar"),
  );
  form.append(
    field("Mod Name (Package ID)", name),
    field("Display Name", displayName),
    field("Version", version),
    field("Author", author),
    field("Load Order", loadOrder),
    runnerTargetEl,
  );
  content.append(form, preflight, changes, conflictCard, actions, feedback, installed);
  root.append(content);
  ctx.stage.append(root);
  let busy = false;

  async function runValidation() {
    const req = ++validateSeq;
    if (!ctx.state.staged.length) {
      preflight.hidden = true;
      return;
    }
    preflight.hidden = false;
    try {
      const report = await ctx.invoke("studio_validate_staged_package", {
        modName: name.value.trim() || "my-vise-mod",
        meta: metaPayload(),
        runnerPath: ctx.runner()?.path || null,
      });
      if (!life.alive || req !== validateSeq) return;
      renderValidation(report);
    } catch (e) {
      if (!life.alive || req !== validateSeq) return;
      preflight.replaceChildren(
        el("div", "notice error", "Validation unavailable: " + String(e.message || e)),
      );
    }
  }

  function renderValidation(report) {
    preflight.replaceChildren();
    const head = el("div", "head-line");
    const statusText = report.ok
      ? report.warnings?.length
        ? `Ready with ${report.warnings.length} warning(s)`
        : "VISE 1.4 Package Pre-Flight: OK"
      : `${report.errors?.length || 1} validation error(s) — fix before launch`;
    head.append(
      el("strong", report.ok ? (report.warnings?.length ? "is-warn" : "is-ok") : "is-error", statusText),
      button("Re-check", () => runValidation()),
    );
    preflight.append(head);

    if (report.budget) {
      const b = report.budget;
      const meters = el("div", "budget-grid");
      meters.append(
        meter("Core Payload", b.coreBytes, b.coreBytesLimit, bytes(b.coreBytes), "512 MiB"),
        meter("Asset Tier", b.assetBytes, b.assetBytesLimit, bytes(b.assetBytes), "2 GiB"),
        meter("Luau Scripts", b.scriptCount, b.scriptLimit, String(b.scriptCount), String(b.scriptLimit)),
        meter("Manifest Size", b.manifestBytes, b.manifestBytesLimit, bytes(b.manifestBytes), "64 KiB"),
      );
      preflight.append(meters);
    }

    if (report.errors?.length || report.warnings?.length) {
      const list = el("div", "validation-list");
      for (const f of report.errors || []) {
        list.append(
          el("div", "finding is-error", `[${f.category}] ${f.path ? f.path + ": " : ""}${f.message}`),
        );
      }
      for (const f of report.warnings || []) {
        list.append(
          el("div", "finding is-warn", `[${f.category}] ${f.path ? f.path + ": " : ""}${f.message}`),
        );
      }
      preflight.append(list);
    }

    if (report.manifestJson) {
      const details = el("details", "manifest-preview");
      details.append(
        el("summary", "", `vise.mod.json preview (${report.fileCount || 0} file(s))`),
        el("pre", "mono pane-scroll", report.manifestJson),
      );
      preflight.append(details);
    }
  }

  async function runConflictPreview() {
    const req = ++conflictSeq;
    if (!ctx.state.staged.length) {
      conflictCard.hidden = true;
      return;
    }
    conflictCard.hidden = false;
    const r = ctx.runner();
    if (!r) {
      conflictCard.replaceChildren(
        el("div", "eyebrow", "PRE-SHIP CONFLICT PREVIEW"),
        el(
          "p",
          "muted",
          "Select a VISE runner in the top bar to scan installed packages, loose mods/, and plugins/ for collisions before shipping.",
        ),
      );
      return;
    }
    try {
      let report;
      if (ctx.preview && !window.__VISE_MOCK__) {
        report = {
          packageId: name.value.trim() || "my-vise-mod",
          runnerPath: r.path,
          scannedPackages: 1,
          scannedLooseFiles: 0,
          conflictCount: 0,
          warningCount: 0,
          conflicts: [],
          rejectedPaths: [],
        };
      } else {
        report = await ctx.invoke("studio_preview_staged_conflicts", {
          modName: name.value.trim() || "my-vise-mod",
          meta: metaPayload(),
          runnerPath: r.path,
        });
      }
      if (!life.alive || req !== conflictSeq) return;
      renderConflictPreview(report);
    } catch (e) {
      if (!life.alive || req !== conflictSeq) return;
      conflictCard.replaceChildren(
        el("div", "eyebrow", "PRE-SHIP CONFLICT PREVIEW"),
        el("div", "notice error", "Conflict preview unavailable: " + String(e.message || e)),
      );
    }
  }

  function renderConflictPreview(report) {
    conflictCard.replaceChildren();
    const hard = report.conflictCount || 0;
    const warn = report.warningCount || 0;
    const head = el("div", "head-line");
    const title =
      hard > 0
        ? `Pre-Ship Conflicts: ${hard} conflict${hard === 1 ? "" : "s"}${warn ? `, ${warn} warning${warn === 1 ? "" : "s"}` : ""}`
        : warn > 0
          ? `Pre-Ship Conflicts: 0 hard conflicts, ${warn} stackable warning${warn === 1 ? "" : "s"}`
          : `Pre-Ship Conflict Check: Clear (${report.scannedPackages || 0} installed package${report.scannedPackages === 1 ? "" : "s"} scanned)`;
    const cls = hard > 0 ? "is-error" : warn > 0 ? "is-warn" : "is-ok";
    head.append(
      el("strong", cls, title),
      button("Re-scan Conflicts", () => runConflictPreview()),
    );
    conflictCard.append(head);

    if (report.rejectedPaths?.length) {
      conflictCard.append(
        el(
          "div",
          "finding is-error",
          `Rejected unsafe path(s): ${report.rejectedPaths.join(", ")}`,
        ),
      );
    }

    if (!report.conflicts?.length) {
      conflictCard.append(
        el(
          "p",
          "muted",
          `Checked stream/, overrides/, patches/ (.vpatch.json targets), textures/, labels/, audio/, modshop/, boot_storage.json, engine_aliases.json, and plugins/*.asi against ${ctx.runner()?.label || "active runner"}.`,
        ),
      );
      return;
    }

    const list = el("div", "conflict-list");
    for (const c of report.conflicts) {
      const row = el(
        "div",
        "conflict-row " + (c.severity === "conflict" ? "is-conflict" : "is-warning"),
      );
      const rowHead = el("div", "conflict-row-head");
      rowHead.append(
        el("span", "conflict-badge", conflictCategoryLabel(c.category)),
        el("strong", "mono", c.stagedPath),
        el("span", "muted", "vs"),
        el("span", "mono", `${c.otherMod}: ${c.otherPath}`),
      );
      row.append(
        rowHead,
        el("div", "", c.reason),
        el(
          "small",
          "mono muted",
          `Target: ${c.conflictKey} · Winner: ${c.winner}`,
        ),
      );
      list.append(row);
    }
    conflictCard.append(list);
  }

  async function build(zip) {
    const r = ctx.runner();
    if (!/^[a-zA-Z0-9][a-zA-Z0-9_-]{0,63}$/.test(name.value) ||
        /^(lib|examples|con|prn|aux|nul|com[1-9]|lpt[1-9])$/i.test(name.value)) {
      feedback.textContent =
        "Use 1–64 ASCII letters, digits, hyphens or underscores. Start with a letter or digit and avoid reserved names.";
      return;
    }
    busy = true;
    update();
    feedback.textContent = zip ? "Exporting mod..." : "Installing mod...";
    try {
      const result = await ctx.invoke(
        zip ? "studio_export_staged_zip" : "studio_install_staged",
        zip
          ? { modName: name.value, outPath: null, meta: metaPayload() }
          : { runnerPath: r.path, modName: name.value, meta: metaPayload() },
      );
      if (!life.alive) return;
      if (
        result.saved === false ||
        result.installed === false ||
        result.success === false
      ) {
        feedback.textContent =
          result.error || result.message || "Canceled. No files installed.";
      } else {
        feedback.textContent = zip
          ? "Saved: " + (result.path || "VISE Mod .zip")
          : "Installed: " + name.value + " \u00b7 " + r.label;
        ctx.toast(feedback.textContent);
        if (!zip) {
          feedback.textContent +=
            " \u00b7 " + (result.reload || "DevBridge status unavailable");
          await loadInstalled();
        }
      }
    } catch (e) {
      if (life.alive) feedback.textContent = String(e.message || e);
    } finally {
      busy = false;
      if (life.alive) update();
    }
  }
  const install = button("Install & Push Live", () => build(false), "accent"),
    zip = button("Export Mod ZIP", () => build(true)),
    validateBtn = button("Validate Package", () => ctx.run(runValidation));
  actions.append(install, zip, validateBtn);
  function update() {
    install.disabled =
      busy || !ctx.state.staged.length || !ctx.runner() || !name.value.trim();
    zip.disabled = busy || !ctx.state.staged.length || !name.value.trim();
    validateBtn.disabled = busy || !ctx.state.staged.length;
    install.textContent = busy ? "Working..." : "Install & Push Live";
  }
  function paint() {
    changes.replaceChildren();
    if (!ctx.state.staged.length) {
      preflight.hidden = true;
      conflictCard.hidden = true;
      const empty = el("div", "staged-empty");
      empty.append(
        el("h2", "", "No staged edits yet"),
        el(
          "p",
          "",
          "Stage vehicle parts, models, textures, labels, modshop kits, configs, or Luau scripts to build your VISE mod.",
        ),
      );
      const links = el("div", "card-actions");
      for (const [v, label] of [
        ["vehicles", "Vehicles"],
        ["models", "Models"],
        ["animations", "Animations"],
        ["textures", "Textures"],
        ["archives", "Archives"],
        ["addons", "Add-ons"],
        ["scripts", "Luau Script Editor"],
      ])
        links.append(button(label, () => ctx.show(v)));
      empty.append(links);
      changes.append(empty);
    } else {
      const header = el("div", "head-line");
      const headerActions = el("div", "toolbar");
      headerActions.append(
        button("Edit Luau Scripts", () => ctx.show("scripts")),
        button("Clear All", () =>
          ctx.run(async () => {
            ctx.state.staged = await ctx.invoke("studio_clear_staged");
            await ctx.refreshStaged();
            paint();
          }),
        ),
      );
      header.append(
        el("h2", "", `${ctx.state.staged.length} staged change${ctx.state.staged.length === 1 ? "" : "s"}`),
        headerActions,
      );
      changes.append(header);
      for (const c of ctx.state.staged) {
        const row = el("div", "staged-row"),
          text = el("div");
        text.append(el("strong", "", c.title), el("small", "muted", c.target));
        const scriptRel = editableScriptRelPath(c);
        row.append(
          el(
            "span",
            "kind-chip" + (c.kind === "anim" || c.kind === "labels" || c.kind === "modshop" ? " is-addon" : ""),
            kindChip(c),
          ),
          text,
          el("span", "mono", bytes(c.sizeBytes)),
        );
        if (scriptRel) {
          row.append(
            button("Edit", () => ctx.show("scripts", { relPath: scriptRel })),
          );
        }
        row.append(
          button("Remove", () =>
            ctx.run(async () => {
              await ctx.invoke("studio_remove_staged", { id: c.id });
              await ctx.refreshStaged();
              paint();
            }),
          ),
        );
        changes.append(row);
      }
      scheduleValidate();
    }
    update();
  }
  async function loadInstalled() {
    installed.replaceChildren(
      el("h2", "", "Installed in " + (ctx.runner()?.label || "active runner")),
    );
    if (!ctx.runner()) {
      installed.append(
        el("p", "muted", "Select a VISE runner to inspect its mods."),
      );
      return;
    }
    try {
      const mods = await ctx.invoke("list_runner_mods", {
        runnerPath: ctx.runner().path,
      });
      if (!life.alive) return;
      if (!mods.length)
        installed.append(el("p", "muted", "No mods installed."));
      for (const m of mods) {
        const row = el("div", "installed-row");
        const meta = [
          m.kind === "package" ? "Package" : null,
          m.version ? `v${m.version}` : null,
          `${m.fileCount || 0} file${m.fileCount === 1 ? "" : "s"}`,
        ]
          .filter(Boolean)
          .join(" \u00b7 ");
        const info = el("div");
        const statusLine = el("small", "muted", "");
        info.append(el("strong", "", m.name || m.id), el("small", "muted", meta), statusLine);
        row.append(info);
        const rowActions = el("div", "toolbar");
        if (m.path && m.kind === "package") {
          rowActions.append(
            button("Validate", () =>
              ctx.run(async () => {
                const res = await ctx.invoke("studio_validate_package_dir", {
                  packagePath: m.path,
                });
                if (!life.alive) return;
                statusLine.textContent = res.ok
                  ? `Valid (${res.fileCount} files · ${res.warnings.length} warning(s))`
                  : `Invalid: ${res.errors.map((e) => e.message).join("; ")}`;
                statusLine.className = res.ok ? "is-ok" : "is-error";
              }),
            ),
          );
        }
        if (m.path) {
          rowActions.append(
            button("Open Folder", () =>
              ctx.run(() =>
                ctx.invoke("reveal_in_explorer", { path: m.path }),
              ),
            ),
          );
        }
        row.append(rowActions);
        installed.append(row);
      }
    } catch (e) {
      if (life.alive)
        installed.append(el("p", "muted", String(e.message || e)));
    }
  }
  life.onRunnerChanged = (next) => {
    if (!life.alive) return;
    runnerTargetEl.textContent =
      "Target VISE Runner: " + (next?.label || "Choose a runner in the top bar");
    update();
    if (ctx.state.staged.length) {
      runValidation();
      runConflictPreview();
    }
    loadInstalled();
  };
  life.add(() => clearTimeout(validateTimer));
  life.ready = (async () => {
    await ctx.refreshStaged();
    if (!life.alive) return;
    paint();
    await loadInstalled();
    if (options.installed && life.alive)
      installed.scrollIntoView({ block: "nearest" });
  })();
  return life;
}
