# Web interface

The page that the controller serves: React, Vite and Tailwind. See the [main README](../README.md) for the whole system.

```bash
pnpm install
pnpm dev:demo     # http://localhost:3000, with a simulated controller
pnpm dev          # the same, with a real controller
pnpm build        # builds ../data, which goes to the controller
pnpm build:demo   # builds ../docs/demo, the public demo
```

`pnpm dev` connects to `irrigation.local`. To use another address, create `web/.env.local`, which Git ignores:

```
VITE_WS_URL=192.168.1.10
```

- `src/components/connection-manager` holds the WebSocket connection to the controller.
- `src/demo/DemoSocket.ts` stands in for that socket in the demo. It is left out of the controller's build.
- Built files are committed, so the controller can be flashed and the demo opened without Node.js.
