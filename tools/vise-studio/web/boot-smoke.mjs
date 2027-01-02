// SPDX-License-Identifier: MIT
// Dependency-free headless Edge/Chromium smoke and screenshot suite.
import { createServer } from "node:http";
import { readFile, writeFile, mkdir, rm } from "node:fs/promises";
import { existsSync } from "node:fs";
import { spawn } from "node:child_process";
import { fileURLToPath } from "node:url";
import path from "node:path";
import assert from "node:assert/strict";
const web = fileURLToPath(new URL(".", import.meta.url));
const executable =
  process.env.CHROME_PATH ||
  [
    "C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe",
    "C:/Program Files/Microsoft/Edge/Application/msedge.exe",
    "/usr/bin/chromium",
    "/usr/bin/google-chrome",
  ].find(existsSync);
assert(executable, "Set CHROME_PATH to an Edge/Chromium executable.");
const artifacts = path.join(web, "artifacts");
await mkdir(artifacts, { recursive: true });
const profile = path.join(web, `.smoke-profile-${process.pid}`);
await mkdir(profile);
const types = {
  ".html": "text/html",
  ".js": "text/javascript",
  ".css": "text/css",
  ".woff2": "font/woff2",
};
const server = createServer(async (req, res) => {
  try {
    const requested = decodeURIComponent(
      new URL(req.url, "http://localhost").pathname,
    );
    const filename = path.resolve(
      web,
      "." + (requested === "/" ? "/index.html" : requested),
    );
    if (!filename.startsWith(web)) {
      res.writeHead(403);
      res.end();
      return;
    }
    const data = await readFile(filename);
    res.writeHead(200, {
      "Content-Type":
        types[path.extname(filename)] || "application/octet-stream",
    });
    res.end(data);
  } catch {
    res.writeHead(404);
    res.end();
  }
});
await new Promise((r) => server.listen(0, "127.0.0.1", r));
const origin = `http://127.0.0.1:${server.address().port}`;
const child = spawn(
  executable,
  [
    "--headless=new",
    "--no-first-run",
    "--no-default-browser-check",
    "--remote-debugging-port=0",
    `--user-data-dir=${profile}`,
    "--use-angle=swiftshader",
    "--enable-unsafe-swiftshader",
    "about:blank",
  ],
  { windowsHide: true, stdio: "ignore" },
);
let socket,
  id = 0,
  pending = new Map(),
  errors = [],
  graphicsLogs = [],
  checks = 0;
const pause = (ms) => new Promise((r) => setTimeout(r, ms));
function check(value, message) {
  assert(value, message);
  checks++;
}
async function send(method, params = {}) {
  const n = ++id;
  return new Promise((resolve, reject) => {
    pending.set(n, { resolve, reject });
    socket.send(JSON.stringify({ id: n, method, params }));
  });
}
async function evaluate(expression) {
  const r = await send("Runtime.evaluate", {
    expression,
    awaitPromise: true,
    returnByValue: true,
    userGesture: true,
  });
  if (r.exceptionDetails)
    throw new Error(
      r.exceptionDetails.exception?.description || r.exceptionDetails.text,
    );
  return r.result.value;
}
async function until(expression) {
  for (let i = 0; i < 150; i++) {
    if (await evaluate(expression)) return;
    await pause(80);
  }
  throw new Error("Timed out: " + expression);
}
async function screenshot(name) {
  await pause(220);
  const r = await send("Page.captureScreenshot", {
    format: "png",
    captureBeyondViewport: false,
  });
  await writeFile(
    path.join(artifacts, name + ".png"),
    Buffer.from(r.data, "base64"),
  );
}
async function settled() {
  await evaluate(
    "(async()=>{await window.__VISE_STUDIO__.current?.ready;await new Promise(r=>requestAnimationFrame(()=>requestAnimationFrame(r)));})()",
  );
}
try {
  let port;
  for (let i = 0; i < 150; i++) {
    try {
      port = Number(
        (
          await readFile(path.join(profile, "DevToolsActivePort"), "utf8")
        ).split("\n")[0],
      );
      if (port) break;
    } catch {}
    await pause(80);
  }
  assert(port, "Headless Edge did not start");
  const targets = await (
    await fetch(`http://127.0.0.1:${port}/json/list`)
  ).json();
  socket = new WebSocket(
    targets.find((t) => t.type === "page").webSocketDebuggerUrl,
  );
  await new Promise((resolve, reject) => {
    socket.onopen = resolve;
    socket.onerror = reject;
  });
  socket.onmessage = (event) => {
    const msg = JSON.parse(event.data);
    if (msg.id) {
      const p = pending.get(msg.id);
      pending.delete(msg.id);
      msg.error
        ? p?.reject(new Error(msg.error.message))
        : p?.resolve(msg.result);
    }
    if (msg.method === "Log.entryAdded")
      graphicsLogs.push(msg.params.entry.text);
    if (msg.method === "Runtime.exceptionThrown")
      errors.push(
        msg.params.exceptionDetails.exception?.description ||
          msg.params.exceptionDetails.text,
      );
  };
  await send("Runtime.enable");
  await send("Log.enable");
  await send("Page.enable");
  await send("Emulation.setDeviceMetricsOverride", {
    width: 1280,
    height: 720,
    deviceScaleFactor: 1,
    mobile: false,
  });
  await send("Page.navigate", { url: origin + "/?demo=1" });
  await until(
    "!!window.__VISE_STUDIO__?.current && !window.__VISE_STUDIO__.state.booting",
  );
  check(
    await evaluate('window.__VISE_STUDIO__.state.view==="home"'),
    "Initial launch defaults to Home before navigation",
  );
  const show = async (view, options = {}) => {
    await evaluate(
      `window.__VISE_STUDIO__.show(${JSON.stringify(view)},${JSON.stringify(options)})`,
    );
    await settled();
  };
  const click = async (text) => {
    await evaluate(
      `(()=>{const b=[...document.querySelectorAll('#stage button')].find(b=>b.textContent===${JSON.stringify(text)});if(!b)throw Error('Missing button: '+${JSON.stringify(text)});b.click();})()`,
    );
    await pause(80);
    await settled();
  };
  const banned =
    /amd_fidelityfx_loader_xbox|Bink2Scarlett|concrt140|gameos\.xvd|libHttpClient\.GDK|\.dll\b/i;
  const inspectorClick = async (text) => {
    await evaluate(
      `(()=>{const b=[...document.querySelectorAll('#inspector button')].find(b=>b.textContent===${JSON.stringify(text)});if(!b)throw Error('Missing inspector button '+${JSON.stringify(text)});b.click();})()`,
    );
    await pause(100);
    await settled();
  };
  const change = async (selector, value, event = "input") => {
    await evaluate(
      `(()=>{const n=document.querySelector(${JSON.stringify(selector)});if(!n)throw Error('Missing '+${JSON.stringify(selector)});n.value=${JSON.stringify(value)};n.dispatchEvent(new Event(${JSON.stringify(event)},{bubbles:true}));})()`,
    );
    await pause(260);
    await settled();
  };
  const bounds = async (label) => {
    await pause(220);
    check(
      await evaluate(
        `document.documentElement.scrollWidth===innerWidth && document.body.scrollWidth===innerWidth`,
      ),
      label + " no horizontal scrollbar",
    );
    check(
      await evaluate(
        `(()=>{const selectors=['#rail','#stage','#inspector','.catalog','.model-viewport','.anim-center','.anim-toolbar','.graph-stage','.config-visual'];return selectors.flatMap(s=>[...document.querySelectorAll(s)]).filter(n=>n.getClientRects().length).every(n=>{const r=n.getBoundingClientRect();return r.left>=-.1&&r.right<=innerWidth+.1&&r.top>=-.1&&r.bottom<=innerHeight+.1;});})()`,
      ),
      label + " panel bounds",
    );
    check(
      await evaluate(
        `(()=>{const controls=[...document.querySelectorAll('#stage button,#stage input,#stage select,#inspector button,#inspector input,#inspector select')].filter(n=>n.getClientRects().length&&!n.closest('.graph-world'));return controls.every(n=>{const r=n.getBoundingClientRect(),p=n.closest('#inspector')||document.querySelector('#stage'),b=p.getBoundingClientRect();return r.left>=b.left-.1&&r.right<=b.right+.1;});})()`,
      ),
      label + " control bounds",
    );
    check(
      await evaluate(
        `['.config-visual','.workbench-panel','.anim-library','.clip-drawer','.fk-center','.fk-luau','.fk-bones'].flatMap(s=>[...document.querySelectorAll(s)]).filter(n=>n.getClientRects().length).every(n=>n.scrollWidth<=n.clientWidth+1)`,
      ),
      label + " no inner horizontal scrollbar",
    );
    check(
      await evaluate(
        `!document.querySelector('#gl') || document.querySelector('#gl').getContext('webgl2').getError()===0`,
      ),
      label + " zero WebGL errors",
    );
  };
  const v5Workflows = async (width, height, dpr) => {
    const suffix = `${width}x${height}-${dpr}`;
    await evaluate(
      `window.__v5BeforeIds=window.__VISE_STUDIO__.state.staged.map(c=>c.id)`,
    );
    await show("vehicles");
    check(
      await evaluate(
        `document.querySelectorAll('#destinations button').length===7`,
      ),
      "Seven clean destinations",
    );
    check(
      await evaluate(
        `document.querySelector('.model-list').textContent.includes('Pfister Comet S2')`,
      ),
      "Named vehicle catalog",
    );
    await change('[aria-label="Vehicle class"]', "veh_cat_super", "change");
    check(
      await evaluate(
        `document.querySelectorAll('.model-list .model-row').length===1&&document.querySelector('.model-list').textContent.includes('Emerus')`,
      ),
      "Class filter uses real catalog counts",
    );
    await change('[aria-label="Vehicle class"]', "all", "change");
    await change('[aria-label="Search vehicles"]', "comet7");
    await click("Pfister Comet S2comet7 · Sports · 4 parts");
    await until(
      `document.querySelector('#inspector').textContent.includes('Pfister Comet S2')`,
    );
    await inspectorClick("Front Bumper 1");
    await until(
      `document.querySelector('[data-view="model_view"]').dataset.overlay==='attach'`,
    );
    check(
      await evaluate(
        `document.querySelector('[data-view="model_view"]').dataset.drawCalls==='4'`,
      ),
      "Attached part rendered beside textured donor",
    );
    await bounds("Attached part");
    await screenshot("v5-attached-" + suffix);
    await evaluate(
      `document.querySelector('[aria-label="Isolate Part"]').click()`,
    );
    await pause(100);
    check(
      await evaluate(
        `document.querySelector('[data-view="model_view"]').dataset.isolate==='true'&&document.querySelector('[data-view="model_view"]').dataset.drawCalls==='1'`,
      ),
      "Isolate hides donor and frames part",
    );
    await screenshot("v5-isolated-" + suffix);
    await evaluate(
      `document.querySelector('[aria-label="Isolate Part"]').click()`,
    );
    await inspectorClick("bumper_f");
    check(
      await evaluate(
        `document.querySelector('[data-view="model_view"]').dataset.highlightedBone==='1'`,
      ),
      "Socket selection highlights actual bone",
    );
    await inspectorClick("Config");
    await change('[aria-label="Vehicle Mass (kg) slider"]', "1800");
    await inspectorClick("Stage Config Edit");
    check(
      await evaluate(
        `window.__VISE_STUDIO__.state.staged.some(c=>c.kind==='meta')`,
      ),
      "Vehicle config field stages",
    );
    await bounds("Vehicle config");
    await screenshot("v5-vehicle-config-" + suffix);
    await inspectorClick("Replace");
    await change('[aria-label="Replacement target"]', "", "change");
    await inspectorClick("Choose .glb / .obj");
    await until(
      `document.querySelector('[data-view="model_view"]').dataset.overlay==='ghost'`,
    );
    await change('[aria-label="Scale"]', "1.2");
    await change('[aria-label="Offset X"]', "0.25");
    await change('[aria-label="Rotate Z"]', "15");
    await until(
      `![...document.querySelectorAll('#inspector button')].find(b=>b.textContent==='Stage Aligned Replacement').disabled`,
    );
    await bounds("Ghost Fit");
    await screenshot("v5-ghost-fit-" + suffix);
    await inspectorClick("Stage Aligned Replacement");
    check(
      await evaluate(
        `(async()=>{const {previewCalls}=await import('./preview.js');const a=previewCalls.filter(c=>c.command==='studio_stage_model_replace_aligned').at(-1).args;return a.autoFit&&a.scale[0]===1.2&&a.offset[0]===.25&&a.rotationDeg[2]===15;})()`,
      ),
      "Preview alignment and staged transform match exact contract",
    );
    await inspectorClick("Cancel Preview");
    check(
      await evaluate(
        `!document.querySelector('[data-view="model_view"]').dataset.overlay`,
      ),
      "Cancel restores donor",
    );
    await inspectorClick("Info");
    check(
      await evaluate(
        `document.querySelector('#inspector').textContent.includes('Pfister Comet S2') && !document.querySelector('#inspector').textContent.includes('Build FK Pose Luau')`,
      ),
      "Vehicle Info tab stays clean without broken FK pose button",
    );
    await inspectorClick("Parts");
    await inspectorClick("Front Bumper 1");
    await inspectorClick("Replace Part GLB");
    await inspectorClick("Choose .glb / .obj");
    await until(
      `document.querySelector('[data-view="model_view"]').dataset.overlay==='ghost'`,
    );
    check(
      await evaluate(
        `document.querySelector('.model-message').hidden&&document.querySelector('[aria-label="Replacement target"]').value==='part_0'`,
      ),
      "Part wizard uses the part donor geometry",
    );
    await inspectorClick("Stage Aligned Replacement");
    check(
      await evaluate(
        `(async()=>{const {previewCalls}=await import('./preview.js');const a=previewCalls.filter(c=>c.command==='studio_stage_model_replace_aligned').at(-1).args;return a.entryIndex===18&&a.archiveChain.includes('#mods');})()`,
      ),
      "Part replacement stages its own archive entry",
    );
    await inspectorClick("Cancel Preview");
    await until(
      `document.querySelector('#hud span')?.textContent.includes('144 verts')`,
    );
    await inspectorClick("Config");
    await inspectorClick("Open Raw XML");
    await until(
      `window.__VISE_STUDIO__.state.view==='archives'&&!!document.querySelector('.xml-editor')`,
    );
    check(
      await evaluate(
        `!document.querySelector('.xml-editor').hidden&&document.querySelector('.breadcrumbs').textContent.includes('handling.meta')`,
      ),
      "Vehicle raw XML jumps to its exact config document",
    );
    await show("models");
    for (const [category, name] of [
      ["weapons", "Pistol"],
      ["peds", "Jason"],
    ]) {
      await evaluate(
        `document.querySelector('[data-category="${category}"]').click()`,
      );
      await settled();
      check(
        await evaluate(
          `document.querySelector('.model-list').textContent.includes(${JSON.stringify(name)})`,
        ),
        "Named " + category + " catalog",
      );
      if (category === "weapons") {
        await evaluate(
          `document.querySelector('.model-list .model-row').click()`,
        );
        await settled();
        check(
          await evaluate(
            `(async()=>{const {previewCalls}=await import('./preview.js');return !!document.querySelector('#gl') && ['studio_inspect_rpf_model','studio_load_rpf_model_vmesh1'].every(command=>previewCalls.some(c=>c.command===command&&c.args.entryIndex===0&&c.args.archiveChain.includes('#12')));})()`,
          ),
          "Named weapon click loads the linked archive entry into the 3D viewport",
        );
      }
      await change('[aria-label="Catalog source"]', "raw", "change");
      check(
        await evaluate(
          `(async()=>{const {previewCalls}=await import('./preview.js');return previewCalls.filter(c=>c.command==='studio_index_models').at(-1).args.category===${JSON.stringify(category)};})()`,
        ),
        "All raw " + category + " remain available",
      );
      await change('[aria-label="Catalog source"]', "named", "change");
    }
    await show("animations");
    check(
      await evaluate(`document.querySelectorAll('.graph-card').length===2`),
      "Native graph preset loaded",
    );
    await click("Add State");
    check(
      await evaluate(
        `document.querySelectorAll('.graph-card').length===3&&document.querySelector('#inspector').textContent.includes('State properties')`,
      ),
      "Add state with contextual properties",
    );
    check(
      await evaluate(
        `(()=>{const b=document.querySelector('.graph-stage').getBoundingClientRect();return [...document.querySelectorAll('.graph-card')].every(n=>{const r=n.getBoundingClientRect();return r.left>=b.left&&r.right<=b.right&&r.top>=b.top&&r.bottom<=b.bottom;});})()`,
      ),
      "New states are framed without clipping",
    );
    // Ports use real pointer events, including the drag gesture used by the canvas.
    await evaluate(
      `(()=>{const out=document.querySelector('.out-port'),input=document.querySelectorAll('.in-port')[2];out.dispatchEvent(new PointerEvent('pointerdown',{bubbles:true,pointerId:11}));input.dispatchEvent(new PointerEvent('pointerup',{bubbles:true,pointerId:11}));})()`,
    );
    check(
      await evaluate(
        `window.__VISE_STUDIO__.current.graph().transitions.length===2&&document.querySelector('#inspector').textContent.includes('Transition properties')`,
      ),
      "Port drag adds editable transition",
    );
    await inspectorClick("Add Guard");
    await click("Signals");
    await click("Add Signal");
    check(
      await evaluate(
        `window.__VISE_STUDIO__.current.graph().signals.length===2`,
      ),
      "Signals blackboard supports adding",
    );
    await click("Presets");
    await click("Locomotion");
    await click("Simulate");
    await click("Signals");
    await change('[aria-label="Live value"]', "0.8", "change");
    await until(
      `document.querySelector('[data-view="animations"]').dataset.activeState==='walk'`,
    );
    check(
      await evaluate(
        `!!document.querySelector('.graph-card.active[data-state="walk"]')`,
      ),
      "Simulator evaluates guards and highlights active state",
    );
    await click("Stop Simulation");
    await click("Game Anims");
    await click("amb_idle_stand.zcd");
    await until(`!document.querySelector('.clip-drawer').hidden`);
    await evaluate(
      `window.__clipExports=[];window.__saveBlob=URL.createObjectURL;URL.createObjectURL=b=>{window.__clipExports.push(b);return window.__saveBlob(b);}`,
    );
    await click("Export Clip JSON");
    check(
      await evaluate(
        `(async()=>{const d=JSON.parse(await window.__clipExports.at(-1).text());return d.clips.length===3 && d.boneManifest.some(b=>b.boneId===11816&&b.name==='SKEL_Pelvis') && !!d.source.archiveChain;})()`,
      ),
      "ZCD JSON exports full clip report and named bone manifest",
    );
    await evaluate(`URL.createObjectURL=window.__saveBlob`);
    await click("Use");
    check(
      await evaluate(
        `document.querySelector('#inspector [aria-label="Clip"]').value==='idle_a'&&document.querySelector('.clip-drawer').textContent.includes('42 tracks')`,
      ),
      "ZCD metrics and Use assign exact clip",
    );
    await bounds("Animation clips");
    await screenshot("v5-animation-clips-" + suffix);
    await click("locomotion.mrf");
    await click("Live DevBridge");
    check(
      await evaluate(
        `(document.querySelector('#bridge')?.textContent || '').includes('Offline')`,
      ),
      "Offline Live DevBridge remains usable",
    );
    await click("Export Luau");
    check(
      await evaluate(
        `document.querySelector('.luau-preview').textContent.includes('-- studio-graph')`,
      ),
      "Luau export contains round-trip footer",
    );
    await click("Stage into Mod");
    check(
      await evaluate(
        `window.__VISE_STUDIO__.state.staged.some(c=>c.kind==='script'&&c.target==='scripts/anim_graph.luau')`,
      ),
      "Animation script stages into mod",
    );
    await bounds("Animation export");
    await screenshot("v5-animation-export-" + suffix);
    await click("Signals");
    await evaluate(
      `(async()=>{const {demoInvoke}=await import('./preview.js');window.__VISE_MOCK__=(c,a)=>c==='studio_anim_live_sync'?{reachable:true,result:{result:{signals:{speed:{ok:true,value:.65,type:'float'}},playing:{walk:true}}}}:demoInvoke(c,a);})()`,
    );
    await click("Live DevBridge");
    await click("Live DevBridge");
    check(
      await evaluate(
        `document.querySelector('[data-signal="speed"]').value==='0.65'&&document.querySelector('.graph-card.active').dataset.state==='walk'`,
      ),
      "Native nested live signal and playing responses synchronize the UI",
    );
    await evaluate(`window.__VISE_MOCK__=null`);
    await click("Presets");
    await click("Import Local .mrf");
    await click("Import Local .zcd");
    await evaluate(
      `window.__clipExports=[];URL.createObjectURL=b=>{window.__clipExports.push(b);return window.__saveBlob(b);}`,
    );
    await click("Export Clip JSON");
    check(
      await evaluate(
        `(async()=>!!JSON.parse(await window.__clipExports.at(-1).text()).source.path)()`,
      ),
      "Local ZCD JSON uses the inspected local report",
    );
    await evaluate(`URL.createObjectURL=window.__saveBlob`);
    check(
      await evaluate(
        `(async()=>{const {previewCalls}=await import('./preview.js');return ['studio_inspect_local_mrf','studio_inspect_local_zcd'].every(c=>previewCalls.some(x=>x.command===c&&x.args.path));})()`,
      ),
      "Local MoVE and ZCD imports use native path commands",
    );
    await click("3D FK Pose Studio");
    await until(
      `document.querySelector('.fk-luau').textContent.includes('local bones')`,
    );
    await evaluate(
      `document.querySelector('[data-bone-id="45509"]').click();window.__fkBefore=document.querySelector('.fk-canvas').toDataURL();window.__fkPositions=JSON.parse(document.querySelector('.fk-canvas').dataset.positions)`,
    );
    await change('#inspector [aria-label="Pitch"]', "65", "input");
    await until(
      `document.querySelector('.fk-luau').textContent.includes('65')`,
    );
    check(
      await evaluate(
        `(()=>{const c=document.querySelector('.fk-canvas'),p=JSON.parse(c.dataset.positions);return c.dataset.selected==='45509'&&c.toDataURL()!==window.__fkBefore&&JSON.stringify(p[9])!==JSON.stringify(window.__fkPositions[9])&&JSON.stringify(p[12])===JSON.stringify(window.__fkPositions[12]);})()`,
      ),
      "FK pitch redraws canvas and moves child forearm while opposite arm stays fixed",
    );
    await change('#inspector [aria-label="Yaw"]', "30", "input");
    await change('#inspector [aria-label="Roll"]', "20", "input");
    await change('#inspector [aria-label="Scale"]', "1.2", "input");
    await change('#inspector [aria-label="Weight"]', "0.7", "input");
    await click("Stage Pose Script");
    check(
      await evaluate(
        `window.__VISE_STUDIO__.state.staged.some(c=>c.kind==='script'&&c.target==='scripts/fk_pose.luau')`,
      ),
      "FK Stage Pose Script queues a script",
    );
    check(
      await evaluate(
        `(async()=>{const {previewCalls}=await import('./preview.js');const b=previewCalls.filter(c=>c.command==='studio_stage_fk_pose').at(-1).args.bones.find(b=>b.boneId===45509);return b.rotDeg.join(',')==='20,65,30'&&b.scale===1.2&&b.weight===.7;})()`,
      ),
      "FK stages XYZ Euler values, scale and weight",
    );
    await click("Push Live");
    check(
      await evaluate(
        `(async()=>{const {previewCalls}=await import('./preview.js');return previewCalls.some(c=>c.command==='studio_anim_live_sync'&&c.args.action==='eval'&&c.args.payload.code.includes('local bones'));})()`,
      ),
      "FK Push Live evaluates generated Luau",
    );
    for (const label of ["Wave", "Hands Up", "Salute", "Reset T-Pose"])
      await click(label);
    await bounds("FK Pose Studio");
    await screenshot("v5-fk-pose-" + suffix);
    await click("State Machine (MoVE v19)");
    await show("archives");
    await evaluate(`document.querySelector('.config-quick').click()`);
    await settled();
    await until(`!!document.querySelector('.config-visual .explained-field')`);
    check(
      await evaluate(
        `document.querySelector('.config-guide').textContent.includes('Interacts with:')&&!document.querySelector('.config-visual').hidden`,
      ),
      "Explained config banner and Visual Editor",
    );
    await change('[aria-label="Vehicle Mass (kg)"]', "1900");
    await click("Stage Config Edit");
    await until(
      `document.querySelector('.config-parameters').textContent.includes('Config edit staged')`,
    );
    await click("XML / Meta");
    check(
      await evaluate(
        `document.querySelector('.xml-editor').value.includes('1900')`,
      ),
      "Visual edits update full XML",
    );
    await click("Visual Editor");
    await bounds("Config editor");
    await screenshot("v5-config-visual-" + suffix);
    await change('[aria-label="Search config items"]', "BANSHEE");
    check(
      await evaluate(
        `document.querySelector('.config-parameters h3').textContent==='Bravado Banshee'`,
      ),
      "Config Item search re-inspects document",
    );
    await show("staged");
    await bounds("Staged v5");
    await screenshot("v5-staged-" + suffix);
    await evaluate(
      `(async()=>{const {demoInvoke}=await import('./preview.js');for(const c of window.__VISE_STUDIO__.state.staged)if(!window.__v5BeforeIds.includes(c.id))await demoInvoke('studio_remove_staged',{id:c.id});await window.__VISE_STUDIO__.refreshStaged();})()`,
    );
  };
  for (const [width, height] of [
    [1280, 720],
    [1600, 900],
  ])
    for (const dpr of [1, 1.25]) {
      await send("Emulation.setDeviceMetricsOverride", {
        width,
        height,
        deviceScaleFactor: dpr,
        mobile: false,
      });
      await v5Workflows(width, height, dpr);
      await show("home");
      check(
        await evaluate('window.__VISE_STUDIO__.state.view==="home"'),
        "Home is default destination",
      );
      check(
        await evaluate(
          'document.querySelector("#inspector").hidden && document.querySelector("#inspector").getBoundingClientRect().width===0',
        ),
        "Home inspector is hidden and exactly 0px",
      );
      check(
        await evaluate(
          'document.querySelector("#console").hidden && document.querySelector("#palette").hidden',
        ),
        "Console and command palette launch collapsed",
      );
      for (const view of ["home", "models", "textures", "archives", "staged"]) {
        await evaluate(
          `document.querySelector('[data-nav="${view}"]').click()`,
        );
        await settled();
        await pause(120);
        check(
          await evaluate(
            `document.querySelectorAll('#stage > [data-view]').length===1 && document.querySelector('#stage > [data-view]').dataset.view==='${view}'`,
          ),
          "Single mounted " + view,
        );
        check(
          !banned.test(await evaluate("document.body.textContent")),
          "No OS binaries anywhere in " + view,
        );
        if (view !== "models")
          check(
            await evaluate('!document.querySelector("#gl,#hud,.vp-toolbar")'),
            "Model renderer completely torn down for " + view,
          );
        if (view === "models") {
          check(
            await evaluate(
              '!!document.querySelector("#gl") && document.querySelector(".model-message").hidden',
            ),
            "Real VMESH1 path rendered via WebGL2",
          );
          check(
            await evaluate(
              '!document.querySelector("#inspector").hidden && getComputedStyle(document.querySelector("#inspector")).width==="300px"',
            ),
            "Selected model opens 300px inspector",
          );
        }
        if (view === "models") {
          check(
            await evaluate(
              `document.querySelector('[aria-label="Render mode"]').value==='Textured' && document.querySelector('[data-view="model_view"]').dataset.textures==='2' && document.querySelector('[data-view="model_view"]').dataset.drawCalls==='3'`,
            ),
            "Two real diffuse textures and three per-part draws, including clay fallback",
          );
          check(
            await evaluate(
              `document.querySelector('.filter-pills').textContent.includes('Vehicles 1,200') && document.querySelector('.filter-pills').textContent.includes('Peds 1,450') && document.querySelector('[aria-label="Hide LODs"]').checked`,
            ),
            "Exact category counts and default Hide LODs",
          );
          await evaluate(
            `window.__beforePart=document.querySelector('#gl').toDataURL();document.querySelector('.material-part button').click()`,
          );
          await pause(120);
          check(
            await evaluate(
              `document.querySelector('[data-view="model_view"]').dataset.drawCalls==='2' && window.__beforePart!==document.querySelector('#gl').toDataURL()`,
            ),
            "Eye hides actual part draw and pixels",
          );
          await evaluate(
            `document.querySelector('.material-part button').click()`,
          );
          await pause(80);
          await evaluate(
            `window.__beforeBones=document.querySelector('#gl').toDataURL()`,
          );
          await click("Bones");
          check(
            await evaluate(
              `document.querySelector('[data-view="model_view"]').dataset.bonesVisible==='true' && window.__beforeBones!==document.querySelector('#gl').toDataURL()`,
            ),
            "3D skeleton joints and segments enabled",
          );
          for (const preset of ["Front", "Side", "Top", "Iso"]) {
            await click(preset);
            check(
              await evaluate(
                `document.querySelector('[data-view="model_view"]').dataset.camera===${JSON.stringify(preset)}`,
              ),
              "Camera preset " + preset,
            );
          }
          await click("Frame (F)");
          await click("Grid");
          await click("Bounds");
          await click("Turntable");
          await click("Turntable");
          for (const mode of ["Lit Clay", "Wireframe", "Normals", "Textured"]) {
            await evaluate(
              `document.querySelector('[aria-label="Render mode"]').value=${JSON.stringify(mode)}`,
            );
            await pause(80);
            check(
              await evaluate(
                `document.querySelector('#gl').getContext('webgl2').getError()===0`,
              ),
              "Clean WebGL render mode " + mode,
            );
          }
          await evaluate(
            `document.querySelector('[aria-label="Hide LODs"]').click()`,
          );
          await settled();
          check(
            await evaluate(
              `(async()=>{const {previewCalls}=await import('./preview.js');return previewCalls.filter(c=>c.command==='studio_index_models').at(-1).args.hideLodVariants===false;})()`,
            ),
            "Hide LODs passes false when unchecked",
          );
          await evaluate(
            `document.querySelector('[aria-label="Hide LODs"]').click()`,
          );
          await settled();
          check(
            await evaluate(
              `(async()=>{const {previewCalls}=await import('./preview.js');return previewCalls.filter(c=>c.command==='studio_index_models').at(-1).args.hideLodVariants===true;})()`,
            ),
            "Hide LODs passes true when checked",
          );
          await screenshot(`v4-checkerboard-${width}x${height}-${dpr}`);
          await evaluate(
            `window.__beforeReplace=document.querySelector('#gl').toDataURL();[...document.querySelectorAll('.material-part button')].find(b=>b.textContent==='Replace Texture').click()`,
          );
          await until(
            `document.querySelector('[data-view="model_view"]').dataset.replacedTexture==='0'`,
          );
          await pause(100);
          check(
            await evaluate(
              `window.__beforeReplace!==document.querySelector('#gl').toDataURL() && document.querySelector('.texture-target').hidden===false && document.querySelector('.replacement-status').textContent.includes('Live preview')`,
            ),
            "PNG uploaded instantly; missing pool prompts inline for staging",
          );
          await screenshot(`v4-textured-bones-${width}x${height}-${dpr}`);
          await evaluate(
            `window.__pngDownload=false;window.__anchorClick=HTMLAnchorElement.prototype.click;HTMLAnchorElement.prototype.click=function(){if(this.download.endsWith('.png'))fetch(this.href).then(r=>r.arrayBuffer()).then(b=>{const a=new Uint8Array(b);window.__pngDownload=a[0]===137&&a[1]===80&&a[2]===78&&a[3]===71;});else window.__anchorClick.call(this);};`,
          );
          await click("Screenshot");
          await until(`window.__pngDownload`);
          check(true, "Screenshot exports a valid canvas PNG");
          await evaluate(
            `HTMLAnchorElement.prototype.click=window.__anchorClick;document.querySelector('.texture-target input').value='F:/Preview/ttdb_vehicles.ttpf';[...document.querySelectorAll('.material-part button')].find(b=>b.textContent==='Stage Texture').click()`,
          );
          await until(
            `document.querySelector('.replacement-status').textContent.includes('replacement staged')`,
          );
          check(
            await evaluate(
              `window.__VISE_STUDIO__.state.staged.some(c=>c.kind==='texture')`,
            ),
            "Live custom texture stages through pool and key",
          );
          await evaluate(
            `(async()=>{const {demoInvoke}=await import('./preview.js');await demoInvoke('studio_clear_staged');await window.__VISE_STUDIO__.refreshStaged();})()`,
          );
        }
        if (view === "textures")
          check(
            await evaluate(
              'document.querySelector(".texture-entries").classList.contains("grid") && document.querySelector(".image-info").textContent.includes("512")',
            ),
            "UI pool opens in grid and immediately decodes texture zero",
          );
        if (["home", "archives", "staged"].includes(view))
          check(
            await evaluate('document.querySelector("#inspector").hidden'),
            "Inspector collapsed without selected asset",
          );
        const geometry = await evaluate(
          `(()=>{const selectors=['.wordmark','#rail','#stage','#statusbar','#console-toggle',...[...document.querySelectorAll('#destinations button')].map(n=>'[data-nav="'+n.dataset.nav+'"]')];return selectors.map(s=>{const b=document.querySelector(s).getBoundingClientRect();return {s,left:b.left,right:b.right,top:b.top,bottom:b.bottom};});})()`,
        );
        for (const b of geometry)
          check(
            b.left >= 0 &&
              b.right <= width + 0.1 &&
              b.top >= 0 &&
              b.bottom <= height + 0.1,
            `${b.s} within ${width}x${height}@${dpr}`,
          );
        check(
          await evaluate(
            "document.documentElement.scrollWidth===innerWidth && document.body.scrollWidth===innerWidth",
          ),
          "No horizontal clipping",
        );
        check(
          await evaluate(
            'document.querySelector("#stage").getBoundingClientRect().left===200',
          ),
          "Stage starts exactly after the 200px rail",
        );
        check(
          await evaluate(
            `(()=>{const stage=document.querySelector('#stage').getBoundingClientRect();return [...document.querySelectorAll('#stage button,#stage input,#stage select,#stage textarea')].filter(n=>n.getClientRects().length).every(n=>{const r=n.getBoundingClientRect();return r.left>=stage.left-.1&&r.right<=stage.right+.1;});})()`,
          ),
          "All view controls remain within stage edges",
        );
        await screenshot(`${view}-${width}x${height}-${dpr}`);
      }
      await show("archives");
      await click("Open archive");
      check(
        await evaluate(
          'document.querySelectorAll(".archive-table tbody tr").length===7',
        ),
        "Archive tree contains only native entries",
      );
      await screenshot(`archive-tree-${width}x${height}-${dpr}`);
      await evaluate(
        `[...document.querySelectorAll('.archive-table tbody tr')].find(r=>r.textContent.includes('downtown.zmap')).click()`,
      );
      await until(
        `document.querySelectorAll('.placements-table tbody tr').length===72`,
      );
      check(
        await evaluate(
          `!document.querySelector('.placements-host').hidden && document.querySelector('.placements-map').width>0 && document.querySelector('.placements-tools').textContent.includes('72 / 72')`,
        ),
        "Zmap defaults to interactive Placements map and full entity table",
      );
      await evaluate(
        `document.querySelector('.placements-table tbody tr').click()`,
      );
      check(
        await evaluate(
          `document.querySelector('.placements-view').dataset.selected==='0' && document.querySelector('.placements-table tbody tr').classList.contains('selected')`,
        ),
        "Placement row selects map entity",
      );
      const dot = await evaluate(
        `(()=>{const r=document.querySelector('.placements-map').getBoundingClientRect(),k=Math.min((r.width-50)/320,(r.height-40)/260);return {x:r.left+r.width/2-108*k,y:r.top+r.height/2+112*k};})()`,
      );
      await send("Input.dispatchMouseEvent", {
        type: "mousePressed",
        x: dot.x,
        y: dot.y,
        button: "left",
        clickCount: 1,
      });
      await send("Input.dispatchMouseEvent", {
        type: "mouseReleased",
        x: dot.x,
        y: dot.y,
        button: "left",
        clickCount: 1,
      });
      check(
        await evaluate(
          `document.querySelector('.placements-view').dataset.selected==='1' && document.querySelectorAll('.placements-table tbody tr')[1].classList.contains('selected')`,
        ),
        "Clicking spatial dot highlights matching table row",
      );
      await screenshot(`v4-placement-selection-${width}x${height}-${dpr}`);
      await evaluate(
        `window.__beforePan=document.querySelector('.placements-map').toDataURL()`,
      );
      await send("Input.dispatchMouseEvent", {
        type: "mousePressed",
        x: dot.x,
        y: dot.y,
        button: "left",
        clickCount: 1,
      });
      await send("Input.dispatchMouseEvent", {
        type: "mouseMoved",
        x: dot.x + 35,
        y: dot.y - 20,
        button: "left",
        buttons: 1,
      });
      await send("Input.dispatchMouseEvent", {
        type: "mouseReleased",
        x: dot.x + 35,
        y: dot.y - 20,
        button: "left",
        clickCount: 1,
      });
      check(
        await evaluate(
          `window.__beforePan!==document.querySelector('.placements-map').toDataURL()`,
        ),
        "Dragging pans spatial map pixels",
      );
      await evaluate(
        `document.querySelector('.placements-map').dispatchEvent(new WheelEvent('wheel',{deltaY:-300,bubbles:true,cancelable:true,clientX:500,clientY:300}))`,
      );
      check(
        await evaluate(
          `Number(document.querySelector('.placements-view').dataset.zoom)>1`,
        ),
        "Spatial map zoom",
      );
      await evaluate(
        `window.constSearch=document.querySelector('[aria-label="Search placements"]');constSearch.value='palm';constSearch.dispatchEvent(new Event('input'))`,
      );
      check(
        await evaluate(
          `document.querySelectorAll('.placements-table tbody tr').length===18`,
        ),
        "Placement archetype search filters map and table",
      );
      await screenshot(`v4-placements-${width}x${height}-${dpr}`);
      check(
        await evaluate(
          `(()=>{const s=document.querySelector('#stage').getBoundingClientRect();return [...document.querySelectorAll('.placements-map,.placements-table-scroll,.placements-tools')].every(n=>{const r=n.getBoundingClientRect();return r.left>=s.left&&r.right<=s.right+.1&&r.bottom<=s.bottom+.1;});})()`,
        ),
        "Placement canvas and table fit stage",
      );
      await click("XML / Meta");
      check(
        await evaluate(
          `!document.querySelector('.xml-editor').hidden && document.querySelector('.xml-editor').value.includes('CEntityDef')`,
        ),
        "Zmap XML alongside placements",
      );
      await click("Hex");
      check(
        await evaluate(`!document.querySelector('.hex-view').hidden`),
        "Zmap Hex alongside placements",
      );
      await click("Back to archive");

      await click("Open archive");
      check(
        await evaluate(
          'document.querySelector(".breadcrumbs").textContent.includes("vehicles.rpf")',
        ),
        "Nested RPF drills into archive chain",
      );
      await evaluate(
        `(()=>{const r=[...document.querySelectorAll('.archive-table tbody tr')].find(r=>r.textContent.includes('handling.meta'));r.click();})()`,
      );
      await until('!!document.querySelector(".xml-editor")');
      await screenshot(`xml-${width}x${height}-${dpr}`);
      await click("Hex");
      await screenshot(`hex-${width}x${height}-${dpr}`);
      await click("XML / Meta");
      await evaluate(
        `(()=>{const e=document.querySelector('.xml-editor');e.value=e.value.replace('1450.0','1500.0');e.dispatchEvent(new Event('input'));})()`,
      );
      await click("Stage XML Edit");
      check(
        await evaluate(
          'window.__VISE_STUDIO__.state.staged.some(c=>c.kind==="meta")',
        ),
        "XML edit stages and refreshes queue",
      );
      await show("staged");
      await screenshot(`staged-populated-${width}x${height}-${dpr}`);
      await show("archives");
      await click("Open archive");
      await evaluate(
        `document.querySelectorAll('.archive-table tbody tr')[5].click()`,
      );
      await until(
        '!!document.querySelector(".dictionary-surface canvas") && document.querySelector(".dictionary-surface canvas").width===512',
      );
      await screenshot(`dictionary-${width}x${height}-${dpr}`);
    }
  await show("models");
  await inspectorClick("Replace with GLB");
  check(
    await evaluate(
      'window.__VISE_STUDIO__.state.staged.some(c=>c.kind==="model")',
    ),
    "GLB replacement stages",
  );
  await show("textures");
  await click("Replace with PNG");
  await click("Choose PNG...");
  await click("Stage Replacement");
  check(
    await evaluate(
      'window.__VISE_STUDIO__.state.staged.some(c=>c.kind==="texture")',
    ),
    "PNG replacement stages DGTEX",
  );
  check(
    await evaluate(
      'document.querySelector("[data-nav=staged] .badge").textContent==="3"',
    ),
    "Staged badge reflects all three edit types",
  );
  await evaluate(
    `(()=>{const s=document.querySelector('#runner');s.value='darner-dev';s.dispatchEvent(new Event('change'));})()`,
  );
  await settled();
  await show("staged");
  await click("Install & Push Live");
  check(
    await evaluate(
      `(async()=>{const {previewCalls}=await import('./preview.js');return previewCalls.filter(c=>c.command==='studio_install_staged').at(-1).args.runnerPath==='F:/VISE/Darner-Dev/native';})()`,
    ),
    "Install uses active topbar runner path",
  );
  check(
    await evaluate(
      'document.querySelector(".inline-feedback").textContent.includes("No files were written")',
    ),
    "Fixture never claims files were installed",
  );
  await click("Export Mod ZIP");
  check(
    await evaluate(
      `(async()=>{const {previewCalls}=await import('./preview.js');return previewCalls.some(c=>c.command==='studio_export_staged_zip'&&c.args.modName==='my-vise-mod');})()`,
    ),
    "ZIP export receives mod name",
  );
  await screenshot("staged-all-types");
  await show("textures");
  check(
    await evaluate(
      `(()=>{const c=document.querySelector('.image-surface canvas'),before=c.toDataURL();document.querySelector('[aria-label="R channel"]').click();return before!==c.toDataURL();})()`,
    ),
    "Channel isolation updates pixels",
  );
  await evaluate(
    `(()=>{const s=document.querySelector('[aria-label="Mip level"]');s.value='1';s.dispatchEvent(new Event('change'));})()`,
  );
  await settled();
  check(
    await evaluate(
      'document.querySelector(".image-info").textContent.includes("256")',
    ),
    "Mip switch requests lower resolution",
  );
  await evaluate(
    'document.querySelector(".texture-paging button:last-child").click()',
  );
  await settled();
  check(
    await evaluate(
      'document.querySelector(".texture-paging span").textContent==="Page 2 of 101"',
    ),
    "Texture pagination",
  );
  await evaluate(
    `(async()=>{const {demoInvoke}=await import('./preview.js');window.__thumbActive=0;window.__thumbPeak=0;window.__VISE_MOCK__=async(c,a)=>{if(c==='decode_ttpf_entry_vimg1'&&a.maxDim===96){window.__thumbActive++;window.__thumbPeak=Math.max(window.__thumbPeak,window.__thumbActive);try{await new Promise(r=>setTimeout(r,20));return await demoInvoke(c,a);}finally{window.__thumbActive--;}}return demoInvoke(c,a);};})()`,
  );
  await show("textures");
  await until("window.__thumbPeak>0 && window.__thumbActive===0");
  check(
    await evaluate(
      'window.__thumbPeak<=4 && document.querySelector(".texture-entry canvas").width===96 && document.querySelector(".texture-entry").getBoundingClientRect().height>=150',
    ),
    "96px lazy thumbnails render with at most four concurrent decodes",
  );
  await evaluate(
    `(()=>{const s=document.querySelector('[aria-label="DXGI format filter"]');s.value='BC5_UNORM';s.dispatchEvent(new Event('change'));})()`,
  );
  await settled();
  check(
    await evaluate(
      '[...document.querySelectorAll(".texture-entry small")].every(n=>n.textContent.includes("BC5_UNORM"))',
    ),
    "DXGI format filter updates pool results",
  );
  await evaluate(
    `(()=>{const s=document.querySelector('[aria-label="Search texture key"]');s.value='ffffffffffffffff';s.dispatchEvent(new Event('input'));})()`,
  );
  await until(
    'document.querySelector(".texture-rail h2").textContent==="0 textures"',
  );
  check(
    await evaluate(
      'document.querySelector("#inspector").hidden && document.querySelectorAll(".texture-entry").length===0',
    ),
    "Empty texture search clears image selection and hides inspector",
  );
  await show("staged");
  await click("Remove");
  check(
    await evaluate("window.__VISE_STUDIO__.state.staged.length===2"),
    "Remove updates staged badge",
  );
  await click("Clear All");
  check(
    await evaluate('!document.querySelector("[data-nav=staged] .badge")'),
    "Clear hides empty staged badge",
  );
  await show("home");
  await evaluate(`document.querySelector('.jump-link').click()`);
  await settled();
  check(
    await evaluate(
      'window.__VISE_STUDIO__.state.view==="models" && !!document.querySelector("#gl")',
    ),
    "Home featured model directly opens viewport",
  );
  await show("home");
  await click("Open .glb / .obj");
  check(
    await evaluate(
      'window.__VISE_STUDIO__.state.view==="models" && document.querySelector("#inspector").textContent.includes("External file")',
    ),
    "External model opens without a game donor",
  );
  await screenshot("external-model");
  await show("addons");
  await until(
    `document.querySelector('.addons-view, [data-view="addons"]')?.textContent.includes('Custom Weapon')`,
  );
  await screenshot("addons-wizards");
  await click("Text Labels (labels/)");
  check(
    await evaluate(
      `document.querySelector('[data-view="addons"]').textContent.includes('JOAAT32') && document.querySelector('[data-view="addons"]').textContent.includes('american')`,
    ),
    "VISE 1.4 Text Labels tab renders live JOAAT32 hash and language selector",
  );
  await click("Stage Text Labels");
  await until(
    `document.querySelector('[data-view="addons"]').textContent.includes('american.json staged')`,
  );
  await click("Override Path Helper");
  check(
    await evaluate(
      `document.querySelector('.override-result code')?.textContent.includes('stream/comet.zft')`,
    ),
    "VISE 1.4 Override Path Helper resolves stock stream path",
  );
  await show("staged");
  await until(`document.querySelector('.preflight-card')?.textContent.includes('512 MiB')`);
  check(
    await evaluate(
      `document.querySelector('.preflight-card').textContent.includes('512 MiB') && document.querySelector('.preflight-card').textContent.includes('Luau Scripts')`,
    ),
    "Staged Mod renders VISE 1.4 Pre-Flight budget meters",
  );
  await evaluate('document.querySelector("#commands").click()');
  check(
    await evaluate(
      '!document.querySelector("#palette").hidden && document.querySelectorAll(".palette-command").length===7',
    ),
    "Command palette exposes seven destinations",
  );
  await evaluate(
    'document.querySelector("#palette-close").click();document.querySelector("#console-toggle").click()',
  );
  check(
    await evaluate(
      '!document.querySelector("#console").hidden && document.querySelector("#console").getBoundingClientRect().height===180',
    ),
    "Console overlays workspace at 180px",
  );
  await evaluate('document.querySelector(\'[data-panel="viselog"]\').click()');
  await until(`document.querySelector('#viselog-list').textContent.includes('VISE 1.4.0')`);
  check(
    await evaluate(
      `!document.querySelector('#viselog-bar').hidden && document.querySelectorAll('#viselog-list .log-line').length===4`,
    ),
    "vise.log viewer parses and renders structured entries",
  );
  await evaluate('document.querySelector(\'[data-panel="diagnostics"]\').click()');
  await until(`document.querySelector('#diag-panel').textContent.includes('512 Luau scripts')`);
  check(
    await evaluate(
      `!document.querySelector('#diag-panel').hidden && document.querySelector('#diag-panel').textContent.includes('All checks passed')`,
    ),
    "Pre-launch Diagnostics panel displays runner checks",
  );
  await evaluate('document.querySelector("#console-toggle").click()');
  // Track A1 smoke assertions: VPatch diff, Override in Mod, Shift-select Batch Extract, Hex Pager, PNG Dropzone
  await evaluate(`(async()=>{
    const { demoInvoke, previewCalls } = await import('./preview.js');
    window.__a1Calls = [];
    window.__VISE_MOCK__ = async (cmd, args = {}) => {
      window.__a1Calls.push({ cmd, args });
      if (cmd === 'studio_stage_xml_vpatch') {
        await demoInvoke('studio_stage_xml_edit', { archiveChain: args.archiveChain || ['levels.rpf'], entryIndex: args.entryIndex ?? 3, xmlText: args.xmlText || '' });
        return {
          stagedRel: 'patches/handling.vpatch.json',
          opCount: 1,
          staged: { id: 'a1-vpatch', kind: 'vpatch', title: 'handling.vpatch.json', target: 'levels:/handling.meta', source: 'vpatch diff (1 op)', sizeBytes: 240 },
        };
      }
      if (cmd === 'studio_stage_rpf_entry_as_override') {
        await demoInvoke('studio_stage_vfs_override', { targetRelPath: args.targetRelPath, filePath: args.entryPath || 'handling.meta', kind: 'override' });
        return { id: 'a1-ovr', kind: 'override', title: (args.targetRelPath || '').split('/').pop(), target: args.targetRelPath, source: args.archivePath || '', sizeBytes: 84200 };
      }
      if (cmd === 'studio_batch_extract_rpf_entries') {
        const count = (args.entryIndices || args.entryPaths || []).length;
        return { extracted: count, failed: 0, errors: [], outDir: 'F:/Temp/extracted', canceled: false };
      }
      if (cmd === 'studio_read_rpf_entry_page') {
        const off = Number(args.offset || 0);
        const len = Math.min(Number(args.length || 4096), 65536);
        const hexOff = off.toString(16).toUpperCase().padStart(8, '0');
        return {
          totalBytes: 84200,
          offset: off,
          length: Math.min(len, Math.max(0, 84200 - off)),
          hexLines: [hexOff + '  3C 43 48 61 6E 64 6C 69  6E 67 44 61 74 61 3E 0A  |<CHandlingData>.|'],
          utf8Preview: '<CHandlingData offset="' + hexOff + '" />',
          isText: true,
        };
      }
      return demoInvoke(cmd, args);
    };
    await demoInvoke('studio_clear_staged');
    await window.__VISE_STUDIO__.refreshStaged();
  })()`);
  await show("archives");
  await click("Open archive");
  check(
    await evaluate(
      `!!document.querySelector('.archive-batch-bar') && document.querySelectorAll('.archive-table tbody tr .col-select input[type="checkbox"]').length===7 && [...document.querySelectorAll('#stage button')].find(b=>b.textContent==='Batch Extract Selected').disabled`,
    ),
    "Archive batch bar and row selection checkboxes render cleanly",
  );
  await evaluate(
    `document.querySelectorAll('.archive-table tbody tr .col-select input[type="checkbox"]')[1].click()`,
  );
  check(
    await evaluate(
      `document.querySelector('.archive-batch-count').textContent==='1 selected' && document.querySelector('.archive-override-input').value==='stream/comet.zft'`,
    ),
    "Selecting a row pre-fills suggested VFS override path",
  );
  await evaluate(
    `document.querySelectorAll('.archive-table tbody tr .col-select input[type="checkbox"]')[3].dispatchEvent(new MouseEvent('click',{bubbles:true,shiftKey:true}))`,
  );
  check(
    await evaluate(
      `document.querySelector('.archive-batch-count').textContent==='3 selected'`,
    ),
    "Shift-select checks contiguous row range",
  );
  await click("Batch Extract Selected");
  check(
    await evaluate(
      `window.__a1Calls.some(c=>c.cmd==='studio_batch_extract_rpf_entries'&&c.args.entryIndices?.length===3) && document.querySelector('#toast').textContent.includes('Extracted 3 files')`,
    ),
    "Batch Extract Selected invokes backend with all checked entries",
  );
  await click("Clear Selection");
  await evaluate(
    `document.querySelectorAll('.archive-table tbody tr .col-select input[type="checkbox"]')[3].click()`,
  );
  await click("Override in Mod");
  check(
    await evaluate(
      `window.__a1Calls.some(c=>c.cmd==='studio_stage_rpf_entry_as_override'&&c.args.targetRelPath==='overrides/handling.meta')`,
    ),
    "One-click Override in Mod stages entry to validated VFS override path",
  );
  await bounds("Archive batch & override");
  // Drop PNG directly onto .ztd archive row
  await evaluate(`(()=>{
    const row = document.querySelector('.archive-table tbody tr.ztd-drop-row');
    const dt = new DataTransfer();
    dt.setData('text/plain', 'C:/Mods/vehicle_badge.png');
    row.dispatchEvent(new DragEvent('drop', { bubbles: true, cancelable: true, dataTransfer: dt }));
  })()`);
  await until(
    `window.__a1Calls.some(c=>c.cmd==='studio_stage_ztd_texture_replace'&&c.args.textureName==='vehicle_badge'&&c.args.pngPath==='C:/Mods/vehicle_badge.png')`,
  );
  check(true, "Dropping PNG onto .ztd archive row stages texture dictionary replacement");
  // Open handling.meta -> VPatch diff + Hex pager
  await evaluate(
    `[...document.querySelectorAll('.archive-table tbody tr')].find(r=>r.textContent.includes('handling.meta')).click()`,
  );
  await until('!!document.querySelector(".xml-editor")');
  await click("XML / Meta");
  await evaluate(
    `(()=>{const e=document.querySelector('.xml-editor');e.value=e.value.replace('1450.0','1625.0');e.dispatchEvent(new Event('input'));})()`,
  );
  await click("Stage .vpatch.json Diff");
  await until(
    `document.querySelector('.archive-content > .inline-feedback').textContent.includes('patches/handling.vpatch.json')`,
  );
  check(
    await evaluate(
      `window.__a1Calls.some(c=>c.cmd==='studio_stage_xml_vpatch'&&c.args.xmlText.includes('1625.0')) && document.querySelector('.archive-content > .inline-feedback').textContent.includes('patches/handling.vpatch.json') && document.querySelector('.archive-content > .inline-feedback').textContent.includes('1 diff op')`,
    ),
    "Stage .vpatch.json Diff invokes backend and reports diff op count",
  );
  await click("Hex");
  await until(
    `!document.querySelector('.hex-pager').hidden && document.querySelector('.hex-view').textContent.includes('00000000')`,
  );
  await evaluate(
    `[...document.querySelectorAll('.hex-pager button')].find(b=>b.textContent==='Next').click()`,
  );
  await until(`document.querySelector('.hex-view').textContent.includes('00001000')`);
  await change('.hex-offset-input', '0x2000');
  await evaluate(
    `[...document.querySelectorAll('.hex-pager button')].find(b=>b.textContent==='Go').click()`,
  );
  await until(`document.querySelector('.hex-view').textContent.includes('00002000')`);
  await evaluate(
    `document.querySelector('[aria-label="Toggle Hex or UTF-8 mode"]').click()`,
  );
  check(
    await evaluate(
      `document.querySelector('.hex-view').dataset.mode==='utf8' && document.querySelector('.hex-view').textContent.includes('<CHandlingData offset="00002000"')`,
    ),
    "Paginated Hex inspector supports Next, Go-to-Offset, and UTF-8 toggle",
  );
  await bounds("Hex pager");
  await click("Back to archive");
  // Open .ztd dictionary -> drop PNG onto texture row + Open in Texture Studio handoff
  await evaluate(
    `document.querySelector('.archive-table tbody tr.ztd-drop-row').click()`,
  );
  await until('document.querySelectorAll(".ztd-tex-row").length===2');
  await evaluate(`(()=>{
    const row = document.querySelectorAll('.ztd-tex-row')[1];
    const dt = new DataTransfer();
    dt.setData('text/plain', 'C:/Mods/vehicle_normal.png');
    row.dispatchEvent(new DragEvent('drop', { bubbles: true, cancelable: true, dataTransfer: dt }));
  })()`);
  await until(
    `window.__a1Calls.some(c=>c.cmd==='studio_stage_ztd_texture_replace'&&c.args.textureName==='vehicle_normal'&&c.args.pngPath==='C:/Mods/vehicle_normal.png')`,
  );
  check(true, "Dropping PNG onto .ztd texture row stages targeted texture replace");
  await click("Open in Texture Studio");
  await until(`window.__VISE_STUDIO__.state.view==='textures' && document.querySelector('.texture-rail-head .eyebrow')?.textContent==='Texture Dictionary' && document.querySelector('#inspector')?.textContent.includes('vehicle_badges.ztd')`);
  check(true, "Open in Texture Studio hands off .ztd dictionary cleanly");
  // Texture workspace (.ttpf pool) PNG dropzone -> studio_stage_texture_replace
  await show("textures");
  await until(`!!document.querySelector('.image-surface .dropzone-overlay')`);
  await evaluate(`(()=>{
    const surf = document.querySelector('.image-surface');
    const dt = new DataTransfer();
    dt.setData('text/plain', 'C:/Mods/custom_ui.png');
    surf.dispatchEvent(new DragEvent('drop', { bubbles: true, cancelable: true, dataTransfer: dt }));
  })()`);
  await until(
    `window.__a1Calls.some(c=>c.cmd==='studio_stage_texture_replace'&&c.args.pngPath==='C:/Mods/custom_ui.png'&&/^0x[0-9a-f]{16}$/i.test(c.args.keyHex||''))`,
  );
  check(true, "Dropping PNG onto Texture Studio workspace stages stock-key .dgtex replacement");
  await evaluate(`(async()=>{
    const { demoInvoke } = await import('./preview.js');
    window.__VISE_MOCK__ = null;
    delete window.__a1Calls;
    await demoInvoke('studio_clear_staged');
    await window.__VISE_STUDIO__.refreshStaged();
  })()`);
  check(
    await evaluate(
      `(async()=>{const {fixtureMesh}=await import('./preview.js');const {decodeMesh}=await import('./model_view.js');const {Reader,decodeImage}=await import('./binary.js');const data=new Uint8Array(fixtureMesh());const r=new Reader(data);r.take(16);r.str();r.str();const n=r.u32();r.take(n*12);const split=r.offset,attributes=new Uint8Array(n*(12+8+8+16)),packed=new Uint8Array(data.length+attributes.length);packed.set(data.subarray(0,split));packed.set(attributes,split);packed.set(data.subarray(split),split+attributes.length);new DataView(packed.buffer).setUint32(8,7,true);const m=decodeMesh(packed);let rejected=0;for(const bad of [data.subarray(0,20),new Uint8Array([...data,0])])try{decodeMesh(bad);}catch{rejected++;}return m.count===6&&m.joints.length===24&&m.weights.length===24&&rejected===2;})()`,
    ),
    "Frozen VMESH1 optional normals, UVs, joints, weights and truncation validated",
  );
  check(
    await evaluate(
      `(async()=>{const {fixtureCar}=await import('./preview.js');const {decodeMesh}=await import('./model_view.js');const data=new Uint8Array(fixtureCar()),m=decodeMesh(data);let rejected=0;for(const bad of [data.subarray(0,data.length-1),new Uint8Array([...data,0])])try{decodeMesh(bad);}catch{rejected++;}return m.submeshes.length===3&&m.submeshes[2].start===72&&m.submeshes[2].count===144&&m.uvs.length===288&&rejected===2;})()`,
    ),
    "Native v4 VMESH1 submesh extension, UVs, ranges and truncation validated",
  );
  check(
    await evaluate(
      `(async()=>{const {decodeImage}=await import('./binary.js');const parts=[],put=(v,n)=>{const b=new Uint8Array(n),d=new DataView(b.buffer);n===2?d.setUint16(0,v,true):d.setUint32(0,v,true);parts.push(b);},str=s=>{const b=new TextEncoder().encode(s);put(b.length,2);parts.push(b);};parts.push(new TextEncoder().encode('VIMG1'));put(1,2);[1,1,0,1].forEach(v=>put(v,4));str('rgba8');str('BC7');str('pixel');put(4,4);parts.push(new Uint8Array([10,20,30,255]));const bytes=new Uint8Array(parts.reduce((s,b)=>s+b.length,0));let o=0;parts.forEach(b=>{bytes.set(b,o);o+=b.length;});const img=decodeImage(bytes);let rejected=false;try{decodeImage(bytes.subarray(0,bytes.length-1));}catch{rejected=true;}return img.rgba[2]===30&&img.width===1&&rejected;})()`,
    ),
    "Frozen VIMG1 unaligned strings and truncated image rejection",
  );
  // Simulate a slow native response, then leave the view before it resolves.
  await evaluate(
    `(async()=>{const {demoInvoke}=await import('./preview.js');window.__VISE_MOCK__=async(c,a)=>{if(c==='studio_inspect_rpf_model'||c==='studio_load_rpf_model_vmesh1')await new Promise(r=>setTimeout(r,150));return demoInvoke(c,a);};window.__VISE_STUDIO__.show('models');await window.__VISE_STUDIO__.show('home');})()`,
  );
  await pause(250);
  check(
    await evaluate(
      'document.querySelectorAll("#stage > [data-view]").length===1 && document.querySelector("#inspector").hidden && !document.querySelector("#gl,#hud,.vp-toolbar")',
    ),
    "Late native responses cannot resurrect unmounted model views",
  );
  await send("Page.navigate", { url: origin + "/" });
  await until(
    "!!window.__VISE_STUDIO__?.current && !window.__VISE_STUDIO__.state.booting",
  );
  check(
    await evaluate(
      'window.__VISE_STUDIO__.state.view==="home" && document.querySelector("#inspector").hidden',
    ),
    "Missing game install still launches guided Home",
  );
  check(
    await evaluate(
      'document.querySelector("#runtime").textContent==="Select Game Folder"',
    ),
    "Missing runtime provides folder CTA",
  );
  await screenshot("home-no-install");
  await evaluate('document.querySelector("#runtime").click()');
  await until("window.__VISE_STUDIO__.state.bootstrap.rpfUnlocked");
  check(
    await evaluate(
      'document.querySelector("#runtime").textContent.includes("RPF9 Unlocked")',
    ),
    "Folder picker applies set_game_folder bootstrap",
  );
  const delayedBoot = await send("Page.addScriptToEvaluateOnNewDocument", {
    source: `window.__VISE_MOCK__=async(c,a)=>{if(c==='studio_bootstrap')await new Promise(r=>setTimeout(r,1200));return (await import('/preview.js')).demoInvoke(c,a);};`,
  });
  await send("Page.navigate", { url: origin + "/?demo=1" });
  await until(
    "!!window.__VISE_STUDIO__?.current && window.__VISE_STUDIO__.state.booting",
  );
  check(
    await evaluate(
      'document.querySelector("#stage > [data-view]").dataset.view==="home" && document.querySelector("#inspector").hidden',
    ),
    "Guided Home paints while native bootstrap is still pending",
  );
  await until("!window.__VISE_STUDIO__.state.booting");
  await send("Page.removeScriptToEvaluateOnNewDocument", {
    identifier: delayedBoot.identifier,
  });
  const css = await readFile(path.join(web, "styles.css"), "utf8"),
    html = await readFile(path.join(web, "index.html"), "utf8");
  check(!/name=["']viewport/.test(html), "No viewport meta");
  check(
    !/\*\s*::?-webkit-scrollbar/.test(css),
    "No universal scrollbar styling",
  );
  for (const name of ["outfit.woff2", "oswald.woff2"]) {
    const own = await readFile(path.join(web, "fonts", name));
    const manager = await readFile(
      path.join(web, "../../vise-manager/web/fonts", name),
    );
    check(own.equals(manager), "Manager font preserved: " + name);
  }
  check(
    errors.length === 0,
    "Zero uncaught browser errors: " + errors.join("\n"),
  );
  check(
    !graphicsLogs.some((s) =>
      /WebGL.*(?:INVALID|ERROR)|GL_INVALID|GL_OUT_OF_MEMORY/i.test(s),
    ),
    "Zero WebGL console errors: " + graphicsLogs.join("\n"),
  );
  const { readdir } = await import("node:fs/promises");
  const screenshots = (await readdir(artifacts)).filter((n) =>
    n.endsWith(".png"),
  ).length;
  const result = {
    result: "PASS",
    assertions: checks,
    screenshots,
    jsErrors: errors,
    webglErrors: graphicsLogs.filter((s) =>
      /WebGL.*(?:INVALID|ERROR)|GL_INVALID|GL_OUT_OF_MEMORY/i.test(s),
    ),
    widths: [1280, 1600],
    heights: [720, 900],
    dpr: [1, 1.25],
  };
  await writeFile(
    path.join(artifacts, "smoke-results.json"),
    JSON.stringify(result, null, 2),
  );
  console.log(
    `PASS | boot-smoke.mjs | ${checks} assertions | ${screenshots} screenshots | zero JS errors`,
  );
} finally {
  socket?.close();
  child.kill();
  server.close();
  await pause(500);
  await rm(profile, {
    recursive: true,
    force: true,
    maxRetries: 5,
    retryDelay: 300,
  }).catch(() => {});
}
