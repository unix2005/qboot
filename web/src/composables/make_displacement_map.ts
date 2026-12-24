/**
 * 源自 liquid-glass-web skill 的 scripts/make_displacement_map.js（TS 化）。
 * 仅在 Chromium 下启用 SVG feDisplacementMap 折射；其他引擎保持 Tier 1 CSS 降级。
 */

export function roundRectSDF(x: number, y: number, w: number, h: number, r: number): number {
  const hw = w / 2
  const hh = h / 2
  const qx = Math.abs(x - hw) - (hw - r)
  const qy = Math.abs(y - hh) - (hh - r)
  return Math.hypot(Math.max(qx, 0), Math.max(qy, 0)) + Math.min(Math.max(qx, qy), 0) - r
}

export function smoothStep(edge0: number, edge1: number, x: number): number {
  const t = Math.max(0, Math.min(1, (x - edge0) / (edge1 - edge0)))
  return t * t * (3 - 2 * t)
}

export function makeDisplacementMapDataURL(
  w: number,
  h: number,
  radius: number,
  bezel: number,
  strength = 40
): { url: string; scale: number } {
  w = Math.max(1, Math.round(w))
  h = Math.max(1, Math.round(h))
  radius = Math.min(radius, Math.min(w, h) / 2)
  const canvas = document.createElement('canvas')
  canvas.width = w
  canvas.height = h
  const ctx = canvas.getContext('2d')
  if (!ctx) return { url: '', scale: 0 }
  const img = ctx.createImageData(w, h)
  const d = (x: number, y: number) => roundRectSDF(x, y, w, h, radius)

  const shifts = new Float32Array(w * h * 2)
  let maxShift = 1e-6
  for (let y = 0; y < h; y++) {
    for (let x = 0; x < w; x++) {
      const inset = -d(x, y)
      let dx = 0
      let dy = 0
      if (inset > 0 && inset < bezel) {
        const nx = d(x + 1, y) - d(x - 1, y)
        const ny = d(x, y + 1) - d(x, y - 1)
        const len = Math.hypot(nx, ny) || 1
        const t = smoothStep(bezel, 0, inset)
        const k = t * t
        dx = (-nx / len) * k
        dy = (-ny / len) * k
      }
      const i = (y * w + x) * 2
      shifts[i] = dx
      shifts[i + 1] = dy
      maxShift = Math.max(maxShift, Math.abs(dx), Math.abs(dy))
    }
  }
  for (let y = 0; y < h; y++) {
    for (let x = 0; x < w; x++) {
      const s = (y * w + x) * 2
      const p = (y * w + x) * 4
      img.data[p] = 128 + (shifts[s] / maxShift) * 127
      img.data[p + 1] = 128 + (shifts[s + 1] / maxShift) * 127
      img.data[p + 2] = 128
      img.data[p + 3] = 255
    }
  }
  ctx.putImageData(img, 0, 0)
  return { url: canvas.toDataURL(), scale: strength * maxShift }
}

export function isChromium(): boolean {
  const uaData = (navigator as Navigator & { userAgentData?: { brands: { brand: string }[] } })
    .userAgentData
  if (uaData?.brands) {
    return uaData.brands.some((b) => b.brand === 'Chromium')
  }
  return (
    /Chrome|Chromium|Edg|OPR|Brave/i.test(navigator.userAgent) &&
    !/EdgA|EdgiOS/i.test(navigator.userAgent)
  )
}

interface FilterDef {
  filterId: string
  mapEl: SVGFEImageElement
  dispEl: SVGFEDisplacementMapElement
  filter: SVGFilterElement
}

let uid = 0

export function createFilterDef(): FilterDef {
  let svg = document.getElementById('lg-filter-svg') as SVGSVGElement | null
  if (!svg) {
    svg = document.createElementNS('http://www.w3.org/2000/svg', 'svg')
    svg.id = 'lg-filter-svg'
    svg.setAttribute('width', '0')
    svg.setAttribute('height', '0')
    svg.setAttribute('aria-hidden', 'true')
    svg.style.position = 'absolute'
    document.body.appendChild(svg)
  }
  const filterId = `lg-refract-${++uid}`
  const filter = document.createElementNS('http://www.w3.org/2000/svg', 'filter')
  filter.setAttribute('id', filterId)
  filter.setAttribute('x', '0')
  filter.setAttribute('y', '0')
  filter.setAttribute('width', '100%')
  filter.setAttribute('height', '100%')
  filter.setAttribute('color-interpolation-filters', 'sRGB')

  const feImage = document.createElementNS('http://www.w3.org/2000/svg', 'feImage')
  feImage.setAttribute('x', '0')
  feImage.setAttribute('y', '0')
  feImage.setAttribute('preserveAspectRatio', 'none')
  feImage.setAttribute('result', 'map')

  const disp = document.createElementNS('http://www.w3.org/2000/svg', 'feDisplacementMap')
  disp.setAttribute('in', 'SourceGraphic')
  disp.setAttribute('in2', 'map')
  disp.setAttribute('scale', '40')
  disp.setAttribute('xChannelSelector', 'R')
  disp.setAttribute('yChannelSelector', 'G')

  filter.appendChild(feImage)
  filter.appendChild(disp)
  svg.appendChild(filter)
  return { filterId, mapEl: feImage, dispEl: disp, filter }
}

export interface RefractionOptions {
  radius?: number
  bezel?: number
  strength?: number
  debounceMs?: number
}

export function enableRefraction(el: HTMLElement, opts: RefractionOptions = {}): () => void {
  const { radius = 24, bezel = 20, strength = 40, debounceMs = 150 } = opts
  if (!isChromium()) return () => {}

  const own = createFilterDef()
  let timer: ReturnType<typeof setTimeout> | null = null

  function apply() {
    const rect = el.getBoundingClientRect()
    if (!rect.width || !rect.height) return
    const { url, scale } = makeDisplacementMapDataURL(
      rect.width,
      rect.height,
      radius,
      bezel,
      strength
    )
    if (!url) return
    own.mapEl.setAttribute('width', String(rect.width))
    own.mapEl.setAttribute('height', String(rect.height))
    own.mapEl.setAttribute('href', url)
    own.dispEl.setAttribute('scale', String(scale))
    const filterValue = `url(#${own.filterId}) blur(1px) saturate(160%)`
    el.style.backdropFilter = filterValue
    el.style.setProperty('-webkit-backdrop-filter', filterValue)
    el.classList.add('is-refracting')
  }

  function onResize() {
    if (timer) clearTimeout(timer)
    timer = setTimeout(apply, debounceMs)
  }

  apply()
  window.addEventListener('resize', onResize)
  const observer = new ResizeObserver(onResize)
  observer.observe(el)

  return () => {
    if (timer) clearTimeout(timer)
    observer.disconnect()
    window.removeEventListener('resize', onResize)
    el.style.backdropFilter = ''
    el.style.removeProperty('-webkit-backdrop-filter')
    el.classList.remove('is-refracting')
    own.filter.remove()
  }
}
