// SPDX-License-Identifier: MIT
import { decodeImage } from "./binary.js";
import { basename, button, bytes, copy, el, makeTable, notice, scope } from "./ui.js";

const MAX_SIDECAR_BYTES = 256 * 1024;
const MAX_SIDECAR_KEYS = 4096;

/** Normalize a 64-bit texture hash string to lowercase `0x` + 16 hex digits, or null if zero/invalid. */
export function normalizeTextureKeyHex(raw) {
  let s = String(raw || "").trim();
  if (!s) return null;
  if (s.length > 2 && (s.startsWith("0x") || s.startsWith("0X"))) s = s.slice(2);
  if (!s || s.length > 16 || !/^[0-9a-f]+$/i.test(s)) return null;
  try {
    const n = BigInt("0x" + s);
    if (n === 0n) return null;
    return "0x" + n.toString(16).padStart(16, "0");
  } catch {
    return null;
  }
}

/** Collect unique non-zero 64-bit `textureHash` keys from `detail.submeshes[]`. */
export function collectModelTextureKeys(detail) {
  const seen = new Set();
  const out = [];
  for (const sub of detail?.submeshes || []) {
    const key = normalizeTextureKeyHex(sub?.textureHash);
    if (key && !seen.has(key)) {
      seen.add(key);
      out.push(key);
    }
  }
  return out;
}

/** Client-side mirror of `plugins/vise-vfs/src/stream_textures.hpp` for browser preview mode. */
export function validateSidecarLocal(rawText) {
  const text = String(rawText ?? "");
  const byteSize = new TextEncoder().encode(text).length;
  const errors = [];
  const warnings = [];
  const keys = [];
  const seen = new Set();
  let duplicateCount = 0;
  let overCap = false;

  if (byteSize > MAX_SIDECAR_BYTES) {
    errors.push(`Sidecar is ${byteSize} bytes (exceeds 256 KiB limit in stream_textures.hpp).`);
  }

  const lines = text.split("\n");
  for (let i = 0; i < lines.length; i++) {
    let line = lines[i].split("#")[0];
    if (i === 0 && line.startsWith("\uFEFF")) line = line.slice(1);
    line = line.replace(/^[ \t\r]+|[ \t\r]+$/g, "");
    if (!line) continue;
    const norm = normalizeTextureKeyHex(line);
    if (!norm) {
      errors.push(`Line ${i + 1} is not a valid non-zero 64-bit hex texture key ('${line}').`);
      continue;
    }
    if (seen.has(norm)) {
      duplicateCount++;
      continue;
    }
    if (keys.length >= MAX_SIDECAR_KEYS) {
      overCap = true;
      continue;
    }
    seen.add(norm);
    keys.push(norm);
  }
  if (overCap) {
    errors.push(`Sidecar exceeds the ${MAX_SIDECAR_KEYS}-key runtime cap in stream_textures.hpp.`);
  }
  if (!keys.length && !errors.length) {
    errors.push("Sidecar has no texture keys; add at least one non-zero 64-bit hex key.");
  }
  if (duplicateCount > 0) {
    warnings.push(`${duplicateCount} duplicate key${duplicateCount === 1 ? "" : "s"} deduplicated.`);
  }
  return {
    ok: errors.length === 0,
    byteSize,
    maxBytes: MAX_SIDECAR_BYTES,
    keyCount: keys.length,
    maxKeys: MAX_SIDECAR_KEYS,
    duplicateCount,
    keys,
    errors,
    warnings,
    formattedText: keys.map((k) => k + "\n").join(""),
  };
}

function isPreviewMode(ctx) {
  return Boolean(ctx.preview && !window.__VISE_MOCK__);
}

function normalizePoolRelative(raw) {
  const normalized = String(raw || "").trim().replaceAll("/", "\\");
  const idx = normalized.search(/(?:^|\\)(?:data\\ttdb|pack)\\/i);
  return idx >= 0 ? normalized.slice(idx).replace(/^\\/, "") : normalized;
}

/** 1-click `.textures` sidecar staging helper shared by Models and Vehicles views. */
export async function stageSidecarQuick(ctx, { modelRelPath, keys, alsoEntriesJson = false }) {
  const uniqueKeys = [...new Set((keys || []).map(normalizeTextureKeyHex).filter(Boolean))];
  if (!uniqueKeys.length) {
    ctx.toast("No submesh texture hashes found — opening .textures Sidecar packer.");
    await ctx.show("textures", {
      packer: { initialTab: "sidecar", initialModelRel: modelRelPath || "stream/addon/model.zft", initialKeys: [] },
    });
    return { staged: false, count: 0 };
  }
  if (isPreviewMode(ctx)) {
    ctx.toast(`Preview: ${basename(modelRelPath)}.textures (${uniqueKeys.length} keys ready in desktop build)`);
    return { staged: true, count: uniqueKeys.length, preview: true };
  }
  const items = await ctx.invoke("studio_stage_textures_sidecar", {
    modelRelPath,
    keys: uniqueKeys,
    alsoEntriesJson: Boolean(alsoEntriesJson),
  });
  await ctx.refreshStaged();
  const label = items?.[0]?.title || `${basename(modelRelPath)}.textures`;
  ctx.toast(`Staged ${label} (${uniqueKeys.length} key${uniqueKeys.length === 1 ? "" : "s"})`);
  return { staged: true, count: uniqueKeys.length, items };
}

function attachField(container, labelText, control) {
  const field = el("label", "field");
  field.append(el("span", "", labelText), control);
  container.append(field);
  return control;
}

export function mount(host, ctx, options = {}) {
  const root = el("div", "view");
  root.dataset.view = "addons";
  const inner = el("div", "view");
  inner.dataset.view = "addons";
  inner.style.padding = "20px 26px 24px";
  inner.style.gap = "14px";
  inner.style.overflow = "auto";
  root.append(inner);
  const life = scope(root);

  let activeTab = options.initialTab === "sidecar" ? "sidecar" : "dds";
  let sharedModelRel = options.initialModelRel || "stream/addon/custom_model.zft";
  let sharedKeysText = Array.isArray(options.initialKeys) && options.initialKeys.length
    ? options.initialKeys.join("\n") + "\n"
    : "";

  const top = el("div", "toolbar");
  if (options.back) top.append(button("Back to textures", options.back));
  top.append(button("Open staging", () => ctx.show("staged")));

  const tabBar = el("div", "tabs filter-pills");
  const panel = el("section", "panel workbench-panel pane-scroll");
  inner.append(
    el("div", "eyebrow", "VISE 1.5 · TEXTURE PIPELINE"),
    el("h2", "", "DDS → DGTEX & #784 .textures Sidecar Packer"),
    top,
    tabBar,
    panel,
  );
  host.replaceChildren(root);

  const tabButtons = new Map();
  const tabDefs = [
    ["dds", "Lossless .dds → .dgtex"],
    ["sidecar", "#784 .textures Sidecar & entries.json"],
  ];

  function paintTabs() {
    for (const [id, btn] of tabButtons) {
      btn.classList.toggle("active", id === activeTab);
      btn.setAttribute("aria-pressed", String(id === activeTab));
    }
  }

  for (const [id, label] of tabDefs) {
    const b = button(label, () => {
      activeTab = id;
      paintTabs();
      renderTab();
    });
    tabButtons.set(id, b);
    tabBar.append(b);
  }

  let tabGen = 0;

  function renderDdsTab(gen) {
    const form = el("form", "card");
    const fields = el("div", "encode-fields");
    form.append(fields);

    let ddsPath = "";
    let ddsInfo = null;

    const pickBtn = button("Choose .dds file…", () =>
      ctx.run(async () => {
        const picked = await ctx.invoke("pick_file", {
          title: "Choose DirectDraw Surface (.dds)",
          extensions: ["dds"],
        });
        if (!picked || !life.alive || gen !== tabGen) return;
        ddsPath = picked;
        pickBtn.textContent = basename(picked);
        pickBtn.title = picked;
        await inspectSelectedDds();
      }),
    );
    pickBtn.setAttribute("aria-label", "Choose DDS file");
    attachField(fields, "Source .dds", pickBtn);

    const actionSel = el("select");
    actionSel.setAttribute("aria-label", "DGTEX action");
    for (const [value, label] of [
      ["add", "Add new texture (ACTION_ADD)"],
      ["replace", "Replace stock key (ACTION_REPLACE)"],
    ]) {
      const opt = el("option", "", label);
      opt.value = value;
      actionSel.append(opt);
    }
    attachField(fields, "Action", actionSel);

    const poolSel = el("select");
    poolSel.setAttribute("aria-label", "Discovered .ttpf pool");
    const pools = ctx.state.bootstrap.ttpfPools || [];
    for (const p of pools) {
      const opt = el("option", "", `${p.name} (${(p.textureCount || 0).toLocaleString()})`);
      opt.value = p.path;
      poolSel.append(opt);
    }
    const customOpt = el("option", "", "Custom game-relative pool path…");
    customOpt.value = "";
    poolSel.append(customOpt);
    attachField(fields, "Target .ttpf pool", poolSel);

    const poolInput = el("input");
    poolInput.placeholder = "data\\ttdb\\vehicles\\ttdb_vehicles.ttpf";
    poolInput.setAttribute("aria-label", "Game-relative .ttpf pool path");
    poolInput.value = pools[0]?.path ? normalizePoolRelative(pools[0].path) : "data\\ttdb\\vehicles\\ttdb_vehicles.ttpf";
    poolInput.required = true;
    attachField(fields, "Pool path (relative or disk)", poolInput);

    poolSel.onchange = () => {
      if (poolSel.value) poolInput.value = poolSel.value;
    };

    const keyInput = el("input");
    keyInput.placeholder = "my_custom_livery or 0x1234abcd5678ef01";
    keyInput.setAttribute("aria-label", "Texture key or asset name");
    keyInput.required = true;
    attachField(fields, "Texture name or 64-bit hex key", keyInput);

    const summaryBox = el("div", "override-result");
    const summaryTitle = el("code", "mono", "No .dds loaded yet");
    const summaryMeta = el("div", "muted", "BC1 / BC3 / BC4 / BC5 / BC7 .dds files tile directly into .dgtex with zero PNG round-trip.");
    const summaryBadge = el("div", "validation-list");
    const previewWrap = el("div");
    previewWrap.style.display = "flex";
    previewWrap.style.gap = "12px";
    previewWrap.style.alignItems = "flex-start";
    previewWrap.style.flexWrap = "wrap";
    const previewCanvas = el("canvas");
    previewCanvas.width = 1;
    previewCanvas.height = 1;
    previewCanvas.hidden = true;
    previewCanvas.style.maxWidth = "220px";
    previewCanvas.style.maxHeight = "220px";
    previewCanvas.style.border = "1px solid var(--line)";
    previewCanvas.style.borderRadius = "4px";
    previewCanvas.style.background = "var(--bg-code)";
    const mipTableHost = el("div", "pane-scroll");
    mipTableHost.style.flex = "1 1 240px";
    mipTableHost.style.maxHeight = "220px";
    previewWrap.append(previewCanvas, mipTableHost);
    summaryBox.append(
      el("div", "eyebrow", "DDS HEADER & MIPCHAIN"),
      summaryTitle,
      summaryMeta,
      summaryBadge,
      previewWrap,
    );
    form.append(summaryBox);

    const status = notice("");
    status.setAttribute("role", "status");
    const actionsRow = el("div");
    actionsRow.style.display = "flex";
    actionsRow.style.gap = "8px";
    actionsRow.style.flexWrap = "wrap";
    const stageBtn = el("button", "accent", "Stage Lossless .dgtex");
    stageBtn.type = "submit";
    const jumpSidecar = button("Add Staged Key to .textures Sidecar", () => {
      activeTab = "sidecar";
      paintTabs();
      renderTab();
    });
    jumpSidecar.hidden = true;
    actionsRow.append(stageBtn, jumpSidecar);
    form.append(status, actionsRow);

    async function inspectSelectedDds() {
      summaryBadge.replaceChildren();
      mipTableHost.replaceChildren();
      previewCanvas.hidden = true;
      status.textContent = "";
      status.className = "notice";
      if (!ddsPath) return;
      if (isPreviewMode(ctx)) {
        ddsInfo = {
          fileName: basename(ddsPath),
          width: 512,
          height: 512,
          mipCount: 10,
          dxgiFormat: 98,
          formatName: "BC7_UNORM",
          isDx10: true,
          isLosslessDgtex: true,
          payloadBytes: 349520,
          mipSpans: [
            { level: 0, width: 512, height: 512, offset: 148, size: 262144 },
            { level: 1, width: 256, height: 256, offset: 262292, size: 65536 },
          ],
        };
      } else {
        ddsInfo = await ctx.invoke("studio_inspect_dds", { path: ddsPath });
      }
      if (!life.alive || gen !== tabGen) return;
      summaryTitle.textContent = `${ddsInfo.fileName} · ${ddsInfo.width} × ${ddsInfo.height} · ${ddsInfo.formatName}`;
      summaryMeta.textContent = `${ddsInfo.mipCount} mip(s) · ${ddsInfo.isDx10 ? "DX10 extended header" : "Standard DDS header"} · ${bytes(ddsInfo.payloadBytes)} payload`;
      summaryBadge.append(
        el(
          "div",
          "finding " + (ddsInfo.isLosslessDgtex ? "is-info" : "is-warn"),
          ddsInfo.isLosslessDgtex
            ? "Lossless BCn block-preserving tile path (zero decode/re-encode, zero PNG round-trip)."
            : "Non-native pool format (RGBA8/BC2): encodes each DDS mip directly to BC7/BC3 without PNG round-trip.",
        ),
      );
      if (ddsInfo.mipSpans?.length) {
        mipTableHost.append(
          makeTable(
            ["Mip", "Size", "Offset", "Bytes"],
            ddsInfo.mipSpans.map((m) => [
              String(m.level),
              `${m.width}×${m.height}`,
              `0x${m.offset.toString(16)}`,
              bytes(m.size),
            ]),
          ),
        );
      }
      if (!isPreviewMode(ctx)) {
        try {
          const decoded = decodeImage(
            await ctx.invoke("load_image_vimg1", { path: ddsPath, maxDim: 512 }),
          );
          if (!life.alive || gen !== tabGen) return;
          previewCanvas.width = decoded.width;
          previewCanvas.height = decoded.height;
          const c2 = previewCanvas.getContext("2d");
          if (c2) {
            const imgData = c2.createImageData(decoded.width, decoded.height);
            imgData.data.set(decoded.rgba);
            c2.putImageData(imgData, 0, 0);
            previewCanvas.hidden = false;
          }
        } catch (err) {
          summaryBadge.append(el("div", "finding is-warn", "Preview decode warning: " + String(err.message || err)));
        }
      }
    }

    form.onsubmit = (e) => {
      e.preventDefault();
      ctx.run(async () => {
        if (!ddsPath) {
          status.className = "notice error";
          status.textContent = "Choose a .dds file first.";
          return;
        }
        stageBtn.disabled = true;
        status.className = "notice";
        status.textContent = "Tiling DDS mipchain into .dgtex…";
        try {
          if (isPreviewMode(ctx)) {
            status.className = "notice ok";
            status.textContent = "Preview mode: lossless .dds → .dgtex staging runs in the native desktop shell.";
            return;
          }
          const staged = await ctx.invoke("studio_stage_dds_dgtex", {
            poolRel: poolInput.value.trim(),
            textureKey: keyInput.value.trim(),
            ddsPath,
            action: actionSel.value,
          });
          if (!life.alive || gen !== tabGen) return;
          await ctx.refreshStaged();
          const keyMatch = staged.title.match(/0x[0-9a-f]{16}/i);
          if (keyMatch) {
            const norm = keyMatch[0].toLowerCase();
            if (!sharedKeysText.toLowerCase().includes(norm)) {
              sharedKeysText = (sharedKeysText ? sharedKeysText.trimEnd() + "\n" : "") + norm + "\n";
            }
            jumpSidecar.hidden = false;
          }
          status.className = "notice ok";
          status.textContent = `Staged ${staged.title} (${bytes(staged.sizeBytes)}) → ${staged.target}`;
          ctx.toast("Staged: " + staged.title);
        } catch (err) {
          if (life.alive && gen === tabGen) {
            status.className = "notice error";
            status.textContent = String(err.message || err);
          }
        } finally {
          if (life.alive && gen === tabGen) stageBtn.disabled = false;
        }
      });
    };

    panel.replaceChildren(form);
  }

  function renderSidecarTab(gen) {
    const form = el("form", "card");
    const topFields = el("div", "encode-fields");
    form.append(topFields);

    const modelInput = el("input");
    modelInput.placeholder = "stream/addon/my_car.zft";
    modelInput.value = sharedModelRel;
    modelInput.required = true;
    modelInput.setAttribute("aria-label", "Target model package path");
    modelInput.oninput = () => {
      sharedModelRel = modelInput.value;
    };
    attachField(topFields, "Target model path (.zft / .zdr / .zdd)", modelInput);

    const entriesWrap = el("label", "field");
    const entriesRow = el("div");
    entriesRow.style.display = "flex";
    entriesRow.style.alignItems = "center";
    entriesRow.style.gap = "8px";
    const entriesCheck = el("input");
    entriesCheck.type = "checkbox";
    entriesCheck.style.width = "15px";
    entriesCheck.style.height = "15px";
    entriesCheck.setAttribute("aria-label", "Also merge into entries/entries.json");
    entriesRow.append(entriesCheck, el("span", "", "Also merge into entries/entries.json (vise.stock_entries.v1)"));
    entriesWrap.append(el("span", "", "Stock entries manifest"), entriesRow);
    topFields.append(entriesWrap);

    // Staged scanner bar
    const scanBox = el("div", "override-result");
    const scanHead = el("div");
    scanHead.style.display = "flex";
    scanHead.style.gap = "8px";
    scanHead.style.flexWrap = "wrap";
    scanHead.style.alignItems = "center";
    const scanBtn = button("Scan Staged .dgtex & Models", () => ctx.run(scanStaged));
    const addAllBtn = button("Add All Staged Keys", () => {
      if (!lastScan?.uniqueKeys?.length) return;
      appendKeys(lastScan.uniqueKeys);
    });
    addAllBtn.disabled = true;
    scanHead.append(el("div", "eyebrow", "STAGED TEXTURES & MODELS"), scanBtn, addAllBtn);
    const scanList = el("div", "validation-list");
    scanList.append(el("small", "muted", "Scan staged textures/*.dgtex headers and staged .zft/.zdr/.zdd models to auto-fill keys."));
    scanBox.append(scanHead, scanList);
    form.append(scanBox);

    // Sidecar text editor
    const editorField = el("label", "field");
    editorField.style.gridColumn = "1 / -1";
    const editor = el("textarea", "json-editor");
    editor.rows = 8;
    editor.placeholder = "# One 64-bit hex texture key per line (<= 4096 keys, <= 256 KiB)\n0x1234abcd5678ef01\n";
    editor.setAttribute("aria-label", ".textures sidecar contents");
    editor.value = sharedKeysText;
    editorField.append(el("span", "", ".textures sidecar lines (# comments & 0x keys supported)"), editor);
    form.append(editorField);

    const valMeta = el("div", "mono muted label-meta", "Enter 1–4,096 non-zero 64-bit hex keys.");
    const valFindings = el("div", "validation-list");
    form.append(valMeta, valFindings);

    const actionRow = el("div");
    actionRow.style.display = "flex";
    actionRow.style.gap = "8px";
    actionRow.style.flexWrap = "wrap";
    const formatBtn = button("Format Canonical", () => {
      if (lastValidation?.formattedText) {
        editor.value = lastValidation.formattedText;
        sharedKeysText = editor.value;
        scheduleValidate();
      }
    });
    const copyBtn = button("Copy Sidecar", () =>
      ctx.run(async () => {
        await copy(lastValidation?.formattedText || editor.value);
        ctx.toast("Copied .textures sidecar");
      }),
    );
    const submitBtn = el("button", "accent", "Stage .textures Sidecar");
    submitBtn.type = "submit";
    actionRow.append(submitBtn, formatBtn, copyBtn);
    const status = notice("");
    status.setAttribute("role", "status");
    form.append(actionRow, status);

    let lastScan = null;
    let lastValidation = null;
    let valTimer = 0;
    let valSeq = 0;

    function appendKeys(newKeys) {
      const existing = new Set(
        editor.value
          .split("\n")
          .map((line) => normalizeTextureKeyHex(line.split("#")[0]))
          .filter(Boolean),
      );
      const toAdd = [];
      for (const k of newKeys) {
        const norm = normalizeTextureKeyHex(k);
        if (norm && !existing.has(norm)) {
          existing.add(norm);
          toAdd.push(norm);
        }
      }
      if (!toAdd.length) {
        ctx.toast("All selected keys are already in the editor.");
        return;
      }
      const prefix = editor.value.trimEnd();
      editor.value = (prefix ? prefix + "\n" : "") + toAdd.join("\n") + "\n";
      sharedKeysText = editor.value;
      scheduleValidate();
    }

    async function validateNow() {
      const seq = ++valSeq;
      const rawText = editor.value;
      sharedKeysText = rawText;
      let res;
      if (isPreviewMode(ctx)) {
        res = validateSidecarLocal(rawText);
      } else {
        try {
          res = await ctx.invoke("studio_validate_textures_sidecar", { rawText });
        } catch {
          res = validateSidecarLocal(rawText);
        }
      }
      if (!life.alive || gen !== tabGen || seq !== valSeq) return;
      lastValidation = res;
      valMeta.textContent = `${res.ok ? "VALID" : "INVALID"} · ${res.keyCount.toLocaleString()} / ${res.maxKeys.toLocaleString()} unique keys · ${bytes(res.byteSize)} / 256 KB${res.duplicateCount ? ` · ${res.duplicateCount} dup(s)` : ""}`;
      valMeta.className = "mono label-meta " + (res.ok ? "is-ok" : "is-error");
      valFindings.replaceChildren();
      for (const err of res.errors || []) {
        valFindings.append(el("div", "finding is-error", err));
      }
      for (const warn of res.warnings || []) {
        valFindings.append(el("div", "finding is-warn", warn));
      }
      submitBtn.disabled = !res.ok;
      formatBtn.disabled = !res.formattedText;
    }

    function scheduleValidate() {
      clearTimeout(valTimer);
      valTimer = setTimeout(() => {
        if (life.alive && gen === tabGen) validateNow();
      }, 120);
    }

    async function scanStaged() {
      let data;
      if (isPreviewMode(ctx)) {
        data = { dgtexTextures: [], models: [], uniqueKeys: [], hasEntriesJson: false };
      } else {
        data = await ctx.invoke("studio_list_staged_texture_keys");
      }
      if (!life.alive || gen !== tabGen) return;
      lastScan = data;
      addAllBtn.disabled = !data.uniqueKeys?.length;
      scanList.replaceChildren();
      if (!data.dgtexTextures?.length && !data.models?.length) {
        scanList.append(el("small", "muted", "No staged textures/*.dgtex or .zft/.zdr/.zdd models yet."));
        return;
      }
      for (const tex of data.dgtexTextures || []) {
        const row = el("div", "finding is-info");
        row.style.display = "flex";
        row.style.justifyContent = "space-between";
        row.style.alignItems = "center";
        row.style.gap = "8px";
        row.style.flexWrap = "wrap";
        row.append(
          el("span", "mono", `${tex.keyHex} · ${basename(tex.relPath)} (${tex.width}×${tex.height} ${tex.formatName}, ${tex.action})`),
          button("+ Add Key", () => appendKeys([tex.keyHex])),
        );
        scanList.append(row);
      }
      for (const m of data.models || []) {
        const row = el("div", "finding");
        row.style.display = "flex";
        row.style.justifyContent = "space-between";
        row.style.alignItems = "center";
        row.style.gap = "8px";
        row.style.flexWrap = "wrap";
        row.append(
          el(
            "span",
            "mono",
            `${m.relPath} · ${m.textureKeys.length} model key(s)${m.hasSidecar ? " · sidecar staged" : ""}`,
          ),
          button("Target Model", () => {
            modelInput.value = m.relPath;
            sharedModelRel = m.relPath;
            if (m.textureKeys.length) appendKeys(m.textureKeys);
          }),
        );
        scanList.append(row);
      }
    }

    editor.addEventListener("input", scheduleValidate);
    life.add(() => clearTimeout(valTimer));

    form.onsubmit = (e) => {
      e.preventDefault();
      ctx.run(async () => {
        await validateNow();
        if (!lastValidation?.ok) return;
        submitBtn.disabled = true;
        status.className = "notice";
        status.textContent = "Staging .textures sidecar…";
        try {
          if (isPreviewMode(ctx)) {
            status.className = "notice ok";
            status.textContent = `Preview: validated ${lastValidation.keyCount} key(s) for ${modelInput.value.trim()}.textures.`;
            return;
          }
          const staged = await ctx.invoke("studio_stage_textures_sidecar", {
            modelRelPath: modelInput.value.trim(),
            keys: lastValidation.keys,
            alsoEntriesJson: entriesCheck.checked,
          });
          if (!life.alive || gen !== tabGen) return;
          await ctx.refreshStaged();
          const names = staged.map((s) => s.title).join(" + ");
          status.className = "notice ok";
          status.textContent = `Staged ${names} (${lastValidation.keyCount} key${lastValidation.keyCount === 1 ? "" : "s"}).`;
          ctx.toast("Staged: " + names);
          await scanStaged();
        } catch (err) {
          if (life.alive && gen === tabGen) {
            status.className = "notice error";
            status.textContent = String(err.message || err);
          }
        } finally {
          if (life.alive && gen === tabGen) submitBtn.disabled = !lastValidation?.ok;
        }
      });
    };

    panel.replaceChildren(form);
    life.ready = Promise.all([validateNow(), scanStaged()]);
  }

  function renderTab() {
    const gen = ++tabGen;
    if (activeTab === "dds") renderDdsTab(gen);
    else renderSidecarTab(gen);
  }

  paintTabs();
  renderTab();
  return {
    ...life,
    unmount() {
      life.dispose();
    },
  };
}
