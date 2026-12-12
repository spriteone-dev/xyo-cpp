import type { ScratchSound } from '@hikkaku/vm'
import { decodeImaAdpcmWav } from '../features/sounds/wav'
import { floatSamplesToWav } from './editor-utils'
import type { RuntimeVM } from './runtime-backends'

export function isWav(bytes: Uint8Array): boolean {
  return bytes.length >= 44 && String.fromCharCode(...bytes.slice(0, 4)) === 'RIFF' && String.fromCharCode(...bytes.slice(8, 12)) === 'WAVE'
}

export async function bytesAsEditableWav(bytes: Uint8Array, dataFormat = 'wav'): Promise<Uint8Array> {
  const decodedAdpcm = decodeImaAdpcmWav(bytes)
  if (decodedAdpcm) return decodedAdpcm
  if (dataFormat === 'wav' && isWav(bytes)) return bytes
  if (typeof AudioContext === 'undefined') throw new Error('Audio editing is not available in this browser')
  const context = new AudioContext()
  try {
    const audioBytes = new Uint8Array(bytes)
    const buffer = await context.decodeAudioData(audioBytes.buffer)
    const samples = new Float32Array(buffer.length)
    for (let channel = 0; channel < buffer.numberOfChannels; channel += 1) {
      const source = buffer.getChannelData(channel)
      for (let i = 0; i < source.length; i += 1) samples[i] = (samples[i] ?? 0) + (source[i] ?? 0) / buffer.numberOfChannels
    }
    return floatSamplesToWav(samples, buffer.sampleRate)
  } finally {
    await context.close().catch(() => undefined)
  }
}

function audioDecodeBuffer(bytes: Uint8Array): ArrayBuffer {
  const buffer = new ArrayBuffer(bytes.byteLength)
  new Uint8Array(buffer).set(bytes)
  return buffer
}

async function decodeRuntimeAudio(context: AudioContext, bytes: Uint8Array, dataFormat = ''): Promise<AudioBuffer> {
  try {
    return await context.decodeAudioData(audioDecodeBuffer(bytes))
  } catch {
    const decodedAdpcm = decodeImaAdpcmWav(bytes)
    if (decodedAdpcm) return context.decodeAudioData(audioDecodeBuffer(decodedAdpcm))
    if (dataFormat && dataFormat !== 'wav') {
      const editable = await bytesAsEditableWav(bytes, dataFormat)
      return context.decodeAudioData(audioDecodeBuffer(editable))
    }
    throw new Error('Unable to decode audio data')
  }
}

export interface RuntimeAudioPlayer {
  audioEngine: {
    playSound: (targetName: string, sound: ScratchSound) => Promise<void>
    stopAllSounds: () => void
    stopSoundsForTarget: () => void
    setVolume: (targetName: string, volume: number) => void
    setEffects: (targetName: string, effects: Record<string, number>) => void
  }
  ensureContext: () => AudioContext
  playSound: (targetName: string, sound: ScratchSound) => Promise<void>
  stopAll: () => void
  dispose: () => void
}

/** Shared Web Audio playback engine for both Editor and Player stage runtimes. */
export function createRuntimeAudioPlayer(vm: RuntimeVM, onError?: (message: string) => void): RuntimeAudioPlayer {
  let runtimeAudioContext: AudioContext | undefined
  let runtimeAudioSources: AudioBufferSourceNode[] = []
  const runtimeAudioVolumes = new Map<string, number>()
  const runtimeAudioEffects = new Map<string, Record<string, number>>()

  const ensureContext = () => {
    runtimeAudioContext ??= new AudioContext()
    return runtimeAudioContext
  }

  const stopAll = () => {
    for (const source of runtimeAudioSources) {
      source.onended = null
      try {
        source.stop()
      } catch {
        // The source may already have ended.
      }
    }
    runtimeAudioSources = []
  }

  const playDecodedRuntimeBuffer = async (targetName: string, buffer: AudioBuffer) => {
    const context = ensureContext()
    const source = context.createBufferSource()
    const gain = context.createGain()
    const panner = new StereoPannerNode(context)
    const effects = runtimeAudioEffects.get(targetName) ?? {}
    const target = vm.getTarget(targetName)
    const volume = runtimeAudioVolumes.get(targetName) ?? target?.volume ?? 100
    source.buffer = buffer
    source.detune.value = effects.PITCH ?? effects.pitch ?? 0
    gain.gain.value = Math.max(0, Math.min(1, volume / 100))
    panner.pan.value = Math.max(-1, Math.min(1, (effects.PAN ?? effects.pan ?? 0) / 100))
    source.connect(gain)
    gain.connect(panner)
    panner.connect(context.destination)
    runtimeAudioSources = [...runtimeAudioSources, source]
    return new Promise<void>((resolve) => {
      source.onended = () => {
        runtimeAudioSources = runtimeAudioSources.filter((item) => item !== source)
        resolve()
      }
      source.start()
    })
  }

  const playSound = async (targetName: string, sound: ScratchSound) => {
    try {
      const context = ensureContext()
      await context.resume().catch(() => undefined)
      const key = sound.md5ext ?? sound.assetId
      const bytes = key ? await vm.loadAsset(key, sound.dataFormat ?? '') : undefined
      if (!bytes || bytes.byteLength === 0) return
      const audioBytes = new Uint8Array(bytes)
      const buffer = await decodeRuntimeAudio(context, audioBytes, sound.dataFormat)
      return playDecodedRuntimeBuffer(targetName, buffer)
    } catch (error) {
      onError?.(error instanceof Error ? `Could not play sound: ${error.message}` : 'Could not play sound')
      return
    }
  }

  const audioEngine = {
    playSound: (targetName: string, sound: ScratchSound) => playSound(targetName, sound),
    stopAllSounds: stopAll,
    stopSoundsForTarget: stopAll,
    setVolume: (targetName: string, volume: number) => {
      runtimeAudioVolumes.set(targetName, volume)
    },
    setEffects: (targetName: string, effects: Record<string, number>) => {
      runtimeAudioEffects.set(targetName, effects)
    },
  }

  return {
    audioEngine,
    ensureContext,
    playSound,
    stopAll,
    dispose: () => {
      stopAll()
      runtimeAudioContext?.close().catch(() => undefined)
      runtimeAudioContext = undefined
    },
  }
}
