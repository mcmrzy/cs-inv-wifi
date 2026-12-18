import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import test from 'node:test';
import { appIdentity, compareCatalog, panelPublicKey, parseFlat, validateManifest, verifySignature } from '../tools/ota_preflight.mjs';

const hash = bytes => createHash('sha256').update(bytes).digest();
const key = panelPublicKey();
const version = '0.6.15-modbus-unified';
const image = Buffer.alloc(1024);
image[0] = 0xe9;
image[1] = 1;
image[12] = 5;
image[23] = 1;
image.writeUInt32LE(952, 28);
image.writeUInt32LE(0xabcd5432, 32);
image.write(version, 48);
image.write('cs_inv_modbus_full', 80);
image.write('CSIV\x01\x00\x01\x00CS-MB-PANEL', 288);
key.copy(image, 400);
function seal(bytes) {
  bytes[991] = bytes.subarray(32, 984).reduce((a,b) => a ^ b, 0xef);
  hash(bytes.subarray(0, -32)).copy(bytes, 992);
}
seal(image);
const command = {
  v:1, action:'start', t:1800000000, task_id:'T1', target:'esp', timeout:300, version,
  url:'http://example.invalid/image', size:image.length, sha256:hash(image).toString('hex'),
  security_version: 42, signature:Buffer.alloc(64).toString('base64'),
};
const policy = { target:'esp', profile:'device', floor:41, variant:'unified' };

test('rejects conflicting keys even when escaped', () => {
  assert.throws(() => parseFlat('{"size":1,"si\\u007ae":2}'));
  assert.deepEqual(parseFlat(JSON.stringify(command)), command);
});
test('release app checks chip, metadata, profile, version, build variant, key and checksum', () => {
  assert.equal(appIdentity(image, policy, key), version);
  for (const offset of [0,12,23,32,80,288,294,296,321,400,985,991,1023]) {
    const wrong = Buffer.from(image);
    wrong[offset] ^= 1;
    if (offset === 991) hash(wrong.subarray(0, -32)).copy(wrong, 992);
    else if (offset !== 1023) seal(wrong);
    assert.throws(() => appIdentity(wrong, policy, key));
  }
  assert.throws(() => appIdentity(image, {...policy,variant:'full'}, key));
  assert.throws(() => appIdentity(image, {...policy,profile:'production'}, key));
  assert.throws(() => appIdentity(Buffer.alloc(4194304), policy, key));
});
test('monotone per-target release and exact MQTT fields', () => {
  validateManifest(command, image, policy, key);
  for (const patch of [
    { target:'bms' }, { security_version:0 }, { security_version:41 }, { security_version:1.5 },
    { security_version:0x100000000 }, { signature:'' }, { version:'0.6.16-modbus-unified' },
    { sha256:'0'.repeat(64) }, { size:1 }, { url:'file:///abc' }, { timeout:1 }, { action:'cancel' },
  ]) assert.throws(() => validateManifest({...command,...patch}, image, policy, key));
  assert.throws(() => validateManifest(command, image, {...policy, floor:undefined}, key));
});
test('catalog must deliver the same signed fields', () => {
  const item = { model:'CS-MB-PANEL', target_chip:'esp', file_size:command.size,
    file_sha256:command.sha256, release_signature:command.signature,
    version, security_version:42, file_url:'https://example.invalid/image' };
  compareCatalog(command, item);
  for (const field of Object.keys(item)) assert.throws(() => compareCatalog(command, {...item,[field]:null}));
});
test('published fixed Ed25519 test vector verifies only with its corresponding public key', () => {
  // Existing tools/tests/ota_signature.test.mjs public test vector.
  const vector = {target:'esp',version:'V1.0.6',size:524288,sha256:'0123456789abcdef'.repeat(4),
    security_version:6, signature:'By1Jj32RGLFgN4AzPb9pMYo5VoMWvxu24+WsroLHzaQjPJIr6uybXtcv/T45ouK4ubM0t/f0LVsmA2av1X1JCA=='};
  const testPublic = Buffer.from('d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a','hex');
  verifySignature(vector, testPublic);
  assert.throws(() => verifySignature({...vector,security_version:7}, testPublic));
  assert.throws(() => verifySignature(vector,key));
  assert.throws(() => verifySignature(command,key));
});
