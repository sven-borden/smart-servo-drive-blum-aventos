// The passphrase's stored form, scrypt:N:r:p:salt:key, the same as Popote's.
// Plain JavaScript, because scripts/gate-hash.mjs uses it without a build.
import { randomBytes, scryptSync, timingSafeEqual } from "node:crypto";

const N = 32768, R = 8, P = 1, KEY = 32;
const derive = (passphrase, salt, n, r, p) =>
  scryptSync(passphrase.normalize("NFKC").trim(), salt, KEY, { N: n, r, p, maxmem: 256 * n * r });

/** @param {string} passphrase */
export function hashPassphrase(passphrase) {
  const salt = randomBytes(16);
  return ["scrypt", N, R, P, salt.toString("base64url"), derive(passphrase, salt, N, R, P).toString("base64url")].join(":");
}

/**
 * @param {string} passphrase
 * @param {string} stored
 */
export function isPassphrase(passphrase, stored) {
  const [scheme, n, r, p, salt, key] = stored.split(":");
  if (scheme !== "scrypt" || !salt || !key) return false;
  const wanted = Buffer.from(key, "base64url");
  const given = derive(passphrase, Buffer.from(salt, "base64url"), Number(n), Number(r), Number(p));
  return wanted.length === KEY && timingSafeEqual(given, wanted);
}
