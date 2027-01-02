// SPDX-License-Identifier: MIT
import { el, button, copy, scope, viewRoot, bytes, basename } from "./ui.js";
import { mountPlacements } from "./placements_view.js";
import { guide, mountConfig } from "./config_view.js";
import { decodeImage } from "./binary.js";
export function mount(ctx, options = {}) {
  const root = viewRoot("archives"),
    life = scope(root),
    bar = el("div", "archive-bar"),
    crumbs = el("div", "breadcrumbs"),
    search = el("input"),
    pills = el("div", "filter-pills"),
    body = el("div", "archive-content pane-scroll");
  let chain = options.archiveChain || [],
    kind = options.filterKind || "all",
    sortBy = null,
    sortDir = "asc",
    seq = 0,
    timer,
    placementLife,
    configLife,
    dictDropLife,
    tableDropLife,
    documentOpen = false;
  function extractPngPathFromDrop(event) {
    const dt = event?.dataTransfer;
    if (!dt) return null;
    if (dt.files?.length) {
      for (const file of dt.files) {
        const candidate = file.path || file.name || "";
        if (/\.png$/i.test(candidate)) return candidate;
      }
    }
    const raw = dt.getData("text/uri-list") || dt.getData("text/plain") || "";
    for (const line of raw.split(/\r?\n/)) {
      const trimmed = line.trim();
      if (!trimmed || trimmed.startsWith("#")) continue;
      let cleaned = trimmed;
      if (cleaned.startsWith("file:///")) {
        try { cleaned = decodeURIComponent(cleaned.slice(8)); } catch {}
      } else if (cleaned.startsWith("file://")) {
        try { cleaned = decodeURIComponent(cleaned.slice(7)); } catch {}
      }
      if (/\.png$/i.test(cleaned)) return cleaned;
    }
    return null;
  }
  function attachTauriPngDrop(targetScope, { onEnter, onLeave, onDrop }) {
    const api = window.__TAURI_INTERNALS__;
    if (!api?.invoke || !api?.transformCallback) return;
    const unsubs = [];
    let disposed = false;
    const listen = async (eventName, fn) => {
      const handler = api.transformCallback((message) => {
        if (!disposed) fn(message?.payload || {});
      });
      try {
        const eventId = await api.invoke("plugin:event|listen", {
          event: eventName,
          target: { kind: "Any" },
          handler,
        });
        if (disposed) {
          api.unregisterCallback?.(handler);
          api.invoke("plugin:event|unlisten", { event: eventName, eventId }).catch(() => {});
          return;
        }
        unsubs.push(() => {
          api.unregisterCallback?.(handler);
          api.invoke("plugin:event|unlisten", { event: eventName, eventId }).catch(() => {});
        });
      } catch {
        api.unregisterCallback?.(handler);
      }
    };
    listen("tauri://drag-enter", (p) => onEnter?.(p));
    listen("tauri://drag-over", (p) => onEnter?.(p));
    listen("tauri://drag-leave", () => onLeave?.());
    listen("tauri://drag-drop", (p) => {
      onLeave?.();
      const png = (p.paths || []).find((path) => /\.png$/i.test(path));
      if (png) onDrop?.(png, p.position || null);
      else if (p.paths?.length) ctx.toast("Drop a .png file to stage a texture replacement.");
    });
    targetScope.add(() => {
      disposed = true;
      while (unsubs.length) unsubs.pop()();
    });
  }
  function formatFallbackPage(rawBytes, totalSize, offset, length) {
    const data = rawBytes || [];
    const total = Number(totalSize ?? data.length);
    const start = Math.max(0, Math.min(Number(offset || 0), data.length));
    const end = Math.min(data.length, start + (length || 4096));
    const slice = data.slice(start, end);
    const hexLines = [];
    for (let rel = 0; rel < slice.length; rel += 16) {
      const row = slice.slice(rel, rel + 16);
      let line = (start + rel).toString(16).toUpperCase().padStart(8, "0") + "  ";
      for (let i = 0; i < 16; i++) {
        if (i === 8) line += " ";
        line += i < row.length ? row[i].toString(16).toUpperCase().padStart(2, "0") + " " : "   ";
      }
      line += " |";
      for (const b of row) line += b >= 0x20 && b < 0x7f ? String.fromCharCode(b) : ".";
      line += "|";
      hexLines.push(line);
    }
    const bytesU8 = new Uint8Array(slice);
    const isText = !slice.includes(0) && slice.every((b) => b === 9 || b === 10 || b === 13 || (b >= 32 && b < 127));
    return {
      totalBytes: total,
      offset: start,
      length: slice.length,
      hexLines,
      utf8Preview: new TextDecoder("utf-8", { fatal: false }).decode(bytesU8),
      isText,
    };
  }
  function parseOffsetInput(raw) {
    const s = String(raw || "").trim();
    if (!s) return null;
    const v = /^0x[0-9a-f]+$/i.test(s)
      ? Number.parseInt(s.slice(2), 16)
      : /^\d+$/.test(s)
        ? Number.parseInt(s, 10)
        : Number.NaN;
    return Number.isFinite(v) && v >= 0 ? v : null;
  }
  search.placeholder = "Search archive by name, ext, or 0x hash (/)";
  search.setAttribute("aria-label", "Search archives");
  bar.append(crumbs, search, pills);
  const pillDefs = [
    ["all", "All"],
    ["archive", "Archives"],
    ["model", "Models"],
    ["texture", "Textures"],
    ["meta", "Meta/XML"],
    ["audio", "Audio"],
  ];
  const pillButtons = new Map();
  for (const [key, label] of pillDefs) {
    const b = button(label, () => {
      kind = key;
      pills
        .querySelectorAll("button")
        .forEach((n) => n.classList.toggle("active", n === b));
      life.ready = load();
    });
    b.classList.toggle("active", key === kind);
    pillButtons.set(key, { button: b, label });
    pills.append(b);
  }
  function updatePillCounts(counts) {
    for (const [key, { button: b, label }] of pillButtons) {
      const n = counts?.[key];
      b.textContent =
        typeof n === "number" ? `${label} ${n.toLocaleString()}` : label;
    }
  }
  function suggestedVfsPath(e) {
    if (e.isArchive || e.ext === "rpf") return `overrides/${e.name}`;
    if (/^(zdr|zft|zdd|ztd|zmap|ztyp|zmt|zbn|zcd|mrf)$/i.test(e.ext || "")) {
      return `stream/${e.name}`;
    }
    if (/^(awc|rel|dat)$/i.test(e.ext || "")) {
      return `overrides/x64/audio/sfx/${e.name}`;
    }
    return `overrides/${e.name}`;
  }
  function openInTextureStudio(e) {
    return ctx.show("textures", {
      pool: {
        name: e.name,
        path: e.name,
        dictionary: { archiveChain: [...chain], entryIndex: e.entryIndex },
      },
    });
  }
  async function overrideEntry(e, customPath) {
    const targetRelPath = String(customPath || suggestedVfsPath(e)).trim();
    if (!targetRelPath) {
      ctx.toast("Enter a package-relative VFS override path.");
      return null;
    }
    const res = await ctx.invoke("studio_stage_rpf_entry_as_override", {
      archivePath: chain.join("::"),
      entryPath: e.name || "#" + e.entryIndex,
      archiveChain: [...chain],
      entryIndex: e.entryIndex,
      targetRelPath,
    });
    await ctx.refreshStaged();
    ctx.toast("Staged override: " + (res?.target || targetRelPath));
    return res;
  }
  function inspectEntry(e) {
    if (!chain.length) {
      ctx.inspect(e.name, {
        Type: "RPF9 Archive",
        Entries: (e.entryCount ?? "--").toLocaleString?.() || "--",
        Size: bytes(e.size),
        Path: e.path || e.name,
      });
      return;
    }
    const vfsPath = suggestedVfsPath(e);
    const actions = [
      ["Override in Mod", () => overrideEntry(e, vfsPath)],
      ["Copy VFS Path", async () => { await copy(vfsPath); ctx.toast("Copied " + vfsPath); }],
    ];
    if (e.ext?.toLowerCase() === "ztd") {
      actions.push(["Open in Texture Studio", () => openInTextureStudio(e)]);
    }
    if (e.hash64) {
      actions.push(["Copy Hash64", async () => { await copy(e.hash64); ctx.toast("Copied " + e.hash64); }]);
    }
    if (!e.isArchive) {
      actions.push(["Extract File", () => extract(e)]);
    }
    ctx.inspect(
      e.name,
      {
        Type: (e.ext || e.kind || "--").toUpperCase(),
        Category: e.kind || "--",
        Size: bytes(e.size),
        Hash64: e.hash64 || "--",
        "VFS Override": vfsPath,
      },
      actions,
    );
  }
  root.append(bar, body);
  ctx.stage.append(root);
  const args = (e) => ({ archiveChain: chain, entryIndex: e.entryIndex });
  async function extract(e) {
    const r = await ctx.invoke("studio_extract_rpf_entry", {
      ...args(e),
      outPath: null,
    });
    ctx.toast(r.saved ? "Saved: " + r.path : "Extract canceled");
  }
  function breadcrumbs(extra) {
    crumbs.replaceChildren(
      button("All Archives", () => {
        chain = [];
        life.ready = load();
      }),
    );
    chain.forEach((c, i) => {
      crumbs.append(
        el("span", "muted", ">"),
        button(basename(c), () => {
          chain = chain.slice(0, i + 1);
          life.ready = load();
        }),
      );
    });
    if (extra) crumbs.append(el("span", "muted", "> " + extra));
  }
  async function openEntry(e) {
    if (e.isArchive || e.ext === "rpf") {
      chain = [...chain, e.name || "#" + e.entryIndex];
      life.ready = load();
      return;
    }
    if (/^(zdr|zdd|zft)$/i.test(e.ext)) {
      await ctx.show("models", { model: { ...e, archiveChain: [...chain] } });
      return;
    }
    if (["zcd", "mrf"].includes(e.ext)) {
      await ctx.show("animations", {
        asset: { ...e, archiveChain: [...chain] },
      });
      return;
    }
    if (e.ext === "ztd") {
      await dictionary(e);
      return;
    }
    await documentView(e);
  }
  async function documentView(e, initialTab) {
    placementLife?.dispose();
    configLife?.dispose();
    dictDropLife?.dispose();
    tableDropLife?.dispose();
    const id = ++seq;
    documentOpen = true;
    ctx.inspect(null);
    body.replaceChildren(el("div", "empty", "Reading document..."));
    try {
      const isZmap = e.ext.toLowerCase() === "zmap";
      const placementsPromise = isZmap
        ? ctx.invoke("studio_parse_zmap_entities", args(e)).then(
            (data) => ({ data }),
            (error) => ({ error }),
          )
        : null;
      const [d, explained] = await Promise.all([
        ctx.invoke("studio_read_rpf_xml", args(e)),
        ctx
          .invoke("studio_inspect_config_doc", { ...args(e), itemQuery: null })
          .catch((error) => ({ error: String(error.message || error) })),
      ]);
      if (!life.alive || id !== seq) return;
      breadcrumbs(d.name);
      body.replaceChildren();
      const toolbar = el("div", "toolbar"),
        editor = el("textarea", "xml-editor pane-scroll"),
        hexControls = el("div", "hex-pager"),
        hex = el("pre", "hex-view pane-scroll"),
        feedback = el("div", "inline-feedback");
      editor.setAttribute("aria-label", "XML editor");
      const originalXml = d.text?.trim() ? d.text : explained.rawXml || "";
      const MAX_EDITABLE_XML = 1048576;
      const PREVIEW_XML_BYTES = 262144;
      const isHugeXml = originalXml.length > MAX_EDITABLE_XML;
      const xmlNotice = isHugeXml
        ? el(
            "div",
            "notice xml-truncated-notice",
            `XML preview truncated to first ${bytes(PREVIEW_XML_BYTES)} of ${bytes(originalXml.length)} (${bytes(d.size)} file). Use Visual Editor or Extract File for full content.`,
          )
        : null;
      if (xmlNotice) xmlNotice.hidden = true;
      editor.value = isHugeXml
        ? originalXml.slice(0, PREVIEW_XML_BYTES)
        : originalXml;
      editor.spellcheck = false;
      editor.readOnly =
        isHugeXml || !(d.text?.trim() ? d.editable : explained.editable);

      let hexOffset = 0,
        hexPageSize = 4096,
        hexTotal = Number(d.size || d.hexBytes?.length || 0),
        hexMode = "hex",
        hexLoaded = false,
        hexSeq = 0,
        lastHexPage = null;
      const hexPrev = button("Prev", () =>
          loadHexPage(Math.max(0, hexOffset - hexPageSize)),
        ),
        hexNext = button("Next", () =>
          loadHexPage(Math.min(Math.max(0, hexTotal - 1), hexOffset + hexPageSize)),
        ),
        hexInfo = el("span", "hex-page-info mono muted", ""),
        hexOffsetInput = el("input", "hex-offset-input"),
        hexGoBtn = button("Go", () => {
          const parsed = parseOffsetInput(hexOffsetInput.value);
          if (parsed === null) {
            ctx.toast("Enter a byte offset (e.g. 0x1000 or 4096).");
            return;
          }
          loadHexPage(parsed);
        }),
        hexSizeSelect = el("select", "hex-size-select"),
        hexModeBtn = button("UTF-8 Text", () => {
          hexMode = hexMode === "hex" ? "utf8" : "hex";
          renderHexPage();
        }),
        hexKindBadge = el("span", "pill hex-kind-badge", "Binary");
      hexOffsetInput.placeholder = "0x0 offset";
      hexOffsetInput.setAttribute("aria-label", "Go to hex offset");
      hexOffsetInput.onkeydown = (ev) => {
        if (ev.key === "Enter") {
          ev.preventDefault();
          hexGoBtn.click();
        }
      };
      hexSizeSelect.setAttribute("aria-label", "Hex page size");
      for (const [val, label] of [
        [4096, "4 KiB"],
        [16384, "16 KiB"],
        [65536, "64 KiB"],
      ]) {
        const o = el("option", "", label);
        o.value = String(val);
        hexSizeSelect.append(o);
      }
      hexSizeSelect.value = String(hexPageSize);
      hexSizeSelect.onchange = () => {
        hexPageSize = Number(hexSizeSelect.value) || 4096;
        loadHexPage(hexOffset);
      };
      hexModeBtn.setAttribute("aria-label", "Toggle Hex or UTF-8 mode");
      hexModeBtn.setAttribute("aria-pressed", "false");
      hexControls.append(
        hexPrev,
        hexNext,
        hexInfo,
        hexOffsetInput,
        hexGoBtn,
        hexSizeSelect,
        hexModeBtn,
        hexKindBadge,
      );
      hexControls.hidden = true;
      hex.hidden = true;

      function renderHexPage() {
        const page = lastHexPage;
        const isUtf8 = hexMode === "utf8";
        hexModeBtn.textContent = isUtf8 ? "Hex + ASCII" : "UTF-8 Text";
        hexModeBtn.setAttribute("aria-pressed", String(isUtf8));
        hex.dataset.mode = hexMode;
        if (!page) return;
        hexTotal = Number(page.totalBytes ?? hexTotal);
        hexOffset = Number(page.offset ?? 0);
        hexKindBadge.textContent = page.isText ? "UTF-8 Text" : "Binary";
        const end = hexOffset + (page.length || 0);
        const pageIdx = Math.floor(hexOffset / hexPageSize) + 1;
        const pageTotal = Math.max(1, Math.ceil(Math.max(1, hexTotal) / hexPageSize));
        hexInfo.textContent = hexTotal
          ? `0x${hexOffset.toString(16).toUpperCase().padStart(8, "0")}–0x${Math.max(hexOffset, end - 1).toString(16).toUpperCase().padStart(8, "0")} / ${bytes(hexTotal)} (Page ${pageIdx}/${pageTotal})`
          : "0 B (empty)";
        hexPrev.disabled = hexOffset <= 0;
        hexNext.disabled = end >= hexTotal;
        hexOffsetInput.value = "0x" + hexOffset.toString(16).toUpperCase();
        hex.textContent = isUtf8
          ? (page.utf8Preview || "(empty page)")
          : ((page.hexLines || []).join("\n") || "(empty page)");
      }
      async function loadHexPage(nextOffset) {
        const req = ++hexSeq;
        hexPrev.disabled = hexNext.disabled = true;
        hex.textContent = "Loading page...";
        const clamped = Math.max(0, Math.floor(nextOffset || 0));
        try {
          const page = await ctx.invoke("studio_read_rpf_entry_page", {
            archivePath: chain.join("::"),
            entryPath: e.name || "#" + e.entryIndex,
            archiveChain: [...chain],
            entryIndex: e.entryIndex,
            offset: clamped,
            length: hexPageSize,
          });
          if (!life.alive || id !== seq || req !== hexSeq) return;
          lastHexPage = page;
          renderHexPage();
        } catch (err) {
          if (!life.alive || id !== seq || req !== hexSeq) return;
          const msg = String(err?.message || err);
          if (msg.includes("requires the desktop backend")) {
            lastHexPage = formatFallbackPage(d.hexBytes, d.size, clamped, hexPageSize);
            renderHexPage();
          } else {
            hex.textContent = "Hex page unavailable: " + msg;
            hexPrev.disabled = hexOffset <= 0;
            hexNext.disabled = hexOffset + hexPageSize >= hexTotal;
          }
        }
      }

      const visual = el("div", "config-visual pane-scroll");
      visual.hidden = true;
      const placements = el("div", "placements-host");
      placements.hidden = true;
      const selectTab = (tab) => {
        visual.hidden = tab !== "visual";
        if (xmlNotice) xmlNotice.hidden = tab !== "xml";
        editor.hidden = tab !== "xml";
        hexControls.hidden = tab !== "hex";
        hex.hidden = tab !== "hex";
        placements.hidden = tab !== "placements";
        toolbar
          .querySelectorAll("[data-tab]")
          .forEach((b) =>
            b.setAttribute("aria-selected", String(b.dataset.tab === tab)),
          );
        if (tab === "hex" && !hexLoaded) {
          hexLoaded = true;
          loadHexPage(0);
        }
      };
      const tabButton = (label, tab) => {
        const b = button(label, () => selectTab(tab));
        b.dataset.tab = tab;
        b.setAttribute("role", "tab");
        return b;
      };
      const stage = button(
        "Stage XML Edit",
        () =>
          ctx.run(async () => {
            stage.disabled = true;
            try {
              await ctx.invoke("studio_stage_xml_edit", {
                ...args(e),
                xmlText: editor.value,
              });
              await ctx.refreshStaged();
              feedback.textContent = "Staged: " + d.name;
              ctx.toast(feedback.textContent);
            } catch (err) {
              feedback.textContent =
                "Not staged: " + String(err.message || err);
              stage.disabled = false;
            }
          }),
        "accent",
      );
      stage.title = "Stage XML Edit (Full Replace)";
      stage.disabled = true;
      const stageVpatch = button(
        "Stage .vpatch.json Diff",
        () =>
          ctx.run(async () => {
            stageVpatch.disabled = true;
            try {
              const res = await ctx.invoke("studio_stage_xml_vpatch", {
                ...args(e),
                archivePath: chain.join("::"),
                entryPath: e.name || "#" + e.entryIndex,
                xmlText: editor.value,
              });
              if (!life.alive || id !== seq) return;
              await ctx.refreshStaged();
              const count = res?.opCount ?? 0;
              const rel = res?.stagedRel || `patches/${d.name}.vpatch.json`;
              feedback.textContent = `Staged ${rel} (${count} diff op${count === 1 ? "" : "s"})`;
              ctx.toast(feedback.textContent);
            } catch (err) {
              if (!life.alive || id !== seq) return;
              feedback.textContent =
                "VPatch unavailable: " + String(err.message || err);
              ctx.toast(feedback.textContent);
              stageVpatch.disabled = false;
            }
          }),
      );
      stageVpatch.title = "Stage stackable vise.xml_patch.v1 diff against stock entry";
      stageVpatch.disabled = true;
      editor.oninput = () => {
        const unchanged = editor.readOnly || editor.value === originalXml;
        stage.disabled = unchanged;
        stageVpatch.disabled = unchanged;
      };
      toolbar.append(
        button("Back to archive", () => {
          life.ready = load();
        }),
        tabButton("Visual Editor", "visual"),
        tabButton("XML / Meta", "xml"),
        tabButton("Hex", "hex"),
        stage,
        stageVpatch,
        button("Override in Mod", () => ctx.run(() => overrideEntry(e))),
        button("Extract File", () => ctx.run(() => extract(e))),
      );
      if (isZmap)
        toolbar.insertBefore(tabButton("Placements", "placements"), stage);
      if (!explained.error) body.append(guide(explained));
      else
        visual.append(
          el("p", "muted", "Visual inspection unavailable: " + explained.error),
        );
      body.append(
        toolbar,
        visual,
        ...(xmlNotice ? [xmlNotice] : []),
        editor,
        hexControls,
        hex,
        placements,
        feedback,
      );
      if (!explained.error)
        configLife = mountConfig(ctx, visual, explained, args(e), (xml) => {
          editor.value =
            xml && xml.length > MAX_EDITABLE_XML
              ? xml.slice(0, PREVIEW_XML_BYTES)
              : xml;
          stage.disabled = true;
          stageVpatch.disabled = editor.readOnly || editor.value === originalXml;
        });
      selectTab(
        initialTab ||
          (isZmap ? "placements" : explained.items?.length ? "visual" : "xml"),
      );
      if (placementsPromise) {
        placements.textContent = "Loading placements...";
        const result = await placementsPromise;
        if (!life.alive || id !== seq) return;
        placements.replaceChildren();
        if (result.error)
          placements.textContent =
            "Placements unavailable: " +
            String(result.error.message || result.error);
        else placementLife = mountPlacements(ctx, placements, result.data);
      }
      body.classList.add("document-open");
      ctx.inspect(
        d.name,
        {
          Format: d.format,
          Size: bytes(d.size),
          Editable: d.editable ? "Yes" : "No",
          "VFS Override": suggestedVfsPath(e),
        },
        [
          ["Override in Mod", () => overrideEntry(e)],
          ["Extract File", () => extract(e)],
        ],
      );
    } catch (err) {
      if (life.alive && id === seq)
        body.replaceChildren(
          el("div", "empty", String(err.message || err)),
          button("Back to archive", () => {
            life.ready = load();
          }),
        );
    }
  }
  async function dictionary(e) {
    placementLife?.dispose();
    configLife?.dispose();
    dictDropLife?.dispose();
    tableDropLife?.dispose();
    const id = ++seq;
    documentOpen = true;
    body.replaceChildren(el("div", "empty", "Reading texture dictionary..."));
    try {
      const d = await ctx.invoke("studio_list_ztd_textures", args(e));
      if (!life.alive || id !== seq) return;
      breadcrumbs(e.name);
      body.replaceChildren();
      const dictBar = el("div", "toolbar"),
        list = el("div", "dictionary-list"),
        surface = el("div", "dictionary-surface drop-target"),
        dropOverlay = el("div", "dropzone-overlay", "Drop PNG to replace texture"),
        canvas = el("canvas"),
        status = el("p", "muted"),
        dropHint = el("p", "muted dropzone-hint", "Drag & drop a .png onto any texture row or preview surface to stage a replacement.");
      dropOverlay.hidden = true;
      surface.append(canvas, status, dropOverlay, dropHint);
      body.append(dictBar, list, surface);
      const textures = d.textures || d.entries || [];
      let selected = 0,
        selectedTex = textures[0] || null,
        decodeSeq = 0;
      async function stageZtdPng(targetTex, pngPath) {
        if (!targetTex) {
          ctx.toast("Select a texture to replace.");
          return;
        }
        if (!/\.png$/i.test(pngPath || "")) {
          ctx.toast("Drop a .png file to replace " + (targetTex.name || "texture") + ".");
          return;
        }
        const res = await ctx.invoke("studio_stage_ztd_texture_replace", {
          ...args(e),
          textureName: targetTex.name,
          textureIndex: targetTex.index ?? selected,
          pngPath,
        });
        if (!life.alive || id !== seq) return;
        await ctx.refreshStaged();
        ctx.toast(`Staged .ztd replace: ${targetTex.name || res?.title || e.name}`);
      }
      async function decode(t, i) {
        const request = ++decodeSeq;
        selected = t.index ?? i;
        selectedTex = t;
        list.querySelectorAll(".ztd-tex-row").forEach((n) =>
          n.classList.toggle("active", Number(n.dataset.textureIndex) === selected),
        );
        const payload = await ctx.invoke("studio_decode_ztd_texture_vimg1", {
          ...args(e),
          textureIndex: selected,
          maxDim: 1024,
        });
        if (!life.alive || id !== seq || request !== decodeSeq) return;
        const img = decodeImage(payload);
        canvas.width = img.width;
        canvas.height = img.height;
        canvas
          .getContext("2d")
          .putImageData(new ImageData(img.rgba, img.width, img.height), 0, 0);
        status.textContent = `${t.name || "Texture " + i} \u00b7 ${img.width} \u00d7 ${img.height}`;
        dropOverlay.textContent = `Drop PNG to replace ${t.name || "Texture " + i}`;
        ctx.inspect(
          e.name,
          {
            Texture: t.name || i,
            Dimensions: `${img.width} \u00d7 ${img.height}`,
            Format: img.format,
            "VFS Override": suggestedVfsPath(e),
          },
          [
            ["Open in Texture Studio", () => openInTextureStudio(e)],
            ["Override in Mod", () => overrideEntry(e)],
          ],
        );
      }
      textures.forEach((t, i) => {
        const rowBtn = button(
          t.name || t.keyHex || "Texture " + i,
          () => ctx.run(() => decode(t, i)),
          "ztd-tex-row drop-target",
        );
        rowBtn.dataset.textureIndex = String(t.index ?? i);
        rowBtn.dataset.textureName = t.name || "";
        rowBtn.title = `Click to preview · Drop .png here to replace ${t.name || "Texture " + i}`;
        rowBtn.ondragover = (ev) => {
          ev.preventDefault();
          rowBtn.classList.add("drop-active");
        };
        rowBtn.ondragleave = () => rowBtn.classList.remove("drop-active");
        rowBtn.ondrop = (ev) => {
          ev.preventDefault();
          ev.stopPropagation();
          rowBtn.classList.remove("drop-active");
          const png = extractPngPathFromDrop(ev);
          if (!png) {
            ctx.toast("Drop a .png file to replace " + (t.name || "this texture") + ".");
            return;
          }
          ctx.run(() => stageZtdPng(t, png));
        };
        list.append(rowBtn);
      });
      surface.ondragover = (ev) => {
        ev.preventDefault();
        surface.classList.add("drop-active");
        dropOverlay.hidden = false;
      };
      surface.ondragleave = (ev) => {
        if (ev.target === surface || !surface.contains(ev.relatedTarget)) {
          surface.classList.remove("drop-active");
          dropOverlay.hidden = true;
        }
      };
      surface.ondrop = (ev) => {
        ev.preventDefault();
        surface.classList.remove("drop-active");
        dropOverlay.hidden = true;
        const png = extractPngPathFromDrop(ev);
        if (!png) {
          ctx.toast("Drop a .png file to replace " + (selectedTex?.name || "this texture") + ".");
          return;
        }
        ctx.run(() => stageZtdPng(selectedTex, png));
      };
      dictDropLife = scope(el("div"));
      attachTauriPngDrop(dictDropLife, {
        onEnter: () => {
          surface.classList.add("drop-active");
          dropOverlay.hidden = false;
        },
        onLeave: () => {
          surface.classList.remove("drop-active");
          dropOverlay.hidden = true;
          list.querySelectorAll(".drop-active").forEach((n) => n.classList.remove("drop-active"));
        },
        onDrop: (pngPath, pos) => {
          let targetTex = selectedTex;
          if (pos && typeof pos.x === "number" && typeof pos.y === "number") {
            const hit = document.elementFromPoint(pos.x, pos.y)?.closest?.(".ztd-tex-row");
            if (hit) {
              const hitIdx = Number(hit.dataset.textureIndex);
              const found = textures.find((tx, idx) => (tx.index ?? idx) === hitIdx);
              if (found) targetTex = found;
            }
          }
          ctx.run(() => stageZtdPng(targetTex, pngPath));
        },
      });
      dictBar.append(
        button("Back to archive", () => {
          life.ready = load();
        }),
        button("Open in Texture Studio", () => ctx.run(() => openInTextureStudio(e))),
        button("Override in Mod", () => ctx.run(() => overrideEntry(e))),
        button("Replace PNG...", () =>
          ctx.run(async () => {
            const pngPath = await ctx.invoke("pick_file", {
              title: "Choose PNG to replace " + (selectedTex?.name || "texture"),
              extensions: ["png"],
            });
            if (pngPath) await stageZtdPng(selectedTex, pngPath);
          }),
        ),
        button(
          "Export PNG",
          () =>
            ctx.run(async () => {
              const r = await ctx.invoke("studio_export_ztd_png", {
                ...args(e),
                textureIndex: selected,
                outPath: null,
              });
              ctx.toast(r.saved ? "Saved: " + r.path : "Export canceled");
            }),
          "accent",
        ),
      );
      if (textures.length) await decode(textures[0], 0);
    } catch (err) {
      if (life.alive && id === seq)
        body.replaceChildren(el("div", "empty", String(err.message || err)));
    }
  }
  async function load() {
    placementLife?.dispose();
    configLife?.dispose();
    dictDropLife?.dispose();
    tableDropLife?.dispose();
    const id = ++seq;
    documentOpen = false;
    ctx.inspect(null);
    body.classList.remove("document-open");
    pills.hidden = !chain.length;
    breadcrumbs();
    const PAGE_SIZE = 250;
    try {
      let entries = [];
      let total = 0;
      let serverPaged = false;
      if (chain.length) {
        const data = await ctx.invoke("studio_rpf_tree", {
          archiveChain: chain,
          query: search.value || null,
          filterKind: kind === "all" ? null : kind,
          sortBy,
          sortDir,
          offset: 0,
          limit: PAGE_SIZE,
        });
        if (!life.alive || id !== seq) return;
        entries = data.entries || [];
        total = data.total ?? entries.length;
        serverPaged = typeof data.offset === "number" && total > entries.length;
        updatePillCounts(data.kindCounts);
      } else {
        updatePillCounts(null);
        const needle = search.value.trim().toLowerCase();
        entries = ctx.state.bootstrap.rpfArchives
          .map((a) => ({
            ...a,
            isArchive: true,
            ext: "rpf",
            kind: "archive",
          }))
          .filter(
            (e) =>
              !/(?:\.dll|\.exe|\.xvd)$/i.test(e.name) &&
              (!needle || e.name.toLowerCase().includes(needle)),
          );
        if (sortBy === "name") {
          entries.sort((a, b) =>
            sortDir === "desc"
              ? b.name.localeCompare(a.name)
              : a.name.localeCompare(b.name),
          );
        } else if (sortBy === "size") {
          entries.sort((a, b) =>
            sortDir === "desc" ? b.size - a.size : a.size - b.size,
          );
        }
        total = entries.length;
      }
      if (!life.alive || id !== seq) return;
      const visible = entries.filter(
        (e) =>
          !/(?:\.dll|\.exe|\.xvd)$/i.test(e.name) &&
          (!chain.length || kind === "all" || e.kind === kind),
      );
      const effectiveTotal = serverPaged ? total : visible.length;
      const inArchive = chain.length > 0;
      const table = el("table", inArchive ? "archive-table has-select" : "archive-table"),
        thead = el("thead"),
        tr = el("tr"),
        tbody = el("tbody"),
        moreBar = el("div", "table-load-more");
      moreBar.hidden = true;

      const selectedMap = new Map();
      const renderedItems = [];
      const rowCheckboxes = new Map();
      let lastCheckedPos = -1;
      let focusedEntry = null;
      let selectAllBox = null;
      const batchBar = el("div", "archive-batch-bar");
      const batchCount = el("span", "archive-batch-count muted", "0 selected");
      const overrideInput = el("input", "archive-override-input");
      overrideInput.placeholder = "overrides/... or stream/...";
      overrideInput.setAttribute("aria-label", "VFS override target");
      const overrideBtn = button(
        "Override in Mod",
        () =>
          ctx.run(async () => {
            const chosen = [...selectedMap.values()];
            if (chosen.length > 1) {
              let ok = 0;
              for (const item of chosen) {
                await overrideEntry(item, suggestedVfsPath(item));
                ok++;
              }
              ctx.toast(`Staged ${ok} VFS override${ok === 1 ? "" : "s"} into mod.`);
              return;
            }
            const target = chosen[0] || focusedEntry;
            if (!target) {
              ctx.toast("Select or focus an entry to override.");
              return;
            }
            await overrideEntry(target, overrideInput.value || suggestedVfsPath(target));
          }),
        "accent",
      );
      const batchExtractBtn = button("Batch Extract Selected", () =>
        ctx.run(async () => {
          const chosen = [...selectedMap.values()];
          if (!chosen.length) {
            ctx.toast("Check one or more entries first.");
            return;
          }
          const r = await ctx.invoke("studio_batch_extract_rpf_entries", {
            archivePath: chain.join("::"),
            archiveChain: [...chain],
            entryPaths: chosen.map((it) => it.name || "#" + it.entryIndex),
            entryIndices: chosen.map((it) => it.entryIndex),
            outDir: null,
          });
          if (!life.alive || id !== seq) return;
          if (r?.canceled) {
            ctx.toast("Batch extract canceled");
            return;
          }
          const summary = `Extracted ${r?.extracted ?? 0} file${r?.extracted === 1 ? "" : "s"}${r?.failed ? `, ${r.failed} failed` : ""}`;
          ctx.toast(r?.outDir ? `${summary} -> ${r.outDir}` : summary);
        }),
      );
      const clearSelBtn = button("Clear Selection", () => {
        selectedMap.clear();
        for (const cb of rowCheckboxes.values()) {
          cb.checked = false;
          cb.closest("tr")?.classList.remove("is-selected");
        }
        lastCheckedPos = -1;
        syncBatchBar();
      });
      batchBar.append(batchCount, overrideInput, overrideBtn, batchExtractBtn, clearSelBtn);
      function syncBatchBar() {
        const count = selectedMap.size;
        batchCount.textContent = `${count} selected`;
        batchExtractBtn.disabled = count === 0;
        clearSelBtn.hidden = count === 0;
        if (count === 1) {
          const [only] = selectedMap.values();
          overrideInput.value = suggestedVfsPath(only);
          overrideInput.disabled = false;
          overrideBtn.disabled = false;
          overrideBtn.textContent = "Override in Mod";
        } else if (count > 1) {
          overrideInput.value = `${count} entries -> suggested VFS paths`;
          overrideInput.disabled = true;
          overrideBtn.disabled = false;
          overrideBtn.textContent = `Override ${count} in Mod`;
        } else if (focusedEntry) {
          overrideInput.value = suggestedVfsPath(focusedEntry);
          overrideInput.disabled = false;
          overrideBtn.disabled = false;
          overrideBtn.textContent = "Override in Mod";
        } else {
          overrideInput.value = "";
          overrideInput.disabled = false;
          overrideBtn.disabled = true;
          overrideBtn.textContent = "Override in Mod";
        }
        if (selectAllBox) {
          const totalBoxes = rowCheckboxes.size;
          selectAllBox.checked = totalBoxes > 0 && count === totalBoxes;
          selectAllBox.indeterminate = count > 0 && count < totalBoxes;
        }
      }
      if (inArchive) {
        const thSel = el("th", "col-select");
        selectAllBox = el("input");
        selectAllBox.type = "checkbox";
        selectAllBox.setAttribute("aria-label", "Select all entries");
        selectAllBox.onchange = () => {
          const check = selectAllBox.checked;
          selectedMap.clear();
          renderedItems.forEach((item) => {
            const cb = rowCheckboxes.get(item.entryIndex);
            if (cb) {
              cb.checked = check;
              cb.closest("tr")?.classList.toggle("is-selected", check);
            }
            if (check) selectedMap.set(item.entryIndex, item);
          });
          syncBatchBar();
        };
        thSel.append(selectAllBox);
        tr.append(thSel);
        syncBatchBar();
      }
      const sortColumns = [
        ["name", "Name"],
        ["ext", "Type"],
        ["size", "Size"],
        [null, "Quick Action"],
      ];
      for (const [colKey, title] of sortColumns) {
        const th = el("th");
        if (colKey) {
          const arrow =
            sortBy === colKey ? (sortDir === "asc" ? " ▲" : " ▼") : "";
          const btn = button(title + arrow, () => {
            if (sortBy === colKey) {
              if (sortDir === "asc") sortDir = "desc";
              else {
                sortBy = null;
                sortDir = "asc";
              }
            } else {
              sortBy = colKey;
              sortDir = "asc";
            }
            life.ready = load();
          }, "th-sort");
          th.setAttribute(
            "aria-sort",
            sortBy === colKey
              ? sortDir === "asc"
                ? "ascending"
                : "descending"
              : "none",
          );
          th.append(btn);
        } else {
          th.textContent = title;
        }
        tr.append(th);
      }
      thead.append(tr);
      const makeRow = (e) => {
        const row = el("tr");
        row.tabIndex = 0;
        const rowPos = renderedItems.length;
        renderedItems.push(e);
        row.onfocus = () => {
          focusedEntry = e;
          inspectEntry(e);
          if (inArchive && selectedMap.size === 0) syncBatchBar();
        };
        row.onclick = () =>
          ctx.run(() =>
            chain.length
              ? openEntry(e)
              : ((chain = [e.path]), (life.ready = load())),
          );
        row.onkeydown = (event) => {
          if (event.key === "Enter") {
            event.preventDefault();
            row.click();
          } else if (event.key === "ArrowDown") {
            event.preventDefault();
            row.nextElementSibling?.focus();
          } else if (event.key === "ArrowUp") {
            event.preventDefault();
            row.previousElementSibling?.focus();
          }
        };
        if (inArchive) {
          const selCell = el("td", "col-select");
          const cb = el("input");
          cb.type = "checkbox";
          cb.setAttribute("aria-label", `Select ${e.name}`);
          cb.checked = selectedMap.has(e.entryIndex);
          cb.onclick = (event) => {
            event.stopPropagation();
            const checked = cb.checked;
            if (event.shiftKey && lastCheckedPos >= 0) {
              const lo = Math.min(lastCheckedPos, rowPos);
              const hi = Math.max(lastCheckedPos, rowPos);
              for (let idx = lo; idx <= hi; idx++) {
                const target = renderedItems[idx];
                const box = rowCheckboxes.get(target.entryIndex);
                if (box) {
                  box.checked = checked;
                  box.closest("tr")?.classList.toggle("is-selected", checked);
                }
                if (checked) selectedMap.set(target.entryIndex, target);
                else selectedMap.delete(target.entryIndex);
              }
            } else {
              row.classList.toggle("is-selected", checked);
              if (checked) selectedMap.set(e.entryIndex, e);
              else selectedMap.delete(e.entryIndex);
            }
            lastCheckedPos = rowPos;
            syncBatchBar();
          };
          rowCheckboxes.set(e.entryIndex, cb);
          selCell.onclick = (event) => {
            event.stopPropagation();
            if (event.target !== cb) cb.click();
          };
          selCell.append(cb);
          row.append(selCell);
        }
        const nameCell = el("td", "asset-table-name", e.name);
        nameCell.title = e.hash64 ? `${e.name} (${e.hash64})` : e.name;
        row.append(
          nameCell,
          el("td", "muted", (e.ext || e.kind).toUpperCase()),
          el("td", "mono", bytes(e.size)),
        );
        const action = el("td");
        action.append(
          button(
            e.isArchive
              ? "Open archive"
              : e.kind === "model"
                ? "Open in 3D"
                : e.ext === "ztd"
                  ? "View textures"
                  : "Inspect",
            (event) => {
              event.stopPropagation();
              row.click();
            },
          ),
        );
        row.append(action);
        if (inArchive && e.ext?.toLowerCase() === "ztd") {
          row.classList.add("ztd-drop-row");
          row.dataset.ztdEntry = String(e.entryIndex);
          row.title = `${e.name} · Drop a .png file onto this row to stage a texture replacement`;
          row.ondragover = (ev) => {
            ev.preventDefault();
            row.classList.add("drop-active");
          };
          row.ondragleave = () => row.classList.remove("drop-active");
          row.ondrop = (ev) => {
            ev.preventDefault();
            ev.stopPropagation();
            row.classList.remove("drop-active");
            const pngPath = extractPngPathFromDrop(ev);
            if (!pngPath) {
              ctx.toast("Drop a .png file onto " + e.name + " to stage a replacement.");
              return;
            }
            ctx.run(async () => {
              const info = await ctx.invoke("studio_list_ztd_textures", args(e));
              const textures = info?.textures || info?.entries || [];
              if (!textures.length) {
                ctx.toast(e.name + " has no replaceable textures.");
                return;
              }
              const stem = basename(pngPath).replace(/\.png$/i, "").toLowerCase();
              const matched =
                textures.find((tx) => String(tx.name || "").toLowerCase() === stem) ||
                textures[0];
              await ctx.invoke("studio_stage_ztd_texture_replace", {
                ...args(e),
                textureName: matched.name,
                textureIndex: matched.index ?? 0,
                pngPath,
              });
              await ctx.refreshStaged();
              ctx.toast(`Staged ${e.name} (${matched.name}) from ${basename(pngPath)}`);
            });
          };
        }
        return row;
      };
      let rendered = 0;
      let loadingMore = false;
      const updateMoreBar = () => {
        moreBar.replaceChildren();
        if (rendered < effectiveTotal) {
          moreBar.hidden = false;
          const loadMoreBtn = button("Load more", async () => {
            if (loadingMore) return;
            if (!serverPaged) {
              appendClientSlice();
              return;
            }
            loadingMore = true;
            loadMoreBtn.disabled = true;
            try {
              const page = await ctx.invoke("studio_rpf_tree", {
                archiveChain: chain,
                query: search.value || null,
                filterKind: kind === "all" ? null : kind,
                sortBy,
                sortDir,
                offset: rendered,
                limit: PAGE_SIZE,
              });
              if (!life.alive || id !== seq) return;
              const frag = document.createDocumentFragment();
              for (const item of page.entries || []) frag.append(makeRow(item));
              tbody.append(frag);
              rendered += (page.entries || []).length;
              updateMoreBar();
            } catch (err) {
              if (life.alive) ctx.toast(String(err.message || err));
            } finally {
              loadingMore = false;
            }
          });
          moreBar.append(
            el(
              "span",
              "muted",
              `Showing ${rendered.toLocaleString()} of ${effectiveTotal.toLocaleString()} entries`,
            ),
            loadMoreBtn,
          );
        } else {
          moreBar.hidden = true;
        }
      };
      const appendClientSlice = () => {
        const nextEnd = Math.min(visible.length, rendered + PAGE_SIZE);
        const frag = document.createDocumentFragment();
        for (let i = rendered; i < nextEnd; i++) frag.append(makeRow(visible[i]));
        tbody.append(frag);
        rendered = nextEnd;
        updateMoreBar();
      };
      appendClientSlice();
      table.append(thead, tbody);
      body.replaceChildren();
      if (!chain.length) {
        const configs = await ctx.invoke("studio_list_game_configs", {
          query: search.value || null,
        });
        if (!life.alive || id !== seq) return;
        const quick = el("section", "game-configs");
        const quickGrid = el("div", "config-quick-grid pane-scroll");
        quick.append(
          el("div", "eyebrow", "GAME CONFIGS"),
          el("h2", "", "Change how the world works"),
          quickGrid,
        );
        for (const c of configs) {
          const b = button(
            "",
            () => {
              chain = [...c.archiveChain];
              life.ready = documentView({ ...c, ext: c.name.split(".").pop() });
            },
            "config-quick",
          );
          b.append(el("strong", "", c.name), el("small", "muted", c.summary));
          quickGrid.append(b);
        }
        body.append(quick, el("h2", "", "Raw RPF9 Archives"));
      }
      if (inArchive) {
        body.append(batchBar);
        tableDropLife = scope(el("div"));
        attachTauriPngDrop(tableDropLife, {
          onEnter: (p) => {
            tbody.querySelectorAll(".drop-active").forEach((n) => n.classList.remove("drop-active"));
            const pos = p?.position;
            if (pos && typeof pos.x === "number" && typeof pos.y === "number") {
              const hit = document.elementFromPoint(pos.x, pos.y)?.closest?.("tr.ztd-drop-row");
              if (hit) hit.classList.add("drop-active");
            }
          },
          onLeave: () => {
            tbody.querySelectorAll(".drop-active").forEach((n) => n.classList.remove("drop-active"));
          },
          onDrop: (pngPath, pos) => {
            if (!pos || typeof pos.x !== "number" || typeof pos.y !== "number") return;
            const hit = document.elementFromPoint(pos.x, pos.y)?.closest?.("tr.ztd-drop-row");
            if (!hit) return;
            const idx = Number(hit.dataset.ztdEntry);
            const targetEntry = renderedItems.find((it) => it.entryIndex === idx);
            if (!targetEntry) return;
            ctx.run(async () => {
              const info = await ctx.invoke("studio_list_ztd_textures", args(targetEntry));
              const textures = info?.textures || info?.entries || [];
              if (!textures.length) {
                ctx.toast(targetEntry.name + " has no replaceable textures.");
                return;
              }
              const stem = basename(pngPath).replace(/\.png$/i, "").toLowerCase();
              const matched =
                textures.find((tx) => String(tx.name || "").toLowerCase() === stem) ||
                textures[0];
              await ctx.invoke("studio_stage_ztd_texture_replace", {
                ...args(targetEntry),
                textureName: matched.name,
                textureIndex: matched.index ?? 0,
                pngPath,
              });
              await ctx.refreshStaged();
              ctx.toast(`Staged ${targetEntry.name} (${matched.name}) from ${basename(pngPath)}`);
            });
          },
        });
      }
      body.append(table, moreBar);
      if (!visible.length) {
        const empty = el("div", "empty");
        empty.append(
          el(
            "p",
            "",
            search.value.trim() || kind !== "all"
              ? `No archive entries match "${search.value.trim() || kind}".`
              : "This archive has no entries.",
          ),
        );
        const recovery = el("div", "card-actions");
        if (search.value.trim() || kind !== "all") {
          recovery.append(
            button("Clear filters", () => {
              search.value = "";
              kind = "all";
              for (const [k, { button: b }] of pillButtons) {
                b.classList.toggle("active", k === "all");
              }
              life.ready = load();
            }),
          );
        }
        if (chain.length) {
          recovery.append(
            button("Up to parent", () => {
              chain = chain.slice(0, -1);
              life.ready = load();
            }),
          );
        }
        if (recovery.childElementCount) empty.append(recovery);
        body.append(empty);
      }
    } catch (err) {
      if (life.alive && id === seq)
        body.replaceChildren(
          el("div", "empty", String(err.message || err)),
          button("Try again", () => {
            life.ready = load();
          }),
        );
    }
  }
  search.oninput = () => {
    clearTimeout(timer);
    timer = setTimeout(() => (life.ready = load()), 120);
  };
  search.onkeydown = (event) => {
    if (event.key === "Escape" && search.value) {
      event.preventDefault();
      search.value = "";
      life.ready = load();
    } else if (event.key === "ArrowDown") {
      event.preventDefault();
      body.querySelector(".archive-table tbody tr")?.focus();
    }
  };
  life.on(document, "keydown", (event) => {
    if (documentOpen) return;
    const tag = event.target?.tagName;
    const inInput = tag === "INPUT" || tag === "TEXTAREA" || tag === "SELECT";
    if (((event.ctrlKey || event.metaKey) && event.key.toLowerCase() === "f") || (!inInput && event.key === "/")) {
      event.preventDefault();
      search.focus();
      search.select();
    } else if (!inInput && event.key === "Backspace" && chain.length) {
      event.preventDefault();
      chain = chain.slice(0, -1);
      life.ready = load();
    }
  });
  life.add(() => {
    ++seq;
    placementLife?.dispose();
    configLife?.dispose();
    dictDropLife?.dispose();
    tableDropLife?.dispose();
    clearTimeout(timer);
  });
  life.ready = options.entry ? documentView(options.entry, options.tab) : load();
  return life;
}
