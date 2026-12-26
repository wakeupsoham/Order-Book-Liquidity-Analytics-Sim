import { defineConfig } from "@playwright/test";

export default defineConfig({
  testDir: "e2e",
  // The tests share one server, and some of them break it.
  workers: 1,
  timeout: 40_000,
  use: {
    baseURL: "http://127.0.0.1:8031",
    channel: "chrome",
    viewport: { width: 1440, height: 900 },
  },
  webServer: {
    command: "../.venv/bin/python e2e/server.py",
    url: "http://127.0.0.1:8031/api/health",
    stdout: "ignore",
    stderr: "ignore",
  },
});
