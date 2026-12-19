import { execFileSync, spawn } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";

const CANDIDATE_BINS = [
  process.env.CHROME_PATH,
  "google-chrome",
  "google-chrome-stable",
  "chromium",
  "chromium-browser",
  "brave",
  "brave-browser",
].filter(Boolean);

export function findChromeBinary() {
  for (const bin of CANDIDATE_BINS) {
    if (path.isAbsolute(bin) && fs.existsSync(bin)) return bin;
    try {
      const resolved = execFileSync("which", [bin], { encoding: "utf8", stdio: ["ignore", "pipe", "ignore"] }).trim();
      if (resolved) return resolved;
    } catch {
      // try next
    }
  }
  return null;
}

export function getChromeVersion(bin) {
  try {
    return execFileSync(bin, ["--version"], { encoding: "utf8", stdio: ["ignore", "pipe", "ignore"] }).trim();
  } catch {
    return "unknown";
  }
}

/**
 * Minimal zero-dependency Chrome DevTools Protocol (CDP) client using Node's built-in WebSocket.
 */
class CdpClient {
  constructor(wsUrl) {
    this.wsUrl = wsUrl;
    this.nextId = 1;
    this.pending = new Map();
    this.eventListeners = new Map();
    this.ws = null;
  }

  async connect() {
    await new Promise((resolve, reject) => {
      const ws = new WebSocket(this.wsUrl);
      this.ws = ws;
      ws.addEventListener("open", () => resolve());
      ws.addEventListener("error", (err) => reject(err));
      ws.addEventListener("message", (event) => {
        const msg = JSON.parse(String(event.data));
        if (msg.id && this.pending.has(msg.id)) {
          const { resolve: res, reject: rej } = this.pending.get(msg.id);
          this.pending.delete(msg.id);
          if (msg.error) rej(new Error(`CDP ${msg.error.code}: ${msg.error.message}`));
          else res(msg.result);
        } else if (msg.method && this.eventListeners.has(msg.method)) {
          const handlers = [...this.eventListeners.get(msg.method)];
          for (const handler of handlers) handler(msg.params);
        }
      });
    });
  }

  once(method, timeoutMs = 30000) {
    return new Promise((resolve, reject) => {
      let set = this.eventListeners.get(method);
      if (!set) {
        set = new Set();
        this.eventListeners.set(method, set);
      }
      const timer = setTimeout(() => {
        set.delete(handler);
        reject(new Error(`Timed out waiting for CDP event ${method}`));
      }, timeoutMs);
      const handler = (params) => {
        clearTimeout(timer);
        set.delete(handler);
        resolve(params);
      };
      set.add(handler);
    });
  }

  async navigate(url, timeoutMs = 30000) {
    const loaded = this.once("Page.loadEventFired", timeoutMs);
    const res = await this.send("Page.navigate", { url });
    if (res.errorText) {
      throw new Error(`Navigation to ${url} failed: ${res.errorText}`);
    }
    await loaded;
  }

  send(method, params = {}) {
    const id = this.nextId++;
    return new Promise((resolve, reject) => {
      this.pending.set(id, { resolve, reject });
      this.ws.send(JSON.stringify({ id, method, params }));
    });
  }

  async evaluate(expression) {
    const res = await this.send("Runtime.evaluate", {
      expression,
      awaitPromise: true,
      returnByValue: true,
    });
    if (res.exceptionDetails) {
      const desc = res.exceptionDetails.exception?.description || res.exceptionDetails.text || "JS exception";
      throw new Error(`Browser eval failed: ${desc}`);
    }
    return res.result?.value;
  }

  close() {
    try {
      this.ws?.close();
    } catch {
      // ignore
    }
  }
}

/**
 * Launch Chrome (headless or headed), open a blank page, run `fn(cdp, meta)`, and clean up.
 */
export async function withBrowserPage({ headless = true } = {}, fn) {
  const chromeBin = findChromeBinary();
  if (!chromeBin) {
    throw new Error("No Chrome/Chromium binary found. Set CHROME_PATH or install google-chrome/chromium.");
  }
  const version = getChromeVersion(chromeBin);
  const tmpRoot = fs.existsSync("/tmp") ? "/tmp" : os.tmpdir();
  const userDataDir = fs.mkdtempSync(path.join(tmpRoot, "xyo-chrome-"));
  const port = 19222 + Math.floor(Math.random() * 10000);

  const args = [
    `--remote-debugging-port=${port}`,
    `--user-data-dir=${userDataDir}`,
    "--no-first-run",
    "--no-default-browser-check",
    "--disable-background-networking",
    "--disable-extensions",
    "--disable-sync",
    "--disable-gpu",
    "--no-sandbox",
    ...(headless ? ["--headless=new"] : []),
    "about:blank",
  ];

  const proc = spawn(chromeBin, args, {
    stdio: ["ignore", "pipe", "pipe"],
    env: { ...process.env, TMPDIR: tmpRoot },
  });
  let stderr = "";
  proc.stderr.on("data", (d) => {
    stderr += d.toString();
  });

  try {
    // Poll CDP /json/list until Chrome is ready
    let pageWsUrl = null;
    const deadline = Date.now() + 15000;
    while (Date.now() < deadline) {
      if (proc.exitCode !== null) {
        throw new Error(`Chrome exited early (${proc.exitCode}): ${stderr.slice(0, 500)}`);
      }
      try {
        const res = await fetch(`http://127.0.0.1:${port}/json/list`);
        if (res.ok) {
          const targets = await res.json();
          const page = targets.find((t) => t.type === "page" && t.webSocketDebuggerUrl);
          if (page) {
            pageWsUrl = page.webSocketDebuggerUrl;
            break;
          }
        }
      } catch {
        // not ready yet
      }
      await new Promise((r) => setTimeout(r, 100));
    }
    if (!pageWsUrl) {
      throw new Error(`Timed out waiting for Chrome DevTools on port ${port}: ${stderr.slice(0, 500)}`);
    }

    const cdp = new CdpClient(pageWsUrl);
    await cdp.connect();
    await cdp.send("Page.enable");
    await cdp.send("Runtime.enable");
    try {
      return await fn(cdp, { chromeBin, version, headless });
    } finally {
      cdp.close();
    }
  } finally {
    try {
      proc.kill("SIGTERM");
    } catch {
      // ignore
    }
    try {
      fs.rmSync(userDataDir, { recursive: true, force: true });
    } catch {
      // ignore
    }
  }
}
