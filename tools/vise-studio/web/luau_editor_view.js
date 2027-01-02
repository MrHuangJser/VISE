// SPDX-License-Identifier: MIT
import { button, bytes, copy, el, scope, viewRoot } from "./ui.js";

const MAX_LUAU_BYTES = 256 * 1024;

const SNIPPETS = [
  {
    id: "vise.state",
    label: "vise.state",
    title: "Hot-reload persistent state table",
    code: [
      "-- Persistent table automatically preserved across live hot-reloads (up to 4 MiB)",
      'vise.state.count = (vise.state.count or 0) + 1',
      'vise.log("Reload count: " .. tostring(vise.state.count))',
    ].join("\n"),
  },
  {
    id: "vise.hotreload",
    label: "vise.hotreload",
    title: "vise.hotreload.preserve + generation check",
    code: [
      'local st = vise.hotreload.preserve("mod_state", function()',
      "    return {",
      "        enabled = true,",
      "        ticks = 0,",
      "    }",
      "end)",
      "if vise.hotreload.is_reloading() then",
      '    vise.log("Hot-reloaded generation " .. tostring(vise.hotreload.generation()))',
      "end",
    ].join("\n"),
  },
  {
    id: "vise.services",
    label: "vise.services",
    title: "Cross-mod versioned service provider & consumer",
    code: [
      'vise.services.register("my_mod.service", "1.0.0", {',
      "    ping = function(tag: string?)",
      '        return "pong:" .. tostring(tag or "ok")',
      "    end,",
      "})",
      "",
      'vise.services.on_ready("my_mod.service", function(api, info)',
      '    vise.log("Service ready: " .. info.name .. " v" .. info.version .. " -> " .. tostring(api.ping("init")))',
      "end)",
    ].join("\n"),
  },
  {
    id: "vise.law",
    label: "vise.law",
    title: "VISE 1.5 law / wanted / incident / recognition API",
    code: [
      "-- VISE 1.5 Law SDK: stars, incident snapshot, recognition & wanted events",
      "local stars = vise.law.stars()",
      "local inc = vise.law.incident()",
      "local rec = vise.law.recognition()",
      "if inc and inc.active and rec and rec.appearance_recognized then",
      '    vise.log(string.format("Wanted %d★ (pursuers=%d)", stars or 0, inc.pursuers or 0))',
      "end",
      'vise.events.on("vise.law.wanted_changed", function(ev)',
      '    vise.log(string.format("Wanted level %d -> %d", ev.from or 0, ev.to or 0))',
      "end)",
    ].join("\n"),
  },
  {
    id: "vise.gameui",
    label: "vise.gameui",
    title: "Native GameUI toast notice & prompt",
    code: [
      "if vise.gameui.available() then",
      '    vise.gameui.notice("toast", "VISE Mod", "Loaded and ready.", nil, 4.0)',
      "end",
    ].join("\n"),
  },
  {
    id: "vise.audio.engine_bind",
    label: "vise.audio.engine_bind",
    title: "RPM-driven custom engine audio with per-vehicle stock mute",
    code: [
      "local ok_veh, veh = pcall(vise.native.call, \"PED::GET_VEHICLE_PED_IS_IN\", \"h,b->h\", ped, false)",
      "if ok_veh and veh ~= nil and #veh == 16 then",
      "    local bind_id = vise.audio.engine_bind(veh, {",
      "        mute_stock_engine = true,",
      "        volume = 1.0,",
      "        near = 4.0,",
      "        far = 65.0,",
      "        loops = {",
      '            { path = "idle.opus", rpm = 900 },',
      '            { path = "mid.opus",  rpm = 3800 },',
      '            { path = "high.opus", rpm = 7600 },',
      "        },",
      "    })",
      "    vise.on_unload(function()",
      "        if bind_id then vise.audio.engine_unbind(bind_id) end",
      "    end)",
      "end",
    ].join("\n"),
  },
];

const HANDLE_IDENTS = new Set([
  "ped",
  "veh",
  "vehicle",
  "ent",
  "entity",
  "player_ped",
  "target_ped",
  "target_veh",
  "prop",
  "obj",
  "handle",
]);

function isHandleIdent(name) {
  const low = name.toLowerCase();
  return (
    HANDLE_IDENTS.has(low) ||
    /_(ped|veh|vehicle|entity|handle)$/.test(low)
  );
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

function lintLuauClient(relPath, content) {
  const diagnostics = [];
  const byteLen = new TextEncoder().encode(content).length;
  if (relPath.toLowerCase() === "settings.json") {
    if (byteLen > MAX_LUAU_BYTES) {
      diagnostics.push({
        line: 1,
        severity: "warning",
        code: "settings_large",
        message: `settings.json is ${bytes(byteLen)} (> 256 KiB).`,
      });
    }
    try {
      const parsed = JSON.parse(content);
      if (!parsed || typeof parsed !== "object" || Array.isArray(parsed)) {
        diagnostics.push({
          line: 1,
          severity: "warning",
          code: "settings_root",
          message: "settings.json should be a JSON object ({ ... }).",
        });
      }
    } catch (err) {
      diagnostics.push({
        line: 1,
        severity: "error",
        code: "invalid_json",
        message: "Invalid JSON: " + String(err.message || err),
      });
    }
    return {
      balanced: !diagnostics.some((d) => d.severity === "error"),
      diagnostics,
      byteLen,
    };
  }

  if (byteLen > MAX_LUAU_BYTES) {
    diagnostics.push({
      line: 1,
      severity: "error",
      code: "script_size_cap",
      message: `Script is ${bytes(byteLen)} (exceeds VISE 256 KiB per-script runtime cap).`,
    });
  }

  const tokens = [];
  const len = content.length;
  let i = 0;
  let line = 1;

  const matchLongOpen = (pos) => {
    if (content[pos] !== "[") return null;
    let eq = 0;
    let j = pos + 1;
    while (j < len && content[j] === "=") {
      eq++;
      j++;
    }
    return j < len && content[j] === "[" ? [eq, j + 1] : null;
  };
  const skipLong = (pos, eq) => {
    while (pos < len) {
      if (content[pos] === "\n") {
        line++;
        pos++;
        continue;
      }
      if (content[pos] === "]") {
        let j = pos + 1;
        let c = 0;
        while (j < len && content[j] === "=" && c < eq) {
          c++;
          j++;
        }
        if (c === eq && j < len && content[j] === "]") return j + 1;
      }
      pos++;
    }
    return -1;
  };

  while (i < len) {
    const ch = content[i];
    if (ch === "\n") {
      line++;
      i++;
      continue;
    }
    if (/\s/.test(ch)) {
      i++;
      continue;
    }
    if (ch === "-" && content[i + 1] === "-") {
      const startLine = line;
      const longOpen = matchLongOpen(i + 2);
      if (longOpen) {
        const end = skipLong(longOpen[1], longOpen[0]);
        if (end < 0) {
          diagnostics.push({
            line: startLine,
            severity: "error",
            code: "unclosed_comment",
            message: "Unterminated block comment '--[['.",
          });
          break;
        }
        i = end;
      } else {
        i += 2;
        while (i < len && content[i] !== "\n") i++;
      }
      continue;
    }
    if (ch === "[") {
      const longOpen = matchLongOpen(i);
      if (longOpen) {
        const startLine = line;
        const end = skipLong(longOpen[1], longOpen[0]);
        if (end < 0) {
          diagnostics.push({
            line: startLine,
            severity: "error",
            code: "unclosed_string",
            message: "Unterminated long string '[['.",
          });
          break;
        }
        tokens.push({ line: startLine, type: "sym", val: "STR" });
        i = end;
        continue;
      }
    }
    if (ch === '"' || ch === "'" || ch === "`") {
      const quote = ch;
      const startLine = line;
      i++;
      let closed = false;
      while (i < len) {
        const c = content[i];
        if (c === "\\" && i + 1 < len) {
          if (content[i + 1] === "\n") line++;
          i += 2;
          continue;
        }
        if (c === "\n") {
          if (quote !== "`") break;
          line++;
        }
        if (c === quote) {
          closed = true;
          i++;
          break;
        }
        i++;
      }
      if (!closed) {
        diagnostics.push({
          line: startLine,
          severity: "error",
          code: "unclosed_string",
          message: `Unterminated string literal starting with '${quote}'.`,
        });
      }
      tokens.push({ line: startLine, type: "sym", val: "STR" });
      continue;
    }
    if (/[A-Za-z_]/.test(ch)) {
      const start = i;
      i++;
      while (i < len && /[A-Za-z0-9_]/.test(content[i])) i++;
      tokens.push({ line, type: "word", val: content.slice(start, i) });
      continue;
    }
    if (/[0-9]/.test(ch)) {
      const start = i;
      i++;
      while (i < len && /[A-Za-z0-9_.]/.test(content[i])) i++;
      tokens.push({ line, type: "sym", val: content.slice(start, i) });
      continue;
    }
    const two = content.slice(i, i + 2);
    if (
      ["==", "~=", "<=", ">=", "..", "::", "->", "+=", "-=", "*=", "/="].includes(
        two,
      )
    ) {
      tokens.push({ line, type: "sym", val: two });
      i += 2;
      continue;
    }
    tokens.push({ line, type: "sym", val: ch });
    i++;
  }

  const brackets = [];
  const blocks = [];
  let uiDepth = 0;
  let pendingUiParen = null;
  let exprIfDepth = 0;

  const isExprPrefix = (idx) => {
    if (idx === 0) return false;
    const prev = tokens[idx - 1];
    if (prev.type === "sym") {
      return [
        "=", "(", ",", "{", "[", "+", "-", "*", "/", "..", "==", "~=", "<", ">", "<=", ">=", "+=", "-=",
      ].includes(prev.val);
    }
    return ["return", "and", "or", "not", "then", "else"].includes(prev.val);
  };

  for (let idx = 0; idx < tokens.length; idx++) {
    const tok = tokens[idx];
    if (tok.type === "sym") {
      if (tok.val === "(") {
        brackets.push(["(", tok.line]);
        if (
          idx >= 5 &&
          tokens[idx - 5].val === "vise" &&
          tokens[idx - 4].val === "." &&
          tokens[idx - 3].val === "ui" &&
          tokens[idx - 2].val === "." &&
          (tokens[idx - 1].val === "on_menu" || tokens[idx - 1].val === "on_hud")
        ) {
          pendingUiParen = brackets.length;
        }
      } else if (tok.val === "[" || tok.val === "{") {
        brackets.push([tok.val, tok.line]);
      } else if (tok.val === ")" || tok.val === "]" || tok.val === "}") {
        const expected = tok.val === ")" ? "(" : tok.val === "]" ? "[" : "{";
        if (pendingUiParen !== null && tok.val === ")" && brackets.length <= pendingUiParen) {
          pendingUiParen = null;
        }
        const top = brackets.pop();
        if (!top) {
          diagnostics.push({
            line: tok.line,
            severity: "error",
            code: "bracket_mismatch",
            message: `Unmatched closing '${tok.val}'.`,
          });
        } else if (top[0] !== expected) {
          diagnostics.push({
            line: tok.line,
            severity: "error",
            code: "bracket_mismatch",
            message: `Unexpected '${tok.val}'; expected match for '${top[0]}' from line ${top[1]}.`,
          });
        }
      } else if (["==", "~=", ">", "<"].includes(tok.val)) {
        const prev = tokens[idx - 1];
        const next = tokens[idx + 1];
        const leftHandle = prev?.type === "word" && isHandleIdent(prev.val);
        const rightZero =
          next?.type === "sym" &&
          (next.val === "0" || (tok.val === "<" && next.val === "1"));
        const rightHandle = next?.type === "word" && isHandleIdent(next.val);
        const leftZero = prev?.type === "sym" && prev.val === "0";
        if (
          (leftHandle && rightZero) ||
          (leftZero && rightHandle && (tok.val === "==" || tok.val === "~="))
        ) {
          const name = leftHandle ? prev.val : next.val;
          diagnostics.push({
            line: tok.line,
            severity: "warning",
            code: "handle_zero_compare",
            message: `'${name} ${tok.val} 0' pitfall: GTA VI 1.0.2.1 handles are 16-byte binary strings (ViseHandle). Use vise.native.handle_valid(${name}) or (${name} ~= nil and #${name} == 16).`,
          });
        }
      }
    } else if (tok.type === "word") {
      if (tok.val === "function") {
        const isUi = pendingUiParen !== null;
        if (isUi) {
          uiDepth++;
          pendingUiParen = null;
        }
        blocks.push(["function", tok.line, isUi]);
      } else if (tok.val === "if") {
        if (isExprPrefix(idx)) exprIfDepth++;
        else blocks.push(["if", tok.line, false]);
      } else if (tok.val === "else") {
        if (exprIfDepth > 0) exprIfDepth--;
      } else if (tok.val === "do" || tok.val === "repeat") {
        blocks.push([tok.val, tok.line, false]);
      } else if (tok.val === "until") {
        const top = blocks.pop();
        if (!top) {
          diagnostics.push({
            line: tok.line,
            severity: "error",
            code: "block_mismatch",
            message: "Unmatched 'until' without 'repeat'.",
          });
        } else if (top[0] !== "repeat") {
          if (top[2]) uiDepth = Math.max(0, uiDepth - 1);
          diagnostics.push({
            line: tok.line,
            severity: "error",
            code: "block_mismatch",
            message: `Unexpected 'until' closing '${top[0]}' from line ${top[1]}.`,
          });
        }
      } else if (tok.val === "end") {
        const top = blocks.pop();
        if (!top) {
          diagnostics.push({
            line: tok.line,
            severity: "error",
            code: "block_mismatch",
            message: "Unmatched 'end' with no open block.",
          });
        } else if (top[0] === "repeat") {
          diagnostics.push({
            line: tok.line,
            severity: "error",
            code: "block_mismatch",
            message: `Unexpected 'end'; 'repeat' on line ${top[1]} closes with 'until'.`,
          });
        } else if (top[2]) {
          uiDepth = Math.max(0, uiDepth - 1);
        }
      } else if (
        (tok.val === "call" || tok.val === "call_by_hash") &&
        idx >= 4 &&
        tokens[idx - 4].val === "vise" &&
        tokens[idx - 3].val === "." &&
        tokens[idx - 2].val === "native" &&
        tokens[idx - 1].val === "."
      ) {
        if (uiDepth > 0) {
          diagnostics.push({
            line: tok.line,
            severity: "error",
            code: "native_on_ui_thread",
            message: `vise.native.${tok.val} inside vise.ui.on_menu / on_hud render callback. Move native calls to vise.on_tick.`,
          });
        } else if (tokens[idx + 1]?.val === "(") {
          let hasPcall = false;
          for (let j = idx - 1; j >= 0 && tokens[j].line === tok.line; j--) {
            if (tokens[j].type === "word" && (tokens[j].val === "pcall" || tokens[j].val === "xpcall")) {
              hasPcall = true;
              break;
            }
          }
          if (!hasPcall) {
            diagnostics.push({
              line: tok.line,
              severity: "warning",
              code: "native_call_unguarded",
              message: `Direct vise.native.${tok.val}(...) without pcall may abort the tick coroutine on an invalid handle.`,
            });
          }
        }
      }
    }
  }

  for (const [open, openLine] of brackets) {
    diagnostics.push({
      line: openLine,
      severity: "error",
      code: "unclosed_bracket",
      message: `Unclosed '${open}' opened on line ${openLine}.`,
    });
  }
  for (const [blk, openLine] of blocks) {
    diagnostics.push({
      line: openLine,
      severity: "error",
      code: "unclosed_block",
      message: `Unclosed '${blk}' block from line ${openLine} (missing '${blk === "repeat" ? "until" : "end"}').`,
    });
  }

  diagnostics.sort((a, b) => a.line - b.line || (a.severity === "error" ? -1 : 1));
  return {
    balanced: !diagnostics.some((d) => d.severity === "error"),
    diagnostics,
    byteLen,
  };
}

// Browser-preview local store when running without the Tauri backend.
const previewScripts = new Map([
  [
    "scripts/main.luau",
    [
      "-- VISE 1.4.0 Luau Script",
      'local st = vise.hotreload.preserve("main", function()',
      "    return { ticks = 0 }",
      "end)",
      "",
      "vise.on_tick(function(dt)",
      "    st.ticks += 1",
      "end)",
      "",
    ].join("\n"),
  ],
]);

export function mount(ctx, options = {}) {
  const root = viewRoot("scripts");
  root.classList.add("luau-view");
  const life = scope(root);

  const isPreviewFallback = () => ctx.preview && !window.__VISE_MOCK__;

  let files = [];
  let activePath = null;
  let savedContent = "";
  let dirty = false;
  let busy = false;
  let hashSeq = 0;
  let lastHash = { joaat32: "", hash64: "" };

  // Header bar
  const head = el("div", "luau-head");
  const titleGroup = el("div", "luau-title-group");
  const activeLabel = el("strong", "mono", "No script selected");
  const dirtyBadge = el("span", "pill is-warn", "Unsaved");
  dirtyBadge.hidden = true;
  titleGroup.append(el("span", "eyebrow", "LUAU EDITOR"), activeLabel, dirtyBadge);

  const balancePill = el("span", "pill luau-status-pill", "Ready");
  const saveBtn = button("Save (Ctrl+S)", () => saveActive(false));
  const reloadBtn = button(
    "Save & Hot-Reload via DevBridge",
    () => saveActive(true),
    "accent",
  );
  const formatBtn = button("Format JSON", formatSettingsJson);
  formatBtn.hidden = true;
  const backBtn = button("Staged Mod", () => ctx.show("staged"));

  const headActions = el("div", "luau-head-actions");
  headActions.append(balancePill, formatBtn, saveBtn, reloadBtn, backBtn);
  head.append(titleGroup, headActions);

  // VISE 1.4/1.5 Snippet bar
  const snippetBar = el("div", "luau-snippets");
  snippetBar.append(el("span", "muted mono", "Snippets:"));
  for (const sn of SNIPPETS) {
    const btn = button(sn.label, () => insertAtCursor(sn.code + "\n"), "luau-chip");
    btn.title = sn.title;
    snippetBar.append(btn);
  }

  // Main 2-column workspace
  const workspace = el("div", "luau-workspace");

  // Left sidebar: File tree + Hash Lookup
  const sidebar = el("aside", "luau-sidebar pane-scroll");
  const filesHead = el("div", "head-line");
  filesHead.append(el("span", "eyebrow", "STAGED SCRIPTS"));
  const fileList = el("div", "luau-files");

  const newForm = el("form", "luau-new-form");
  const newPathInput = el("input");
  newPathInput.placeholder = "scripts/helper.luau";
  newPathInput.setAttribute("aria-label", "New staged script path");
  const newSubmit = el("button", "", "+ Create");
  newSubmit.type = "submit";
  newForm.append(newPathInput, newSubmit);

  const fileActions = el("div", "luau-file-actions");
  const addSettingsBtn = button("+ settings.json", () =>
    createScript("settings.json", '{\n  "enabled": true,\n  "debug_log": false\n}\n'),
  );
  const deleteBtn = button("Delete File", () => deleteActive());
  fileActions.append(addSettingsBtn, deleteBtn);

  // Hash Lookup panel (wires commands::hash_lookup)
  const hashBox = el("section", "luau-hash-box");
  const hashInput = el("input");
  hashInput.placeholder = "Hash lookup (e.g. comet2)";
  hashInput.setAttribute("aria-label", "JOAAT32 and Murmur3-64 hash lookup");
  const hashOut32 = el("div", "mono muted", "JOAAT32: --");
  const hashOut64 = el("div", "mono muted", "MM3-64:  --");
  const hashBtns = el("div", "luau-file-actions");
  const ins32 = button("Insert 32", () => lastHash.joaat32 && insertAtCursor(lastHash.joaat32));
  const ins64 = button("Insert 64", () => lastHash.hash64 && insertAtCursor(`"${lastHash.hash64}"`));
  const copyHashBtn = button("Copy", () =>
    ctx.run(async () => {
      if (!lastHash.joaat32) return;
      await copy(`${lastHash.joaat32} / ${lastHash.hash64}`);
      ctx.toast("Copied hashes");
    }),
  );
  ins32.disabled = ins64.disabled = copyHashBtn.disabled = true;
  hashBtns.append(ins32, ins64, copyHashBtn);
  hashBox.append(
    el("div", "eyebrow", "HASH LOOKUP"),
    hashInput,
    hashOut32,
    hashOut64,
    hashBtns,
  );

  sidebar.append(filesHead, fileList, newForm, fileActions, hashBox);

  // Center Editor pane
  const main = el("section", "luau-main");
  const editorWrap = el("div", "luau-editor-wrap");
  const gutter = el("pre", "luau-gutter mono", "1");
  gutter.setAttribute("aria-hidden", "true");
  const textarea = el("textarea", "luau-textarea mono pane-scroll");
  textarea.spellcheck = false;
  textarea.setAttribute("wrap", "off");
  textarea.setAttribute("aria-label", "Luau script editor");
  textarea.placeholder = "Select or create a staged scripts/*.luau or settings.json file...";
  editorWrap.append(gutter, textarea);

  const diagBar = el("div", "luau-diag-bar");
  const cursorInfo = el("span", "mono muted", "Ln 1, Col 1 · 0 B / 256 KB");
  const feedback = el("span", "mono muted", "");
  diagBar.append(cursorInfo, feedback);

  const diagList = el("div", "luau-diag-list pane-scroll");

  main.append(editorWrap, diagBar, diagList);
  workspace.append(sidebar, main);
  root.append(head, snippetBar, workspace);
  ctx.stage.append(root);

  function syncButtons() {
    const hasFile = !!activePath;
    textarea.disabled = !hasFile;
    saveBtn.disabled = busy || !hasFile;
    reloadBtn.disabled = busy || !hasFile;
    deleteBtn.disabled = busy || !hasFile;
    formatBtn.hidden = !(activePath && activePath.toLowerCase() === "settings.json");
    dirtyBadge.hidden = !dirty;
    addSettingsBtn.hidden = files.some((f) => f.relPath.toLowerCase() === "settings.json");
  }

  function updateGutter() {
    const lines = textarea.value.split("\n").length;
    const nums = [];
    for (let n = 1; n <= Math.max(1, lines); n++) nums.push(n);
    gutter.textContent = nums.join("\n");
    gutter.scrollTop = textarea.scrollTop;
  }

  function updateCursor() {
    const val = textarea.value;
    const pos = textarea.selectionStart || 0;
    const before = val.slice(0, pos);
    const lines = before.split("\n");
    const ln = lines.length;
    const col = lines[lines.length - 1].length + 1;
    const totalLines = val.split("\n").length;
    const size = new TextEncoder().encode(val).length;
    cursorInfo.textContent = `Ln ${ln}, Col ${col} · ${totalLines} lines · ${bytes(size)} / 256 KB`;
  }

  function jumpToLine(lineNo) {
    const lines = textarea.value.split("\n");
    const clamped = Math.max(1, Math.min(lines.length, lineNo));
    let offset = 0;
    for (let k = 0; k < clamped - 1; k++) offset += lines[k].length + 1;
    const end = offset + (lines[clamped - 1]?.length || 0);
    textarea.focus();
    textarea.setSelectionRange(offset, end);
    const approxLineHeight = 19.2;
    textarea.scrollTop = Math.max(0, (clamped - 4) * approxLineHeight);
    gutter.scrollTop = textarea.scrollTop;
    updateCursor();
  }

  function renderDiagnostics(diags, balanced) {
    const errN = diags.filter((d) => d.severity === "error").length;
    const warnN = diags.filter((d) => d.severity === "warning").length;
    if (!activePath) {
      balancePill.textContent = "No file";
      balancePill.className = "pill luau-status-pill";
    } else if (errN > 0) {
      balancePill.textContent = `${errN} error${errN === 1 ? "" : "s"}${warnN ? ` · ${warnN} warn` : ""}`;
      balancePill.className = "pill luau-status-pill is-error";
    } else if (warnN > 0) {
      balancePill.textContent = `Balanced · ${warnN} warning${warnN === 1 ? "" : "s"}`;
      balancePill.className = "pill luau-status-pill is-warn";
    } else {
      balancePill.textContent = "Balanced · 0 issues";
      balancePill.className = "pill luau-status-pill is-ok";
    }

    diagList.replaceChildren();
    if (!activePath) return;
    if (!diags.length) {
      diagList.append(
        el("div", "mono muted luau-diag-empty", "No syntax, bracket, block, or VISE ABI lint issues."),
      );
      return;
    }
    for (const d of diags) {
      const row = button(
        `Ln ${d.line} [${d.severity.toUpperCase()}] ${d.message}`,
        () => jumpToLine(d.line),
        "luau-diag-item " + (d.severity === "error" ? "is-error" : "is-warn"),
      );
      diagList.append(row);
    }
  }

  function runLiveLint() {
    if (!activePath) {
      renderDiagnostics([], true);
      return;
    }
    const res = lintLuauClient(activePath, textarea.value);
    renderDiagnostics(res.diagnostics, res.balanced);
  }

  function insertAtCursor(snippet) {
    if (!activePath) {
      ctx.toast("Create or select a script first.");
      return;
    }
    const start = textarea.selectionStart ?? textarea.value.length;
    const end = textarea.selectionEnd ?? start;
    const val = textarea.value;
    const lineStart = val.lastIndexOf("\n", start - 1) + 1;
    const indent = (val.slice(lineStart, start).match(/^[ \t]*/) || [""])[0];
    const indented = snippet
      .split("\n")
      .map((ln, idx) => (idx === 0 || !ln ? ln : indent + ln))
      .join("\n");
    textarea.value = val.slice(0, start) + indented + val.slice(end);
    const nextPos = start + indented.length;
    textarea.focus();
    textarea.setSelectionRange(nextPos, nextPos);
    dirty = textarea.value !== savedContent;
    updateGutter();
    updateCursor();
    runLiveLint();
    syncButtons();
  }

  function formatSettingsJson() {
    if (!activePath || activePath.toLowerCase() !== "settings.json") return;
    try {
      const parsed = JSON.parse(textarea.value);
      textarea.value = JSON.stringify(parsed, null, 2) + "\n";
      dirty = textarea.value !== savedContent;
      updateGutter();
      updateCursor();
      runLiveLint();
      syncButtons();
    } catch (err) {
      feedback.textContent = "Cannot format: " + String(err.message || err);
    }
  }

  function renderFileList() {
    fileList.replaceChildren();
    if (!files.length) {
      fileList.append(
        el(
          "div",
          "muted luau-empty-tree",
          "No staged scripts yet. Create scripts/main.luau below or pick a template in Add-ons.",
        ),
      );
      return;
    }
    for (const f of files) {
      const active = f.relPath === activePath;
      const row = button("", () => openFile(f.relPath), "luau-file-row" + (active ? " active" : ""));
      const badge =
        f.errorCount > 0
          ? el("small", "is-error mono", `${f.errorCount}E`)
          : f.warningCount > 0
            ? el("small", "is-warn mono", `${f.warningCount}W`)
            : el("small", "muted mono", `${f.lineCount}L`);
      row.append(el("span", "mono", f.relPath), badge);
      fileList.append(row);
    }
  }

  async function apiListScripts() {
    if (isPreviewFallback()) {
      return Array.from(previewScripts.entries()).map(([relPath, content]) => {
        const res = lintLuauClient(relPath, content);
        return {
          relPath,
          name: relPath.split("/").pop(),
          kind: relPath === "settings.json" ? "settings" : "luau",
          sizeBytes: res.byteLen,
          lineCount: content.split("\n").length,
          errorCount: res.diagnostics.filter((d) => d.severity === "error").length,
          warningCount: res.diagnostics.filter((d) => d.severity === "warning").length,
        };
      });
    }
    return ctx.invoke("studio_list_staged_scripts");
  }

  async function apiReadScript(relPath) {
    if (isPreviewFallback()) {
      const content = previewScripts.get(relPath);
      if (content === undefined) throw new Error(`Staged file '${relPath}' not found.`);
      const res = lintLuauClient(relPath, content);
      return {
        relPath,
        name: relPath.split("/").pop(),
        kind: relPath === "settings.json" ? "settings" : "luau",
        content,
        sizeBytes: res.byteLen,
        lineCount: content.split("\n").length,
        balanced: res.balanced,
        diagnostics: res.diagnostics,
      };
    }
    return ctx.invoke("studio_read_staged_script", { relPath });
  }

  async function apiWriteScript(relPath, content) {
    if (isPreviewFallback()) {
      previewScripts.set(relPath, content);
      const res = lintLuauClient(relPath, content);
      return {
        relPath,
        name: relPath.split("/").pop(),
        kind: relPath === "settings.json" ? "settings" : "luau",
        content,
        sizeBytes: res.byteLen,
        lineCount: content.split("\n").length,
        balanced: res.balanced,
        diagnostics: res.diagnostics,
      };
    }
    return ctx.invoke("studio_write_staged_script", { relPath, content });
  }

  async function apiDeleteScript(relPath) {
    if (isPreviewFallback()) {
      previewScripts.delete(relPath);
      return apiListScripts();
    }
    return ctx.invoke("studio_delete_staged_script", { relPath });
  }

  async function refreshTree(selectTarget = null) {
    files = await apiListScripts();
    if (!life.alive) return;
    renderFileList();
    syncButtons();
    const next =
      (selectTarget && files.find((f) => f.relPath === selectTarget)?.relPath) ||
      (activePath && files.find((f) => f.relPath === activePath)?.relPath) ||
      files[0]?.relPath ||
      null;
    if (next && next !== activePath) {
      await openFile(next);
    } else if (!next) {
      activePath = null;
      savedContent = "";
      dirty = false;
      activeLabel.textContent = "No script selected";
      textarea.value = "";
      updateGutter();
      updateCursor();
      renderDiagnostics([], true);
      syncButtons();
    }
  }

  async function openFile(relPath) {
    try {
      const doc = await apiReadScript(relPath);
      if (!life.alive) return;
      activePath = doc.relPath;
      savedContent = doc.content;
      dirty = false;
      activeLabel.textContent = doc.relPath;
      textarea.value = doc.content;
      updateGutter();
      updateCursor();
      renderDiagnostics(doc.diagnostics || [], doc.balanced);
      renderFileList();
      syncButtons();
      feedback.textContent = `Opened ${doc.relPath}`;
    } catch (e) {
      if (life.alive) feedback.textContent = String(e.message || e);
    }
  }

  async function createScript(rawPath, starterContent = null) {
    let target = rawPath.trim().replace(/\\/g, "/");
    if (!target) return;
    if (target.toLowerCase() !== "settings.json") {
      if (!target.toLowerCase().startsWith("scripts/")) target = "scripts/" + target;
      if (!target.toLowerCase().endsWith(".luau")) target += ".luau";
    }
    const content =
      starterContent ??
      (target.toLowerCase() === "settings.json"
        ? '{\n  "enabled": true,\n  "debug_log": false\n}\n'
        : [
            `-- ${target}`,
            'local st = vise.hotreload.preserve("state", function()',
            "    return { enabled = true }",
            "end)",
            "",
            "vise.on_tick(function(dt)",
            "    if not st.enabled then return end",
            "end)",
            "",
          ].join("\n"));
    busy = true;
    syncButtons();
    try {
      const saved = await apiWriteScript(target, content);
      await ctx.refreshStaged();
      if (!life.alive) return;
      activePath = saved.relPath;
      savedContent = saved.content;
      dirty = false;
      activeLabel.textContent = saved.relPath;
      textarea.value = saved.content;
      files = await apiListScripts();
      if (!life.alive) return;
      renderFileList();
      updateGutter();
      updateCursor();
      renderDiagnostics(saved.diagnostics || [], saved.balanced);
      feedback.textContent = `Created ${saved.relPath}`;
      ctx.toast(`Created ${saved.relPath}`);
    } catch (e) {
      if (life.alive) {
        feedback.textContent = String(e.message || e);
        ctx.toast(feedback.textContent);
      }
    } finally {
      busy = false;
      if (life.alive) syncButtons();
    }
  }

  async function saveActive(hotReload) {
    if (!activePath || busy) return;
    busy = true;
    syncButtons();
    feedback.textContent = hotReload ? "Saving & hot-reloading..." : "Saving...";
    try {
      const saved = await apiWriteScript(activePath, textarea.value);
      await ctx.refreshStaged();
      if (!life.alive) return;
      savedContent = saved.content;
      dirty = false;
      files = await apiListScripts();
      if (!life.alive) return;
      renderFileList();
      renderDiagnostics(saved.diagnostics || [], saved.balanced);
      if (!hotReload) {
        feedback.textContent = `Saved ${saved.relPath} (${bytes(saved.sizeBytes)})`;
        ctx.toast(`Saved ${saved.relPath}`);
      } else {
        const r = ctx.runner();
        const modName = (localStorage.getItem("vise.modName") || "my-vise-mod").trim();
        let installNote = "";
        if (r && !isPreviewFallback()) {
          try {
            await ctx.invoke("studio_install_staged", {
              runnerPath: r.path,
              modName,
              meta: {
                name: localStorage.getItem("vise.modDisplayName") || null,
                version: localStorage.getItem("vise.modVersion") || "1.0.0",
                author: localStorage.getItem("vise.modAuthor") || null,
                loadOrder: Number.parseInt(localStorage.getItem("vise.modLoadOrder") || "0", 10) || 0,
              },
            });
            installNote = `Pushed ${modName} · `;
          } catch (instErr) {
            installNote = `Stage saved (install skipped: ${String(instErr.message || instErr)}) · `;
          }
        }
        const res = await ctx.invoke("studio_devbridge_hot_reload", {
          runnerRoot: r?.path || null,
          rescanVfs: true,
        });
        if (!life.alive) return;
        const msg = `${installNote}${res.ok ? "Hot-Reload OK" : "DevBridge Offline"}: ${res.detail || res.endpoint || ""}`;
        feedback.textContent = msg;
        ctx.toast(msg);
      }
    } catch (e) {
      if (life.alive) {
        feedback.textContent = String(e.message || e);
        ctx.toast(feedback.textContent);
      }
    } finally {
      busy = false;
      if (life.alive) syncButtons();
    }
  }

  async function deleteActive() {
    if (!activePath || busy) return;
    const removing = activePath;
    busy = true;
    syncButtons();
    try {
      files = await apiDeleteScript(removing);
      await ctx.refreshStaged();
      if (!life.alive) return;
      activePath = null;
      await refreshTree();
      feedback.textContent = `Deleted ${removing}`;
      ctx.toast(`Deleted ${removing}`);
    } catch (e) {
      if (life.alive) feedback.textContent = String(e.message || e);
    } finally {
      busy = false;
      if (life.alive) syncButtons();
    }
  }

  // Hash lookup handler
  hashInput.oninput = async () => {
    const q = hashInput.value.trim();
    const req = ++hashSeq;
    if (!q) {
      lastHash = { joaat32: "", hash64: "" };
      hashOut32.textContent = "JOAAT32: --";
      hashOut64.textContent = "MM3-64:  --";
      ins32.disabled = ins64.disabled = copyHashBtn.disabled = true;
      return;
    }
    try {
      const res = await ctx.invoke("hash_lookup", { input: q });
      if (!life.alive || req !== hashSeq) return;
      lastHash = { joaat32: res.joaat32, hash64: res.hash64 };
      hashOut32.textContent = `JOAAT32: ${res.joaat32}`;
      hashOut64.textContent = `MM3-64:  ${res.hash64}`;
      ins32.disabled = ins64.disabled = copyHashBtn.disabled = false;
    } catch {
      if (!life.alive || req !== hashSeq) return;
      const j32 = joaat32Js(q);
      lastHash = { joaat32: j32, hash64: "" };
      hashOut32.textContent = `JOAAT32: ${j32}`;
      hashOut64.textContent = "MM3-64:  (desktop backend)";
      ins32.disabled = copyHashBtn.disabled = false;
      ins64.disabled = true;
    }
  };

  newForm.onsubmit = (event) => {
    event.preventDefault();
    const raw = newPathInput.value.trim();
    if (!raw) return;
    newPathInput.value = "";
    createScript(raw);
  };

  textarea.addEventListener("scroll", () => {
    gutter.scrollTop = textarea.scrollTop;
  });

  textarea.addEventListener("input", () => {
    dirty = textarea.value !== savedContent;
    updateGutter();
    updateCursor();
    runLiveLint();
    syncButtons();
  });

  textarea.addEventListener("keyup", updateCursor);
  textarea.addEventListener("click", updateCursor);

  textarea.addEventListener("keydown", (e) => {
    if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === "s") {
      e.preventDefault();
      saveActive(e.shiftKey);
      return;
    }
    if (e.key === "Tab") {
      e.preventDefault();
      const val = textarea.value;
      const start = textarea.selectionStart;
      const end = textarea.selectionEnd;
      if (start === end && !e.shiftKey) {
        textarea.value = val.slice(0, start) + "    " + val.slice(end);
        textarea.setSelectionRange(start + 4, start + 4);
      } else {
        const lineStart = val.lastIndexOf("\n", start - 1) + 1;
        const block = val.slice(lineStart, end);
        const lines = block.split("\n");
        let deltaStart = 0;
        let deltaTotal = 0;
        const updated = lines.map((ln, idx) => {
          if (e.shiftKey) {
            const cut = ln.startsWith("    ") ? 4 : ln.startsWith("\t") ? 1 : (ln.match(/^ +/)?.[0].length || 0);
            if (idx === 0) deltaStart = -Math.min(cut, start - lineStart);
            deltaTotal -= cut;
            return ln.slice(cut);
          }
          if (idx === 0) deltaStart = 4;
          deltaTotal += 4;
          return "    " + ln;
        });
        textarea.value = val.slice(0, lineStart) + updated.join("\n") + val.slice(end);
        textarea.setSelectionRange(Math.max(lineStart, start + deltaStart), Math.max(lineStart, end + deltaTotal));
      }
      dirty = textarea.value !== savedContent;
      updateGutter();
      updateCursor();
      runLiveLint();
      syncButtons();
      return;
    }
    if (e.key === "Enter") {
      const val = textarea.value;
      const start = textarea.selectionStart;
      const end = textarea.selectionEnd;
      const lineStart = val.lastIndexOf("\n", start - 1) + 1;
      const curLine = val.slice(lineStart, start);
      const baseIndent = (curLine.match(/^[ \t]*/) || [""])[0];
      const extra =
        /(?:\b(?:then|do|repeat|else)\s*$|\bfunction\b[^)]*\)\s*$|\{\s*$)/.test(
          curLine.trimEnd(),
        )
          ? "    "
          : "";
      if (baseIndent || extra) {
        e.preventDefault();
        const ins = "\n" + baseIndent + extra;
        textarea.value = val.slice(0, start) + ins + val.slice(end);
        const pos = start + ins.length;
        textarea.setSelectionRange(pos, pos);
        dirty = textarea.value !== savedContent;
        updateGutter();
        updateCursor();
        runLiveLint();
        syncButtons();
      }
    }
  });

  life.on(window, "keydown", (e) => {
    if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === "s" && activePath) {
      e.preventDefault();
      saveActive(e.shiftKey);
    }
  });

  life.ready = (async () => {
    await refreshTree(options.relPath || null);
  })();

  return life;
}
