// Local conformance fixture: the adjacent database repository's real worker
// and migration, backed by SQLite transactions. No external network or auth.
import { createServer } from "node:http";
import { DatabaseSync } from "node:sqlite";
import { readFileSync } from "node:fs";
import { resolve } from "node:path";
import { pathToFileURL } from "node:url";

const [repoPath, dbFile] = process.argv.slice(2);
if (!repoPath || !dbFile) throw Error("Expected database repository and SQLite output");
const repo = resolve(repoPath);
const { default: worker } = await import(pathToFileURL(resolve(repo, "intake/worker.mjs")));
const sql = readFileSync(resolve(repo, "intake/migrations/0001_inbox.sql"), "utf8");
const db = new DatabaseSync(dbFile);
db.exec("PRAGMA foreign_keys=ON");
db.exec(sql);
const binding = {
  prepare: q => ({ bind: (...p) => [q, p] }),
  async batch(operations) {
    db.exec("BEGIN");
    try {
      const rows = operations.map(([q, p]) => ({success: true, results: db.prepare(q).all(...p)}));
      db.exec("COMMIT");
      return rows;
    } catch (error) {
      db.exec("ROLLBACK");
      throw error;
    }
  }
};
const server = createServer(async (request, response) => {
  try {
    const chunks = [];
    let size = 0;
    for await (const bytes of request) {
      if ((size += bytes.length) > 256 * 1024) {
        response.writeHead(413).end();
        return;
      }
      chunks.push(bytes);
    }
    const result = await worker.fetch(new Request("http://127.0.0.1" + request.url, {
      method: request.method, headers: request.headers,
      body: request.method === "POST" ? Buffer.concat(chunks) : undefined
    }), { DB: binding });
    response.writeHead(result.status, Object.fromEntries(result.headers));
    response.end(Buffer.from(await result.arrayBuffer()));
  } catch {
    response.writeHead(500).end();
  }
});
server.listen(0, "127.0.0.1", () => console.log("READY " + server.address().port));
