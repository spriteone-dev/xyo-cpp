/*
 * Optional compatibility smoke test against TurboWarp's scratch-vm.
 *
 *   node tests/scratch_vm_smoke.cjs examples/synthetic_world.sb3
 *
 * It loads the SB3, starts it without a renderer (pen operations become
 * no-ops), verifies that the render loop advances `frame_no`, and verifies
 * that pressing W moves the camera.  Set SCRATCH_VM_PATH if the VM checkout
 * is not at <repo>/refs/scratch-vm.  The script exits 0 with a "skipped"
 * message when no VM checkout is available.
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
  if (!file) {
    console.error('usage: node scratch_vm_smoke.cjs <project.sb3>');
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

  vm.runtime._step();
  const frame0 = getVar('frame_no');
  for (let i = 0; i < 3; i++) vm.runtime._step();
  const frame1 = getVar('frame_no');
  if (!(frame1 > frame0)) throw new Error('frame_no did not advance: ' + frame0 + ' -> ' + frame1);

  const z0 = getVar('cam_z');
  vm.postIOData('keyboard', {key: 'w', isDown: true});
  for (let i = 0; i < 3; i++) vm.runtime._step();
  vm.postIOData('keyboard', {key: 'w', isDown: false});
  const z1 = getVar('cam_z');
  if (!(z1 !== z0)) throw new Error('W key did not move the camera');

  console.log(JSON.stringify({
    ok: true,
    file,
    targets: vm.runtime.targets.length,
    frame_no: frame1,
    cam_z_before: z0,
    cam_z_after: z1
  }));
  process.exit(0);
})().catch(error => {
  console.error(error && error.stack || error);
  process.exit(1);
});
