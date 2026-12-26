import tailwindcss from "@tailwindcss/vite";
import react from "@vitejs/plugin-react";
import { defineConfig } from "vitest/config";

const api = process.env.OBL_API ?? "http://127.0.0.1:8000";

export default defineConfig({
  plugins: [react(), tailwindcss()],
  server: {
    port: 5173,
    strictPort: true,
    proxy: { "/api": api, "/ws": { target: api, ws: true } },
  },
  test: { include: ["src/**/*.test.{ts,tsx}"], environment: "happy-dom" },
});
