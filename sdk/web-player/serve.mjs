import { constants } from "node:fs";
import { lstat, open, realpath, stat } from "node:fs/promises";
import { createServer } from "node:http";
import { resolve } from "node:path";
import { fileURLToPath } from "node:url";

const ASSETS = new Map([
  ["/", ["index.html", "text/html; charset=utf-8"]],
  ["/index.html", ["index.html", "text/html; charset=utf-8"]],
  ["/player.mjs", ["player.mjs", "text/javascript; charset=utf-8"]],
  ["/player.css", ["player.css", "text/css; charset=utf-8"]],
  ["/player-wasm.mjs", ["player-wasm.mjs", "text/javascript; charset=utf-8"]],
  ["/player-wasm.wasm", ["player-wasm.wasm", "application/wasm"]],
  ["/saves.mjs", ["saves.mjs", "text/javascript; charset=utf-8"]],
]);

const SECURITY_HEADERS = {
  "Cache-Control": "no-store",
  "Content-Security-Policy": "default-src 'self'; script-src 'self' 'wasm-unsafe-eval'; style-src 'self'; img-src 'self' data:; connect-src 'self'; object-src 'none'; base-uri 'none'; form-action 'none'; frame-ancestors 'none'",
  "Referrer-Policy": "no-referrer",
  "X-Content-Type-Options": "nosniff",
  "X-Frame-Options": "DENY",
};

function sendText(response, status, message, extraHeaders = {}) {
  response.writeHead(status, {
    ...SECURITY_HEADERS,
    "Content-Type": "text/plain; charset=utf-8",
    "Content-Length": Buffer.byteLength(message),
    ...extraHeaders,
  });
  response.end(message);
}

function loopbackAndHostAreValid(request, server) {
  if (request.socket.remoteAddress !== "127.0.0.1") return false;
  const address = server.address();
  if (!address || typeof address === "string" || address.address !== "127.0.0.1") return false;
  return request.headers.host === `127.0.0.1:${address.port}`;
}

async function writeAsset(request, response, root, name, contentType) {
  const filePath = resolve(root, name);
  let handle;
  try {
    // Reject links explicitly and again at open time to prevent a final-component
    // symlink swap between the metadata check and opening the asset.
    const entry = await lstat(filePath);
    if (!entry.isFile() || entry.isSymbolicLink()) {
      sendText(response, 404, "Not found\n");
      return;
    }
    handle = await open(filePath, constants.O_RDONLY | constants.O_NOFOLLOW);
    const opened = await handle.stat();
    if (!opened.isFile()) {
      await handle.close();
      sendText(response, 404, "Not found\n");
      return;
    }

    response.writeHead(200, {
      ...SECURITY_HEADERS,
      "Content-Type": contentType,
      "Content-Length": opened.size,
    });
    if (request.method === "HEAD") {
      await handle.close();
      response.end();
      return;
    }

    const stream = handle.createReadStream({ autoClose: true });
    stream.on("error", () => response.destroy());
    stream.pipe(response);
  } catch {
    if (handle) {
      try { await handle.close(); } catch { /* The descriptor may already be closed. */ }
    }
    if (!response.headersSent) sendText(response, 404, "Not found\n");
    else response.destroy();
  }
}

/**
 * Create and start the static player server on IPv4 loopback. The returned
 * http.Server is already listening; close it with server.close() when finished.
 */
export async function createPlayerServer({ root, port = 0 } = {}) {
  if (typeof root !== "string" || root.length === 0) {
    throw new TypeError("root must be a non-empty directory path");
  }
  if (!Number.isInteger(port) || port < 0 || port > 65535) {
    throw new RangeError("port must be an integer from 0 through 65535");
  }

  const rootPath = await realpath(resolve(root));
  if (!(await stat(rootPath)).isDirectory()) {
    throw new TypeError("root must name a directory");
  }

  const server = createServer((request, response) => {
    if (!loopbackAndHostAreValid(request, server)) {
      sendText(response, 403, "Forbidden\n");
      return;
    }
    if (request.method !== "GET" && request.method !== "HEAD") {
      request.resume();
      sendText(response, 405, "Method not allowed\n", { Allow: "GET, HEAD" });
      return;
    }

    // Require the exact route string. This also rejects query strings, encoded
    // separators, dot segments, and alternate spellings before touching disk.
    const asset = ASSETS.get(request.url);
    if (!asset) {
      sendText(response, 404, "Not found\n");
      return;
    }
    void writeAsset(request, response, rootPath, asset[0], asset[1]);
  });

  await new Promise((resolveListen, rejectListen) => {
    const onError = error => {
      server.off("listening", onListening);
      rejectListen(error);
    };
    const onListening = () => {
      server.off("error", onError);
      resolveListen();
    };
    server.once("error", onError);
    server.once("listening", onListening);
    server.listen({ host: "127.0.0.1", port, exclusive: true });
  });
  return server;
}

function parseCliArguments(args) {
  const values = new Map();
  for (let index = 0; index < args.length; index += 1) {
    const flag = args[index];
    if (flag !== "--dir" && flag !== "--port") {
      throw new Error("expected --dir <built-assets> --port <1-65535>");
    }
    if (values.has(flag) || index + 1 >= args.length || args[index + 1].startsWith("--")) {
      throw new Error("expected --dir <built-assets> --port <1-65535>");
    }
    values.set(flag, args[++index]);
  }
  if (!values.has("--dir") || !values.has("--port")) {
    throw new Error("expected --dir <built-assets> --port <1-65535>");
  }
  const portText = values.get("--port");
  if (!/^[0-9]{1,5}$/.test(portText)) throw new Error("port must be from 1 through 65535");
  const port = Number(portText);
  if (port < 1 || port > 65535) throw new Error("port must be from 1 through 65535");
  return { root: values.get("--dir"), port };
}

async function runCli() {
  try {
    const { root, port } = parseCliArguments(process.argv.slice(2));
    const server = await createPlayerServer({ root, port });
    process.stdout.write(`Player server listening at http://127.0.0.1:${server.address().port}\n`);
    const close = () => server.close(() => process.exit(0));
    process.once("SIGINT", close);
    process.once("SIGTERM", close);
  } catch (error) {
    process.stderr.write(`${error instanceof RangeError ? error.message : "Unable to start player server"}\n`);
    process.exitCode = 1;
  }
}

if (process.argv[1] && resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  void runCli();
}
