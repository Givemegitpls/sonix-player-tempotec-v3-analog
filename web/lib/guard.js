// Is this the vendor's image this port is built on?
//
// One question, two halves, and both have to be answered by the file the user
// dropped: the *model* (TempoTec V3 Analog, not a sibling from the same family)
// and the *vendor version* -- one of the two bases this port builds on, 1.3 or
// 1.0. A user is never asked to choose either: the page reads both out of the
// image, says which base it found, and refuses with a sentence that says what it
// found and what it expected.
//
// The evidence, cheapest first:
//
//   UBOOT.BIN   the stock bootloader. A wrong one is the only mistake this device
//               cannot undo, so it is checked before anything is parsed further.
//               Its digest is also what tells the two bases apart.
//   UIMAGE.BIN  the stock kernel: a second, independent identifier, and it has to
//               belong to the *same* base the bootloader named. One digest can in
//               principle belong to more than one model; two that both have to
//               match cannot.
//   VERSION.TXT carries `name=v3_analog`, the vendor's own name for the board.
//   config.json inside the rootfs is the vendor's own product description:
//               `"firmware_name":"v3_analog"`, `"ota_name":"TempoTec V3_ANALOG"` and
//               `"version":"1.3"` on the newer base. It is the only place the
//               vendor version is stated -- the .upt itself does not carry it --
//               and the port never overwrites the file, so it answers the same
//               question in a stock image and in one of ours. The vendor's 1.0
//               predates the file: there the absence is the evidence.
//
// Everything here takes its expectations as a parameter with the real values as
// defaults, so the tests can feed their own: an MD5 that has to be *the* stock
// one cannot be forged in a test, but the comparison logic can.

/**
 * The two vendor bases this port builds on. Each one is a pair of digests that
 * have to match together, and what `usr/resource/config.json` says about it
 * (`null` when the base has no such file at all).
 *
 * 1.3 is the base everything was measured against; 1.0 is the older one, still
 * offered because the vendor only ever published it, and its kernel is the one
 * without the battery/charging rework.
 */
export const BASES = [
  {
    version: '1.3',
    uboot: '1f54858d6b4e6f482a81a3378c0e5bf8',
    kernel: '35889275f8bed2f967a18f6a8b66495c',
    vendorConfig: '1.3',
  },
  {
    version: '1.0',
    uboot: 'e1b0c012da7094b8a9686f15c9132ce1',
    kernel: '49d032f87135aa70ec61d38b726dd2a2',
    vendorConfig: null,
  },
];

/** "1.3 or 1.0", for the sentences that have to name what is accepted. */
export const VENDOR_BASES = BASES.map((base) => base.version).join(' or ');

export const BOARD_NAME = 'TempoTec V3 Analog';
export const BOARD_ID = 'v3_analog';

/** The six files every .upt of this device has, and nothing else is read. */
export const REQUIRED_FILES = ['SYSTEM.UBI', 'UBOOT.BIN', 'UIMAGE.BIN', 'UPDATE.TXT', 'VERSION.TXT', '_GITIGNO'];

const VENDOR_CONFIG = 'usr/resource/config.json';

export class GuardError extends Error {}

const decoder = new TextDecoder();

/** The accepted bases, as a sentence: "1.3 (UBOOT.BIN 1f54…, UIMAGE.BIN 3588…) or 1.0 (…)". */
const describeBases = (bases) =>
  bases
    .map((base) => `${base.version} (UBOOT.BIN ${base.uboot}, UIMAGE.BIN ${base.kernel})`)
    .join(' or ');

/**
 * The model and the vendor base, from the image's own files.
 *
 * The bootloader's digest names the base; the kernel's has to agree with it, so a
 * mix of two images is refused instead of packed.
 *
 * @param {Map<string, {data: Uint8Array}>} files the ISO's files
 * @param {(bytes: Uint8Array) => string} md5
 * @param {{bases?: typeof BASES, versionName?: string}} [expect]
 * @returns {{base: (typeof BASES)[number], uboot: string, kernel: string, versionTxt: string}}
 */
export function checkImageFiles(files, md5, expect = {}) {
  const bases = expect.bases ?? BASES;
  const versionName = expect.versionName ?? BOARD_ID;

  for (const name of REQUIRED_FILES) {
    if (!files.has(name)) {
      throw new GuardError(
        `the image has no ${name}: it is not a ${BOARD_NAME} firmware image (a .upt of another model, or a file that is not one)`,
      );
    }
  }

  const uboot = md5(files.get('UBOOT.BIN').data);
  const base = bases.find((candidate) => candidate.uboot === uboot);
  if (!base) {
    throw new GuardError(
      `this image's UBOOT.BIN is ${uboot}, which is none of the ${BOARD_NAME} stock bootloaders this port builds on: ` +
        `${describeBases(bases)}. It is another model's firmware, or a vendor version this port has not been built on.`,
    );
  }

  const kernel = md5(files.get('UIMAGE.BIN').data);
  if (kernel !== base.kernel) {
    throw new GuardError(
      `this image's UBOOT.BIN is the ${base.version} one, but its UIMAGE.BIN is ${kernel}, ` +
        `and the ${base.version} stock kernel is ${base.kernel}. ` +
        'The two halves are from different images; this is not one of the bases this port builds on ' +
        `(${bases.map((candidate) => candidate.version).join(' or ')}).`,
    );
  }

  const versionTxt = decoder.decode(files.get('VERSION.TXT').data);
  if (!versionTxt.includes(`name=${versionName}`)) {
    throw new GuardError(
      `this image's VERSION.TXT does not name ${versionName}: it is another model’s firmware.`,
    );
  }
  return { base, uboot, kernel, versionTxt };
}

/**
 * The vendor base as the *rootfs* states it, which has to be the one the
 * bootloader and kernel already named.
 *
 * On 1.3 that is `usr/resource/config.json`, the vendor's own product list; on
 * 1.0 the file does not exist, so `text` is `null` and its absence is checked
 * instead. `text` is `null` for a rootfs that lacks the file.
 *
 * @param {string | null} text the contents of `usr/resource/config.json`, or null
 * @param {{firmwareName?: string, otaName?: string, base?: (typeof BASES)[number]}} [expect]
 */
export function checkVendorConfig(text, expect = {}) {
  const firmwareName = expect.firmwareName ?? BOARD_ID;
  const otaName = expect.otaName ?? 'TempoTec V3_ANALOG';
  const base = expect.base ?? BASES[0];

  if (base.vendorConfig === null) {
    if (text !== null) {
      throw new GuardError(
        `this image's rootfs carries ${VENDOR_CONFIG}, and the vendor's ${base.version} has no such file: ` +
          `the bootloader and kernel say ${base.version}, the rootfs says otherwise. ` +
          `This port builds on the vendor's ${VENDOR_BASES}, each taken whole.`,
      );
    }
    return { firmwareName, otaName, base: base.version, version: null };
  }

  if (text === null) {
    throw new GuardError(
      `this rootfs has no ${VENDOR_CONFIG}: the vendor's ${base.version} states its version there, ` +
        `so this is not the ${base.version} base the bootloader and kernel named. ` +
        `This port builds on the vendor's ${VENDOR_BASES}.`,
    );
  }

  let records;
  try {
    records = JSON.parse(text);
  } catch {
    throw new GuardError(
      `this rootfs's ${VENDOR_CONFIG} is not readable JSON: it is not the vendor's product list, ` +
        `and this port builds on the vendor's ${VENDOR_BASES}.`,
    );
  }
  if (!Array.isArray(records)) {
    throw new GuardError(`this rootfs's ${VENDOR_CONFIG} is not the vendor's product list.`);
  }
  const product = records.find((record) => record?.type === 'product');
  if (!product) {
    throw new GuardError(
      `this rootfs's ${VENDOR_CONFIG} has no product record: it is not a vendor image this port can build on.`,
    );
  }
  if (product.firmware_name !== firmwareName || product.ota_name !== otaName) {
    throw new GuardError(
      `this image is the vendor firmware "${product.firmware_name ?? '?'}" (${product.ota_name ?? '?'}), ` +
        `not ${firmwareName} (${otaName}): it is another model's firmware.`,
    );
  }

  const found = String(product.version ?? '');
  const foundBase = found.split('/')[0].split('.').slice(0, 2).join('.');
  if (foundBase !== base.vendorConfig) {
    throw new GuardError(
      `this image is the vendor's ${foundBase || '?'} firmware, and the bootloader and kernel say ${base.version}: ` +
        `this port builds on the vendor's ${VENDOR_BASES}, and the two halves have to be the same one.`,
    );
  }
  return { firmwareName, otaName, base: foundBase, version: found };
}

/** Where the guard reads the vendor's version from, for the caller's own checks. */
export const VENDOR_CONFIG_PATH = VENDOR_CONFIG;
