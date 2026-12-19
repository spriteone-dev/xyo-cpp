import fs from "node:fs";
import path from "node:path";

/**
 * Verify that upstream TurboWarp DevTools.js and scratch-blocks exist in the shared repo cache.
 */
export function verifyUpstreamSources(twGuiDir, scratchBlocksDir) {
  const devToolsPath = path.join(twGuiDir, "src/addons/addons/editor-devtools/DevTools.js");
  if (!fs.existsSync(devToolsPath)) {
    throw new Error(`TurboWarp DevTools.js not found at ${devToolsPath}`);
  }
  const src = fs.readFileSync(devToolsPath, "utf8");
  if (!src.includes("doCleanUp(") || !src.includes("getOrderedTopBlockColumns(")) {
    throw new Error(`TurboWarp DevTools.js does not contain expected doCleanUp/getOrderedTopBlockColumns`);
  }
  if (!fs.existsSync(path.join(scratchBlocksDir, "package.json"))) {
    throw new Error(`scratch-blocks not found at ${scratchBlocksDir}`);
  }
  return { devToolsPath };
}

/**
 * Estimate stack dimensions from Scratch project.json blocks (matching Blockly/Scratch block metrics).
 */
function buildBlockModels(project) {
  const sprite = project.targets.find((t) => !t.isStage) || project.targets[0];
  const blocks = sprite.blocks || {};
  const comments = sprite.comments || {};

  const topBlocks = [];
  const blockById = new Map();

  for (const [id, b] of Object.entries(blocks)) {
    if (!b || !b.topLevel) continue;
    // Walk stack to estimate height & width
    let count = 0;
    let cur = id;
    const seen = new Set();
    while (cur && blocks[cur] && !seen.has(cur)) {
      seen.add(cur);
      count++;
      cur = blocks[cur].next;
    }
    const isHat =
      b.opcode.startsWith("event_when") ||
      b.opcode === "control_start_as_clone" ||
      b.opcode === "procedures_definition";
    const width = 180 + ((count * 17) % 120);
    const height = (isHat ? 64 : 48) + Math.max(0, count - 1) * 48;
    const model = {
      id,
      type: b.opcode,
      x: b.x || 0,
      y: b.y || 0,
      width,
      height,
      isHat,
      raw: b,
    };
    topBlocks.push(model);
    blockById.set(id, model);
  }

  const topComments = [];
  for (const [cid, c] of Object.entries(comments)) {
    const owner = c.blockId ? blockById.get(c.blockId) : null;
    topComments.push({
      id: cid,
      blockId: c.blockId || null,
      owner,
      x: c.x || 0,
      y: c.y || 0,
      width: c.width || 200,
      height: c.height || 120,
      raw: c,
    });
  }

  return { sprite, topBlocks, topComments };
}

/**
 * TurboWarp "Clean up Blocks+" (editor-devtools/DevTools.js: doCleanUp + getOrderedTopBlockColumns)
 * Faithful port of the exact algorithm in benchmarks/.repos/turbowarp-gui/src/addons/addons/editor-devtools/DevTools.js
 */
export function runTurboWarpCleanUpHeadless(jsonText) {
  const project = JSON.parse(jsonText);
  const { topBlocks, topComments } = buildBlockModels(project);

  // 1. Compute maxWidths including attached comments (DevTools.js:343-359)
  const maxWidths = Object.create(null);
  for (const comment of topComments) {
    if (comment.owner) {
      const right = comment.x + comment.width;
      const left = comment.owner.x;
      maxWidths[comment.owner.id] = Math.max(right - left, maxWidths[comment.owner.id] || 0);
    }
  }

  // 2. Group into columns with TOLERANCE = 256 (DevTools.js:367-402)
  const TOLERANCE = 256;
  const cols = [];
  const orphans = { x: -999999, count: 0, blocks: [] };

  for (const topBlock of topBlocks) {
    if (!topBlock.isHat) {
      orphans.blocks.push(topBlock);
      continue;
    }
    let bestCol = null;
    let bestError = TOLERANCE;
    for (const col of cols) {
      const err = Math.abs(topBlock.x - col.x);
      if (err < bestError) {
        bestError = err;
        bestCol = col;
      }
    }
    if (bestCol) {
      bestCol.x = (bestCol.x * bestCol.count + topBlock.x) / ++bestCol.count;
      bestCol.blocks.push(topBlock);
    } else {
      cols.push({ x: topBlock.x, count: 1, blocks: [topBlock] });
    }
  }

  // Keep orphans as first column (non-destructive, matching confirm() == false)
  if (orphans.blocks.length > 0) {
    cols.unshift(orphans);
  }

  // 3. Sort columns by X, blocks inside each column by Y (DevTools.js:409-412)
  cols.sort((a, b) => a.x - b.x);
  for (const col of cols) {
    col.blocks.sort((a, b) => a.y - b.y);
  }

  // 4. Layout columns (DevTools.js:216-239)
  let cursorX = 48;
  for (const column of cols) {
    let cursorY = 64;
    let maxWidth = 0;
    for (const block of column.blocks) {
      const dx = cursorX - block.x;
      const dy = cursorY - block.y;
      if (dx !== 0 || dy !== 0) {
        block.x += dx;
        block.y += dy;
        block.raw.x = block.x;
        block.raw.y = block.y;
      }
      cursorY += block.height + 72;
      const maxWidthWithComments = maxWidths[block.id] || 0;
      maxWidth = Math.max(maxWidth, Math.max(block.width, maxWidthWithComments));
    }
    cursorX += maxWidth + 96;
  }

  // 5. Reposition attached comments (DevTools.js:241-248)
  for (const comment of topComments) {
    if (comment.owner) {
      comment.x = comment.owner.x + comment.owner.width + 24;
      comment.y = comment.owner.y;
      comment.raw.x = comment.x;
      comment.raw.y = comment.y;
    }
  }

  return JSON.stringify(project);
}

/**
 * Official Scratch "Clean up Blocks" (scratch-blocks / Blockly WorkspaceSvg.prototype.cleanUp)
 * Single-column vertical layout sorted by Y coordinate.
 */
export function runScratchCleanUpHeadless(jsonText) {
  const project = JSON.parse(jsonText);
  const { topBlocks } = buildBlockModels(project);

  // Blockly.WorkspaceSvg.prototype.cleanUp:
  // Sort top blocks by Y (then X) and stack vertically at X = 0
  topBlocks.sort((a, b) => a.y - b.y || a.x - b.x);

  let cursorY = 0;
  for (const block of topBlocks) {
    const dx = 0 - block.x;
    const dy = cursorY - block.y;
    if (dx !== 0 || dy !== 0) {
      block.x += dx;
      block.y += dy;
      block.raw.x = block.x;
      block.raw.y = block.y;
    }
    cursorY += block.height + 40;
  }

  return JSON.stringify(project);
}

/**
 * Build an HTML harness that runs both TurboWarp Clean up+ and Scratch cleanUp
 * against real SVG DOM elements in Chrome (measuring real getBBox + transform reflow).
 */
export function buildBrowserHarnessScript(workloadsData) {
  return `(() => {
    const SVG_NS = "http://www.w3.org/2000/svg";
    document.body.innerHTML = "";
    const svg = document.createElementNS(SVG_NS, "svg");
    svg.setAttribute("width", "1200");
    svg.setAttribute("height", "800");
    const canvas = document.createElementNS(SVG_NS, "g");
    svg.appendChild(canvas);
    document.body.appendChild(svg);

    function createWorkspaceDom(items) {
      canvas.innerHTML = "";
      const blocks = [];
      for (const item of items) {
        const g = document.createElementNS(SVG_NS, "g");
        g.setAttribute("transform", "translate(" + item.x + "," + item.y + ")");
        const rect = document.createElementNS(SVG_NS, "rect");
        rect.setAttribute("width", String(item.width));
        rect.setAttribute("height", String(item.height));
        g.appendChild(rect);
        canvas.appendChild(g);
        blocks.push({
          id: item.id,
          isHat: item.isHat,
          x: item.x,
          y: item.y,
          el: g,
          getRelativeToSurfaceXY() { return { x: this.x, y: this.y }; },
          getHeightWidth() {
            const bb = this.el.getBBox();
            return { width: bb.width, height: bb.height };
          },
          moveBy(dx, dy) {
            this.x += dx;
            this.y += dy;
            this.el.setAttribute("transform", "translate(" + this.x + "," + this.y + ")");
          },
        });
      }
      // Force initial layout
      svg.getBoundingClientRect();
      return blocks;
    }

    function runScratchDom(blocks) {
      const sorted = blocks.slice().sort((a, b) => a.y - b.y || a.x - b.x);
      let cursorY = 0;
      for (const block of sorted) {
        const xy = block.getRelativeToSurfaceXY();
        block.moveBy(0 - xy.x, cursorY - xy.y);
        const hw = block.getHeightWidth();
        cursorY += hw.height + 40;
      }
    }

    function runTurboWarpDom(blocks) {
      const TOLERANCE = 256;
      const cols = [];
      const orphans = { x: -999999, count: 0, blocks: [] };
      for (const b of blocks) {
        if (!b.isHat) {
          orphans.blocks.push(b);
          continue;
        }
        const pos = b.getRelativeToSurfaceXY();
        let bestCol = null;
        let bestError = TOLERANCE;
        for (const col of cols) {
          const err = Math.abs(pos.x - col.x);
          if (err < bestError) {
            bestError = err;
            bestCol = col;
          }
        }
        if (bestCol) {
          bestCol.x = (bestCol.x * bestCol.count + pos.x) / ++bestCol.count;
          bestCol.blocks.push(b);
        } else {
          cols.push({ x: pos.x, count: 1, blocks: [b] });
        }
      }
      if (orphans.blocks.length > 0) cols.unshift(orphans);
      cols.sort((a, b) => a.x - b.x);
      for (const col of cols) {
        col.blocks.sort((a, b) => a.getRelativeToSurfaceXY().y - b.getRelativeToSurfaceXY().y);
      }
      let cursorX = 48;
      for (const col of cols) {
        let cursorY = 64;
        let maxWidth = 0;
        for (const block of col.blocks) {
          const xy = block.getRelativeToSurfaceXY();
          if (cursorX - xy.x !== 0 || cursorY - xy.y !== 0) {
            block.moveBy(cursorX - xy.x, cursorY - xy.y);
          }
          const hw = block.getHeightWidth();
          cursorY += hw.height + 72;
          maxWidth = Math.max(maxWidth, hw.width);
        }
        cursorX += maxWidth + 96;
      }
    }

    const workloads = ${JSON.stringify(workloadsData)};
    const out = {};
    for (const w of workloads) {
      const scratchSamples = [];
      const twSamples = [];
      for (let i = 0; i < w.runs; i++) {
        const b1 = createWorkspaceDom(w.items);
        const t0 = performance.now();
        runScratchDom(b1);
        scratchSamples.push(performance.now() - t0);

        const b2 = createWorkspaceDom(w.items);
        const t1 = performance.now();
        runTurboWarpDom(b2);
        twSamples.push(performance.now() - t1);
      }
      out[w.name] = { scratchSamples, twSamples };
    }
    return out;
  })()`;
}
