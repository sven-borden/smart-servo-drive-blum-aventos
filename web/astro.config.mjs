import node from "@astrojs/node";
import { defineConfig } from "astro/config";

export default defineConfig({
  output: "server",
  // A board's message is a few kilobytes; nothing else is posted here.
  adapter: node({ mode: "standalone", bodySizeLimit: 128 * 1024 }),
  // Astro's own check compares the origin with the address the server sees,
  // which is http behind Coolify's proxy. src/middleware.ts does it instead.
  security: { checkOrigin: false },
  // Everything as files of our own, so that the content security policy can
  // refuse inline scripts and styles.
  build: { inlineStylesheets: "never" },
  vite: { build: { assetsInlineLimit: 0 } },
  devToolbar: { enabled: false },
});
