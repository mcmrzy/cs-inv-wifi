// Offline release gate. Never fetch URLs or load a private key.
import { createHash, verify } from 'node:crypto';
import { readFileSync } from 'node:fs';
import { pathToFileURL } from 'node:url';

function check(condition, reason) {
  if (!condition) throw new Error(reason);
}
const sha = bytes => createHash('sha256').update(bytes).digest();
const uint = n => Number.isSafeInteger(n) && n >= 0 && n <= 0xffffffff;
const isUrl = s => {
  if (typeof s !== 'string' || !/^https?:\/\//.test(s) || /[\s\\#]/.test(s)) return false;
  const u = new URL(s);
  return !u.username && !u.password && !!u.hostname;
};

export function panelPublicKey() {
  const header = readFileSync(new URL('../../esp32_direct/main/ota/ota_release_pubkey.h', import.meta.url), 'utf8');
  const body = header.match(/OTA_RELEASE_PUBLIC_KEY\[32\]\s*=\s*\{([^}]+)\}/)?.[1];
  const bytes = Buffer.from(body?.match(/0x[\da-f]{2}/gi)?.map(Number) ?? []);
  check(bytes.length === 32 && header.includes(sha(bytes).toString('hex')), 'Invalid release public key fingerprint');
  const signingKey = readFileSync(new URL('../../keys/ota_ed25519_public.hex', import.meta.url), 'utf8').trim();
  check(bytes.toString('hex') === signingKey, 'Signing tool and panel public keys differ');
  return bytes;
}

export function parseFlat(text) {
  const parsed = JSON.parse(text);
  check(parsed && typeof parsed === 'object' && !Array.isArray(parsed), 'Expected one JSON object');
  const keys = new Set();
  // JSON.parse already checked the grammar. Walk string tokens to catch
  // duplicate member names, including equivalent Unicode escapes.
  for (const match of text.matchAll(/"(?:[^"\\]|\\.)*"/g)) {
    if (!/^\s*:/.test(text.slice(match.index + match[0].length))) continue;
    const name = JSON.parse(match[0]);
    check(!keys.has(name), 'Repeated JSON field ' + name);
    keys.add(name);
  }
  check(Object.values(parsed).every(x => x === null || typeof x !== 'object'), 'Use a flat release record');
  return parsed;
}

export function appIdentity(image, policy, key = panelPublicKey()) {
  check(Buffer.isBuffer(image) && image.length >= 384 && image.length <= 0x1a0000, 'Invalid OTA slot size');
  check(image[0] === 0xe9 && image[1] > 0 && image[1] <= 16 && image.readUInt16LE(12) === 5 &&
        image[23] === 1 && image.readUInt32LE(32) === 0xabcd5432, 'Invalid ESP32-C3 application');
  check(sha(image.subarray(0, -32)).equals(image.subarray(-32)), 'Invalid appended image SHA256');
  let pos = 24, checksum = 0xef;
  for (let i = 0; i < image[1]; ++i) {
    const length = image.readUInt32LE(pos + 4);
    check(i || length >= 320, 'Missing application metadata');
    pos += 8;
    check(pos + length <= image.length - 33 && length % 4 === 0, 'Truncated or unaligned segment');
    for (const byte of image.subarray(pos, pos + length)) checksum ^= byte;
    pos += length;
  }
  check(image.length === Math.ceil((pos + 1) / 16) * 16 + 32 &&
        image.subarray(pos, -33).every(byte => byte === 0) && checksum === image.at(-33),
        'Invalid ESP segment checksum or padding');
  const fixed = (offset, length, value) => {
    const expected = Buffer.alloc(length);
    expected.write(value);
    check(expected.equals(image.subarray(offset, offset + length)), 'Unexpected field at byte ' + offset);
  };
  fixed(80, 32, 'cs_inv_modbus_full');
  const profile = ['device', 'factory', 'production'].indexOf(policy.profile) + 1;
  check(profile && ['unified', 'full'].includes(policy.variant), 'Specify profile and variant');
  fixed(288, 64, 'CSIV\x01\x00' + String.fromCharCode(profile) + '\x00CS-MB-PANEL');
  const version = image.subarray(48, 80).toString('utf8').split('\0')[0];
  check(/^\d+\.\d+\.\d+-modbus-(unified|full)$/.test(version) && version.endsWith('-' + policy.variant),
        'Wrong version or build variant');
  fixed(48, 32, version);
  check(key.length === 32 && image.subarray(352, -32).includes(key), 'Missing release public key');
  return version;
}

export function validateManifest(m, image, policy, key = panelPublicKey()) {
  check(m.v === 1 && m.action === 'start' && uint(m.t) && m.t > 0 &&
        typeof m.task_id === 'string' && /^[!-~]{1,63}$/.test(m.task_id), 'Invalid command envelope');
  check(policy.target === 'esp' && m.target === policy.target && uint(m.timeout) &&
        m.timeout >= 60 && m.timeout <= 3600 && isUrl(m.url), 'Invalid target, timeout or URL');
  check(uint(policy.floor) && uint(m.security_version) && m.security_version > policy.floor,
        'Security version must exceed the installed floor');
  check(m.version === appIdentity(image, policy, key) && m.size === image.length &&
        m.sha256 === sha(image).toString('hex'), 'Manifest does not match the image');
  check(typeof m.signature === 'string' && /^[A-Za-z0-9+/]{86}==$/.test(m.signature) &&
        Buffer.from(m.signature, 'base64').toString('base64') === m.signature, 'Invalid signature encoding');
}

export function compareCatalog(m, item) {
  check(item.model === 'CS-MB-PANEL' && item.target_chip === m.target && isUrl(item.file_url) &&
        item.file_size === m.size && item.file_sha256 === m.sha256 && item.version === m.version &&
        item.security_version === m.security_version && item.release_signature === m.signature,
        'Catalog entry does not match the signed command');
}

export function verifySignature(m, key = panelPublicKey()) {
  const message = ['CS_INV_OTA_V1', ...['target','version','size','sha256','security_version']
    .map(field => field + '=' + m[field]), ''].join('\n');
  const der = Buffer.concat([Buffer.from('302a300506032b6570032100', 'hex'), key]);
  check(verify(null, Buffer.from(message), {key:der, format:'der', type:'spki'},
    Buffer.from(m.signature, 'base64')), 'Ed25519 signature mismatch');
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
  try {
    const [file, command, catalog, floor, variant, profile] = process.argv.slice(2);
    check(profile && /^\d+$/.test(floor), 'Usage: node tools/ota_preflight.mjs app.bin command.json catalog.json floor unified|full device|factory|production');
    const m = parseFlat(readFileSync(command, 'utf8'));
    validateManifest(m, readFileSync(file), {target:'esp', floor:Number(floor), variant, profile});
    compareCatalog(m, parseFlat(readFileSync(catalog, 'utf8')));
    verifySignature(m);
    console.log('PASS', m.version, m.security_version, m.sha256);
  } catch (error) {
    console.error('FAIL', error.message);
    process.exitCode = 1;
  }
}
