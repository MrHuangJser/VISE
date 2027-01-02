// SPDX-License-Identifier: MIT
import { el, button, scope, viewRoot, basename } from "./ui.js";
import { mount as viewer } from "./texture_view.js";
import { mount as mountAddons } from "./addons_view.js";
import { mount as mountSidecarPacker } from "./sidecar_packer.js";
export function mount(ctx, options = {}) {
  const root = viewRoot("textures"),
    life = scope(root),
    bar = el("div", "pool-bar"),
    pills = el("div", "filter-pills"),
    select = el("select"),
    host = el("div", "texture-host");
  select.setAttribute("aria-label", "Texture pool");
  let child, wizard, dictionaryLife, packerLife,
    category = "all",
    active =
      options.pool ||
      ctx.state.bootstrap.ttpfPools.find((p) => p.category === "ui") ||
      ctx.state.bootstrap.ttpfPools[0];
  const categories = [
    "All", "UI", "Vehicles", "Weapons", "Peds", "Props", "Terrain",
    "Interiors", "VFX", "Maps", "Lighting", "Graphics",
  ];
  function poolCategory(pool) {
    const folder = pool.path.match(/(?:^|[\\/])data[\\/]ttdb[\\/]([^\\/]+)[\\/]/i)?.[1].toLowerCase();
    return categories.some((name) => name.toLowerCase() === folder) ? folder : pool.category?.toLowerCase();
  }
  for (const c of categories) {
    if (c !== "All" && !ctx.state.bootstrap.ttpfPools.some((pool) => poolCategory(pool) === c.toLowerCase())) continue;
    const b = button(c, () => {
      category = c.toLowerCase();
      pills
        .querySelectorAll("button")
        .forEach((n) => n.classList.toggle("active", n === b));
      fill();
      if (select.value) {
        active = ctx.state.bootstrap.ttpfPools.find(
          (p) => p.path === select.value,
        );
        life.ready = open();
      } else {
        child?.dispose();
        host.replaceChildren(
          el("div", "empty", "No texture pools in this category."),
        );
        ctx.inspect(null);
      }
    });
    b.classList.toggle("active", c === "All");
    pills.append(b);
  }
  function fill() {
    select.replaceChildren();
    for (const pool of ctx.state.bootstrap.ttpfPools.filter(
      (p) => category === "all" || poolCategory(p) === category,
    )) {
      const o = el(
        "option",
        "",
        `${pool.name} (${(pool.textureCount || 0).toLocaleString()})`,
      );
      o.value = pool.path;
      select.append(o);
    }
    if (active) select.value = active.path;
    if (!select.value && select.options.length) select.selectedIndex = 0;
  }
  function openPacker(packerOpts = {}) {
    child?.dispose();
    wizard?.unmount();
    wizard = null;
    dictionaryLife?.dispose();
    dictionaryLife = null;
    packerLife?.unmount();
    ctx.inspect(null);
    tools.hidden = bar.hidden = true;
    const back = () => {
      packerLife?.unmount();
      packerLife = null;
      tools.hidden = bar.hidden = false;
      life.ready = open();
    };
    packerLife = mountSidecarPacker(host, ctx, { ...packerOpts, back });
    life.ready = packerLife.ready;
  }
  const tools = el("div", "toolbar");
  tools.append(
    button("Add-on Wizards", () => {
      child?.dispose();
      dictionaryLife?.dispose();
      packerLife?.unmount();
      packerLife = null;
      ctx.inspect(null);
      tools.hidden = bar.hidden = true;
      const back = () => {
        wizard?.unmount();
        wizard = null;
        tools.hidden = bar.hidden = false;
        life.ready = open();
      };
      wizard = mountAddons(host, ctx, { back });
      life.ready = wizard.ready;
    }),
    button("Browse .ztd Dictionaries", () => {
      child?.dispose();
      packerLife?.unmount();
      packerLife = null;
      ctx.inspect(null);
      tools.hidden = bar.hidden = true;
      dictionaryLife = dictionaries(host, ctx, (asset, stage) => open(asset, stage), () => {
        dictionaryLife?.dispose();
        dictionaryLife = null;
        tools.hidden = bar.hidden = false;
        life.ready = open();
      }, () => child?.dispose());
      life.ready = dictionaryLife.ready;
    }),
    button("DDS → DGTEX", () => openPacker({ initialTab: "dds" })),
    button(".textures Sidecar", () => openPacker({ initialTab: "sidecar" })),
  );
  bar.append(
    pills,
    select,
    button("Open Local .dgtex/.dds/.png", () =>
      ctx.run(async () => {
        const path = await ctx.invoke("pick_file", {
          title: "Open local texture",
          extensions: ["dgtex", "dds", "png"],
        });
        if (path) life.ready = open({ path, name: basename(path) });
      }),
    ),
  );
  root.append(tools, bar, host);
  ctx.stage.append(root);
  async function open(local, stage = host) {
    child?.dispose();
    stage.replaceChildren();
    ctx.inspect(null);
    const asset = local || active;
    if (!asset) {
      stage.append(
        el("div", "empty", "Choose a game folder to browse texture pools."),
      );
      return;
    }
    child = viewer({
      ...ctx,
      asset,
      stage,
      texture: (d) => {
        if (!life.alive) return;
        if (!d) {
          ctx.inspect(null);
          return;
        }
        ctx.inspect(
          d.keyHex || d.name || asset.name,
          {
            [asset.dictionary ? "Dictionary" : "Source"]: asset.name,
            Dimensions: `${d.width} \u00d7 ${d.height}`,
            Format: d.formatName || d.format,
            Mips: d.mipCount,
            ...(d.keyHex ? { Key: d.keyHex } : {}),
          },
        );
      },
    });
    await child.ready;
  }
  select.onchange = () => {
    active = ctx.state.bootstrap.ttpfPools.find((p) => p.path === select.value);
    life.ready = open();
  };
  fill();
  life.add(() => {
    child?.dispose();
    wizard?.unmount();
    dictionaryLife?.dispose();
    packerLife?.unmount();
  });
  if (options.packer) openPacker(options.packer);
  else life.ready = open();
  return life;
}

function dictionaries(host, ctx, open, back, closeViewer) {
  const root = el("div", "view");
  const life = scope(root);
  const toolbar = el("div", "toolbar");
  const content = el("div", "texture-host pane-scroll");
  let chain = [];
  let sequence = 0;
  let active = null;
  function paintToolbar() {
    toolbar.replaceChildren(button("Back to texture pools", back));
    if (!chain.length) return;
    toolbar.append(button("All archives", () => browse([])));
    chain.forEach((part, index) => {
      toolbar.append(button(basename(part), () => browse(chain.slice(0, index + 1))));
    });
    if (active) toolbar.append(el("strong", "", active.name));
  }
  function browse(next) {
    chain = next;
    active = null;
    closeViewer();
    ctx.inspect(null);
    paintToolbar();
    const request = ++sequence;
    content.replaceChildren(el("p", "muted", "Loading archive…"));
    life.ready = (async () => {
      try {
        const entries = next.length
          ? (await ctx.invoke("studio_rpf_tree", {
              archiveChain: next, query: null, filterKind: null,
            })).entries
          : ctx.state.bootstrap.rpfArchives.map((entry) => ({ ...entry, isArchive: true }));
        if (!life.alive || request !== sequence) return;
        const list = el("div", "dictionary-list");
        for (const entry of entries) {
          if (entry.isArchive) {
            list.append(button(entry.name, () => browse([...next, entry.path || entry.name || "#" + entry.entryIndex])));
          } else if (entry.ext.toLowerCase() === "ztd") {
            list.append(button(entry.name, () => {
              active = entry;
              paintToolbar();
              life.ready = open({
                name: entry.name, path: entry.name,
                dictionary: { archiveChain: next, entryIndex: entry.entryIndex },
              }, content);
            }));
          }
        }
        content.replaceChildren(list);
        if (!list.childElementCount) content.append(el("p", "muted", "No dictionaries or nested archives here."));
      } catch (error) {
        if (life.alive && request === sequence) {
          content.replaceChildren(el("p", "notice error", String(error.message || error)));
        }
      }
    })();
  }
  root.append(toolbar, content);
  host.replaceChildren(root);
  life.add(closeViewer);
  browse([]);
  return life;
}
