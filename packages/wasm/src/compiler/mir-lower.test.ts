import { describe, expect, test } from 'bun:test'
import { zipSync, strToU8 } from 'fflate'
import {
  compileSb3,
  compileSb3Async,
  createXyoMirWasmOptimizer,
  instantiate,
  type MirModule,
  type XyoMirWasmModule,
} from '../index'

const num = (n: number) => [1, [4, String(n)]]
const vget = (id: string, name: string, parent: string) => ({
  opcode: 'data_variable',
  next: null,
  parent,
  inputs: {},
  fields: { VARIABLE: [name, id] },
  topLevel: false,
  shadow: false,
})

function makeWarpProject(
  variables: Record<string, [string, number]>,
  lists: Record<string, [string, unknown[]]>,
  bodyBlocks: Record<string, any>,
  firstBodyId: string,
) {
  const mutation = {
    tagName: 'mutation',
    children: [],
    proccode: 'bench',
    argumentids: '[]',
    argumentnames: '[]',
    argumentdefaults: '[]',
    warp: 'true',
  }
  const blocks: Record<string, any> = {
    hat: {
      opcode: 'event_whenflagclicked',
      next: 'call',
      parent: null,
      inputs: {},
      fields: {},
      topLevel: true,
      shadow: false,
    },
    call: {
      opcode: 'procedures_call',
      next: null,
      parent: 'hat',
      inputs: {},
      fields: {},
      topLevel: false,
      shadow: false,
      mutation,
    },
    def: {
      opcode: 'procedures_definition',
      next: firstBodyId,
      parent: null,
      inputs: { custom_block: [1, 'proto'] },
      fields: {},
      topLevel: true,
      shadow: false,
    },
    proto: {
      opcode: 'procedures_prototype',
      next: null,
      parent: 'def',
      inputs: {},
      fields: {},
      topLevel: false,
      shadow: true,
      mutation,
    },
    ...bodyBlocks,
  }
  blocks[firstBodyId].parent = 'def'
  return {
    targets: [
      {
        isStage: true,
        name: 'Stage',
        variables,
        lists,
        broadcasts: {},
        blocks,
        costumes: [],
        sounds: [],
        currentCostume: 0,
        volume: 100,
        layerOrder: 0,
      },
    ],
    monitors: [],
    extensions: [],
    meta: { semver: '3.0.0' },
  }
}

function makeArithProject(iters: number) {
  return makeWarpProject(
    { vi: ['i', 0], vsum: ['sum', 0] },
    {},
    {
      s0: {
        opcode: 'data_setvariableto',
        next: 's1',
        parent: 'def',
        inputs: { VALUE: num(0) },
        fields: { VARIABLE: ['i', 'vi'] },
      },
      s1: {
        opcode: 'data_setvariableto',
        next: 'rep',
        parent: 's0',
        inputs: { VALUE: num(0) },
        fields: { VARIABLE: ['sum', 'vsum'] },
      },
      rep: {
        opcode: 'control_repeat',
        next: null,
        parent: 's1',
        inputs: { TIMES: num(iters), SUBSTACK: [2, 'setsum'] },
        fields: {},
      },
      setsum: {
        opcode: 'data_setvariableto',
        next: 'inci',
        parent: 'rep',
        inputs: { VALUE: [3, 'modbig', [4, '0']] },
        fields: { VARIABLE: ['sum', 'vsum'] },
      },
      modbig: {
        opcode: 'operator_mod',
        next: null,
        parent: 'setsum',
        inputs: { NUM1: [3, 'addsum', [4, '0']], NUM2: num(1000000007) },
        fields: {},
      },
      addsum: {
        opcode: 'operator_add',
        next: null,
        parent: 'modbig',
        inputs: { NUM1: [3, 'rsum', [4, '0']], NUM2: [3, 'mod97', [4, '0']] },
        fields: {},
      },
      rsum: vget('vsum', 'sum', 'addsum'),
      mod97: {
        opcode: 'operator_mod',
        next: null,
        parent: 'addsum',
        inputs: { NUM1: [3, 'add7', [4, '0']], NUM2: num(97) },
        fields: {},
      },
      add7: {
        opcode: 'operator_add',
        next: null,
        parent: 'mod97',
        inputs: { NUM1: [3, 'mul3', [4, '0']], NUM2: num(7) },
        fields: {},
      },
      mul3: {
        opcode: 'operator_multiply',
        next: null,
        parent: 'add7',
        inputs: { NUM1: [3, 'ri', [4, '0']], NUM2: num(3) },
        fields: {},
      },
      ri: vget('vi', 'i', 'mul3'),
      inci: {
        opcode: 'data_changevariableby',
        next: null,
        parent: 'setsum',
        inputs: { VALUE: num(1) },
        fields: { VARIABLE: ['i', 'vi'] },
      },
    },
    's0',
  )
}

function makeArithMir(iters: number): MirModule {
  return {
    name: 'project',
    strings: ['bench'],
    targets: [
      {
        id: 0,
        name: 'Stage',
        kind: 'stage',
        variables: [
          { id: 0, name: 'i', scratch_id: 'vi', scope: 'global', initial_number: 0 },
          { id: 1, name: 'sum', scratch_id: 'vsum', scope: 'global', initial_number: 0 },
        ],
        lists: [],
        procedures: [
          {
            id: 0,
            proccode: 0,
            warp: true,
            may_yield: false,
            params: [],
            body: {
              ops: [
                {
                  effects: 0,
                  op: { op: 'const_f64', data: 0 },
                  results: [{ id: 0, mask: 8, ty: 'f64' }],
                },
                { effects: 2, op: { op: 'var_set_f64', data: { var: 0, value: 0 } } },
                { effects: 2, op: { op: 'var_set_f64', data: { var: 1, value: 0 } } },
                {
                  effects: 0,
                  op: { op: 'const_f64', data: iters },
                  results: [{ id: 2, mask: 2, ty: 'f64' }],
                },
                {
                  effects: 3,
                  op: {
                    op: 'ctrl_repeat',
                    data: {
                      count: 2,
                      init_args: [],
                      body: {
                        ops: [
                          {
                            effects: 1,
                            op: { op: 'var_get_f64', data: 1 },
                            results: [{ id: 3, mask: 8191, ty: 'f64' }],
                          },
                          {
                            effects: 1,
                            op: { op: 'var_get_f64', data: 0 },
                            results: [{ id: 4, mask: 8191, ty: 'f64' }],
                          },
                          {
                            effects: 0,
                            op: { op: 'const_f64', data: 3 },
                            results: [{ id: 5, mask: 2, ty: 'f64' }],
                          },
                          {
                            effects: 0,
                            op: { op: 'f64_mul', data: [4, 5] },
                            results: [{ id: 6, mask: 8191, ty: 'f64' }],
                          },
                          {
                            effects: 0,
                            op: { op: 'const_f64', data: 7 },
                            results: [{ id: 7, mask: 2, ty: 'f64' }],
                          },
                          {
                            effects: 0,
                            op: { op: 'f64_add', data: [6, 7] },
                            results: [{ id: 8, mask: 8191, ty: 'f64' }],
                          },
                          {
                            effects: 0,
                            op: { op: 'const_f64', data: 97 },
                            results: [{ id: 9, mask: 2, ty: 'f64' }],
                          },
                          {
                            effects: 0,
                            op: { op: 'sc_mod', data: [8, 9] },
                            results: [{ id: 10, mask: 8191, ty: 'any' }],
                          },
                          {
                            effects: 0,
                            op: { op: 'sc_add', data: [3, 10] },
                            results: [{ id: 11, mask: 8191, ty: 'any' }],
                          },
                          {
                            effects: 0,
                            op: { op: 'const_f64', data: 1000000007 },
                            results: [{ id: 12, mask: 2, ty: 'f64' }],
                          },
                          {
                            effects: 0,
                            op: { op: 'sc_mod', data: [11, 12] },
                            results: [{ id: 13, mask: 8191, ty: 'any' }],
                          },
                          { effects: 2, op: { op: 'var_set', data: { var: 1, value: 13 } } },
                          {
                            effects: 0,
                            op: { op: 'const_f64', data: 1 },
                            results: [{ id: 14, mask: 2, ty: 'f64' }],
                          },
                          {
                            effects: 1,
                            op: { op: 'var_get_f64', data: 0 },
                            results: [{ id: 15, mask: 8191, ty: 'f64' }],
                          },
                          {
                            effects: 0,
                            op: { op: 'f64_add', data: [15, 14] },
                            results: [{ id: 16, mask: 8191, ty: 'f64' }],
                          },
                          { effects: 2, op: { op: 'var_set_f64', data: { var: 0, value: 16 } } },
                        ],
                      },
                    },
                  },
                },
              ],
            },
          },
        ],
      },
    ],
  }
}

describe('xyo-mir integration mode in scratch2wasm', () => {
  test('lowers warp arithmetic loop with i32 magic-mod and matches baseline bit-for-bit', async () => {
    const project = makeArithProject(50000)
    const mirModule = makeArithMir(50000)

    const baseCompiled = compileSb3(project)
    const mirCompiled = compileSb3(project, { mirModule })

    expect(mirCompiled.mirLoweredCount).toBe(1)
    expect(WebAssembly.validate(mirCompiled.wasmBytes)).toBe(true)

    const rtBase = await instantiate(baseCompiled)
    rtBase.greenFlag()
    rtBase.steps(1)
    const baseSum = rtBase.getVar('sum')
    const baseI = rtBase.getVar('i')
    rtBase.dispose()

    const rtMir = await instantiate(mirCompiled)
    rtMir.greenFlag()
    rtMir.steps(1)
    const mirSum = rtMir.getVar('sum')
    const mirI = rtMir.getVar('i')
    rtMir.dispose()

    expect(mirSum).toBe(baseSum)
    expect(mirI).toBe(baseI)
    expect(mirI).toBe(50000)
  })

  test('lowers warp list push + indexed get and preserves exact sum', async () => {
    const project = makeWarpProject(
      { vi: ['i', 0], vsum: ['sum', 0] },
      { larr: ['arr', []] },
      {
        clr: {
          opcode: 'data_deletealloflist',
          next: 's0',
          parent: 'def',
          inputs: {},
          fields: { LIST: ['arr', 'larr'] },
        },
        s0: {
          opcode: 'data_setvariableto',
          next: 's1',
          parent: 'clr',
          inputs: { VALUE: num(1) },
          fields: { VARIABLE: ['i', 'vi'] },
        },
        s1: {
          opcode: 'data_setvariableto',
          next: 'rep',
          parent: 's0',
          inputs: { VALUE: num(0) },
          fields: { VARIABLE: ['sum', 'vsum'] },
        },
        rep: {
          opcode: 'control_repeat',
          next: null,
          parent: 's1',
          inputs: { TIMES: num(1000), SUBSTACK: [2, 'addl'] },
          fields: {},
        },
        addl: {
          opcode: 'data_addtolist',
          next: 'chgs',
          parent: 'rep',
          inputs: { ITEM: [3, 'add1', [4, '0']] },
          fields: { LIST: ['arr', 'larr'] },
        },
        add1: {
          opcode: 'operator_add',
          next: null,
          parent: 'addl',
          inputs: { NUM1: [3, 'mul2', [4, '0']], NUM2: num(1) },
          fields: {},
        },
        mul2: {
          opcode: 'operator_multiply',
          next: null,
          parent: 'add1',
          inputs: { NUM1: [3, 'ri1', [4, '0']], NUM2: num(2) },
          fields: {},
        },
        ri1: vget('vi', 'i', 'mul2'),
        chgs: {
          opcode: 'data_changevariableby',
          next: 'inci',
          parent: 'addl',
          inputs: { VALUE: [3, 'item', [4, '0']] },
          fields: { VARIABLE: ['sum', 'vsum'] },
        },
        item: {
          opcode: 'data_itemoflist',
          next: null,
          parent: 'chgs',
          inputs: { INDEX: [3, 'ri2', [4, '0']] },
          fields: { LIST: ['arr', 'larr'] },
        },
        ri2: vget('vi', 'i', 'item'),
        inci: {
          opcode: 'data_changevariableby',
          next: null,
          parent: 'chgs',
          inputs: { VALUE: num(1) },
          fields: { VARIABLE: ['i', 'vi'] },
        },
      },
      'clr',
    )
    const mirModule: MirModule = {
      name: 'project',
      strings: ['bench'],
      targets: [
        {
          id: 0,
          name: 'Stage',
          kind: 'stage',
          variables: [
            { id: 0, name: 'i', scratch_id: 'vi', scope: 'global', initial_number: 0 },
            { id: 1, name: 'sum', scratch_id: 'vsum', scope: 'global', initial_number: 0 },
          ],
          lists: [{ id: 0, name: 'arr', scratch_id: 'larr', scope: 'global' }],
          procedures: [
            {
              id: 0,
              proccode: 0,
              warp: true,
              may_yield: false,
              params: [],
              body: {
                ops: [
                  { effects: 8, op: { op: 'list_delete_all', data: { list: 0 } } },
                  {
                    effects: 0,
                    op: { op: 'const_f64', data: 1 },
                    results: [{ id: 0, mask: 2, ty: 'f64' }],
                  },
                  { effects: 2, op: { op: 'var_set_f64', data: { var: 0, value: 0 } } },
                  {
                    effects: 0,
                    op: { op: 'const_f64', data: 0 },
                    results: [{ id: 1, mask: 8, ty: 'f64' }],
                  },
                  { effects: 2, op: { op: 'var_set_f64', data: { var: 1, value: 1 } } },
                  {
                    effects: 0,
                    op: { op: 'const_f64', data: 1000 },
                    results: [{ id: 2, mask: 2, ty: 'f64' }],
                  },
                  {
                    effects: 15,
                    op: {
                      op: 'ctrl_repeat',
                      data: {
                        count: 2,
                        init_args: [],
                        body: {
                          ops: [
                            {
                              effects: 1,
                              op: { op: 'var_get_f64', data: 0 },
                              results: [{ id: 3, mask: 8191, ty: 'f64' }],
                            },
                            {
                              effects: 0,
                              op: { op: 'const_f64', data: 2 },
                              results: [{ id: 4, mask: 2, ty: 'f64' }],
                            },
                            {
                              effects: 0,
                              op: { op: 'f64_mul', data: [3, 4] },
                              results: [{ id: 5, mask: 8191, ty: 'f64' }],
                            },
                            {
                              effects: 0,
                              op: { op: 'const_f64', data: 1 },
                              results: [{ id: 6, mask: 2, ty: 'f64' }],
                            },
                            {
                              effects: 0,
                              op: { op: 'f64_add', data: [5, 6] },
                              results: [{ id: 7, mask: 8191, ty: 'f64' }],
                            },
                            { effects: 8, op: { op: 'list_push', data: { list: 0, value: 7 } } },
                            {
                              effects: 1,
                              op: { op: 'var_get_f64', data: 0 },
                              results: [{ id: 8, mask: 8191, ty: 'f64' }],
                            },
                            {
                              effects: 4,
                              op: { op: 'list_get', data: { list: 0, index: 8 } },
                              results: [{ id: 9, mask: 8191, ty: 'any' }],
                            },
                            {
                              effects: 1,
                              op: { op: 'var_get_f64', data: 1 },
                              results: [{ id: 10, mask: 8191, ty: 'f64' }],
                            },
                            {
                              effects: 0,
                              op: { op: 'sc_add', data: [10, 9] },
                              results: [{ id: 11, mask: 8191, ty: 'any' }],
                            },
                            { effects: 2, op: { op: 'var_set', data: { var: 1, value: 11 } } },
                            {
                              effects: 1,
                              op: { op: 'var_get_f64', data: 0 },
                              results: [{ id: 12, mask: 8191, ty: 'f64' }],
                            },
                            {
                              effects: 0,
                              op: { op: 'f64_add', data: [12, 6] },
                              results: [{ id: 13, mask: 8191, ty: 'f64' }],
                            },
                            { effects: 2, op: { op: 'var_set_f64', data: { var: 0, value: 13 } } },
                          ],
                        },
                      },
                    },
                  },
                ],
              },
            },
          ],
        },
      ],
    }

    const compiled = compileSb3(project, { mirModule })
    expect(compiled.mirLoweredCount).toBe(1)
    const rt = await instantiate(compiled)
    rt.greenFlag()
    rt.steps(1)
    // sum_{i=1..1000} (2*i + 1) = 1000 * 1001 + 1000 = 1002000
    expect(rt.getVar('sum')).toBe(1002000)
    expect(rt.getList('arr')?.length).toBe(1000)
    rt.dispose()
  })

  test('preserves fractional entry value when variable is read before first write', async () => {
    const project = makeWarpProject(
      { vx: ['x', 1.5], vy: ['y', 0] },
      {},
      {
        s0: {
          opcode: 'data_setvariableto',
          next: 's1',
          parent: 'def',
          inputs: { VALUE: [3, 'rx', [4, '0']] },
          fields: { VARIABLE: ['y', 'vy'] },
        },
        rx: vget('vx', 'x', 's0'),
        s1: {
          opcode: 'data_setvariableto',
          next: null,
          parent: 's0',
          inputs: { VALUE: num(5) },
          fields: { VARIABLE: ['x', 'vx'] },
        },
      },
      's0',
    )
    const mirModule: MirModule = {
      name: 'project',
      strings: ['bench'],
      targets: [
        {
          id: 0,
          name: 'Stage',
          kind: 'stage',
          variables: [
            { id: 0, name: 'x', scratch_id: 'vx', scope: 'global', initial_number: 1.5 },
            { id: 1, name: 'y', scratch_id: 'vy', scope: 'global', initial_number: 0 },
          ],
          lists: [],
          procedures: [
            {
              id: 0,
              proccode: 0,
              warp: true,
              may_yield: false,
              params: [],
              body: {
                ops: [
                  {
                    effects: 1,
                    op: { op: 'var_get_f64', data: 0 },
                    results: [{ id: 0, mask: 8191, ty: 'f64' }],
                  },
                  { effects: 2, op: { op: 'var_set_f64', data: { var: 1, value: 0 } } },
                  {
                    effects: 0,
                    op: { op: 'const_f64', data: 5 },
                    results: [{ id: 1, mask: 2, ty: 'f64' }],
                  },
                  { effects: 2, op: { op: 'var_set_f64', data: { var: 0, value: 1 } } },
                ],
              },
            },
          ],
        },
      ],
    }

    const compiled = compileSb3(project, { mirModule })
    expect(compiled.mirLoweredCount).toBe(1)
    const rt = await instantiate(compiled)
    rt.greenFlag()
    rt.steps(1)
    expect(rt.getVar('y')).toBe(1.5)
    expect(rt.getVar('x')).toBe(5)
    rt.dispose()
  })

  test('compileSb3Async integrates with createXyoMirWasmOptimizer wrapper', async () => {
    const project = makeArithProject(1000)
    const sb3Bytes = zipSync({ 'project.json': strToU8(JSON.stringify(project)) })
    const expectedMir = makeArithMir(1000)

    const heap = new Uint8Array(65536)
    const encoder = new TextEncoder()
    const decoder = new TextDecoder()
    let allocPtr = 1024
    let receivedLength = 0

    const fakeWasm: XyoMirWasmModule = {
      HEAPU8: heap,
      UTF8ToString(ptr: number) {
        let end = ptr
        while (end < heap.length && heap[end] !== 0) end++
        return decoder.decode(heap.subarray(ptr, end))
      },
      _malloc(size: number) {
        const p = allocPtr
        allocPtr += size + 16
        return p
      },
      _free() {},
      _xyo_mir_optimize_sb3_json(_ptr: number, len: number) {
        receivedLength = len
        const jsonBytes = encoder.encode(`${JSON.stringify(expectedMir)}\0`)
        const outPtr = allocPtr
        allocPtr += jsonBytes.length
        heap.set(jsonBytes, outPtr)
        return outPtr
      },
    }

    const compiled = await compileSb3Async(sb3Bytes, {
      mir: createXyoMirWasmOptimizer(fakeWasm),
    })
    expect(receivedLength).toBe(sb3Bytes.byteLength)
    expect(compiled.mirLoweredCount).toBe(1)

    const rt = await instantiate(compiled)
    rt.greenFlag()
    rt.steps(1)
    expect(rt.getVar('i')).toBe(1000)
    rt.dispose()
  })

  test('falls back cleanly to standard directMode when MIR contains unsupported ops', async () => {
    const project = makeArithProject(100)
    const unsupportedMir: MirModule = {
      name: 'project',
      strings: ['bench'],
      targets: [
        {
          id: 0,
          name: 'Stage',
          kind: 'stage',
          variables: [],
          lists: [],
          procedures: [
            {
              id: 0,
              proccode: 0,
              warp: true,
              may_yield: false,
              params: [],
              body: { ops: [{ effects: 0, op: { op: 'unsupported_custom_op', data: null } }] },
            },
          ],
        },
      ],
    }

    const compiled = compileSb3(project, { mirModule: unsupportedMir })
    expect(compiled.mirLoweredCount).toBe(0)
    const rt = await instantiate(compiled)
    rt.greenFlag()
    rt.steps(1)
    expect(rt.getVar('i')).toBe(100)
    rt.dispose()
  })
})
