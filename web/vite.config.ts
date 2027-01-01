import { defineConfig, loadEnv, type Plugin } from 'vite'
import react from '@vitejs/plugin-react'
import path from "path";

// Browsers refuse module scripts in a page opened straight from disk, so the demo
// is one plain script.
const plainScript: Plugin = {
  name: 'plain-script',
  enforce: 'post',
  transformIndexHtml: (html) =>
    html.replace(/<script type="module" crossorigin/g, '<script defer').replace(/<link rel="stylesheet" crossorigin/g, '<link rel="stylesheet"'),
}

// https://vite.dev/config/
// Mode "demo" builds the web page with a simulated controller, see src/demo.
export default defineConfig(({ mode }) => {
  const demo = mode === 'demo';
  const controller = loadEnv(mode, __dirname).VITE_WS_URL || 'irrigation.local';

  return {
    base: './',
    resolve: {
      alias: {
        "@": path.resolve(__dirname, "./"),
      },
    },
    plugins: [
      react({
        include: "**/*.tsx",
      }),
      ...(demo ? [plainScript] : []),
    ],
    server: {
      port: 3000,
      watch: {
        usePolling: true,
      },
      hmr: {
        host: 'localhost', // or use your WSL IP if accessing from Windows browser
        protocol: 'ws',
        port: 3000,
      },
      // The controller only accepts its own page, so the origin is rewritten too
      proxy: demo ? undefined : {
        '/ws': { target: `ws://${controller}`, ws: true, changeOrigin: true, rewriteWsOrigin: true },
      },
    },
    build: {
      outDir: path.resolve(__dirname, demo ? '../docs/demo' : '../data'),
      emptyOutDir: true,
      assetsDir: 'assets',
      ...(demo ? { rollupOptions: { output: { format: 'iife' as const } } } : {}),
    },
  }
})
