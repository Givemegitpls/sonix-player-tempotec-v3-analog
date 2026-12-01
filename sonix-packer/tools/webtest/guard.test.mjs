// The page's answer to "is this the right image?", as a test.
//
// Runs on plain node -- no wasm, no browser, no firmware fixture: the guard takes
// its expectations as parameters, so a test can compare real bytes against a
// digest it computed itself and, separately, against a digest that cannot match.
// That is the whole point of the parameter: the stock MD5s cannot be forged here,
// but the comparison, the order of the checks and every message can be.
//
//   node sonix-packer/tools/webtest/guard.test.mjs
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';

const guard = await import(new URL('../../../web/lib/guard.js', import.meta.url).href);
const { md5 } = await import(new URL('../../../web/lib/md5.js', import.meta.url).href);

let failures = 0;
const test = (name, fn) => {
  try {
    fn();
    console.log(`  ok   ${name}`);
  } catch (error) {
    failures += 1;
    console.log(`  FAIL ${name}: ${error.message}`);
  }
};

const encoder = new TextEncoder();
const bytes = (text) => encoder.encode(text);

// An image made of the six files, with a bootloader and a kernel whose digests the
// test knows, and a VERSION.TXT that names the board.
const image = (overrides = {}) => {
  const files = new Map([
    ['SYSTEM.UBI', { data: bytes('rootfs') }],
    ['UBOOT.BIN', { data: bytes('bootloader') }],
    ['UIMAGE.BIN', { data: bytes('kernel') }],
    ['UPDATE.TXT', { data: bytes('kernel={md5=...}') }],
    ['VERSION.TXT', { data: bytes('version={\n name=v3_analog\n}') }],
    ['_GITIGNO', { data: bytes('*.*') }],
  ]);
  for (const [name, data] of Object.entries(overrides)) files.set(name, { data });
  return files;
};

const expect = () => ({
  bases: [{ version: 'test', uboot: md5(bytes('bootloader')), kernel: md5(bytes('kernel')), vendorConfig: '1.3' }],
  versionName: 'v3_analog',
});

// Two synthetic bases, so the selection between them can be exercised without the
// real digests: 1.3 is the one `expect()` describes, 1.0 is a second pair.
const alternative = {
  version: '1.0',
  uboot: md5(bytes('older bootloader')),
  kernel: md5(bytes('older kernel')),
  vendorConfig: null,
};
const twoBases = () => ({ bases: [expect().bases[0], alternative], versionName: 'v3_analog' });

console.log('image files');

test('the right image passes and reports both digests and its base', () => {
  const result = guard.checkImageFiles(image(), md5, expect());
  assert.equal(result.uboot, md5(bytes('bootloader')));
  assert.equal(result.kernel, md5(bytes('kernel')));
  assert.equal(result.base.version, 'test');
});

test('either base passes, and the one that matched is reported', () => {
  const older = image({ 'UBOOT.BIN': bytes('older bootloader'), 'UIMAGE.BIN': bytes('older kernel') });
  assert.equal(guard.checkImageFiles(older, md5, twoBases()).base.version, '1.0');
  assert.equal(guard.checkImageFiles(image(), md5, twoBases()).base.version, 'test');
});

test('the two halves of different bases are refused', () => {
  const mixed = image({ 'UBOOT.BIN': bytes('older bootloader') });
  assert.throws(() => guard.checkImageFiles(mixed, md5, twoBases()), /stock kernel.*different images/s);
});

test('a missing file is refused by name', () => {
  const files = image();
  files.delete('SYSTEM.UBI');
  assert.throws(() => guard.checkImageFiles(files, md5, expect()), /no SYSTEM\.UBI/);
});

test("another model's bootloader is refused before anything else", () => {
  const files = image({ 'UBOOT.BIN': bytes('someone else’s bootloader') });
  assert.throws(() => guard.checkImageFiles(files, md5, expect()), /stock bootloader/);
});

test('an unknown bootloader is refused naming every accepted base', () => {
  const files = image({ 'UBOOT.BIN': bytes('someone else’s bootloader') });
  assert.throws(() => guard.checkImageFiles(files, md5, twoBases()), /1\.0.*1\.0|test.*1\.0/);
  assert.throws(
    () => guard.checkImageFiles(files, md5, twoBases()),
    new RegExp(alternative.uboot),
  );
});

test('a matching bootloader with a foreign kernel is refused too', () => {
  const files = image({ 'UIMAGE.BIN': bytes('another kernel') });
  assert.throws(() => guard.checkImageFiles(files, md5, expect()), /stock kernel/);
});

test('a VERSION.TXT that names another board is refused', () => {
  const files = image({ 'VERSION.TXT': bytes('version={\n name=r3proii\n}') });
  assert.throws(() => guard.checkImageFiles(files, md5, expect()), /does not name v3_analog/);
});

console.log('the vendor image');

// The vendor's own usr/resource/config.json, trimmed to the product record.
const vendorConfig = (overrides = {}) => {
  const product = {
    type: 'product',
    company: 'TempoTec',
    device: 'V3',
    version: '1.3',
    ota_name: 'TempoTec V3_ANALOG',
    pid: '0xF008',
    vid: '0x22E1',
    firmware_name: 'v3_analog',
    ...overrides,
  };
  return JSON.stringify([{ type: 'version', value: 1 }, product]);
};

test('the vendor 1.3 for this device passes', () => {
  const result = guard.checkVendorConfig(vendorConfig());
  assert.equal(result.base, '1.3');
  assert.equal(result.firmwareName, 'v3_analog');
});

test('a newer vendor base is refused with both numbers', () => {
  assert.throws(() => guard.checkVendorConfig(vendorConfig({ version: '1.4' })), /1\.4.*1\.3/);
});

test('the 1.0 base is accepted, and needs no config.json', () => {
  const result = guard.checkVendorConfig(null, { base: { version: '1.0', vendorConfig: null } });
  assert.equal(result.base, '1.0');
  assert.equal(result.version, null);
});

test('a rootfs claiming 1.0 for a 1.3 bootloader and kernel is refused', () => {
  assert.throws(() => guard.checkVendorConfig(vendorConfig({ version: '1.0' })), /1\.0.*1\.3/);
});

test('a 1.0 base that carries config.json is refused', () => {
  assert.throws(
    () => guard.checkVendorConfig(vendorConfig(), { base: { version: '1.0', vendorConfig: null } }),
    /carries usr\/resource\/config\.json/,
  );
});

test('a 1.3 rootfs without config.json is refused', () => {
  assert.throws(() => guard.checkVendorConfig(null), /no usr\/resource\/config\.json/);
});

test('another model is refused with the firmware it names', () => {
  const text = vendorConfig({ firmware_name: 'r3proii', ota_name: 'HiBy R3 Pro II' });
  assert.throws(() => guard.checkVendorConfig(text), /r3proii/);
});

test('a config.json that is not the vendor list is refused', () => {
  assert.throws(() => guard.checkVendorConfig('{"not": "a list"}'), /not the vendor's product list/);
});

test('a config.json with no product record is refused', () => {
  assert.throws(() => guard.checkVendorConfig('[{"type":"version","value":1}]'), /no product record/);
});

test('unreadable JSON is refused without throwing a parse error at the caller', () => {
  assert.throws(() => guard.checkVendorConfig('not json at all'), /not readable JSON/);
});

console.log(failures === 0 ? '\nok' : `\n${failures} failure(s)`);
process.exit(failures === 0 ? 0 : 1);
