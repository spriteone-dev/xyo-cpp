// SHA-256 integrity checks on HTTPS AND ordinary HTTP. This is not a signature
// or an origin-authentication mechanism. Never skip checking an asset hash.
;(function (root) {
  'use strict'
  const K = new Uint32Array([
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
  ])
  const rotate = (n, bits) => (n >>> bits) | (n << (32 - bits))
  function view(input) {
    if (input instanceof Uint8Array) return input
    if (input instanceof ArrayBuffer) return new Uint8Array(input)
    if (ArrayBuffer.isView(input))
      return new Uint8Array(input.buffer, input.byteOffset, input.byteLength)
    throw new TypeError('SHA-256 input must be binary bytes')
  }
  function fallback(input) {
    const bytes = view(input)
    const state = new Uint32Array([
      0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab,
      0x5be0cd19,
    ])
    const w = new Uint32Array(64)
    function block(data, offset) {
      for (let i = 0; i < 16; ++i) {
        const p = offset + i * 4
        w[i] = (data[p] << 24) | (data[p + 1] << 16) | (data[p + 2] << 8) | data[p + 3]
      }
      for (let i = 16; i < 64; ++i) {
        const x = w[i - 15],
          y = w[i - 2]
        const s0 = rotate(x, 7) ^ rotate(x, 18) ^ (x >>> 3)
        const s1 = rotate(y, 17) ^ rotate(y, 19) ^ (y >>> 10)
        w[i] = (w[i - 16] + s0 + w[i - 7] + s1) >>> 0
      }
      let [a, b, c, d, e, f, g, h] = state
      for (let i = 0; i < 64; ++i) {
        const s1 = rotate(e, 6) ^ rotate(e, 11) ^ rotate(e, 25)
        const choose = (e & f) ^ (~e & g)
        const t1 = (h + s1 + choose + K[i] + w[i]) >>> 0
        const s0 = rotate(a, 2) ^ rotate(a, 13) ^ rotate(a, 22)
        const majority = (a & b) ^ (a & c) ^ (b & c)
        const t2 = (s0 + majority) >>> 0
        h = g
        g = f
        f = e
        e = (d + t1) >>> 0
        d = c
        c = b
        b = a
        a = (t1 + t2) >>> 0
      }
      const result = [a, b, c, d, e, f, g, h]
      for (let i = 0; i < 8; ++i) state[i] = (state[i] + result[i]) >>> 0
    }
    const complete = bytes.length - (bytes.length % 64)
    for (let p = 0; p < complete; p += 64) block(bytes, p)
    // Only pad the final block(s), rather than copying a large Wasm/SB3.
    const tail = new Uint8Array(bytes.length % 64 < 56 ? 64 : 128)
    tail.set(bytes.subarray(complete))
    tail[bytes.length % 64] = 0x80
    const end = new DataView(tail.buffer)
    end.setUint32(tail.length - 8, Math.floor(bytes.length / 0x20000000), false)
    end.setUint32(tail.length - 4, (bytes.length * 8) >>> 0, false)
    for (let p = 0; p < tail.length; p += 64) block(tail, p)
    return Array.from(state, (n) => n.toString(16).padStart(8, '0')).join('')
  }
  async function sha256(input) {
    const bytes = view(input)
    const subtle = root.crypto && root.crypto.subtle
    if (subtle && typeof subtle.digest === 'function') {
      const digest = await subtle.digest('SHA-256', bytes)
      return Array.from(new Uint8Array(digest), (n) => n.toString(16).padStart(2, '0')).join('')
    }
    return fallback(bytes)
  }
  sha256.fallback = fallback
  root.xyoSha256 = sha256
  if (typeof module !== 'undefined' && module.exports) module.exports = sha256
})(globalThis)

// Rasterize SVG costumes before starting AOT execution. SVG is loaded as an
// isolated image, NEVER inserted as active DOM; the same straight RGBA bitmap
// is consumed by SDL display, effects, hit testing and pen stamps.
;(function (root) {
  'use strict'
  const MAX_SIDE = 8192
  const MAX_PIXELS = 64 * 1024 * 1024
  async function prepare(module, manifest) {
    if (!manifest || manifest.version !== 1 || !Array.isArray(manifest.assets))
      throw new Error('SVG manifest format is invalid')
    const bitmaps = Object.create(null)
    const summary = { ready: 0, failed: 0, skipped: 0 }
    if (document.fonts && document.fonts.ready) await document.fonts.ready
    // Sequential decoding avoids peak memory from many simultaneous canvases.
    for (const asset of manifest.assets) {
      if (
        !asset ||
        typeof asset.name !== 'string' ||
        typeof asset.source !== 'string' ||
        typeof asset.scale !== 'number' ||
        !Number.isFinite(asset.scale) ||
        asset.scale <= 0
      )
        throw new Error('SVG asset metadata is invalid')
      if (Object.hasOwn(bitmaps, asset.name)) throw new Error('duplicate SVG asset')
      let url
      try {
        const xml = new DOMParser().parseFromString(asset.source, 'image/svg+xml')
        const svg = xml.documentElement
        if (xml.querySelector('parsererror') || !svg || svg.localName !== 'svg')
          throw new Error('invalid SVG XML')
        if (svg.namespaceURI && svg.namespaceURI !== 'http://www.w3.org/2000/svg')
          throw new Error('invalid SVG namespace')
        if (!svg.getAttribute('xmlns')) svg.setAttribute('xmlns', 'http://www.w3.org/2000/svg')
        const rawViewBox = svg.getAttribute('viewBox')
        let viewBox = null
        if (rawViewBox !== null) {
          viewBox = rawViewBox
            .trim()
            .split(/[\s,]+/)
            .map(Number)
          if (
            viewBox.length !== 4 ||
            !viewBox.every(Number.isFinite) ||
            viewBox[2] <= 0 ||
            viewBox[3] <= 0
          )
            throw new Error('invalid SVG viewBox')
        }
        const widthAttr = svg.getAttribute('width'),
          heightAttr = svg.getAttribute('height')
        const absolute = (value) => value !== null && value.trim() !== '' && !value.includes('%')
        if (!absolute(widthAttr) || !absolute(heightAttr)) {
          if (!viewBox) {
            // Keep NanoSVG's existing shape-bounds fallback for dimensionless
            // legacy files. Never invent the browser's default 300x150 size.
            ++summary.skipped
            console.warn(
              'xyo: SVG has no explicit size/viewBox, retaining shape decoder: ' + asset.name,
            )
            continue
          }
          svg.setAttribute('width', String(viewBox[2]))
          svg.setAttribute('height', String(viewBox[3]))
        }
        const source = new XMLSerializer().serializeToString(svg)
        url = URL.createObjectURL(new Blob([source], { type: 'image/svg+xml' }))
        const image = new Image()
        image.src = url
        await image.decode()
        // SVGLength handles px/pt/cm/etc. Preserve the logical extent rather
        // than rounding it to naturalWidth before computing raster size.
        const w = svg.width?.baseVal?.value || image.naturalWidth
        const h = svg.height?.baseVal?.value || image.naturalHeight
        const width = Math.ceil(w * asset.scale),
          height = Math.ceil(h * asset.scale)
        if (
          !Number.isFinite(w) ||
          !Number.isFinite(h) ||
          w <= 0 ||
          h <= 0 ||
          !Number.isSafeInteger(width) ||
          !Number.isSafeInteger(height) ||
          width <= 0 ||
          height <= 0 ||
          width > MAX_SIDE ||
          height > MAX_SIDE ||
          width * height > MAX_PIXELS
        )
          throw new Error('SVG raster size is invalid or exceeds renderer limits')
        const canvas = document.createElement('canvas')
        canvas.width = width
        canvas.height = height
        const context = canvas.getContext('2d', { willReadFrequently: true })
        if (!context) throw new Error('SVG canvas context is unavailable')
        context.setTransform(asset.scale, 0, 0, asset.scale, 0, 0)
        context.drawImage(image, 0, 0, w, h)
        const pixels = context.getImageData(0, 0, width, height).data
        bitmaps[asset.name] = {
          width,
          height,
          scale: asset.scale,
          pixels,
          viewBoxX: viewBox ? viewBox[0] : 0,
          viewBoxY: viewBox ? viewBox[1] : 0,
          logicalWidth: viewBox ? viewBox[2] : w,
          logicalHeight: viewBox ? viewBox[3] : h,
        }
        // Release canvas GPU/backing memory; ImageData has its own storage.
        canvas.width = canvas.height = 0
        ++summary.ready
      } catch (error) {
        bitmaps[asset.name] = { failed: true }
        ++summary.failed
        console.warn('xyo: SVG decode failed: ' + asset.name + ': ' + error.message)
      } finally {
        if (url) URL.revokeObjectURL(url)
      }
    }
    module.xyoSvgBitmaps = bitmaps
    module.xyoSvgSummary = summary
    return summary
  }
  root.xyoPrepareSvgAssets = prepare
})(globalThis)

// Browser player for `xyo html`: the runtime is built with the native
// backend and receives the precompiled native-wasm script bundle.  Scripts
// absent from the bundle run in the interpreter.
'use strict'
;(async () => {
  const status = document.getElementById('status')
  const start = document.getElementById('start')
  const canvas = document.getElementById('canvas')
  const fps = document.getElementById('fps')
  // Start the context inside the click gesture. BufferSource nodes run on
  // the browser audio thread, independent of SDL paints and VM frame time.
  function createAudio() {
    const context = new AudioContext({ latencyHint: 'interactive' })
    context.resume().catch(console.warn)
    const buffers = new Map()
    const voices = new Map()
    function stop(key) {
      const voice = voices.get(key)
      if (!voice) return
      voices.delete(key)
      voice.source?.stop()
    }
    function refresh(key, rate, left, right) {
      const voice = voices.get(key)
      if (!voice) return false
      if (voice.source) {
        if (voice.rate !== rate) voice.source.playbackRate.value = rate
        if (voice.left !== left) voice.l.gain.setTargetAtTime(left, context.currentTime, 0.003)
        if (voice.right !== right) voice.r.gain.setTargetAtTime(right, context.currentTime, 0.003)
      }
      Object.assign(voice, { rate, left, right })
      return true
    }
    function play(key, heap, ptr, length, rate, left, right) {
      stop(key)
      const voice = { rate, left, right }
      voices.set(key, voice)
      // Copy only the encoded bytes before WASM memory can grow. Concurrent
      // restarts share one decode, but only the latest request may start.
      if (!buffers.has(key)) {
        buffers.set(key, context.decodeAudioData(heap.slice(ptr, ptr + length).buffer))
      }
      buffers.get(key).then((buffer) => {
        if (voices.get(key) !== voice) return
        const source = context.createBufferSource()
        source.buffer = buffer
        source.playbackRate.value = voice.rate
        const split = context.createChannelSplitter(2)
        const merge = context.createChannelMerger(2)
        const l = context.createGain(), r = context.createGain()
        l.gain.value = voice.left
        r.gain.value = voice.right
        source.connect(split)
        split.connect(l, 0)
        split.connect(r, buffer.numberOfChannels > 1 ? 1 : 0)
        l.connect(merge, 0, 0)
        r.connect(merge, 0, 1)
        merge.connect(context.destination)
        source.onended = () => {
          merge.disconnect()
          if (voices.get(key) === voice) voices.delete(key)
        }
        Object.assign(voice, { source, l, r })
        source.start()
      }).catch((error) => {
        if (voices.get(key) === voice) voices.delete(key)
        console.warn('Sound playback failed:', error)
      })
    }
    return { play, stop, refresh, close() {
      for (const key of voices.keys()) stop(key)
      buffers.clear()
      context.close()
    } }
  }
  const fail = (error) => {
    status.textContent = '起動失敗: ' + error.message
    console.error(error)
  }
  // Single-file export (`xyo html --single`): every asset is embedded in the
  // HTML itself as gzip-compressed base64, so no fetch()/server is needed and
  // the file works when opened directly. Cross-file SHA-256 verification is
  // meaningless there — the payload and this player share the same trust unit.
  const embedded = globalThis.XYO_EMBEDDED
  function decodeBase64(text) {
    const binary = atob(text)
    const bytes = new Uint8Array(binary.length)
    for (let i = 0; i < binary.length; ++i) bytes[i] = binary.charCodeAt(i)
    return bytes
  }
  async function gunzip(bytes) {
    if (typeof DecompressionStream !== 'function')
      throw new Error('このブラウザは gzip 展開（DecompressionStream）に対応していません')
    const stream = new Blob([bytes]).stream().pipeThrough(new DecompressionStream('gzip'))
    return new Uint8Array(await new Response(stream).arrayBuffer())
  }
  async function embeddedBytes(name) {
    const item = embedded && embedded.files && embedded.files[name]
    if (!item) throw new Error('embedded asset missing: ' + name)
    const bytes = decodeBase64(item.data)
    return item.gz ? await gunzip(bytes) : bytes
  }
  async function fetchBytes(name, hash) {
    if (embedded) return embeddedBytes(name)
    const response = await fetch(name, { cache: 'no-cache' })
    if (!response.ok) throw new Error(name + ': HTTP ' + response.status)
    const bytes = await response.arrayBuffer()
    const digest = await globalThis.xyoSha256(bytes)
    if (digest !== hash) throw new Error(name + ': ビルドの整合性が一致しません')
    return new Uint8Array(bytes)
  }
  try {
    let report
    if (embedded) {
      report = JSON.parse(new TextDecoder().decode(await embeddedBytes('build.json')))
    } else {
      const response = await fetch('build.json', { cache: 'no-cache' })
      if (!response.ok) throw new Error('build.json: HTTP ' + response.status)
      report = await response.json()
    }
    if (
      report.version !== 1 ||
      report.mode !== 'native-wasm' ||
      !Number.isInteger(report.compiledScripts) ||
      !Number.isInteger(report.totalScripts) ||
      !Number.isInteger(report.fallbackScripts) ||
      report.compiledScripts < 0 ||
      report.fallbackScripts < 0 ||
      report.compiledScripts + report.fallbackScripts !== report.totalScripts
    )
      throw new Error('native-wasm ビルド情報が不正です')
    // In the single-file export browser.js is already inlined in the HTML as
    // a classic script, so only the binary assets are embedded in the payload.
    const inlined = typeof createXyo === 'function'
    const names = [
      ...(inlined ? [] : ['browser.js']),
      'browser.wasm',
      'project.sb3',
      'aot.json',
      ...(report.files['svg.json'] ? ['svg.json'] : []),
    ]
    const assets = Object.fromEntries(
      await Promise.all(
        names.map(async (name) => [name, await fetchBytes(name, report.files[name])]),
      ),
    )
    if (!inlined) {
      // Verify JS before executing it. These hashes bind the build together;
      // they are not authentication against a compromised hosting origin.
      const source = URL.createObjectURL(
        new Blob([assets['browser.js']], { type: 'text/javascript' }),
      )
      try {
        await new Promise((resolve, reject) => {
          const script = document.createElement('script')
          script.src = source
          script.onload = resolve
          script.onerror = reject
          document.head.append(script)
        })
      } finally {
        URL.revokeObjectURL(source)
      }
    }
    const memory = new WebAssembly.Memory({ initial: 256, maximum: 32768 })
    // Compile/instantiate asynchronously: Chrome rejects synchronous
    // compilation/instantiation of modules larger than 8 MiB on the main
    // thread. Emscripten's instantiateWasm hook accepts a callback, so the
    // promise resolves once WebAssembly.instantiate has finished.
    const compiledRuntime = await WebAssembly.compile(assets['browser.wasm'])
    const module = await createXyo({
      wasmMemory: memory,
      instantiateWasm(imports, receive) {
        WebAssembly.instantiate(compiledRuntime, imports).then(
          (instance) => receive(instance),
          (error) => console.error(error),
        )
        return {}
      },
      noInitialRun: true,
      canvas,
      print: (text) => {
        console.log(text)
      },
      printErr: (text) => {
        console.error(text)
      },
      preRun: [
        function (m) {
          Object.assign(m.ENV, {
            XYO_NATIVE_WASM: '/aot.json',
            // Standalone warp procedure JIT otherwise scans the whole
            // project on first call, blocking input during level changes.
            // Procedures lowered inside bundled hats still run as WASM.
            XYO_NATIVE_WASM_PROC: '0',
            XYO_JIT_MODE: 'eager',
            XYO_JIT_MEGA: '0',
            XYO_NESTED_WASM: '0',
            XYO_PAR: '0',
            // The standalone player owns its canvas. Keep a software override
            // for devices with a broken WebGL driver; SDL also falls back if
            // the accelerated renderer cannot be created.
            XYO_HTML_WEBGL: new URLSearchParams(location.search).get('renderer') === 'software' ? '0' : '1',
            XYO_AUDIO_SYNC: '1',
            XYO_SKIN_CACHE: '0',
          })
          m.FS.writeFile('/project.sb3', assets['project.sb3'])
          m.FS.writeFile('/aot.json', assets['aot.json'])
        },
      ],
    })
    if (assets['svg.json']) {
      status.textContent = 'SVG コスチュームを準備中…'
      const svgManifest = JSON.parse(new TextDecoder().decode(assets['svg.json']))
      await globalThis.xyoPrepareSvgAssets(module, svgManifest)
    }
    window.xyoAot = { module, report }
    status.textContent =
      'native-wasm: ' +
      report.compiledScripts +
      ' / ' +
      report.totalScripts +
      ' スクリプトを事前生成' +
      (report.resumableScripts == null ? '' : `（直接 ${report.directScripts}、再開可能 ${report.resumableScripts}）`) +
      '（残り ' +
      report.fallbackScripts +
      ' はインタプリタで実行）。起動すると再生を開始します。'
    start.disabled = false
    start.addEventListener(
      'click',
      () => {
        start.disabled = true
        fps.disabled = true
        if (window.AudioContext) {
          try { module.xyoAudio = createAudio() } catch (error) { console.warn(error) }
        }
        status.textContent = `実行中 — 目標 ${fps.value} FPS　実測 `
        const meter = document.createElement('span')
        meter.id = 'actual-fps'
        meter.style.fontVariantNumeric = 'tabular-nums'
        meter.textContent = '— FPS'
        status.append(meter)
        // Count game presents, not display refreshes. Start the measurement
        // after loading and discard intervals spent in a background tab.
        let frames = 0, since = 0
        module.xyoFramePresented = () => {
          if (!since) since = performance.now()
          else ++frames
        }
        document.addEventListener('visibilitychange', () => {
          frames = since = 0
          meter.textContent = '— FPS'
        })
        setInterval(() => {
          if (!since || document.hidden) return
          const now = performance.now()
          if (now - since < 500) return
          meter.textContent = `${(frames * 1000 / (now - since)).toFixed(1)} FPS`
          frames = 0
          since = now
        }, 500)
        canvas.focus()
        try {
          module.callMain(['play', '/project.sb3', '--jit=eager', '--no-mega', '--fps', fps.value])
        } catch (error) {
          if (error.name !== 'ExitStatus') fail(error)
        }
      },
      { once: true },
    )
  } catch (error) {
    fail(error)
  }
})()
