/* Local-only provisioning. Keep the record format in sync with ui/stt_protocol.c. */
export const PROVISION = Object.freeze({address: 0x12000, size: 4096, type: 1, subtype: 0x40, label: 'pipcfg', format: 'pipkey-v1'});
export const AI_PROVISION = Object.freeze({...PROVISION, address: 0x13000, label: "pipllm"});
export function validKey(key) {
  return typeof key === 'string' && key.length <= 128 && !/[^\x21-\x7e]/.test(key);
}
function crc32(data) {
  let crc = 0xffffffff;
  for (const byte of data) {
    crc ^= byte;
    for (let bit = 0; bit < 8; bit++) crc = (crc >>> 1) ^ ((crc & 1) ? 0xedb88320 : 0);
  }
  return (crc ^ 0xffffffff) >>> 0;
}
export function buildProvision(key) {
  if (!validKey(key)) throw new Error('Недопустимый формат ключа');
  const bytes = new Uint8Array(PROVISION.size).fill(0xff);
  if (!key) return bytes; // explicitly clear the sector
  const secret = new TextEncoder().encode(key);
  bytes.set(new TextEncoder().encode('PIPKEY01'), 0);
  const view = new DataView(bytes.buffer);
  view.setUint16(8, secret.length, true);
  view.setUint16(10, 0, true);
  view.setUint32(12, crc32(secret), true);
  bytes.set(secret, 16);
  secret.fill(0);
  return bytes;
}
export function hasProvisionPartition(data, slot = PROVISION) {
  if (!(data instanceof Uint8Array) || data.length < 32) return false;
  const view = new DataView(data.buffer, data.byteOffset, data.byteLength);
  let found = false;
  for (let i = 0; i + 32 <= data.length; i += 32) {
    const magic = view.getUint16(i, true);
    if (magic === 0xffff || magic === 0xebeb) break;
    if (magic !== 0x50aa) return false;
    const addr = view.getUint32(i+4, true), size = view.getUint32(i+8, true);
    const label = String.fromCharCode(...data.slice(i+12,i+28)).split('\0')[0];
    const overlaps = addr < slot.address + slot.size && addr + size > slot.address;
    if (label === slot.label) {
      if (found || data[i+2] !== slot.type || data[i+3] !== slot.subtype ||
          addr !== slot.address || size !== slot.size || view.getUint32(i+28,true) !== 0) return false;
      found = true;
    } else if (overlaps) return false;
  }
  return found;
}
