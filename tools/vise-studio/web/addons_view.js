// SPDX-License-Identifier: MIT
import { basename, button, copy, el, notice, scope, viewRoot } from "./ui.js";

const tabs = [
  ["weapon", "Custom Weapon", "studio_stage_custom_weapon", "Stage Custom Weapon"],
  ["props", "Body Prop & Add-on Prop", "studio_stage_body_prop_script", "Stage Body Prop"],
  ["timecycle", "TimeCycle & Atmosphere", "studio_stage_timecycle_preset", "Stage TimeCycle Preset"],
  ["modshop", "Vehicle Modshop Kit", "studio_stage_modshop_kit", "Stage Modshop Kit"],
  ["labels", "Text Labels (labels/)", "studio_stage_labels", "Stage Text Labels"],
  ["overrides", "Override Path Helper", "studio_stage_vfs_override", "Stage VFS Override"],
];

const GTA_LANGUAGES = [
  ["american", "American / English (fallback)"],
  ["french", "French (french.json)"],
  ["german", "German (german.json)"],
  ["italian", "Italian (italian.json)"],
  ["spanish", "Spanish (spanish.json)"],
  ["portuguese", "Portuguese (portuguese.json)"],
  ["polish", "Polish (polish.json)"],
  ["russian", "Russian (russian.json)"],
  ["korean", "Korean (korean.json)"],
  ["chinese", "Chinese Trad. (chinese.json)"],
  ["chinesesimp", "Chinese Simp. (chinesesimp.json)"],
  ["japanese", "Japanese (japanese.json)"],
  ["mexican", "Mexican Spanish (mexican.json)"],
];

function attachField(container, label, input) {
  const field = el("label", "field");
  field.append(el("span", "", label), input);
  container.append(field);
  return input;
}

function input(container, label, placeholder = "", type = "text") {
  const control = el("input");
  control.type = type;
  control.placeholder = placeholder;
  control.required = true;
  return attachField(container, label, control);
}

function select(container, label, options) {
  const control = el("select");
  for (const [value, title] of options) {
    const option = el("option", "", title);
    option.value = value;
    control.append(option);
  }
  return attachField(container, label, control);
}

function number(container, label, value, min, max, step, slider = false) {
  const control = input(container, label, "", slider ? "range" : "number");
  Object.assign(control, { min, max, step, value });
  if (slider) {
    const readout = el("output", "mono");
    control.parentElement.append(readout);
    control.oninput = () => { readout.textContent = control.value; };
    control.oninput();
  }
  return control;
}

function fields(container) {
  const group = el("div", "encode-fields");
  container.append(group);
  return group;
}

function picker(container, { life, ctx, update }, label, extension) {
  let path = null;
  const pick = button("Choose file…", () => ctx.run(async () => {
    const selected = await ctx.invoke("pick_file", {
      title: label,
      extensions: [extension],
    });
    if (selected && life.alive && pick.isConnected) {
      path = selected;
      pick.textContent = basename(path);
      pick.title = path;
      clear.hidden = false;
      update();
    }
  }));
  const clear = button("Clear", () => {
    path = null;
    pick.textContent = "Choose file…";
    pick.title = "";
    clear.hidden = true;
    update();
  });
  clear.hidden = true;
  const group = el("div", "field");
  pick.setAttribute("aria-label", label);
  clear.setAttribute("aria-label", "Clear " + label);
  group.append(el("span", "", label), pick, clear);
  container.append(group);
  return () => path;
}

function weapon(form, ctx) {
  const identity = fields(form);
  const name = input(identity, "Weapon name", "Neon Pistol");
  const id = input(identity, "Weapon ID / slug", "my_neon_pistol");
  const template = select(identity, "Base template", [
    ["WEAPON_PISTOL", "Pistol · Klose K17"],
    ["WEAPON_CARBINERIFLE", "Carbine rifle · Duke 556"],
    ["WEAPON_SMG", "SMG · Vom Feuer VF5"],
    ["WEAPON_PUMPSHOTGUN", "Pump shotgun · Moreland 850"],
    ["WEAPON_SNIPERRIFLE", "Sniper rifle · Fairview FF-SR"],
    ["custom", "Other stock weaponspec…"],
  ]);
  const custom = input(identity, "Stock weaponspec name", "weaponspec_…");
  template.onchange = () => {
    custom.parentElement.hidden = template.value !== "custom";
    custom.disabled = template.value !== "custom";
  };
  template.onchange();
  const stats = fields(form);
  const damage = number(stats, "Damage target", 25, 0, 200, 1, true);
  const clip = number(stats, "Clip size target", 12, 1, 100, 1, true);
  const range = number(stats, "Range target (m)", 60, 1, 500, 1, true);
  const fireRate = number(stats, "Fire rate target (RPM)", 360, 2, 1500, 1, true);
  form.append(el("p", "muted", "The script records these design targets. In-game stats come from the shared stock template."));
  const icons = fields(form);
  const iconPng = picker(icons, ctx, "Optional icon PNG", "png");
  const action = select(icons, "Icon PNG action", [
    ["add", "Add unique icon key"],
    ["replace", "Replace template icon globally"],
  ]);
  const key = input(icons, "Optional icon name or 64-bit hex key", "Auto from weapon ID when adding");
  key.required = false;
  action.onchange = () => {
    key.disabled = action.value === "replace";
    key.parentElement.hidden = key.disabled;
  };
  form.append(el("p", "muted", "Staging resolves the final icon key against the game’s UI texture pool."));
  return () => ({
    name: name.value, id: id.value, template: template.value === "custom" ? custom.value : template.value,
    damage: damage.valueAsNumber, clip: clip.valueAsNumber, range: range.valueAsNumber,
    fireRate: fireRate.valueAsNumber, iconPng: iconPng(), iconKey: key.disabled ? null : key.value,
    replaceIcon: action.value === "replace",
  });
}

function props(form, ctx) {
  const identity = fields(form);
  const model = input(identity, "Prop model name or 64-bit hex hash", "prop_am_camera_action_01a");
  const bone = select(identity, "Ped bone", [
    "SKEL_Head", "SKEL_Spine3", "SKEL_R_Hand", "SKEL_L_Hand", "SKEL_Pelvis",
    "SKEL_Neck_1", "SKEL_R_Foot", "SKEL_L_Foot",
  ].map((name) => [name, name]));
  const likeDonor = input(
    identity,
    "Donor .like model (optional)",
    "e.g. prop_am_camera_action_01a",
  );
  likeDonor.required = false;
  const transforms = fields(form);
  const offset = ["X · right", "Y · forward", "Z · up"].map((label, index) =>
    number(transforms, label + " (m)", index === 2 ? 0.4 : 0, -10, 10, 0.01),
  );
  const rotation = ["Pitch", "Roll", "Yaw"].map((label) =>
    number(transforms, label + " (°)", 0, -360, 360, 0.1),
  );
  const assets = el("details", "card");
  assets.append(el("summary", "", "Include add-on prop files"));
  const inputs = fields(assets);
  const drawable = picker(inputs, ctx, "Drawable (.zdr)", "zdr");
  const archetype = picker(inputs, ctx, "Archetype (.ztyp)", "ztyp");
  const needs = picker(inputs, ctx, "Texture dependencies (.zdr.needs)", "needs");
  assets.append(el("p", "muted", "Select the matching drawable and archetype to package them under stream/addon."));
  form.append(assets);
  return () => ({
    model: model.value, bone: bone.value,
    likeDonor: likeDonor.value.trim() || null,
    offset: offset.map((n) => n.valueAsNumber), rotation: rotation.map((n) => n.valueAsNumber),
    drawablePath: drawable(), archetypePath: archetype(), needsPath: needs(),
  });
}

function timecycle(form) {
  const identity = fields(form);
  const name = input(identity, "Preset name", "Coastal morning");
  const clock = input(identity, "Set game time on load (optional)", "", "time");
  clock.required = false;
  const atmosphere = fields(form);
  const controls = Object.fromEntries([
    ["atmosphere", "Atmosphere haze", 1, 0, 4],
    ["sky", "Sky intensity", 1, 0, 4],
    ["fog", "Fog density", 0, 0, 1],
    ["exposure", "Exposure tweak", 0, -8, 8],
    ["contrast", "Contrast", 1, 0, 2.5],
    ["bloom", "Bloom", 2.88, 0, 10],
    ["saturation", "Saturation", 1, 0, 1],
    ["sunIntensity", "Sun intensity", 1, 0, 10],
  ].map(([key, label, value, min, max]) =>
    [key, number(atmosphere, label, value, min, max, 0.01, true)],
  ));
  return () => {
    const [hour, minute] = clock.value.split(":").map(Number);
    return {
      name: name.value,
      minuteOfDay: clock.value ? hour * 60 + minute : null,
      ...Object.fromEntries(Object.entries(controls).map(([k, n]) => [k, n.valueAsNumber])),
    };
  };
}

function modshop(form, { life, ctx, update }) {
  const identity = fields(form);
  const vehicle = input(identity, "Vehicle spawn name", "emerus");
  const name = input(identity, "Kit name", "Coastal Street Kit");
  const loadOrder = number(identity, "Load order (optional)", 0, -1000000, 1000000, 1);
  loadOrder.required = false;
  const parts = el("div", "field-group");
  const rows = new Map();
  function addPart() {
    const row = el("div", "encode-fields");
    const slot = input(row, "Part slot name or hash", "0x…");
    const label = input(row, "Part label", "Rear spoiler");
    const price = number(row, "Price", 100, 0, 100000000, 1);
    const bone = el("input");
    bone.readOnly = true;
    bone.value = "From the vehicle asset";
    attachField(row, "Bone binding", bone);
    const remove = button("Remove part", () => {
      rows.delete(row);
      row.remove();
      updateButtons();
      update();
    });
    row.append(remove);
    rows.set(row, { slot, label, price, remove });
    parts.append(row);
    updateButtons();
  }
  const itemsWrap = el("details", "card");
  itemsWrap.append(el("summary", "", "Catalogue item clones (items[] — VISE 1.4)"));
  itemsWrap.append(
    el(
      "p",
      "muted",
      "Clone stock catalogue items (item, price, and unlock rows) for add-on vehicles or custom parts (up to 64).",
    ),
  );
  const itemsList = el("div", "field-group");
  const itemRows = new Map();
  function addItemRow() {
    const row = el("div", "encode-fields");
    const item = input(row, "New item name or 0x hash", "mycar_vented_hood");
    const copyFrom = input(row, "Copy template item", "0xae64ac90");
    const prices = input(row, "Prices template (optional)", "Defaults to copy");
    prices.required = false;
    const kit = input(row, "Kit / part hash (optional)", "0x1a2b3c4d");
    kit.required = false;
    const price = input(row, "Override price (optional)", "Keep template", "number");
    price.required = false;
    price.min = "0";
    price.max = "100000000";
    const remove = button("Remove item", () => {
      itemRows.delete(row);
      row.remove();
      updateButtons();
      update();
    });
    row.append(remove);
    itemRows.set(row, { item, copyFrom, prices, kit, price, remove });
    itemsList.append(row);
    updateButtons();
  }
  const addItem = button("Add catalogue item", () => {
    addItemRow();
    update();
  });
  itemsWrap.append(itemsList, addItem);

  function updateButtons() {
    add.disabled = rows.size >= 64;
    addItem.disabled = itemRows.size >= 64;
    for (const row of rows.values()) row.remove.disabled = rows.size === 1 && itemRows.size === 0;
  }
  const add = button("Add part", () => {
    addPart();
    update();
  });

  // Raw .modshop.json validator & importer
  const rawBox = el("details", "card");
  rawBox.append(el("summary", "", "Validate / Stage existing .modshop.json"));
  const rawStem = input(rawBox, "Output filename stem (modshop/<stem>.modshop.json)", "mycar");
  rawStem.required = false;
  const rawArea = el("textarea", "json-editor mono pane-scroll");
  rawArea.rows = 6;
  rawArea.spellcheck = false;
  rawArea.placeholder =
    '{\n  "schema": "vise.modshop.v1",\n  "id": "mycar",\n  "items": [{ "item": "mycar_item", "copy": "0x6f41c811", "price": 4500 }]\n}';
  rawArea.setAttribute("aria-label", "Raw modshop JSON");
  const rawReport = el("div", "validation-list");
  const rawActions = el("div", "toolbar");
  rawActions.append(
    button("Validate JSON", () =>
      ctx.run(async () => {
        const res = await ctx.invoke("studio_validate_modshop_json", {
          rawJson: rawArea.value,
        });
        if (!life.alive) return;
        rawReport.replaceChildren();
        const badge = el(
          "div",
          "notice " + (res.ok ? "ok" : "error"),
          res.ok
            ? `Valid vise.modshop.v1 · id=${res.id} · ${res.partCount} part(s), ${res.itemCount} item(s), ${res.tabCount} tab(s)`
            : `${res.errors.length} error(s) found`,
        );
        rawReport.append(badge);
        for (const err of res.errors || []) rawReport.append(el("div", "finding is-error", err));
        for (const warn of res.warnings || []) rawReport.append(el("div", "finding is-warn", warn));
        if (res.resolvedHashes?.length) {
          rawReport.append(
            el(
              "div",
              "mono muted",
              "JOAAT32: " +
                res.resolvedHashes
                  .slice(0, 8)
                  .map((h) => `${h.input}=${h.hashHex}`)
                  .join(" · "),
            ),
          );
        }
      }),
    ),
    button(
      "Stage Validated .modshop.json",
      () =>
        ctx.run(async () => {
          const dto = await ctx.invoke("studio_stage_modshop_raw", {
            fileStem: rawStem.value.trim(),
            rawJson: rawArea.value,
          });
          await ctx.refreshStaged();
          if (!life.alive) return;
          rawReport.replaceChildren(el("div", "notice ok", `Staged ${dto.title} (${dto.target})`));
          ctx.toast(`Staged ${dto.title}`);
        }),
      "accent",
    ),
  );
  rawBox.append(rawArea, rawActions, rawReport);

  form.append(parts, add, itemsWrap, rawBox);
  addPart();
  return () => ({
    vehicle: vehicle.value,
    name: name.value,
    loadOrder: Number.isFinite(loadOrder.valueAsNumber) ? loadOrder.valueAsNumber : 0,
    parts: Array.from(rows.values(), ({ slot, label, price }) => ({
      slot: slot.value,
      label: label.value,
      price: price.valueAsNumber,
    })),
    items: Array.from(itemRows.values(), ({ item, copyFrom, prices, kit, price }) => ({
      item: item.value,
      copy: copyFrom.value,
      prices: prices.value.trim() || null,
      kit: kit.value.trim() || null,
      price: price.value.trim() === "" ? null : price.valueAsNumber,
    })),
  });
}

function joaat32Js(text) {
  let h = 0 >>> 0;
  const low = text.toLowerCase();
  for (let i = 0; i < low.length; i++) {
    h = (h + (low.charCodeAt(i) & 0xff)) >>> 0;
    h = (h + (h << 10)) >>> 0;
    h = (h ^ (h >>> 6)) >>> 0;
  }
  h = (h + (h << 3)) >>> 0;
  h = (h ^ (h >>> 11)) >>> 0;
  h = (h + (h << 15)) >>> 0;
  return "0x" + h.toString(16).padStart(8, "0");
}

function labelsTab(form, { life, ctx, update }) {
  const header = fields(form);
  const langSelect = select(header, "Target language archive", [
    ...GTA_LANGUAGES,
    ["custom", "Custom language stem…"],
  ]);
  const customLang = input(header, "Custom language stem", "american");
  customLang.required = false;
  const syncCustomLang = () => {
    const isCustom = langSelect.value === "custom";
    customLang.parentElement.hidden = !isCustom;
    customLang.disabled = !isCustom;
    customLang.required = isCustom;
  };
  langSelect.onchange = () => {
    syncCustomLang();
    update();
  };
  syncCustomLang();

  const list = el("div", "field-group");
  const rows = new Map();
  const encoder = new TextEncoder();

  function addRow(initialKey = "", initialText = "") {
    const row = el("div", "encode-fields label-entry-row");
    const key = input(row, "Label key (name or 0x8hex)", "mycar_name");
    key.value = initialKey;
    const text = input(row, "Display text (1–511 UTF-8 bytes)", "Pfister Comet Custom");
    text.value = initialText;
    const meta = el("div", "mono muted label-meta");
    const refreshMeta = () => {
      const k = key.value.trim();
      const hash = /^0x[0-9a-f]{8}$/i.test(k) ? k.toLowerCase() : k ? joaat32Js(k) : "--";
      const byteLen = encoder.encode(text.value).length;
      const flag =
        byteLen > 511
          ? " · OVER 511B LIMIT"
          : byteLen > 255
            ? " · >255B (_SET_TEXT_LABEL fallback)"
            : "";
      meta.textContent = `JOAAT32 ${hash} · ${byteLen}/511 B${flag}`;
      meta.classList.toggle("is-error", byteLen > 511);
      meta.classList.toggle("is-warn", byteLen > 255 && byteLen <= 511);
    };
    key.addEventListener("input", refreshMeta);
    text.addEventListener("input", refreshMeta);
    refreshMeta();
    const remove = button("Remove", () => {
      rows.delete(row);
      row.remove();
      syncButtons();
      update();
    });
    row.append(meta, remove);
    rows.set(row, { key, text, remove });
    list.append(row);
    syncButtons();
  }

  function syncButtons() {
    for (const r of rows.values()) r.remove.disabled = rows.size === 1;
  }

  const controls = el("div", "toolbar");
  const validationBox = el("div", "validation-list");
  controls.append(
    button("Add label entry", () => {
      addRow();
      update();
    }),
    button("Validate labels", () =>
      ctx.run(async () => {
        const payload = read();
        const rawObj = Object.fromEntries(payload.entries.map((e) => [e.key, e.text]));
        const res = await ctx.invoke("studio_validate_labels_json", {
          language: payload.language,
          rawJson: JSON.stringify(rawObj, null, 2),
        });
        if (!life.alive) return;
        validationBox.replaceChildren();
        validationBox.append(
          el(
            "div",
            "notice " + (res.ok ? "ok" : "error"),
            res.ok
              ? `Valid labels/${res.language}.json · ${res.entryCount} entry(s) · ${res.byteSize} bytes`
              : `${res.errors.length} error(s) in labels/${res.language}.json`,
          ),
        );
        for (const err of res.errors || []) validationBox.append(el("div", "finding is-error", err));
        for (const warn of res.warnings || []) validationBox.append(el("div", "finding is-warn", warn));
      }),
    ),
  );
  form.append(
    el(
      "p",
      "muted",
      "Packages merge labels/american.json first, then labels/<language>.json for the active game language. Keys accept printable ASCII names (auto-hashed JOAAT32) or 0x + 8 hex digits.",
    ),
    list,
    controls,
    validationBox,
  );
  addRow("mycar_name", "Pfister Comet Custom");

  function read() {
    const language =
      langSelect.value === "custom" ? customLang.value.trim() : langSelect.value;
    return {
      language,
      entries: Array.from(rows.values(), ({ key, text }) => ({
        key: key.value.trim(),
        text: text.value,
      })),
    };
  }
  return read;
}

function overridesTab(form, { life, ctx, update }) {
  const top = fields(form);
  const kind = select(top, "Override type", [
    ["stream", "Streaming Model / Anim (.zft, .zdr, .ztd, .zcd, .mrf)"],
    ["texture", "Texture Pool Override (.dgtex)"],
    ["audio", "Audio Bank / Metadata (.awc, .rel)"],
    ["mount", "Virtual Mount Config (common:/data/...)"],
    ["range", "Byte Range Patch (ranges/ranges.json)"],
  ]);
  const assetInput = input(
    top,
    "Stock asset name, hex key, or virtual path",
    "comet.zft or common:/data/handling.meta",
  );
  const mode = select(top, "Mode", [
    ["replace", "Replace stock asset"],
    ["addon", "Add-on (brand new asset)"],
  ]);
  const localFile = picker(top, { life, ctx, update }, "Local file to stage (optional)", "*");
  const resolvedBox = el("div", "override-result card");
  const resolvedPath = el("code", "mono");
  const resolvedLayer = el("div", "muted");
  const resolvedHashes = el("div", "mono muted");
  const resolvedNotes = el("div", "validation-list");
  const copyBtn = button("Copy target path", () =>
    ctx.run(async () => {
      if (!lastTarget) return;
      await copy(lastTarget);
      ctx.toast("Copied " + lastTarget);
    }),
  );
  resolvedBox.append(
    el("div", "eyebrow", "RESOLVED VISE PACKAGE TARGET"),
    resolvedPath,
    resolvedLayer,
    resolvedHashes,
    copyBtn,
    resolvedNotes,
  );
  form.append(resolvedBox);

  let lastTarget = "";
  let resolveSeq = 0;
  async function resolveNow() {
    const req = ++resolveSeq;
    try {
      const res = await ctx.invoke("studio_resolve_override_path", {
        kind: kind.value,
        input: assetInput.value,
        isAddon: mode.value === "addon",
      });
      if (!life.alive || req !== resolveSeq) return;
      lastTarget = res.targetRelPath || "";
      resolvedPath.textContent = lastTarget || "--";
      resolvedLayer.textContent = res.runtimeLayer || "";
      resolvedHashes.textContent = `JOAAT32 ${res.joaat32Hex} · Murmur3-64 ${res.murmur64Hex}`;
      resolvedNotes.replaceChildren();
      if (res.sidecarHint) {
        resolvedNotes.append(el("div", "finding is-info", "Sidecar: " + res.sidecarHint));
      }
      for (const w of res.warnings || []) resolvedNotes.append(el("div", "finding is-warn", w));
      for (const n of res.notes || []) resolvedNotes.append(el("div", "finding", n));
    } catch (e) {
      if (life.alive && req === resolveSeq) {
        resolvedPath.textContent = String(e.message || e);
      }
    }
  }
  kind.addEventListener("change", resolveNow);
  mode.addEventListener("change", resolveNow);
  assetInput.addEventListener("input", resolveNow);
  assetInput.value = "comet.zft";
  resolveNow();

  return () => ({
    targetRelPath: lastTarget,
    filePath: localFile() || "",
    kind: kind.value,
  });
}

const QUICK_PRESETS = [
  {
    kind: "luau_script",
    title: "Luau Script",
    blurb: "Hot-reloadable scripts/main.luau using vise.state + settings.json",
    hasScript: true,
  },
  {
    kind: "texture_pack",
    title: "Texture Pack",
    blurb: "DirectStorage textures/ layout + .dgtex authoring README guide",
    hasScript: false,
  },
  {
    kind: "audio_engine",
    title: "Audio Engine",
    blurb: "audio/ + engine_aliases.json + scripts/main.luau (vise.audio.engine_bind)",
    hasScript: true,
  },
  {
    kind: "gameplay_service",
    title: "Gameplay Service",
    blurb: "Cross-mod vise.services provider + hot-reload state + settings.json",
    hasScript: true,
  },
];

function buildPresetStrip(ctx, life) {
  const strip = el("section", "preset-strip");
  const head = el("div", "head-line");
  head.append(
    el("div", "eyebrow", "QUICK-START MOD TEMPLATES · VISE 1.4.0"),
    el("span", "muted", "One-click scaffold staged into your active mod package"),
  );

  const inputs = el("div", "preset-inputs");
  const modIdInput = el("input");
  modIdInput.value = localStorage.getItem("vise.modName") || "my-vise-mod";
  modIdInput.placeholder = "my-vise-mod";
  modIdInput.setAttribute("aria-label", "Preset Mod ID");

  const displayNameInput = el("input");
  displayNameInput.value = localStorage.getItem("vise.modDisplayName") || "";
  displayNameInput.placeholder = "My VISE Mod";
  displayNameInput.setAttribute("aria-label", "Preset Display Name");

  const wrap = (caption, ctrl) => {
    const lbl = el("label", "", caption);
    lbl.append(ctrl);
    return lbl;
  };
  inputs.append(wrap("Mod ID", modIdInput), wrap("Display Name", displayNameInput));

  const grid = el("div", "preset-grid");
  const feedback = el("div", "preset-feedback");
  let scaffolding = false;

  for (const preset of QUICK_PRESETS) {
    const card = button("", () => scaffold(preset), "preset-card");
    card.append(el("strong", "", preset.title), el("small", "", preset.blurb));
    grid.append(card);
  }

  async function scaffold(preset) {
    if (scaffolding) return;
    const modId = modIdInput.value.trim() || "my-vise-mod";
    const displayName = displayNameInput.value.trim() || modId;
    scaffolding = true;
    feedback.replaceChildren(el("span", "muted", `Scaffolding ${preset.title}...`));
    try {
      let res;
      if (ctx.preview && !window.__VISE_MOCK__) {
        res = {
          presetKind: preset.kind,
          modId,
          displayName,
          summary: `Scaffolded '${displayName}' (${preset.kind}) in preview.`,
          staged: [],
        };
      } else {
        res = await ctx.invoke("studio_scaffold_mod_preset", {
          presetKind: preset.kind,
          modId,
          displayName,
        });
      }
      localStorage.setItem("vise.modName", res.modId || modId);
      localStorage.setItem("vise.modDisplayName", res.displayName || displayName);
      await ctx.refreshStaged();
      if (!life.alive) return;
      feedback.replaceChildren(
        el("span", "is-ok", res.summary || `Scaffolded ${preset.title}.`),
      );
      if (preset.hasScript) {
        feedback.append(
          button(
            "Open in Luau Editor",
            () => ctx.show("scripts", { relPath: "scripts/main.luau" }),
            "accent",
          ),
        );
      }
      feedback.append(button("Open Staged Mod", () => ctx.show("staged")));
      ctx.toast(res.summary || `Scaffolded ${preset.title}`);
    } catch (e) {
      if (life.alive) {
        feedback.replaceChildren(el("span", "is-error", String(e.message || e)));
      }
    } finally {
      scaffolding = false;
    }
  }

  strip.append(head, inputs, grid, feedback);
  return strip;
}

export function mount(stage, ctx, options = {}) {
  const root = viewRoot("addons");
  const life = scope(root);
  const top = el("div", "toolbar");
  if (options.back) top.append(button("Back to textures", options.back));
  top.append(
    button("Open staging", () => ctx.show("staged")),
    button("Edit Luau Scripts", () => ctx.show("scripts")),
  );
  const presets = buildPresetStrip(ctx, life);
  const tabBar = el("div", "tabs filter-pills");
  const panel = el("section", "panel workbench-panel pane-scroll");
  root.append(el("h2", "", "VISE Add-on Wizards"), top, presets, tabBar, panel);
  stage.append(root);
  let generation = 0;
  let timer;
  const tabButtons = new Map();
  const builders = {
    weapon,
    props,
    timecycle,
    modshop,
    labels: labelsTab,
    overrides: overridesTab,
  };
  let ready;

  function show(tab) {
    const [kind, , command, caption] = tab;
    clearTimeout(timer);
    const tabId = ++generation;
    for (const [key, button] of tabButtons) {
      button.classList.toggle("active", key === kind);
      button.setAttribute("aria-pressed", String(key === kind));
    }
    const form = el("form", "card");
    const preview = el("pre", "mono pane-scroll");
    const previewBox = el("details");
    previewBox.open = kind !== "timecycle" && kind !== "overrides";
    previewBox.append(
      el(
        "summary",
        "",
        kind === "modshop" || kind === "labels"
          ? "JSON preview"
          : kind === "overrides"
            ? "Staging summary"
            : "Luau preview",
      ),
      preview,
    );
    const status = notice("");
    status.setAttribute("role", "status");
    let revision = 0;
    let busy = false;
    function update() {
      const current = ++revision;
      clearTimeout(timer);
      if (kind === "labels") {
        const data = read();
        const obj = Object.fromEntries(
          data.entries.filter((e) => e.key).map((e) => [e.key, e.text]),
        );
        preview.textContent = JSON.stringify(obj, null, 2) + "\n";
        return;
      }
      if (kind === "overrides") {
        const data = read();
        preview.textContent = data.targetRelPath
          ? `Package path: ${data.targetRelPath}\nSource file:  ${data.filePath || "(choose a local file to stage)"}`
          : "Enter an asset name or virtual path above.";
        return;
      }
      if (!form.checkValidity()) {
        preview.textContent = "Complete the required fields to preview the output.";
        return;
      }
      timer = setTimeout(async () => {
        try {
          const text = await ctx.invoke("studio_preview_addon", { kind, req: read() });
          if (life.alive && generation === tabId && revision === current) preview.textContent = text;
        } catch (e) {
          if (life.alive && generation === tabId && revision === current) preview.textContent = String(e.message || e);
        }
      }, 150);
    }
    const read = builders[kind](form, { life, ctx, update });
    form.addEventListener("input", update);
    form.addEventListener("change", update);
    const submit = el("button", "btn accent", caption);
    submit.type = "submit";
    form.onsubmit = (event) => {
      event.preventDefault();
      if (busy) return;
      busy = true;
      submit.disabled = true;
      status.textContent = "";
      ready = (async () => {
        try {
          const payload = read();
          let invokeArgs;
          if (kind === "labels") {
            invokeArgs = { language: payload.language, entries: payload.entries };
          } else if (kind === "overrides") {
            if (!payload.filePath) {
              throw new Error("Choose a local file to stage into " + (payload.targetRelPath || "the package") + ".");
            }
            invokeArgs = {
              targetRelPath: payload.targetRelPath,
              filePath: payload.filePath,
              kind: payload.kind,
            };
          } else {
            invokeArgs = { req: payload };
          }
          const result = await ctx.invoke(command, invokeArgs);
          await ctx.refreshStaged();
          if (!life.alive || generation !== tabId) return;
          const entries = Array.isArray(result) ? result : [result];
          status.textContent = entries.map((item) => item.title).join(" · ") + " staged";
        } catch (e) {
          if (life.alive && generation === tabId) status.textContent = String(e.message || e);
        } finally {
          busy = false;
          submit.disabled = false;
        }
      })();
    };
    form.append(submit, status);
    panel.replaceChildren(form, previewBox);
    update();
  }
  for (const tab of tabs) {
    const control = button(tab[1], () => show(tab), "btn");
    tabButtons.set(tab[0], control);
    tabBar.append(control);
  }
  show(tabs.find(([name]) => name === options.tab) || tabs[0]);
  life.add(() => {
    generation++;
    clearTimeout(timer);
  });
  return {
    get alive() { return life.alive; },
    get ready() { return ready || Promise.resolve(); },
    dispose: () => life.dispose(),
    unmount: () => life.dispose(),
  };
}
