/*
 * Optional frames-per-second benchmark against TurboWarp's scratch-vm.
 *
 *   node tests/scratch_vm_bench.cjs examples/synthetic_world.sb3 2
 *
 * The VM is run without a renderer, so this measures the Scratch script
 * workload (including the framebuffer update and pen calls, which are no-ops
 * without a renderer), not the real pen/SVG painting cost.
 */
'use strict';

const fs = require('fs');
const path = require('path');

const vmRoot = process.env.SCRATCH_VM_PATH ||
  path.resolve(__dirname, '..', '..', '..', 'refs', 'scratch-vm');
let VM;
try {
  VM = require(path.join(vmRoot, 'src', 'virtual-machine.js'));
} catch (error) {
  console.log('skipped: scratch-vm not found at ' + vmRoot);
  process.exit(0);
}

(async () => {
  const file = process.argv[2];
  const seconds = Number(process.argv[3] || 2);
  if (!file) {
    console.error('usage: node scratch_vm_bench.cjs <project.sb3> [seconds]');
    process.exit(2);
  }
  const vm = new VM();
  await vm.loadProject(fs.readFileSync(file));
  vm.start();
  vm.greenFlag();
  const sprite = vm.runtime.targets.find(t => !t.isStage && t.getName() !== 'HUD');
  if (!sprite) throw new Error('renderer sprite not found');
  const getVar = (name) => {
    for (const id of Object.keys(sprite.variables)) {
      if (sprite.variables[id].name === name) return Number(sprite.variables[id].value);
    }
    return NaN;
  };
  for (let i = 0; i < 5; i++) vm.runtime._step();
  const frame0 = getVar('frame_no');
  const started = Date.now();
  while (Date.now() - started < seconds * 1000) vm.runtime._step();
  const elapsed = (Date.now() - started) / 1000;
  const frames = getVar('frame_no') - frame0;
  console.log(JSON.stringify({
    file,
    seconds: Number(elapsed.toFixed(3)),
    frames,
    fps: Number((frames / elapsed).toFixed(1))
  }));
  process.exit(0);
})().catch(error => {
  console.error(error && error.stack || error);
  process.exit(1);
});
