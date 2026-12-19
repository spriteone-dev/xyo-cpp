import { getWasmSync } from './wasm.ts'

export interface LanguageData {
  code?: string
  name?: string
  commands?: Record<string, string>
  aliases?: Record<string, string>
  renamedBlocks?: Record<string, string>
  dropdowns?: Record<string, string>
  definePrefix?: string[]
  defineSuffix?: string[]
  ignorelt?: string[]
  math?: string[]
  faceParts?: string[]
  soundEffects?: string[]
  microbitWhen?: string[]
  osis?: string[]
  palette?: Record<string, string>
  percentTranslated?: number
}

export interface BlockInfo {
  shape: string
  category: string
  categoryIsDefault?: boolean
  shapeIsDefault?: boolean
  hasLoopArrow?: boolean
  isReset?: boolean
  isRTL?: boolean
  id?: string
  selector?: string
  hash?: string
  color?: string
  diff?: string
  argument?: string
  call?: string
  names?: string[]
  language?: LanguageData | string
}

export type ASTNode = Label | Icon | Input | Block | Comment | Glow | Script

export const allLanguages: Record<string, LanguageData> = {
  en: { code: 'en', name: 'English' },
}

export function registerLanguageInRegistry(code: string, data: LanguageData): void {
  const withCode: LanguageData = { ...data, code }
  allLanguages[code] = withCode
}

export class Label {
  value: string
  cls: string
  readonly isLabel = true as const

  constructor(value: string, cls = '') {
    this.value = value
    this.cls = cls
  }

  stringify(): string {
    const doc = new Document([
      new Script([new Block({ shape: 'stack', category: 'obsolete' }, [this])]),
    ])
    return doc.stringify()
  }

  toJSON(): Record<string, unknown> {
    return { type: 'Label', value: this.value, cls: this.cls }
  }
}

export class Icon {
  name: string
  isArrow: boolean
  readonly isIcon = true as const

  static readonly icons: Record<string, boolean> = {
    greenFlag: true,
    stopSign: true,
    turnLeft: true,
    turnRight: true,
    loopArrow: true,
    addInput: true,
    delInput: true,
    list: true,
  }

  constructor(name: string) {
    this.name = name
    this.isArrow = name === 'loopArrow'
  }

  stringify(): string {
    const map: Record<string, string> = {
      greenFlag: '⚑',
      turnRight: '↻',
      turnLeft: '↺',
      addInput: '▸',
      delInput: '◂',
    }
    return map[this.name] ?? ''
  }

  toJSON(): Record<string, unknown> {
    return { type: 'Icon', name: this.name }
  }
}

export class Input {
  shape: string
  value: string
  menu: string | null
  isRound: boolean
  isBoolean: boolean
  isStack: boolean
  isInset: boolean
  isColor: boolean
  hasArrow: boolean
  isDarker: boolean
  isSquare: boolean
  hasLabel: boolean
  label: Label | null
  readonly isInput = true as const

  constructor(shape: string, value = '', menu?: string | null) {
    this.shape = shape
    this.value = value
    this.menu = menu || null

    this.isRound = shape === 'number' || shape === 'number-dropdown'
    this.isBoolean = shape === 'boolean'
    this.isStack = shape === 'stack'
    this.isInset = shape === 'boolean' || shape === 'stack' || shape === 'reporter'
    this.isColor = shape === 'color'
    this.hasArrow = shape === 'dropdown' || shape === 'number-dropdown'
    this.isDarker = shape === 'boolean' || shape === 'stack' || shape === 'dropdown'
    this.isSquare = shape === 'string' || shape === 'color' || shape === 'dropdown'
    this.hasLabel = !(this.isColor || this.isInset)
    this.label = this.hasLabel ? new Label(value, `literal-${shape}`) : null
  }

  stringify(): string {
    const bridge = getWasmSync()
    const doc = {
      type: 'Document',
      scripts: [
        {
          type: 'Script',
          blocks: [
            {
              type: 'Block',
              info: { shape: 'stack', category: 'obsolete' },
              children: [this.toJSON()],
            },
          ],
        },
      ],
    }
    return bridge.docJsonStringify(JSON.stringify(doc))
  }

  translate(_lang: LanguageData | string): void {
    if (this.hasArrow) {
      const value = this.menu || this.value
      this.value = value
      this.label = new Label(this.value, `literal-${this.shape}`)
    }
  }

  toJSON(): Record<string, unknown> {
    return {
      type: 'Input',
      shape: this.shape,
      value: this.value,
      ...(this.menu ? { menu: this.menu } : {}),
    }
  }
}

export class Comment {
  label: Label
  hasBlock: boolean
  readonly isComment = true as const

  constructor(value: string, hasBlock = false) {
    this.label = new Label(value, 'comment-label')
    this.hasBlock = hasBlock
  }

  stringify(): string {
    return `// ${this.label.value.trim()}`
  }

  translate(_lang: LanguageData | string): void {
    // Comments are translated no-op
  }

  toJSON(): Record<string, unknown> {
    return {
      type: 'Comment',
      value: this.label.value,
      hasBlock: this.hasBlock,
    }
  }
}

export class Block {
  info: BlockInfo
  children: ASTNode[]
  comment: Comment | null
  diff: string | null

  isHat: boolean
  hasPuzzle: boolean
  isFinal: boolean
  isCommand: boolean
  isOutline: boolean
  isReporter: boolean
  isBoolean: boolean
  isRing: boolean
  hasScript: boolean
  isElse: boolean
  isEnd: boolean
  readonly isBlock = true as const

  constructor(
    info: BlockInfo,
    children: ASTNode[],
    comment?: Comment | null,
    diff?: string | null,
  ) {
    this.info = { ...info }
    this.children = children
    this.comment = comment ?? null
    this.diff = diff ?? null

    const shape = this.info.shape
    this.isHat =
      shape === 'hat' || shape === 'cat' || shape === 'define-hat' || shape === 'define-cat'
    this.hasPuzzle =
      shape === 'stack' ||
      shape === 'hat' ||
      shape === 'cat' ||
      shape === 'c-block' ||
      shape === 'define-hat' ||
      shape === 'define-cat'
    this.isFinal = /cap/.test(shape)
    this.isCommand = shape === 'stack' || shape === 'cap' || /block/.test(shape)
    this.isOutline = shape === 'outline'
    this.isReporter = shape === 'reporter'
    this.isBoolean = shape === 'boolean'
    this.isRing = shape === 'ring'
    this.hasScript = /block/.test(shape)
    this.isElse = shape === 'celse'
    this.isEnd = shape === 'cend'
  }

  stringify(): string {
    const bridge = getWasmSync()
    const docJson = JSON.stringify({
      type: 'Document',
      scripts: [{ type: 'Script', blocks: [this.toJSON()] }],
    })
    return bridge.docJsonStringify(docJson)
  }

  translate(lang: LanguageData | string): void {
    const targetCode = typeof lang === 'string' ? lang : lang?.code
    if (!targetCode) throw new Error('Missing language')
    const bridge = getWasmSync()
    const docJson = JSON.stringify({
      type: 'Document',
      scripts: [{ type: 'Script', blocks: [this.toJSON()] }],
    })
    const outJson = bridge.docJsonTranslate(docJson, targetCode)
    const err = bridge.lastError()
    if (err) throw new Error(err)
    const parsed = documentFromJsonObject(JSON.parse(outJson))
    const translated = parsed.scripts[0]?.blocks[0]
    if (translated instanceof Block) {
      this.info = translated.info
      this.children = translated.children
      this.comment = translated.comment
      this.diff = translated.diff
      Object.assign(this, {
        isHat: translated.isHat,
        hasPuzzle: translated.hasPuzzle,
        isFinal: translated.isFinal,
        isCommand: translated.isCommand,
        isOutline: translated.isOutline,
        isReporter: translated.isReporter,
        isBoolean: translated.isBoolean,
        isRing: translated.isRing,
        hasScript: translated.hasScript,
        isElse: translated.isElse,
        isEnd: translated.isEnd,
      })
    }
  }

  toJSON(): Record<string, unknown> {
    const langCode =
      typeof this.info.language === 'string' ? this.info.language : this.info.language?.code
    return {
      type: 'Block',
      info: {
        ...this.info,
        ...(langCode ? { language: langCode } : {}),
      },
      children: this.children.map((c) => c.toJSON()),
      ...(this.comment ? { comment: this.comment.toJSON() } : {}),
      ...(this.diff ? { diff: this.diff } : {}),
    }
  }
}

export class Glow {
  child: Block | Script
  shape: string
  info?: BlockInfo
  readonly isGlow = true as const

  constructor(child: Block | Script) {
    this.child = child
    if (child instanceof Block) {
      this.shape = child.info.shape
      this.info = child.info
    } else {
      this.shape = 'stack'
    }
  }

  stringify(): string {
    const bridge = getWasmSync()
    const docJson = JSON.stringify({
      type: 'Document',
      scripts: [{ type: 'Script', blocks: [this.toJSON()] }],
    })
    return bridge.docJsonStringify(docJson)
  }

  translate(lang: LanguageData | string): void {
    this.child.translate(lang)
  }

  toJSON(): Record<string, unknown> {
    return {
      type: 'Glow',
      child: this.child.toJSON(),
    }
  }
}

export class Script {
  blocks: ASTNode[]
  isEmpty: boolean
  isFinal: boolean
  readonly isScript = true as const

  constructor(blocks: ASTNode[]) {
    this.blocks = blocks
    this.isEmpty = blocks.length === 0
    const last = blocks[blocks.length - 1]
    this.isFinal = !this.isEmpty && last instanceof Block && last.isFinal
  }

  stringify(): string {
    const bridge = getWasmSync()
    const docJson = JSON.stringify({
      type: 'Document',
      scripts: [this.toJSON()],
    })
    return bridge.docJsonStringify(docJson)
  }

  translate(lang: LanguageData | string): void {
    const targetCode = typeof lang === 'string' ? lang : lang?.code
    if (!targetCode) throw new Error('Missing language')
    const bridge = getWasmSync()
    const docJson = JSON.stringify({
      type: 'Document',
      scripts: [this.toJSON()],
    })
    const outJson = bridge.docJsonTranslate(docJson, targetCode)
    const err = bridge.lastError()
    if (err) throw new Error(err)
    const parsed = documentFromJsonObject(JSON.parse(outJson))
    const translated = parsed.scripts[0]
    if (translated) {
      this.blocks = translated.blocks
      this.isEmpty = translated.isEmpty
      this.isFinal = translated.isFinal
    }
  }

  toJSON(): Record<string, unknown> {
    return {
      type: 'Script',
      blocks: this.blocks.map((b) => b.toJSON()),
    }
  }
}

export class Document {
  scripts: Script[]

  constructor(scripts: Script[]) {
    this.scripts = scripts
  }

  stringify(): string {
    const bridge = getWasmSync()
    return bridge.docJsonStringify(JSON.stringify(this.toJSON()))
  }

  translate(lang: LanguageData | string): void {
    const targetCode = typeof lang === 'string' ? lang : lang?.code
    if (!targetCode) throw new Error('Missing language')
    const bridge = getWasmSync()
    const outJson = bridge.docJsonTranslate(JSON.stringify(this.toJSON()), targetCode)
    const err = bridge.lastError()
    if (err) throw new Error(err)
    const parsed = documentFromJsonObject(JSON.parse(outJson))
    this.scripts = parsed.scripts
  }

  toJSON(): Record<string, unknown> {
    return {
      type: 'Document',
      scripts: this.scripts.map((s) => s.toJSON()),
    }
  }
}

export function nodeFromJsonObject(raw: any): ASTNode {
  switch (raw?.type) {
    case 'Label':
      return new Label(raw.value ?? '', raw.cls ?? '')
    case 'Icon':
      return new Icon(raw.name ?? '')
    case 'Input':
      return new Input(raw.shape ?? 'string', raw.value ?? '', raw.menu ?? null)
    case 'Comment':
      return new Comment(raw.value ?? '', Boolean(raw.hasBlock))
    case 'Glow':
      return new Glow(nodeFromJsonObject(raw.child) as Block | Script)
    case 'Script':
      return new Script((raw.blocks ?? []).map(nodeFromJsonObject))
    case 'Block': {
      const info: BlockInfo = { ...(raw.info ?? { shape: 'stack', category: 'obsolete' }) }
      if (typeof info.language === 'string' && allLanguages[info.language]) {
        info.language = allLanguages[info.language]
      }
      const children = (raw.children ?? []).map(nodeFromJsonObject)
      const comment = raw.comment ? (nodeFromJsonObject(raw.comment) as Comment) : null
      return new Block(info, children, comment, raw.diff ?? null)
    }
    default:
      throw new Error(`Unknown AST node type: ${raw?.type}`)
  }
}

export function documentFromJsonObject(raw: any): Document {
  const scripts = (raw?.scripts ?? []).map((s: any) => nodeFromJsonObject(s) as Script)
  return new Document(scripts)
}
