// SPDX-License-Identifier: MIT
import { el, button, scope, viewRoot, basename, bytes } from "./ui.js";
import { decodeImage } from "./binary.js";
import { mount as renderer } from "./model_view.js";
import { collectModelTextureKeys, stageSidecarQuick } from "./sidecar_packer.js";
export function mount(ctx, options = {}) {
  const root = viewRoot("models"),
    life = scope(root),
    rail = el("section", "catalog"),
    head = el("div", "catalog-head"),
    list = el("div", "model-list pane-scroll"),
    viewport = el("div", "model-viewport"),
    search = el("input"),
    pills = el("div", "filter-pills"),
    pager = el("div", "catalog-pager");
  const namedToggle = el("select");
  namedToggle.setAttribute("aria-label", "Catalog source");
  for (const [v, t] of [
    ["named", "Named Catalog"],
    ["raw", "All Raw Files"],
  ]) {
    const o = el("option", "", t);
    o.value = v;
    namedToggle.append(o);
  }
  namedToggle.hidden = true;
  namedToggle.onchange = () => {
    offset = 0;
    clearSelection();
    life.ready = load();
  };
  let child,
    seq = 0,
    loadSeq = 0,
    offset = 0,
    total = 0,
    category = (options.category || "all").toLowerCase(),
    timer,
    selected = null;
  search.placeholder = "Search models or hashes";
  search.setAttribute("aria-label", "Search models");
  head.append(
    el("div", "eyebrow", "3D MODELS"),
    el("h2", "", "Model catalog"),
    namedToggle,
    search,
    pills,
    (() => {
      const label = el("label", "lod-filter"),
        input = el("input");
      input.type = "checkbox";
      input.checked = true;
      input.setAttribute("aria-label", "Hide LODs");
      input.onchange = () => {
        offset = 0;
        life.ready = load();
      };
      label.append(input, document.createTextNode("Hide LODs"));
      return label;
    })(),
    button("Open Local .glb/.obj", () => ctx.run(ctx.pickModel)),
  );
  for (const c of ["All", "Vehicles", "Weapons", "Peds", "Props", "World"]) {
    const key = c.toLowerCase();
    const b = button(c, () => {
      if (key === "vehicles") {
        ctx.show("vehicles");
        return;
      }
      category = key;
      namedToggle.hidden = !["weapons", "peds"].includes(category);
      offset = 0;
      clearSelection();
      pills
        .querySelectorAll("button")
        .forEach((n) => n.classList.toggle("active", n === b));
      life.ready = load();
    });
    b.dataset.category = key;
    b.classList.toggle("active", key === category);
    pills.append(b);
  }
  namedToggle.hidden = !["weapons", "peds"].includes(category);
  rail.append(head, list, pager);
  root.append(rail, viewport);
  ctx.stage.append(root);
  function clearSelection() {
    ++loadSeq;
    selected = null;
    child?.dispose();
    child = null;
    viewport.replaceChildren();
    ctx.inspect(null);
  }
  async function exportModel() {
    const r = await ctx.invoke(
      selected.external ? "export_mesh_glb" : "studio_export_rpf_model_glb",
      selected.external
        ? { sourcePath: selected.path, outPath: null }
        : {
            archiveChain: selected.archiveChain,
            entryIndex: selected.entryIndex,
            outPath: null,
          },
    );
    ctx.toast(r.saved ? `Saved: ${r.path}` : "Export canceled");
  }
  async function replaceModel() {
    if (selected.external) return;
    const glbPath = await ctx.invoke("pick_file", {
      title: "Replace model with GLB",
      extensions: ["glb"],
    });
    if (!glbPath) return;
    await ctx.invoke("studio_stage_model_replace", {
      archiveChain: selected.archiveChain,
      entryIndex: selected.entryIndex,
      glbPath,
    });
    await ctx.refreshStaged();
    ctx.toast("Staged: " + selected.name);
  }
  async function select(m) {
    m = { ...m, name: m.name || m.entryName };
    const id = ++loadSeq;
    selected = m;
    child?.dispose();
    viewport.replaceChildren();
    const loading = el(
      "div",
      "viewport-loading",
      `Loading ${m.displayName || m.name}…`,
    );
    viewport.append(loading);
    ctx.inspect(null);
    list
      .querySelectorAll("button")
      .forEach((n) =>
        n.classList.toggle(
          "selected",
          n.dataset.key === JSON.stringify([m.archiveChain, m.entryIndex]),
        ),
      );
    const asset = {
      ...m,
      name: m.displayName || m.name,
      path: m.path || m.name,
    };
    const detailPromise = m.external
      ? Promise.resolve({})
      : ctx.invoke("studio_inspect_rpf_model", {
          archiveChain: m.archiveChain,
          entryIndex: m.entryIndex,
        });
    child = renderer({
      ...ctx,
      stage: viewport,
      asset,
      loadDetail: () => detailPromise,
      loadTexture: (key) =>
        ctx.invoke("studio_load_model_texture_vimg1", {
          archiveChain: m.archiveChain,
          entryIndex: m.entryIndex,
          textureKey: key,
        }),
      loadMesh: () =>
        ctx.invoke(
          m.external ? "load_mesh_vmesh1" : "studio_load_rpf_model_vmesh1",
          m.external
            ? { path: m.path }
            : { archiveChain: m.archiveChain, entryIndex: m.entryIndex },
        ),
    });
    const meshReady = child.ready;
    try {
      if (m.external) {
        ctx.inspect(
          m.name,
          {
            Source: "External file \u00b7 not a game entry",
            Format: m.name.split(".").pop(),
          },
          [["Export GLB", exportModel]],
        );
      } else {
        const d = await detailPromise;
        if (!life.alive || id !== loadSeq) return;
        ctx.inspect(
          d.name,
          {
            Archive: d.archiveLabel,
            Size: bytes(d.size),
            Vertices: d.vertexCount,
            Triangles: d.triangleCount,
            Bones: d.boneCount,
            Shaders: d.shaders,
            Textures: d.textureNames,
            "Bounds min": d.boundsMin,
            "Bounds max": d.boundsMax,
          },
          [
            ["Export GLB", exportModel],
            ["Replace with GLB", replaceModel],
            [
              "Stage .textures Sidecar",
              () =>
                stageSidecarQuick(ctx, {
                  modelRelPath: "stream/" + (d.name || m.name),
                  keys: collectModelTextureKeys(d),
                }),
            ],
          ],
        );
      }
      await meshReady;
      if (!life.alive || id !== loadSeq || m.external) return;
      const d = await detailPromise,
        rendererLife = child;
      const section = el("section", "parts-materials");
      section.append(el("h3", "", "Parts & Materials"));
      for (const part of d.submeshes || []) {
        const row = el("div", "material-part"),
          eye = button("Visible", () => {
            const visible = eye.getAttribute("aria-pressed") !== "true";
            eye.setAttribute("aria-pressed", String(visible));
            eye.textContent = visible ? "Visible" : "Hidden";
            rendererLife.setPartVisible(part.index, visible);
          });
        eye.setAttribute("aria-label", `Show ${part.name}`);
        eye.setAttribute("aria-pressed", "true");
        row.append(
          el("strong", "", part.name),
          eye,
          el(
            "small",
            "",
            `${part.shader || "Material"} | ${Number(part.triangleCount).toLocaleString()} tris`,
          ),
        );
        if (part.textureName || part.textureHash) {
          row.append(
            el("small", "muted", part.textureName || part.textureHash),
          );
          const status = el("small", "replacement-status");
          const pool = el("input"),
            key = el("input");
          pool.placeholder = "Target .ttpf pool path";
          pool.setAttribute("aria-label", `Texture pool for ${part.name}`);
          pool.value = part.poolPath || d.poolPath || "";
          key.placeholder = "0x + 16-digit texture key";
          key.setAttribute("aria-label", `Texture key for ${part.name}`);
          key.value = part.textureHash || "";
          const targets = el("div", "texture-target");
          targets.hidden = true;
          targets.append(pool, key);
          let pngPath;
          const stage = button("Stage Texture", () =>
            ctx.run(async () => {
              if (
                !pool.value.trim() ||
                !/^(?:0x)?[a-f0-9]{16}$/i.test(key.value.trim())
              ) {
                status.textContent =
                  "Enter a pool path and 16-digit key to stage.";
                return;
              }
              await ctx.invoke("studio_stage_texture_replace", {
                pngPath,
                format: "BC7",
                poolPath: pool.value.trim(),
                keyHex: key.value.trim(),
              });
              if (!life.alive || id !== loadSeq) return;
              await ctx.refreshStaged();
              status.textContent = "Live preview | replacement staged";
            }),
          );
          targets.append(stage);
          row.append(
            button("Replace Texture", () =>
              ctx.run(async () => {
                const path = await ctx.invoke("pick_file", {
                  title: "Replace diffuse texture",
                  extensions: ["png"],
                });
                if (!path || !life.alive || id !== loadSeq) return;
                const image = decodeImage(
                  await ctx.invoke("load_image_vimg1", { path, maxDim: 4096 }),
                );
                if (!life.alive || id !== loadSeq) return;
                rendererLife.replaceTexture(part.index, image);
                pngPath = path;
                targets.hidden = false;
                status.textContent = pool.value && key.value
                  ? "Live preview applied. Stage when ready."
                  : "Live preview applied. Enter the target pool and key to stage.";
              }),
            ),
            status,
            targets,
          );
        }
        section.append(row);
      }
      const inspector = document.querySelector("#inspector");
      inspector.insertBefore(
        section,
        inspector.querySelector(".inspector-facts"),
      );
    } catch (e) {
      if (life.alive && id === loadSeq) ctx.toast(String(e.message || e));
    } finally {
      loading.remove();
    }
  }
  function updateCategoryCounts(counts) {
    if (counts) ctx.state.modelCategoryCounts = counts;
    for (const pill of pills.querySelectorAll("button")) {
      const c = pill.dataset.category,
        count = ctx.state.modelCategoryCounts?.[c];
      pill.textContent = c[0].toUpperCase() + c.slice(1) +
        (count == null ? "" : " " + count.toLocaleString("en-US"));
    }
  }
  updateCategoryCounts();
  async function load() {
    const id = ++seq;
    try {
      const named =
        ["weapons", "peds"].includes(category) && namedToggle.value === "named";
      const pageRequest = ctx.invoke(
        named ? "studio_list_named_entities" : "studio_index_models",
        {
          category,
          query: search.value || null,
          offset,
          limit: 80,
          ...(named
            ? {}
            : {
                hideLodVariants: head.querySelector('[aria-label="Hide LODs"]')
                  .checked,
              }),
        },
      );
      const countsRequest = named && !ctx.state.modelCategoryCounts
        ? ctx.invoke("studio_index_models", { category: "all", offset: 0, limit: 1 })
            .then((page) => page.categoryCounts, () => null)
        : null;
      const [page, initialCounts] = await Promise.all([pageRequest, countsRequest]);
      if (!life.alive || id !== seq) return;
      updateCategoryCounts(page.categoryCounts ?? initialCounts);
      total = page.total;
      if (category === "all") ctx.state.modelCount = total;
      ctx.updateCounts();
      list.replaceChildren();
      for (const raw of page.items.filter(
        (m) =>
          named ||
          /^(zdr|zdd|zft)$/i.test(
            m.ext || (m.name || m.entryName || "").split(".").pop(),
          ),
      )) {
        const m = { ...raw, name: raw.name || raw.entryName };
        const row = button(
          "",
          () => {
            life.ready = select(m);
          },
          "model-row",
        );
        row.disabled = m.foundInGame === false;
        row.dataset.key = JSON.stringify([m.archiveChain, m.entryIndex]);
        row.classList.toggle("selected", !!selected && !selected.external &&
          row.dataset.key === JSON.stringify([selected.archiveChain, selected.entryIndex]));
        row.append(
          el("strong", "", m.displayName || m.name),
          el(
            "small",
            "",
            m.displayName
              ? `${m.model} · ${m.classLabel}${m.foundInGame === false ? " · No model found" : ""}`
              : m.archiveLabel || m.category,
          ),
        );
        list.append(row);
      }
      pager.replaceChildren();
      const prev = button("Prev", () => {
          offset = Math.max(0, offset - 80);
          life.ready = load();
        }),
        next = button("Next", () => {
          offset += 80;
          life.ready = load();
        });
      prev.disabled = offset === 0;
      next.disabled = offset + 80 >= total;
      pager.append(
        prev,
        el(
          "span",
          "",
          `${Math.floor(offset / 80) + 1} / ${Math.max(1, Math.ceil(total / 80))}`,
        ),
        next,
      );
      if (!page.items.length) {
        list.append(
          el(
            "p",
            "empty-catalog",
            page.indexing ? "Indexing models..." : "No matching models.",
          ),
        );
      }
      const first = page.items.find((m) => m.foundInGame !== false);
      if (!selected && first) await select(first);
    } catch (e) {
      if (life.alive && id === seq) {
        list.replaceChildren(el("p", "empty-catalog", String(e.message || e)));
      }
    }
  }
  search.oninput = () => {
    clearTimeout(timer);
    timer = setTimeout(() => {
      offset = 0;
      life.ready = load();
    }, 180);
  };
  life.add(() => {
    ++seq;
    ++loadSeq;
    clearTimeout(timer);
    child?.dispose();
  });
  life.ready = options.external
    ? select({
        external: true,
        path: options.external,
        name: basename(options.external),
      })
    : options.model
      ? Promise.all([select(options.model), load()])
      : load();
  return life;
}
