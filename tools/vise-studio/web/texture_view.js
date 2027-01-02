// SPDX-License-Identifier: MIT
import { decodeImage } from "./binary.js";
import { el, button, scope, viewRoot, notice, basename } from "./ui.js";
export function mount(ctx) {
  const root = viewRoot("texture_view"),
    life = scope(root),
    isPool = /\.ttpf$/i.test(ctx.asset.path),
    dictionary = ctx.asset.dictionary,
    hasEntries = isPool || Boolean(dictionary),
    layout = el("div", hasEntries ? "texture-layout" : "view"),
    main = el("div", "texture-main");
  let offset = 0,
    total = 0,
    query = "",
    formatFilter = "",
    pageSeq = 0,
    decodeSeq = 0,
    thumbSeq = 0,
    selected = null,
    image = null,
    channel = "RGBA",
    zoom = 1,
    pan = { x: 0, y: 0 },
    fitting = true,
    drag = null,
    gridMode = !dictionary,
    pngPath = null,
    thumbObserver = null,
    resizeObserver = null,
    drawFrame = 0,
    surfaceW = 0,
    surfaceH = 0,
    queryTimer;
  const rail = el("div", "texture-rail"),
    railHead = el("div", "texture-rail-head"),
    count = el("h2", "", "Loading textures…"),
    search = el("input"),
    formats = el("select"),
    entries = el("div", "texture-entries pane-scroll"),
    paging = el("div", "texture-paging"),
    pageLabel = el("span");
  search.placeholder = dictionary ? "Search texture names…" : "Search 64-bit key…";
  search.setAttribute("aria-label", dictionary ? "Search texture names" : "Search texture key");
  formats.setAttribute("aria-label", "DXGI format filter");
  const allFormat = el("option", "", "All DXGI formats");
  allFormat.value = "";
  formats.append(allFormat);
  const modes = el("div", "segments");
  const listBtn = button("List", () => {
      gridMode = false;
      paintEntries();
    }),
    gridBtn = button("Grid", () => {
      gridMode = true;
      paintEntries();
    });
  modes.append(listBtn, gridBtn);
  const prev = button("Prev", () => {
      offset = Math.max(0, offset - 100);
      life.ready = loadPage();
    }),
    next = button("Next", () => {
      offset += 100;
      life.ready = loadPage();
    });
  paging.append(prev, pageLabel, next);
  railHead.append(
    el("div", "eyebrow", dictionary ? "Texture Dictionary" : "Texture Pool"),
    count,
    search,
    formats,
    modes,
    paging,
  );
  rail.append(railHead, entries);
  if (hasEntries) layout.append(rail);
  layout.append(main);
  root.append(layout);
  ctx.stage.append(root);
  const toolbar = el("div", "toolbar"),
    mip = el("select");
  mip.setAttribute("aria-label", "Mip level");
  const mipLabel = el("label", "", "Mip");
  mipLabel.append(mip);
  const channels = el("div", "channel-group");
  ["RGBA", "RGB", "R", "G", "B", "A", "Normal"].forEach((c) => {
    const b = button(c, () => {
      channel = c;
      paintChannels();
      updatePixels();
      paint();
    });
    b.setAttribute("aria-label", `${c} channel`);
    channels.append(b);
  });
  const fitBtn = button("Fit", () => {
      fitting = true;
      pan = { x: 0, y: 0 };
      draw();
    }),
    actualBtn = button("1:1", () => {
      fitting = false;
      zoom = 1;
      pan = { x: 0, y: 0 };
      draw();
    }),
    exportBtn = button("Export PNG", () => ctx.run(exportPng), "accent"),
    encodeBtn = button(dictionary ? "Replace Texture" : "Replace with PNG", () => {
      encodeDrawer.hidden = !encodeDrawer.hidden;
    });
  toolbar.append(mipLabel, channels, fitBtn, actualBtn, exportBtn, encodeBtn);
  encodeBtn.hidden = !hasEntries;
  encodeBtn.disabled = !isPool;
  const encodeDrawer = el("div", "encode-drawer");
  encodeDrawer.hidden = true;
  const fields = el("div", "encode-fields");
  const png = button(
    "Choose PNG...",
    () =>
      ctx.run(async () => {
        const target = selected;
        const path = await ctx.invoke("pick_file", {
          title: "Choose PNG to encode",
          extensions: ["png"],
        });
        if (path && life.alive && target === selected) {
          pngPath = path;
          png.textContent = basename(path);
          png.title = path;
        }
      }),
    "encode-png",
  );
  const encodeFormat = el("select");
  ["BC1", "BC1_UNORM_SRGB", "BC3", "BC3_UNORM_SRGB", "BC5", "BC5_SNORM", "BC7", "BC7_UNORM_SRGB"].forEach((f) => {
    const o = el("option", "", f);
    o.value = f;
    encodeFormat.append(o);
  });
  encodeFormat.value = "BC7";
  const pool = el("input");
  const poolPath = ctx.asset.path.replaceAll("/", "\\");
  const start = poolPath.search(/(?:^|\\)(?:data\\ttdb|pack)\\/i);
  pool.value = isPool
    ? poolPath.slice(Math.max(0, start)).replace(/^\\/, "")
    : "";
  pool.placeholder = "Target texture pool";
  pool.readOnly = true;
  const key = el("input");
  key.readOnly = true;
  key.placeholder = "0x0000000000000000";
  const newKey = el("input");
  newKey.placeholder = "texture_name or 0x…";
  const action = el("select");
  for (const [value, label] of [["replace", "Replace stock key"], ["add", "Add new key (ACTION_ADD)"]]) {
    const option = el("option", "", label);
    option.value = value;
    action.append(option);
  }
  function addField(label, input) {
    const field = el("label", "", label);
    field.append(input);
    fields.append(field);
    return field;
  }
  addField("Source PNG", png);
  if (isPool) {
    addField("Action", action);
    addField("Pool", pool);
  }
  const formatField = addField("Format", encodeFormat);
  const stockField = addField(dictionary ? "Texture name" : "Stock key", key);
  const newKeyField = addField("Texture name or hex key", newKey);
  const encodeHint = dictionary
    ? el("p", "muted", "Use a PNG with the same width and height as the selected texture.")
    : el("p", "muted", "Named keys may receive a suffix to fit the pool shard. The staged file shows the final name and key.");
  const encodeError = notice("", true),
    encodeActions = el("div", "encode-actions");
  const saveEncode = button(
    "Stage Replacement",
    () =>
      ctx.run(async () => {
        const adding = isPool && action.value === "add";
        if (!pngPath || (adding ? !newKey.value.trim() : !selected)) {
          encodeError.textContent = adding
            ? "Choose a PNG and enter a new texture name or hex key."
            : "Select a texture and choose a PNG.";
          return;
        }
        saveEncode.disabled = true;
        encodeError.textContent = "";
        try {
          const current = selected;
          const result = dictionary
            ? await ctx.invoke("studio_stage_ztd_texture_replace", {
                ...dictionary, pngPath, textureName: current.name,
              })
            : adding
              ? await ctx.invoke("studio_stage_dgtex_add", {
                  poolRel: ctx.asset.path, textureKey: newKey.value.trim(),
                  pngPath, format: encodeFormat.value,
                })
              : await ctx.invoke("studio_stage_dgtex_replace", {
                  pngPath, poolRel: ctx.asset.path, textureKey: current.keyHex,
                });
          await ctx.refreshStaged();
          if (!life.alive) return;
          ctx.toast("Staged: " + result.title);
          if (current === selected) encodeDrawer.hidden = true;
        } catch (e) {
          if (life.alive) encodeError.textContent = String(e.message || e);
        } finally {
          saveEncode.disabled = false;
        }
      }),
    "accent",
  );
  encodeActions.append(
    button("Cancel", () => (encodeDrawer.hidden = true)),
    saveEncode,
  );
  function updateAction() {
    const adding = isPool && action.value === "add";
    newKeyField.hidden = formatField.hidden = !adding;
    stockField.hidden = adding;
    encodeHint.hidden = !adding && !dictionary;
    saveEncode.textContent = adding ? "Stage Texture Add-on" : "Stage Replacement";
    encodeError.textContent = "";
  }
  action.onchange = updateAction;
  updateAction();
  encodeDrawer.append(fields, encodeHint, encodeError, encodeActions);
  const error = notice("", true),
    surface = el("div", "image-surface"),
    canvas = el("canvas"),
    dropOverlay = el("div", "dropzone-overlay", "Drop a .png file to stage a .dgtex replacement"),
    info = el("div", "image-info"),
    dimensions = el("span", "", "Loading decoded pixels…"),
    scaleInfo = el("span");
  dropOverlay.hidden = true;
  surface.append(canvas, dropOverlay);
  info.append(dimensions, scaleInfo);
  main.append(toolbar, encodeDrawer, error, surface, info);
  function extractPngDropPath(event) {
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
  async function stageDroppedPng(pngFilePath, targetEntry) {
    if (!hasEntries) return;
    if (!/\.png$/i.test(pngFilePath || "")) {
      ctx.toast("Drop a .png file to stage a texture replacement.");
      return;
    }
    const target = targetEntry || selected;
    if (!target) {
      ctx.toast("Select a texture before dropping a PNG.");
      return;
    }
    const result = dictionary
      ? await ctx.invoke("studio_stage_ztd_texture_replace", {
          ...dictionary,
          pngPath: pngFilePath,
          textureName: target.name,
          textureIndex: target.index,
        })
      : await ctx.invoke("studio_stage_texture_replace", {
          poolPath: ctx.asset.path,
          keyHex: target.keyHex,
          pngPath: pngFilePath,
          format: target.formatName || "BC7",
        });
    if (!life.alive) return;
    await ctx.refreshStaged();
    ctx.toast("Staged: " + (result?.title || target.keyHex || target.name));
  }
  if (hasEntries) {
    surface.classList.add("drop-target");
    life.on(surface, "dragover", (ev) => {
      ev.preventDefault();
      surface.classList.add("drop-active");
      const label = selected?.keyHex || selected?.name || "selected texture";
      dropOverlay.textContent = `Drop PNG to replace ${label}`;
      dropOverlay.hidden = false;
    });
    life.on(surface, "dragleave", (ev) => {
      if (ev.target === surface || !surface.contains(ev.relatedTarget)) {
        surface.classList.remove("drop-active");
        dropOverlay.hidden = true;
      }
    });
    life.on(surface, "drop", (ev) => {
      ev.preventDefault();
      surface.classList.remove("drop-active");
      dropOverlay.hidden = true;
      const dropped = extractPngDropPath(ev);
      if (!dropped) {
        ctx.toast("Drop a .png file to replace this texture.");
        return;
      }
      ctx.run(() => stageDroppedPng(dropped, selected));
    });
    const api = window.__TAURI_INTERNALS__;
    if (api?.invoke && api?.transformCallback) {
      const unsubs = [];
      let dropDisposed = false;
      const listen = async (eventName, fn) => {
        const handler = api.transformCallback((message) => {
          if (!dropDisposed) fn(message?.payload || {});
        });
        try {
          const eventId = await api.invoke("plugin:event|listen", {
            event: eventName,
            target: { kind: "Any" },
            handler,
          });
          if (dropDisposed) {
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
      const showOverlay = (p) => {
        surface.classList.add("drop-active");
        const label = selected?.keyHex || selected?.name || "selected texture";
        dropOverlay.textContent = `Drop PNG to replace ${label}`;
        dropOverlay.hidden = false;
        entries.querySelectorAll(".drop-active").forEach((n) => n.classList.remove("drop-active"));
        const pos = p?.position;
        if (pos && typeof pos.x === "number" && typeof pos.y === "number") {
          const hit = document.elementFromPoint(pos.x, pos.y)?.closest?.(".texture-entry");
          if (hit) hit.classList.add("drop-active");
        }
      };
      const hideOverlay = () => {
        surface.classList.remove("drop-active");
        dropOverlay.hidden = true;
        entries.querySelectorAll(".drop-active").forEach((n) => n.classList.remove("drop-active"));
      };
      listen("tauri://drag-enter", showOverlay);
      listen("tauri://drag-over", showOverlay);
      listen("tauri://drag-leave", hideOverlay);
      listen("tauri://drag-drop", (p) => {
        hideOverlay();
        const pngFile = (p.paths || []).find((path) => /\.png$/i.test(path));
        if (!pngFile) {
          if (p.paths?.length) ctx.toast("Drop a .png file to replace this texture.");
          return;
        }
        let target = selected;
        const pos = p?.position;
        if (pos && typeof pos.x === "number" && typeof pos.y === "number") {
          const hit = document.elementFromPoint(pos.x, pos.y)?.closest?.(".texture-entry");
          if (hit) {
            const found = pageEntries.find((en) => en.index === Number(hit.dataset.index));
            if (found) target = found;
          }
        }
        ctx.run(() => stageDroppedPng(pngFile, target));
      });
      life.add(() => {
        dropDisposed = true;
        while (unsubs.length) unsubs.pop()();
      });
    }
  }
  const source = el("canvas");
  const off = () => source.getContext("2d");
  const target = () => canvas.getContext("2d");
  let pageEntries = [], dictionaryEntries = [];
  exportBtn.disabled = true;
  mip.disabled = true;
  function paintChannels() {
    channels.querySelectorAll("button").forEach((b) => {
      b.classList.toggle("active", b.textContent === channel);
      b.setAttribute("aria-pressed", String(b.textContent === channel));
    });
  }
  function updatePixels() {
    if (!image) return;
    source.width = image.width;
    source.height = image.height;
    const context = off();
    if (!context) return;
    const out = context.createImageData(image.width, image.height);
    out.data.set(image.rgba);
    if (channel !== "RGBA") {
      for (let i = 0; i < out.data.length; i += 4) {
        if (["R", "G", "B", "A"].includes(channel)) {
          const value = image.rgba[i + { R: 0, G: 1, B: 2, A: 3 }[channel]];
          out.data[i] = out.data[i + 1] = out.data[i + 2] = value;
        } else if (channel === "Normal") {
          const x = image.rgba[i] / 127.5 - 1,
            y = image.rgba[i + 1] / 127.5 - 1;
          out.data[i + 2] = Math.round(
            (Math.sqrt(Math.max(0, 1 - x * x - y * y)) * 0.5 + 0.5) * 255,
          );
        }
        out.data[i + 3] = 255;
      }
    }
    context.putImageData(out, 0, 0);
  }
  function draw() {
    if (!life.alive || drawFrame) return;
    drawFrame = window.requestAnimationFrame(paint);
  }
  function paint() {
    drawFrame = 0;
    if (!life.alive) return;
    const dpr = Math.min(2, window.devicePixelRatio || 1),
      w = Math.max(1, surfaceW || surface.clientWidth || 1),
      h = Math.max(1, surfaceH || surface.clientHeight || 1);
    const cw = Math.round(w * dpr),
      ch = Math.round(h * dpr);
    if (canvas.width !== cw || canvas.height !== ch) {
      canvas.width = cw;
      canvas.height = ch;
    }
    const context = target();
    if (!context) return;
    context.setTransform(dpr, 0, 0, dpr, 0, 0);
    context.clearRect(0, 0, w, h);
    if (!image) return;
    if (fitting)
      zoom = Math.max(
        0.001,
        Math.min((w - 32) / image.width, (h - 32) / image.height),
      );
    context.imageSmoothingEnabled = zoom < 2;
    context.drawImage(
      source,
      (w - image.width * zoom) / 2 + pan.x,
      (h - image.height * zoom) / 2 + pan.y,
      image.width * zoom,
      image.height * zoom,
    );
    scaleInfo.textContent = `${Math.round(zoom * 100)}%`;
    fitBtn.classList.toggle("active", fitting);
    actualBtn.classList.toggle("active", !fitting && zoom === 1);
  }
  function fail(e) {
    if (!life.alive) return;
    error.textContent = String(e.message || e);
    ctx.log(error.textContent);
    dimensions.textContent = "Decode unavailable";
  }
  function setMips(entry, img) {
    mip.replaceChildren();
    const count = entry?.mipCount || img.mipCount,
      width = entry?.width || img.width * 2 ** img.mip,
      height = entry?.height || img.height * 2 ** img.mip;
    for (let i = 0; i < count; i++) {
      const o = el(
        "option",
        "",
        `Mip ${i} (${Math.max(1, width >> i)}×${Math.max(1, height >> i)})`,
      );
      o.value = String(i);
      mip.append(o);
    }
    mip.value = String(img.mip);
    mip.disabled = !isPool;
  }
  function resetReplacement(entry) {
    selected = entry;
    pngPath = null;
    png.textContent = "Choose PNG...";
    png.title = "";
    encodeError.textContent = "";
    key.value = entry?.keyHex || entry?.name || "";
    encodeBtn.disabled = Boolean(dictionary && !entry);
    encodeFormat.value =
      [...encodeFormat.options].find((option) => option.value === entry?.formatName)?.value ||
      entry?.formatName?.match(/^BC[1357](?=_|$)/i)?.[0].toUpperCase() || "BC7";
    image = null;
    draw();
  }
  async function selectEntry(entry, mipLevel = 0, reset = true) {
    if (entry !== selected) resetReplacement(entry);
    const id = ++decodeSeq;
    entries
      .querySelectorAll(".texture-entry")
      .forEach((n) =>
        n.classList.toggle(
          "selected",
          Number(n.dataset.index) === entry?.index,
        ),
      );
    if (entry) {
      ctx.texture({ ...entry, decodedMip: undefined });
    }
    error.textContent = "";
    dimensions.textContent = "Decoding…";
    exportBtn.disabled = mip.disabled = true;
    try {
      const payload = dictionary
        ? await ctx.invoke("studio_decode_ztd_texture_vimg1", { ...dictionary, textureIndex: entry.index })
        : await ctx.invoke(
            isPool ? "decode_ttpf_entry_vimg1" : "load_image_vimg1",
            isPool
              ? { path: ctx.asset.path, index: entry.index, mipLevel, maxDim: reset ? 2048 : null }
              : { path: ctx.asset.path },
          );
      if (!life.alive || id !== decodeSeq) return;
      image = decodeImage(payload);
      if (reset) {
        pan = { x: 0, y: 0 };
        fitting = true;
      }
      setMips(entry, image);
      updatePixels();
      draw();
      exportBtn.disabled = false;
      dimensions.textContent = `${image.width} × ${image.height} · ${entry?.formatName || image.format}`;
      ctx.texture({
        ...image,
        ...entry,
        rgba: undefined,
        decodedMip: image.mip,
      });
      ctx.log(
        `Decoded ${entry?.keyHex || entry?.name || ctx.asset.name} · ${image.width} × ${image.height} · Mip ${image.mip}`,
      );
    } catch (e) {
      if (life.alive && id === decodeSeq) {
        image = null;
        draw();
        fail(e);
      }
    }
  }
  async function exportPng() {
    if (!image) return;
    if (hasEntries) {
      const r = dictionary
        ? await ctx.invoke("studio_export_ztd_png", { ...dictionary, textureIndex: selected.index, outPath: null })
        : await ctx.invoke("export_ttpf_png", {
            path: ctx.asset.path, index: selected.index, mipLevel: image.mip, outPath: null,
          });
      if (life.alive)
        ctx.log(r.saved ? `Exported ${r.path}` : "PNG export canceled");
    } else {
      const a = el("a");
      a.download = ctx.asset.name.replace(/\.[^.]+$/, ".png");
      const raw = el("canvas");
      raw.width = image.width;
      raw.height = image.height;
      const context = raw.getContext("2d");
      const pixels = context.createImageData(image.width, image.height);
      pixels.data.set(image.rgba);
      context.putImageData(pixels, 0, 0);
      a.href = raw.toDataURL("image/png");
      a.click();
      ctx.log("PNG download started");
    }
  }
  let thumbQueue = [],
    thumbBusy = 0;
  const thumbCache = new Map();
  function pump() {
    while (thumbBusy < 4 && thumbQueue.length && life.alive) {
      const task = thumbQueue.shift();
      if (task.generation !== thumbSeq) continue;
      thumbBusy++;
      (async () => {
        try {
          const cacheKey = task.entry.index;
          let img = thumbCache.get(cacheKey);
          if (!img) {
            img = decodeImage(
              dictionary
                ? await ctx.invoke("studio_decode_ztd_texture_vimg1", {
                    ...dictionary,
                    textureIndex: task.entry.index,
                    maxDim: 96,
                  })
                : await ctx.invoke("decode_ttpf_entry_vimg1", {
                path: ctx.asset.path,
                index: task.entry.index,
                mipLevel: null,
                maxDim: 96,
              }),
            );
            if (thumbCache.size > 200)
              thumbCache.delete(thumbCache.keys().next().value);
            thumbCache.set(cacheKey, img);
          }
          if (!life.alive || task.generation !== thumbSeq) return;
          const c = task.canvas;
          c.width = img.width;
          c.height = img.height;
          const c2 = c.getContext("2d");
          if (c2) {
            const pixels = c2.createImageData(img.width, img.height);
            pixels.data.set(img.rgba);
            c2.putImageData(pixels, 0, 0);
          }
        } catch (e) {
          if (life.alive && task.generation === thumbSeq)
            task.canvas.title = String(e.message || e);
        } finally {
          thumbBusy--;
          pump();
        }
      })();
    }
  }
  function paintEntries() {
    thumbSeq++;
    thumbQueue = [];
    thumbObserver?.disconnect();
    entries.replaceChildren();
    entries.classList.toggle("grid", gridMode);
    listBtn.classList.toggle("active", !gridMode);
    gridBtn.classList.toggle("active", gridMode);
    listBtn.setAttribute("aria-pressed", String(!gridMode));
    gridBtn.setAttribute("aria-pressed", String(gridMode));
    const generation = thumbSeq;
    if (gridMode && window.IntersectionObserver) {
      thumbObserver = new window.IntersectionObserver(
        (items) => {
          items.forEach((item) => {
            if (item.isIntersecting) {
              const c = item.target;
              thumbObserver.unobserve(c);
              const entry = pageEntries.find(
                (e) => e.index === Number(c.dataset.index),
              );
              thumbQueue.push({ entry, canvas: c, generation });
            }
          });
          pump();
        },
        { root: entries, rootMargin: "120px" },
      );
    }
    pageEntries.forEach((entry, i) => {
      const row = button(
        "",
        () => {
          life.ready = selectEntry(entry);
        },
        "texture-entry",
      );
      const name = entry.keyHex || entry.name;
      row.title = `${name} | ${entry.width} x ${entry.height} | ${entry.formatName}`;
      row.dataset.index = String(entry.index);
      row.classList.toggle("selected", entry.index === selected?.index);
      if (gridMode) {
        const thumb = el("canvas");
        thumb.setAttribute("aria-label", `Texture ${name}`);
        thumb.dataset.index = String(entry.index);
        row.append(thumb);
        if (thumbObserver) thumbObserver.observe(thumb);
        else if (i < 12) thumbQueue.push({ entry, canvas: thumb, generation });
      }
      row.append(
        el("span", "key", name),
        el("small", "", `${entry.width}×${entry.height} · ${entry.formatName}`),
      );
      if (hasEntries) {
        row.ondragover = (ev) => {
          ev.preventDefault();
          row.classList.add("drop-active");
        };
        row.ondragleave = () => row.classList.remove("drop-active");
        row.ondrop = (ev) => {
          ev.preventDefault();
          ev.stopPropagation();
          row.classList.remove("drop-active");
          const dropped = extractPngDropPath(ev);
          if (!dropped) {
            ctx.toast("Drop a .png file to replace " + name + ".");
            return;
          }
          ctx.run(() => stageDroppedPng(dropped, entry));
        };
      }
      entries.append(row);
    });
    if (!pageEntries.length)
      entries.append(el("div", "inspector-empty", "No matching textures."));
    pump();
  }
  async function loadPage() {
    const id = ++pageSeq;
    prev.disabled = next.disabled = true;
    count.textContent = "Loading textures…";
    try {
      const p = dictionary ? dictionaryPage() : await ctx.invoke("list_ttpf_entries", {
        path: ctx.asset.path,
        offset,
        limit: 100,
        query: query || null,
        formatFilter: formatFilter || null,
      });
      if (!life.alive || id !== pageSeq) return;
      total = p.total;
      pageEntries = p.entries;
      count.textContent = `${total.toLocaleString()} textures`;
      const value = formats.value;
      formats.replaceChildren();
      const o = el("option", "", "All DXGI formats");
      o.value = "";
      formats.append(o);
      p.formats.forEach((f) => {
        const opt = el("option", "", f);
        opt.value = f;
        formats.append(opt);
      });
      formats.value = value;
      pageLabel.textContent = `Page ${Math.floor(offset / 100) + 1} of ${Math.max(1, Math.ceil(total / 100))}`;
      prev.disabled = offset === 0;
      next.disabled = offset + 100 >= total;
      paintEntries();
      if (pageEntries.length) await selectEntry(pageEntries[0]);
      else {
        ++decodeSeq;
        resetReplacement(null);
        encodeDrawer.hidden = true;
        exportBtn.disabled = true;
        ctx.texture(null);
        dimensions.textContent = "No matching textures";
      }
    } catch (e) {
      if (life.alive && id === pageSeq) {
        count.textContent = "Pool unavailable";
        fail(e);
      }
    }
  }
  function dictionaryPage() {
    const filtered = dictionaryEntries.filter((entry) =>
      entry.name.toLowerCase().includes(query) && (!formatFilter || entry.formatName === formatFilter),
    );
    return {
      total: filtered.length,
      entries: filtered.slice(offset, offset + 100),
      formats: [...new Set(dictionaryEntries.map((entry) => entry.formatName))].sort(),
    };
  }
  search.oninput = () => {
    clearTimeout(queryTimer);
    queryTimer = setTimeout(() => {
      query = search.value.trim().toLowerCase();
      offset = 0;
      life.ready = loadPage();
    }, 180);
  };
  formats.onchange = () => {
    formatFilter = formats.value;
    offset = 0;
    life.ready = loadPage();
  };
  mip.onchange = () => {
    life.ready = selectEntry(selected, Number(mip.value), false);
  };
  life.on(
    canvas,
    "wheel",
    (e) => {
      e.preventDefault();
      if (!image) return;
      const before = zoom;
      fitting = false;
      zoom = Math.max(0.02, Math.min(64, zoom * Math.exp(-e.deltaY * 0.0015)));
      const rect = canvas.getBoundingClientRect(),
        x = e.clientX - rect.left - rect.width / 2,
        y = e.clientY - rect.top - rect.height / 2;
      pan = {
        x: x - ((x - pan.x) * zoom) / before,
        y: y - ((y - pan.y) * zoom) / before,
      };
      draw();
    },
    { passive: false },
  );
  life.on(canvas, "pointerdown", (e) => {
    drag = { x: e.clientX, y: e.clientY };
    canvas.setPointerCapture?.(e.pointerId);
  });
  life.on(canvas, "pointermove", (e) => {
    if (!drag) return;
    fitting = false;
    pan.x += e.clientX - drag.x;
    pan.y += e.clientY - drag.y;
    drag = { x: e.clientX, y: e.clientY };
    draw();
  });
  ["pointerup", "pointercancel", "lostpointercapture"].forEach((type) =>
    life.on(canvas, type, () => (drag = null)),
  );
  if (window.ResizeObserver) {
    resizeObserver = new window.ResizeObserver((entries) => {
      const rect = entries[entries.length - 1]?.contentRect;
      if (rect) {
        surfaceW = rect.width;
        surfaceH = rect.height;
      }
      draw();
    });
    resizeObserver.observe(surface);
  } else life.on(window, "resize", draw);
  life.add(() => {
    ++decodeSeq;
    ++pageSeq;
    ++thumbSeq;
    clearTimeout(queryTimer);
    window.cancelAnimationFrame(drawFrame);
    thumbQueue = [];
    thumbCache.clear();
    thumbObserver?.disconnect();
    resizeObserver?.disconnect();
    image = null;
    source.width = source.height = 1;
    canvas.width = canvas.height = 1;
  });
  paintChannels();
  life.ready = (async () => {
    try {
      if (isPool) {
        await ctx.invoke("open_ttpf_pool", { path: ctx.asset.path });
        if (life.alive) await loadPage();
      } else if (dictionary) {
        const result = await ctx.invoke("studio_list_ztd_textures", dictionary);
        dictionaryEntries = result.textures.map((entry) => ({ ...entry, formatName: entry.format }));
        if (life.alive) await loadPage();
      } else await selectEntry(null);
    } catch (e) {
      fail(e);
    }
  })();
  return life;
}
