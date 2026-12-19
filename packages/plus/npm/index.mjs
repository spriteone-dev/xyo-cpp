import { createRequire } from 'node:module';

const require = createRequire(import.meta.url);

const TARGETS = {
  'linux-x64': { pkg: '@spriteone-dev/xyo-linux-x64-gnu', bin: 'bin/xyo' },
  'darwin-arm64': { pkg: '@spriteone-dev/xyo-darwin-arm64', bin: 'bin/xyo' },
  'darwin-x64': { pkg: '@spriteone-dev/xyo-darwin-x64', bin: 'bin/xyo' },
  'win32-x64': { pkg: '@spriteone-dev/xyo-win32-x64', bin: 'bin/xyo.exe' },
};

export function getTargetKey(platform = process.platform, arch = process.arch) {
  return `${platform}-${arch}`;
}

export function resolveBinaryPath(platform = process.platform, arch = process.arch) {
  if (process.env.XYO_BINARY_PATH) {
    return process.env.XYO_BINARY_PATH;
  }

  const key = getTargetKey(platform, arch);
  const target = TARGETS[key];
  if (!target) {
    throw new Error(
      `Unsupported platform for @spriteone-dev/xyo: ${key}. ` +
        `Supported targets: ${Object.keys(TARGETS).join(', ')}. ` +
        `You can override the binary path with XYO_BINARY_PATH.`
    );
  }

  try {
    return require.resolve(`${target.pkg}/${target.bin}`);
  } catch (err) {
    throw new Error(
      `Failed to locate native binary package "${target.pkg}" for ${key}. ` +
        `Ensure optionalDependencies are enabled when installing @spriteone-dev/xyo.\n` +
        `Original error: ${err instanceof Error ? err.message : String(err)}`
    );
  }
}
