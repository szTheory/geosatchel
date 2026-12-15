// The transaction and readback pattern follows the pinned libfuturo browser consumer.
const databaseName = "geosatchel-pocket-color-v1";
const storeName = "progress";
const format = "geosatchel-ngpc-diagnostic-v1/ngpc-package-boot/geosatchel-ngpc-save-v1";

export async function digest(bytes) {
  const hash = await crypto.subtle.digest("SHA-256", bytes);
  return Array.from(new Uint8Array(hash), byte => byte.toString(16).padStart(2, "0")).join("");
}

export async function saveKey(bootPackage) {
  return `${format}/${await digest(bootPackage)}`;
}

function openDatabase() {
  return new Promise((resolve, reject) => {
    const request = indexedDB.open(databaseName, 1);
    request.onupgradeneeded = () => request.result.createObjectStore(storeName);
    request.onsuccess = () => resolve(request.result);
    request.onerror = () => reject(request.error);
  });
}

async function withStore(mode, operation) {
  const db = await openDatabase();
  try {
    return await new Promise((resolve, reject) => {
      const tx = db.transaction(storeName, mode);
      let result;
      let refusal;
      tx.oncomplete = () => resolve(result);
      tx.onabort = () => reject(refusal ?? tx.error ?? new Error("Storage transaction aborted"));
      operation(tx.objectStore(storeName), value => { result = value; }, error => {
        refusal = error;
        tx.abort();
      });
    });
  } finally {
    db.close();
  }
}

export function readSave(key) {
  return withStore("readonly", (store, done) => {
    const request = store.get(key);
    request.onsuccess = () => done(request.result);
  });
}

export async function verifySave(record, key, extent) {
  if (record?.key !== key || typeof record.revision !== "string" ||
      !(record.bytes instanceof Uint8Array) || record.bytes.length !== extent ||
      record.digest !== await digest(record.bytes)) {
    throw new Error("The stored save does not match these boot files or failed its integrity check.");
  }
  return record;
}

export async function commitSave(key, bytes, expectedRevision) {
  const record = { key, bytes, digest: await digest(bytes), revision: crypto.randomUUID() };
  await withStore("readwrite", (store, done, refuse) => {
    const request = store.get(key);
    request.onsuccess = () => {
      const current = request.result;
      if ((current?.revision ?? null) !== expectedRevision) {
        refuse(new Error("Another tab changed this save. Reload the boot files before saving again."));
        return;
      }
      store.put(record, key);
    };
  });
  const saved = await verifySave(await readSave(key), key, bytes.length);
  if (saved.revision !== record.revision) {
    throw new Error("Another tab replaced the save. Reload the boot files before saving again.");
  }
  return saved.revision;
}
