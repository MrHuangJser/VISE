// SPDX-License-Identifier: MIT
import { el, button, scope, viewRoot } from "./ui.js";
import { decodeImage } from "./binary.js";
import { mount as renderer } from "./model_view.js";
import { fieldsEditor, guide } from "./config_view.js";
import { collectModelTextureKeys, stageSidecarQuick } from "./sidecar_packer.js";
export function mount(ctx) {
  const root = viewRoot("vehicles"),
    life = scope(root),
    rail = el("section", "catalog"),
    head = el("div", "catalog-head"),
    search = el("input"),
    pills = el("div", "filter-pills"),
    classes = el("select"),
    list = el("div", "model-list pane-scroll"),
    pager = el("div", "catalog-pager"),
    viewport = el("div", "model-viewport");
  search.placeholder = "Comet, Banshee, comet7…";
  search.setAttribute("aria-label", "Search vehicles");
  classes.setAttribute("aria-label", "Vehicle class");
  for (const c of ["All", "Vehicles", "Weapons", "Peds", "Props", "World"]) {
    const key = c.toLowerCase();
    const b = button(c, () => {
      if (key !== "vehicles") ctx.show("models", { category: key });
    });
    b.dataset.category = key;
    b.classList.toggle("active", key === "vehicles");
    pills.append(b);
  }
  head.append(
    el("div", "eyebrow", "3D MODELS · VEHICLES"),
    el("h2", "", "Vehicle workbench"),
    search,
    pills,
    classes,
  );
  rail.append(head, list, pager);
  const loading = el("div", "viewport-loading");
  loading.hidden = true;
  loading.setAttribute("role", "status");
  viewport.append(loading);
  root.append(rail, viewport);
  ctx.stage.append(root);
  let child,
    renderedTarget,
    selected,
    work,
    detail,
    socket = null,
    part = null,
    partPayload = null,
    isolated = false,
    tab = "Parts",
    offset = 0,
    seq = 0,
    loadSeq = 0,
    overlaySeq = 0,
    timer,
    previewTimer,
    glbPath = "",
    fit = true,
    scale = 1,
    translation = [0, 0, 0],
    rotation = [0, 0, 0],
    previewReady = false;
  const args = (a = selected) => ({
    archiveChain: a.archiveChain,
    entryIndex: a.entryIndex,
  });
  const target = () => part || selected;
  const exportMesh = async (a = target()) => {
    const r = await ctx.invoke("studio_export_rpf_model_glb", {
      ...args(a),
      outPath: null,
    });
    ctx.toast(r.saved ? "Saved: " + r.path : "Export canceled");
  };
  const inspector = document.querySelector("#inspector");
  function renderInspector() {
    if (!life.alive || !work) return;
    inspector.hidden = false;
    inspector.replaceChildren(
      el("div", "eyebrow", work.classLabel),
      el("h2", "inspector-name", work.displayName),
    );
    const tabs = el("div", "workbench-tabs"),
      body = el("div", "workbench-panel");
    for (const name of ["Parts", "Config", "Replace", "Info"]) {
      const b = button(name, () => {
        tab = name;
        renderInspector();
      });
      b.setAttribute("role", "tab");
      b.setAttribute("aria-selected", String(tab === name));
      tabs.append(b);
    }
    inspector.append(tabs, body);
    if (tab === "Parts") {
      body.append(el("h3", "", "Submeshes"));
      for (const sub of detail.submeshes || []) {
        const row = el("section", "part-card"),
          visible = el("input");
        visible.type = "checkbox";
        visible.checked = sub.visible !== false;
        visible.setAttribute("aria-label", "Visible " + sub.name);
        visible.onchange = () => {
          sub.visible = visible.checked;
          child.setPartVisible(sub.index, visible.checked);
        };
        const label = el("label");
        label.append(visible, document.createTextNode(sub.name));
        const textureTarget = el("div", "texture-target"),
          textureStatus = el("small", "replacement-status"),
          pool = el("input"),
          key = el("input");
        let pngPath;
        textureTarget.hidden = true;
        pool.placeholder = "Target .ttpf pool";
        pool.setAttribute("aria-label", "Texture pool for " + sub.name);
        pool.value = sub.poolPath || detail.poolPath || "";
        key.placeholder = "16-digit texture key";
        key.setAttribute("aria-label", "Texture key for " + sub.name);
        key.value = sub.textureHash || "";
        const stageTexture = button("Stage Texture", () =>
          ctx.run(async () => {
            if (
              !pngPath ||
              !pool.value.trim() ||
              !/^(?:0x)?[a-f0-9]{16}$/i.test(key.value.trim())
            ) {
              textureStatus.textContent =
                "Enter a texture pool and 16-digit key to stage.";
              return;
            }
            await ctx.invoke("studio_stage_texture_replace", {
              pngPath,
              format: "BC7",
              poolPath: pool.value.trim(),
              keyHex: key.value.trim(),
            });
            if (!life.alive) return;
            await ctx.refreshStaged();
            textureStatus.textContent = "Texture replacement staged.";
          }),
        );
        textureTarget.append(pool, key, stageTexture);
        row.append(
          label,
          button("Replace Texture", () =>
            ctx.run(async () => {
              const selectionId = loadSeq;
              const path = await ctx.invoke("pick_file", {
                title: "Replace diffuse texture",
                extensions: ["png"],
              });
              if (!path || !life.alive || selectionId !== loadSeq) return;
              const image = decodeImage(
                await ctx.invoke("load_image_vimg1", { path, maxDim: 4096 }),
              );
              if (life.alive && selectionId === loadSeq) {
                child.replaceTexture(sub.index, image);
                pngPath = path;
                textureTarget.hidden = false;
                textureStatus.textContent =
                  "Live preview applied. Stage when ready.";
              }
            }),
          ),
        );
        row.append(textureStatus, textureTarget);
        body.append(row);
      }
      const sidecarRow = el("div", "replace-actions");
      sidecarRow.style.position = "static";
      sidecarRow.style.marginTop = "8px";
      sidecarRow.style.marginBottom = "12px";
      const sidecarStatus = el("small", "replacement-status");
      const sidecarKeys = collectModelTextureKeys(detail);
      const sidecarBtn = button("Stage .textures Sidecar", () =>
        ctx.run(async () => {
          const modelName = work.entryName || `${work.model}.zft`;
          const res = await stageSidecarQuick(ctx, {
            modelRelPath: `stream/${modelName}`,
            keys: collectModelTextureKeys(detail),
          });
          if (life.alive && res?.staged) {
            sidecarStatus.textContent = `Staged ${modelName}.textures (${res.count} keys).`;
          }
        }),
      );
      sidecarBtn.title = sidecarKeys.length
        ? `Stage ${sidecarKeys.length} submesh texture key(s) into #784 .textures sidecar`
        : "Open .textures Sidecar packer for this vehicle";
      sidecarRow.append(sidecarBtn, sidecarStatus);
      body.append(sidecarRow);
      body.append(el("h3", "", `Attached Mod Parts (${work.parts.length})`));
      if (!work.parts.length)
        body.append(
          el(
            "p",
            "muted",
            "No separate mod parts found. Submeshes and bone sockets remain available.",
          ),
        );
      const partsHost = el("div");
      const paintParts = (q = "") => {
        partsHost.replaceChildren();
        const needle = q.trim().toLowerCase();
        for (const p of work.parts.filter(
          (p) =>
            !needle ||
            p.label.toLowerCase().includes(needle) ||
            (p.attachBone || "").toLowerCase().includes(needle),
        )) {
          const b = button(
            p.label,
            () =>
              ctx.run(async () => {
                const id = ++overlaySeq;
                part = p;
                isolated = false;
                glbPath = "";
                previewReady = false;
                const payload = await ctx.invoke(
                  "studio_load_rpf_model_vmesh1",
                  args(p),
                );
                if (!life.alive || id !== overlaySeq) return;
                partPayload = payload;
                if (renderedTarget !== selected) await loadRenderer(selected);
                if (!life.alive || id !== overlaySeq) return;
                child.setOverlayMesh(payload, {
                  mode: "attach",
                  offset: p.attachPos,
                  isolate: false,
                });
                renderInspector();
              }),
            "model-row",
          );
          b.classList.toggle("selected", p === part);
          b.title = p.attachBone;
          partsHost.append(b);
        }
      };
      if (work.parts.length > 8) {
        const partFilter = el("input");
        partFilter.placeholder = "Filter mod parts (spoiler, bumper, bonnet…)";
        partFilter.setAttribute("aria-label", "Filter mod parts");
        partFilter.oninput = () => paintParts(partFilter.value);
        body.append(partFilter);
      }
      paintParts();
      body.append(partsHost);
      if (part && partPayload) {
        const isolate = el("input");
        isolate.type = "checkbox";
        isolate.checked = isolated;
        isolate.setAttribute("aria-label", "Isolate Part");
        isolate.onchange = () => {
          isolated = isolate.checked;
          child.setOverlayMesh(partPayload, {
            mode: "attach",
            offset: part.attachPos,
            isolate: isolated,
          });
        };
        const label = el("label", "check-row");
        label.append(isolate, document.createTextNode("Isolate Part"));
        body.append(
          label,
          button("Export Part GLB", () => ctx.run(() => exportMesh(part))),
          button("Replace Part GLB", () => {
            tab = "Replace";
            renderInspector();
          }),
          button("Clear Part Preview", () => {
            ++overlaySeq;
            part = null;
            partPayload = null;
            child.clearOverlayMesh();
            if (renderedTarget !== selected)
              ctx.run(() => loadRenderer(selected));
            renderInspector();
          }),
        );
      }
      body.append(el("h3", "", "Bone Sockets"));
      const filter = el("input"),
        bones = el("div");
      filter.placeholder = "Find a socket";
      filter.setAttribute("aria-label", "Search bone sockets");
      bones.setAttribute("role", "group");
      bones.setAttribute("aria-label", "Bone sockets");
      const paint = () => {
        bones.replaceChildren();
        for (const b of work.bones.filter((b) =>
          b.name.toLowerCase().includes(filter.value.toLowerCase()),
        )) {
          const row = button(b.name, () => {
            socket = b.index;
            child.highlightBone(socket);
            for (const item of bones.children) {
              item.classList.toggle("active", item === row);
              item.setAttribute("aria-pressed", String(item === row));
            }
          }, "model-row socket-row");
          row.classList.toggle("active", socket === b.index);
          row.setAttribute("aria-pressed", String(socket === b.index));
          bones.append(row);
        }
      };
      filter.oninput = paint;
      paint();
      body.append(filter, bones);
    } else if (tab === "Config") {
      if (!work.configs.length)
        body.append(
          el(
            "p",
            "muted",
            "No linked configuration found. Explore Game Configs in Archives.",
          ),
        );
      for (const config of work.configs) {
        const fields = fieldsEditor(config.fields),
          status = el("p", "inline-feedback");
        body.append(
          guide(config),
          fields.root,
          button(
            "Stage Config Edit",
            () =>
              ctx.run(async () => {
                const updates = fields.dirtyUpdates();
                if (!updates.length) {
                  status.textContent =
                    "Modify at least one field before staging.";
                  return ctx.toast("No modified fields to stage.");
                }
                if (!fields.valid(true))
                  return ctx.toast("Check modified parameter ranges.");
                await ctx.invoke("studio_apply_config_fields", {
                  ...args(config),
                  itemKey: config.entryKey,
                  updates,
                  stage: true,
                });
                await ctx.refreshStaged();
                status.textContent = "Config edit staged.";
              }),
            "accent",
          ),
          button("Reset to Stock", () => {
            fields.reset();
            status.textContent = "Reverted fields to stock values.";
          }),
          button("Open Raw XML", () =>
            ctx.show("archives", {
              archiveChain: config.archiveChain,
              entry: {
                name: config.fileName,
                ext: "meta",
                entryIndex: config.entryIndex,
              },
              tab: "xml",
            }),
          ),
          status,
        );
      }
    } else if (tab === "Replace") {
      body.append(
        el("h3", "", "Fit your replacement"),
        el(
          "p",
          "muted",
          "Choose a mesh, align it against the ghost donor, then stage the exact fit.",
        ),
      );
      const selector = el("select");
      selector.setAttribute("aria-label", "Replacement target");
      for (const p of [null, ...work.parts]) {
        const o = el("option", "", p ? p.label : "Whole Vehicle");
        o.value = p?.id || "";
        selector.append(o);
      }
      selector.value = part?.id || "";
      selector.onchange = () => {
        ++overlaySeq;
        part = work.parts.find((p) => p.id === selector.value) || null;
        glbPath = "";
        previewReady = false;
        child.clearOverlayMesh();
        if (renderedTarget !== selected) ctx.run(() => loadRenderer(selected));
        renderInspector();
      };
      body.append(selector);
      const source = el("small", "muted", glbPath || "No replacement selected");
      body.append(
        button("Choose .glb / .obj", () =>
          ctx.run(async () => {
            const selectionId = loadSeq;
            const path = await ctx.invoke("pick_file", {
              title: "Align replacement mesh",
              extensions: ["glb", "obj"],
            });
            if (!path || !life.alive || selectionId !== loadSeq || !source.isConnected) return;
            glbPath = path;
            source.textContent = path;
            schedulePreview(transform.valid());
          }),
        ),
        source,
      );
      const auto = el("input");
      auto.type = "checkbox";
      auto.checked = fit;
      auto.setAttribute("aria-label", "Auto-Fit to Donor");
      auto.onchange = () => {
        fit = auto.checked;
        schedulePreview(transform.valid());
      };
      const label = el("label", "check-row");
      label.append(auto, document.createTextNode("Auto-Fit to Donor"));
      body.append(label);
      const transform = fieldsEditor(
        [
          {
            key: "scale",
            label: "Scale",
            group: "Alignment",
            kind: "float",
            value: scale,
            min: 0.01,
            max: 10,
            step: 0.01,
            description: "Uniform size after auto-fit.",
          },
          ...["X", "Y", "Z"].map((axis, i) => ({
            key: "offset" + i,
            label: "Offset " + axis,
            group: "Position",
            kind: "float",
            value: translation[i],
            min: -20,
            max: 20,
            step: 0.01,
            description: "Translation in donor model units.",
          })),
          ...["X", "Y", "Z"].map((axis, i) => ({
            key: "rotate" + i,
            label: "Rotate " + axis,
            group: "Rotation",
            kind: "float",
            value: rotation[i],
            min: -180,
            max: 180,
            step: 1,
            description: "Euler rotation in degrees.",
          })),
        ],
        () => {
          if (!transform.valid()) {
            schedulePreview(false);
            return;
          }
          for (const u of transform.updates()) {
            if (u.key === "scale") scale = u.value;
            else if (u.key.startsWith("offset"))
              translation[+u.key.slice(-1)] = u.value;
            else rotation[+u.key.slice(-1)] = u.value;
          }
          schedulePreview();
        },
      );
      body.append(transform.root);
      const stage = button(
        "Stage Aligned Replacement",
        () =>
          ctx.run(async () => {
            if (!previewReady || !transform.valid()) return;
            await ctx.invoke("studio_stage_model_replace_aligned", {
              ...args(target()),
              ...alignment(),
            });
            if (!life.alive) return;
            await ctx.refreshStaged();
            ctx.toast("Aligned replacement staged");
          }),
        "accent",
      );
      stage.disabled = !previewReady;
      const replaceActions = el("div", "replace-actions");
      replaceActions.append(
        stage,
        button("Reset Transform", () => {
          scale = 1;
          translation = [0, 0, 0];
          rotation = [0, 0, 0];
          renderInspector();
          schedulePreview();
        }),
        button("Cancel Preview", () => {
          ++overlaySeq;
          clearTimeout(previewTimer);
          child.clearOverlayMesh();
          glbPath = "";
          previewReady = false;
          if (renderedTarget !== selected)
            ctx.run(() => loadRenderer(selected));
          renderInspector();
        }),
      );
      body.append(replaceActions);
    } else {
      for (const [k, v] of Object.entries({
        Archive: work.archiveLabel,
        Entry: work.entryName,
        Vertices: detail.vertexCount,
        Triangles: detail.triangleCount,
        Bones: detail.boneCount,
        Bounds: [detail.boundsMin, detail.boundsMax]
          .map((a) => a?.join(", "))
          .join(" to "),
      }))
        body.append(el("h3", "", k), el("p", "muted", v));
      body.append(
        button(
          "Export GLB",
          () => ctx.run(() => exportMesh(selected)),
          "accent",
        ),
      );
    }
  }
  function alignment() {
    return {
      glbPath,
      autoFit: fit,
      scale: [scale, scale, scale],
      offset: [...translation],
      rotationDeg: [...rotation],
    };
  }
  async function previewMesh() {
    clearTimeout(previewTimer);
    const id = ++overlaySeq;
    previewReady = false;
    const a = target(),
      donor = part
        ? await ctx.invoke("studio_load_rpf_model_vmesh1", args(a))
        : null;
    const payload = await ctx.invoke("studio_preview_glb_vmesh1", {
      ...alignment(),
      donorArchiveChain: a.archiveChain,
      donorEntryIndex: a.entryIndex,
    });
    if (!life.alive || id !== overlaySeq) return;
    // A part replacement uses its own donor geometry and coordinate space.
    if (part && renderedTarget !== part) {
      await loadRenderer(a, donor);
      if (!life.alive || id !== overlaySeq) return;
    }
    if (!part && renderedTarget !== selected) await loadRenderer(selected);
    if (!life.alive || id !== overlaySeq) return;
    child.setOverlayMesh(payload, { mode: "ghost" });
    previewReady = true;
  }
  function schedulePreview(valid = true) {
    ++overlaySeq;
    clearTimeout(previewTimer);
    previewReady = false;
    const b = [...inspector.querySelectorAll("button")].find(
      (b) => b.textContent === "Stage Aligned Replacement",
    );
    if (b) b.disabled = true;
    if (glbPath && valid)
      previewTimer = setTimeout(
        () =>
          ctx.run(async () => {
            await previewMesh();
            const b = [...inspector.querySelectorAll("button")].find(
              (b) => b.textContent === "Stage Aligned Replacement",
            );
            if (b) b.disabled = !previewReady;
          }),
        180,
      );
  }
  async function loadRenderer(a, payload) {
    if (!life.alive) return;
    renderedTarget = a;
    child?.dispose();
    child = renderer({
      ...ctx,
      stage: viewport,
      asset: { ...a, name: a.displayName || a.name || a.entryName },
      loadMesh: () =>
        payload || ctx.invoke("studio_load_rpf_model_vmesh1", args(a)),
      loadDetail: () => a === selected
        ? { ...detail, bones: work.bones }
        : ctx.invoke("studio_inspect_rpf_model", args(a)),
      loadTexture: (textureKey) =>
        ctx.invoke("studio_load_model_texture_vimg1", {
          ...args(a),
          textureKey,
        }),
    });
    await child.ready;
  }
  async function select(a) {
    clearTimeout(previewTimer);
    const id = ++loadSeq;
    ++overlaySeq;
    selected = a;
    socket = null;
    child?.dispose();
    child = renderedTarget = null;
    part = null;
    partPayload = null;
    glbPath = "";
    previewReady = false;
    fit = true;
    scale = 1;
    translation = [0, 0, 0];
    rotation = [0, 0, 0];
    list
      .querySelectorAll(".model-row")
      .forEach((r) => r.classList.toggle("selected", r.dataset.model === a.model));
    loading.textContent = `Loading ${a.displayName || a.model}…`;
    loading.hidden = false;
    ctx.inspect(null);
    try {
      const [w, d] = await Promise.all([
        ctx.invoke("studio_inspect_vehicle_workbench", { model: a.model }),
        ctx.invoke("studio_inspect_rpf_model", args(a)),
      ]);
      if (!life.alive || id !== loadSeq) return;
      work = w;
      detail = d;
      await loadRenderer(a);
      if (life.alive && id === loadSeq) renderInspector();
    } catch (error) {
      if (life.alive && id === loadSeq) throw error;
    } finally {
      if (id === loadSeq) loading.hidden = true;
    }
  }
  async function load() {
    const id = ++seq;
    if (!list.childElementCount) {
      list.replaceChildren(
        el("p", "empty-catalog", "Indexing GTA VI vehicles…"),
      );
    }
    const page = await ctx.invoke("studio_list_vehicles", {
      classId: classes.value || null,
      query: search.value || null,
      offset,
      limit: 80,
    });
    if (!life.alive || id !== seq) return;
    const value = classes.value;
    classes.replaceChildren();
    for (const c of page.classes) {
      const o = el("option", "", `${c.label} (${c.count})`);
      o.value = c.id;
      classes.append(o);
    }
    classes.value = value || "all";
    list.replaceChildren();
    for (const a of [...page.items].sort(
      (a, b) =>
        Number(b.foundInGame) - Number(a.foundInGame) ||
        a.displayName.localeCompare(b.displayName),
    )) {
      const row = button(
        "",
        () => {
          life.ready = ctx.run(() => select(a));
        },
        "model-row",
      );
      row.disabled = !a.foundInGame;
      row.dataset.model = a.model;
      row.classList.toggle("selected", selected?.model === a.model);
      row.append(
        el("strong", "", a.displayName),
        el(
          "small",
          "",
          `${a.model} · ${a.classLabel}${a.modPartCount ? " · " + a.modPartCount + " parts" : ""}${!a.foundInGame ? " · Not installed" : ""}`,
        ),
      );
      list.append(row);
    }
    if (!page.items.length)
      list.append(el("p", "muted", "No matching vehicles."));
    pager.replaceChildren();
    const prev = button("Prev", () => {
        offset = Math.max(0, offset - 80);
        life.ready = ctx.run(load);
      }),
      next = button("Next", () => {
        offset += 80;
        life.ready = ctx.run(load);
      });
    prev.disabled = !offset;
    next.disabled = offset + 80 >= page.total;
    pager.append(prev, el("span", "", `${page.total} vehicles`), next);
    if (!selected) {
      const first = page.items.find((a) => a.foundInGame);
      if (first) await select(first);
    }
  }
  search.oninput = () => {
    clearTimeout(timer);
    timer = setTimeout(() => {
      offset = 0;
      life.ready = ctx.run(load);
    }, 180);
  };
  classes.onchange = () => {
    offset = 0;
    life.ready = ctx.run(load);
  };
  life.add(() => {
    ++seq;
    ++loadSeq;
    ++overlaySeq;
    clearTimeout(timer);
    clearTimeout(previewTimer);
    child?.dispose();
  });
  life.ready = ctx.run(load);
  life.renderer = () => child;
  return life;
}
