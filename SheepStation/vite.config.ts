import { writeFileSync } from "node:fs";
import { defineConfig, type Plugin } from "vite";

const host = process.env.TAURI_DEV_HOST;

// Release licence notices (#2549): `tools/package-release.py` needs to know which npm packages
// actually end up in the production frontend, so it ships notices for exactly those and never
// for test-only devDependencies. Rather than guess from package.json, this records the module
// ids rolled into the output chunks and the script maps each one to its package. It only writes
// when the script asks (SILICONSHEEP_BUNDLED_MODULES=<path>), so `pnpm build` is unchanged.
// It records what was bundled; it does not decide licensing.
function recordBundledModules(path: string | undefined): Plugin | null {
  if (!path) return null;
  return {
    name: "siliconsheep-record-bundled-modules",
    apply: "build",
    generateBundle(_options, bundle) {
      const ids = new Set<string>();
      for (const output of Object.values(bundle)) {
        if (output.type === "chunk") {
          for (const id of Object.keys(output.modules)) ids.add(id);
        }
      }
      writeFileSync(path, JSON.stringify([...ids].sort(), null, 1) + "\n");
    },
  };
}

export default defineConfig({
  clearScreen: false,
  plugins: [recordBundledModules(process.env.SILICONSHEEP_BUNDLED_MODULES)],
  server: {
    port: 1420,
    strictPort: true,
    host: host || false,
    hmr: host
      ? {
          protocol: "ws",
          host,
          port: 1421,
        }
      : undefined,
  },
});
