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
