import fs from "node:fs";
import path from "node:path";
import zlib from "node:zlib";

function mulberry32(seed) {
  let a = seed >>> 0;
  return () => {
    a = (a + 0x6d2b79f5) >>> 0;
    let t = Math.imul(a ^ (a >>> 15), 1 | a);
    t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}

const HAT_OPCODES = [
  "event_whenflagclicked",
  "event_whenkeypressed",
  "event_whenbroadcastreceived",
  "control_start_as_clone",
  "procedures_definition",
];

const BODY_OPCODES = [
  "motion_movesteps",
  "motion_turnright",
  "motion_gotoxy",
  "looks_say",
  "looks_nextcostume",
  "data_changevariableby",
  "data_setvariableto",
  "sound_play",
];

/**
 * Generate a deterministic synthetic Scratch 3 project.json object.
 */
export function generateProjectJson({ scripts, avgStackLen = 6, comments = 10, seed = 42 }) {
  const rand = mulberry32(seed);
  const blocks = {};
  const commentsObj = {};
  let blockIdSeq = 1;
  const nextId = () => `b${blockIdSeq++}`;

  const topBlockIds = [];
  const colCount = Math.max(1, Math.round(Math.sqrt(scripts)));

  for (let s = 0; s < scripts; s++) {
    const hatId = nextId();
    topBlockIds.push(hatId);
    const col = s % colCount;
    // Intentionally messy coordinates across columns
    const x = Math.round(col * 340 + (rand() - 0.5) * 180);
    const y = Math.round(rand() * scripts * 35);
    const isOrphan = s % 20 === 19;
    const hatOpcode = isOrphan
      ? BODY_OPCODES[Math.floor(rand() * BODY_OPCODES.length)]
      : HAT_OPCODES[s % HAT_OPCODES.length];

    const stackLen = Math.max(1, Math.round(avgStackLen * (0.5 + rand())));
    let prevId = hatId;

    blocks[hatId] = {
      opcode: hatOpcode,
      next: null,
      parent: null,
      inputs: {},
      fields: {},
      shadow: false,
      topLevel: true,
      x,
      y,
    };

    for (let k = 1; k < stackLen; k++) {
      const id = nextId();
      blocks[prevId].next = id;
      blocks[id] = {
        opcode: BODY_OPCODES[Math.floor(rand() * BODY_OPCODES.length)],
        next: null,
        parent: prevId,
        inputs: {
          STEPS: [1, [4, String(Math.floor(rand() * 100))]],
        },
        fields: {},
        shadow: false,
        topLevel: false,
      };
      prevId = id;
    }
  }

  for (let c = 0; c < comments; c++) {
    const blockId = topBlockIds[c % topBlockIds.length];
    const b = blocks[blockId];
    commentsObj[`c${c + 1}`] = {
      blockId,
      x: b.x + 260,
      y: b.y + 10,
      width: 200,
      height: 120,
      minimized: false,
      text: `Comment #${c + 1} attached to ${blockId}`,
    };
  }

  return {
    targets: [
      {
        isStage: true,
        name: "Stage",
        variables: {},
        lists: {},
        broadcasts: {},
        blocks: {},
        comments: {},
        currentCostume: 0,
        costumes: [
          {
            name: "backdrop1",
            dataFormat: "svg",
            assetId: "cd21514d0531fdffb22204e0ec5ed84a",
            md5ext: "cd21514d0531fdffb22204e0ec5ed84a.svg",
            rotationCenterX: 240,
            rotationCenterY: 180,
          },
        ],
        sounds: [],
        volume: 100,
      },
      {
        isStage: false,
        name: "Sprite1",
        variables: { v1: ["score", 0] },
        lists: {},
        broadcasts: {},
        blocks,
        comments: commentsObj,
        currentCostume: 0,
        costumes: [
          {
            name: "costume1",
            dataFormat: "svg",
            assetId: "bcf454acf82e4504149f7ffe07081dbc",
            md5ext: "bcf454acf82e4504149f7ffe07081dbc.svg",
            rotationCenterX: 48,
            rotationCenterY: 50,
          },
        ],
        sounds: [],
        volume: 100,
        visible: true,
        x: 0,
        y: 0,
        size: 100,
        direction: 90,
        draggable: false,
        rotationStyle: "all around",
      },
    ],
    monitors: [],
    extensions: [],
    meta: { semver: "3.0.0", vm: "0.2.0", agent: "xyo-benchmark" },
  };
}

// Minimal CRC32 + ZIP writer (single-entry or multi-entry deflate) with zero dependencies
const CRC_TABLE = new Uint32Array(256);
for (let i = 0; i < 256; i++) {
  let c = i;
  for (let k = 0; k < 8; k++) c = (c & 1) ? (0xedb88320 ^ (c >>> 1)) : (c >>> 1);
  CRC_TABLE[i] = c >>> 0;
}

function crc32(buf) {
  let c = 0xffffffff;
  for (let i = 0; i < buf.length; i++) c = CRC_TABLE[(c ^ buf[i]) & 0xff] ^ (c >>> 8);
  return (c ^ 0xffffffff) >>> 0;
}

export function buildZipBuffer(entries) {
  const locals = [];
  const centrals = [];
  let offset = 0;

  for (const { name, data } of entries) {
    const nameBuf = Buffer.from(name, "utf8");
    const raw = Buffer.isBuffer(data) ? data : Buffer.from(data, "utf8");
    const comp = zlib.deflateRawSync(raw, { level: 6 });
    const crc = crc32(raw);

    const local = Buffer.alloc(30 + nameBuf.length);
    local.writeUInt32LE(0x04034b50, 0);
    local.writeUInt16LE(20, 4);
    local.writeUInt16LE(0, 6);
    local.writeUInt16LE(8, 8); // deflate
    local.writeUInt16LE(0, 10);
    local.writeUInt16LE(0, 12);
    local.writeUInt32LE(crc, 14);
    local.writeUInt32LE(comp.length, 18);
    local.writeUInt32LE(raw.length, 22);
    local.writeUInt16LE(nameBuf.length, 26);
    local.writeUInt16LE(0, 28);
    nameBuf.copy(local, 30);

    const central = Buffer.alloc(46 + nameBuf.length);
    central.writeUInt32LE(0x02014b50, 0);
    central.writeUInt16LE(20, 4);
    central.writeUInt16LE(20, 6);
    central.writeUInt16LE(0, 8);
    central.writeUInt16LE(8, 10);
    central.writeUInt16LE(0, 12);
    central.writeUInt16LE(0, 14);
    central.writeUInt32LE(crc, 16);
    central.writeUInt32LE(comp.length, 20);
    central.writeUInt32LE(raw.length, 24);
    central.writeUInt16LE(nameBuf.length, 28);
    central.writeUInt16LE(0, 30);
    central.writeUInt16LE(0, 32);
    central.writeUInt16LE(0, 34);
    central.writeUInt16LE(0, 36);
    central.writeUInt32LE(0, 38);
    central.writeUInt32LE(offset, 42);
    nameBuf.copy(central, 46);

    locals.push(local, comp);
    centrals.push(central);
    offset += local.length + comp.length;
  }

  const centralBuf = Buffer.concat(centrals);
  const eocd = Buffer.alloc(22);
  eocd.writeUInt32LE(0x06054b50, 0);
  eocd.writeUInt16LE(0, 4);
  eocd.writeUInt16LE(0, 6);
  eocd.writeUInt16LE(entries.length, 8);
  eocd.writeUInt16LE(entries.length, 10);
  eocd.writeUInt32LE(centralBuf.length, 12);
  eocd.writeUInt32LE(offset, 16);
  eocd.writeUInt16LE(0, 20);

  return Buffer.concat([...locals, centralBuf, eocd]);
}

export const WORKLOADS = [
  { name: "small", scripts: 10, avgStackLen: 6, comments: 2, seed: 101 },
  { name: "medium", scripts: 80, avgStackLen: 6, comments: 15, seed: 202 },
  { name: "large", scripts: 300, avgStackLen: 7, comments: 50, seed: 303 },
  { name: "xlarge", scripts: 1000, avgStackLen: 7, comments: 150, seed: 404 },
];

export function writeWorkloads(workDir) {
  fs.mkdirSync(workDir, { recursive: true });
  const results = [];
  for (const w of WORKLOADS) {
    const project = generateProjectJson(w);
    const sprite = project.targets[1];
    const blockCount = Object.keys(sprite.blocks).length;
    const jsonText = JSON.stringify(project);
    const jsonPath = path.join(workDir, `${w.name}.json`);
    const sb3Path = path.join(workDir, `${w.name}.sb3`);

    fs.writeFileSync(jsonPath, jsonText, "utf8");
    const sb3Buf = buildZipBuffer([{ name: "project.json", data: jsonText }]);
    fs.writeFileSync(sb3Path, sb3Buf);

    results.push({
      ...w,
      blockCount,
      jsonPath,
      sb3Path,
      jsonBytes: Buffer.byteLength(jsonText, "utf8"),
      sb3Bytes: sb3Buf.length,
    });
  }
  return results;
}
