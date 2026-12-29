// The browser and CLI use the same RGB scanlines, independently of screen DPI and WebGL.
const crc = new Uint32Array(256)
for (let i = 0; i < crc.length; ++i) {
  let x = i
  for (let bit = 0; bit < 8; ++bit) x = (x >>> 1) ^ (x & 1 ? 0xedb88320 : 0)
  crc[i] = x
}

export function encodePng(width: number, height: number, rgba: Uint8ClampedArray,
  compress: (src: Uint8Array) => Uint8Array) {
  const raw = new Uint8Array(height * (1 + width * 3))
  let p = 0
  for (let y = 0, i = 0; y < height; y++) {
    raw[p++] = 0
    for (let x = 0; x < width; x++, i += 4) {
      raw[p++] = rgba[i]!
      raw[p++] = rgba[i + 1]!
      raw[p++] = rgba[i + 2]!
    }
  }
  const payload = compress(raw)
  const out = new Uint8Array(57 + payload.length)
  const view = new DataView(out.buffer)
  out.set([137, 80, 78, 71, 13, 10, 26, 10])
  let offset = 8
  function chunk(name: string, data: Uint8Array) {
    view.setUint32(offset, data.length)
    const start = offset += 4
    for (let i = 0; i < 4; i++) out[offset++] = name.charCodeAt(i)
    out.set(data, offset)
    offset += data.length
    let value = 0xffffffff
    for (let i = start; i < offset; i++) value = (value >>> 8) ^ crc[(value ^ out[i]!) & 255]!
    view.setUint32(offset, value ^ 0xffffffff)
    offset += 4
  }
  const header = new Uint8Array(13)
  const dimensions = new DataView(header.buffer)
  dimensions.setUint32(0, width)
  dimensions.setUint32(4, height)
  header.set([8, 2], 8)
  chunk('IHDR', header)
  chunk('IDAT', payload)
  chunk('IEND', new Uint8Array())
  return out
}
