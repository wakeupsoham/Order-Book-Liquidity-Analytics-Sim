/** Draws heat map columns with WebGL2.
 *
 *  Each time resolution has a texture with one line per column, holding its bid
 *  rows and then its ask rows, and a buffer describing where each column lies.
 *  Only new columns are uploaded. Every column is drawn as a rectangle covering
 *  exactly its own time, so an outage is left as background. */

import type { Column } from "./column.ts";
import { colorTable, type Curve, LOG_STRENGTH, NO_DATA, type Palette } from "./colors.ts";
import type { Level } from "./history.ts";
import type { Range } from "./view.ts";

export type Measure = "average" | "peak";

export interface HeatStyle {
  palette: Palette;
  curve: Curve;
  measure: Measure;
  /** Quantity at the top of the scale. */
  max: number;
}

const VERTEX = `#version 300 es
layout(location = 0) in vec2 a_time;    // start, end
layout(location = 1) in vec4 a_rows;    // first bid row, count, first ask row, count
layout(location = 2) in float a_line;
uniform vec2 u_time;                    // left edge, 1 / width
uniform vec2 u_price;                   // bottom edge, 1 / height, in rows
out float v_row;
flat out ivec4 v_rows;
flat out int v_line;
void main() {
  vec2 corner = vec2(gl_VertexID & 1, gl_VertexID >> 1);
  float low = a_rows.y > 0.0 ? a_rows.x : a_rows.z;
  float high = a_rows.w > 0.0 ? a_rows.z + a_rows.w : a_rows.x + a_rows.y;
  v_row = mix(low, high, corner.y);
  v_rows = ivec4(a_rows);
  v_line = int(a_line);
  vec2 at = vec2(mix(a_time.x, a_time.y, corner.x) - u_time.x, v_row - u_price.x);
  gl_Position = vec4(at * vec2(u_time.y, u_price.y) * 2.0 - 1.0, 0.0, 1.0);
}`;

const FRAGMENT = `#version 300 es
precision highp float;
precision highp int;
precision highp sampler2D;
uniform sampler2D u_cells;    // average and peak; negative is unknown
uniform sampler2D u_colors;   // bids, then asks
uniform vec4 u_unknown;
uniform float u_max;
uniform float u_rows_per_pixel;
uniform int u_peak;
uniform int u_curve;
in float v_row;
flat in ivec4 v_rows;
flat in int v_line;
out vec4 color;

float bid(int row) {
  int i = row - v_rows.x;
  if (v_rows.y == 0) return 0.0;
  if (i < 0) return -1.0;
  if (i >= v_rows.y) return 0.0;
  vec4 cell = texelFetch(u_cells, ivec2(i, v_line), 0);
  return u_peak == 1 ? cell.g : cell.r;
}
float ask(int row) {
  int i = row - v_rows.z;
  if (v_rows.w == 0) return 0.0;
  if (i >= v_rows.w) return -1.0;
  if (i < 0) return 0.0;
  vec4 cell = texelFetch(u_cells, ivec2(v_rows.y + i, v_line), 0);
  return u_peak == 1 ? cell.g : cell.r;
}
void main() {
  // When several rows share a pixel show the largest, so none disappears.
  int count = clamp(int(ceil(u_rows_per_pixel)), 1, 32);
  int first = int(floor(v_row - 0.5 * float(count - 1)));
  float b = -1.0;
  float a = -1.0;
  for (int i = 0; i < count; i++) {
    b = max(b, bid(first + i));
    a = max(a, ask(first + i));
  }
  float quantity = max(a, b);
  if (quantity <= 0.0 && min(a, b) < 0.0) {
    color = u_unknown;
    return;
  }
  float x = u_max > 0.0 ? clamp(quantity / u_max, 0.0, 1.0) : 0.0;
  if (u_curve == 1) x = sqrt(x);
  if (u_curve == 2) x = log(1.0 + ${LOG_STRENGTH.toFixed(1)} * x) / log(1.0 + ${LOG_STRENGTH.toFixed(1)});
  color = texelFetch(u_colors, ivec2(int(round(x * 255.0)), a > b ? 1 : 0), 0);
}`;

const FLOATS = 7;
const CURVES: Record<Curve, number> = { linear: 0, sqrt: 1, log: 2 };
/** Start again from a nearer origin before 32-bit times lose precision. */
const MAX_ORIGIN_DISTANCE_MS = 3_600_000;

interface LevelData {
  texture: WebGLTexture;
  buffer: WebGLBuffer;
  array: WebGLVertexArrayObject;
  width: number;
  generation: number;
  revision: number;
  /** Columns up to here are on the GPU. */
  uploaded: number;
  originMs: number;
  originRow: number;
}

export class HeatmapRenderer {
  private readonly gl: WebGL2RenderingContext;
  private readonly program: WebGLProgram;
  private readonly uniforms: Record<string, WebGLUniformLocation | null> = {};
  private readonly colors: WebGLTexture;
  private readonly levels = new Map<Level, LevelData>();
  private readonly maxTexture: number;
  private palette: Palette | null = null;

  constructor(canvas: HTMLCanvasElement) {
    const gl = canvas.getContext("webgl2", { alpha: false, antialias: false });
    if (!gl) throw new Error("This browser does not provide WebGL2, which the heat map needs.");
    this.gl = gl;
    this.maxTexture = gl.getParameter(gl.MAX_TEXTURE_SIZE) as number;
    this.program = this.link();
    const names = [
      "u_time", "u_price", "u_cells", "u_colors", "u_unknown", "u_max", "u_rows_per_pixel",
      "u_peak", "u_curve",
    ]; // prettier-ignore
    for (const name of names) this.uniforms[name] = gl.getUniformLocation(this.program, name);
    this.colors = this.texture();
  }

  /** Prices fall in the middle of their rows: with one-tick rows, a quote line then
   *  runs through its own row and the mid along the border of bids and asks. */
  draw(level: Level, range: Range, style: HeatStyle, tick: number): void {
    const { gl, uniforms } = this;
    const { drawingBufferWidth: width, drawingBufferHeight: height } = gl;
    gl.viewport(0, 0, width, height);
    const unknown = [1, 3, 5].map((i) => parseInt(NO_DATA.slice(i, i + 2), 16) / 255);
    gl.clearColor(unknown[0]!, unknown[1]!, unknown[2]!, 1);
    gl.clear(gl.COLOR_BUFFER_BIT);
    const newest = level.newest;
    if (!newest || width === 0 || height === 0) return;
    const data = this.upload(level, newest);
    if (this.palette !== style.palette) this.setPalette(style.palette);

    const rows = (range.p1 - range.p0) / newest.bin;
    gl.useProgram(this.program);
    gl.uniform2f(uniforms.u_time!, range.t0 - data.originMs, 1 / (range.t1 - range.t0));
    gl.uniform2f(uniforms.u_price!, (range.p0 + tick / 2) / newest.bin - data.originRow, 1 / rows);
    gl.uniform4f(uniforms.u_unknown!, unknown[0]!, unknown[1]!, unknown[2]!, 1);
    gl.uniform1f(uniforms.u_max!, style.max);
    gl.uniform1f(uniforms.u_rows_per_pixel!, rows / height);
    gl.uniform1i(uniforms.u_peak!, style.measure === "peak" ? 1 : 0);
    gl.uniform1i(uniforms.u_curve!, CURVES[style.curve]);
    gl.uniform1i(uniforms.u_cells!, 0);
    gl.uniform1i(uniforms.u_colors!, 1);
    gl.activeTexture(gl.TEXTURE1);
    gl.bindTexture(gl.TEXTURE_2D, this.colors);
    gl.activeTexture(gl.TEXTURE0);
    gl.bindTexture(gl.TEXTURE_2D, data.texture);
    gl.bindVertexArray(data.array);
    gl.drawArraysInstanced(gl.TRIANGLE_STRIP, 0, 4, Math.min(level.count, level.capacity));
    gl.bindVertexArray(null);
  }

  /** Free the GPU memory of a history that is no longer shown. */
  forget(): void {
    for (const data of this.levels.values()) this.release(data);
    this.levels.clear();
  }

  private upload(level: Level, newest: Column): LevelData {
    const { gl } = this;
    let data = this.levels.get(level);
    if (data?.revision === level.revision) return data;
    const cells = (c: Column) => c.bidRows + c.askRows;
    const from = data ? Math.max(level.first, data.uploaded - 1) : level.first;
    let needed = 0;
    for (let i = from; i < level.count; i++) needed = Math.max(needed, cells(level.at(i)));
    if (
      !data ||
      data.generation !== level.generation ||
      needed > data.width ||
      newest.end - data.originMs > MAX_ORIGIN_DISTANCE_MS
    ) {
      if (data) this.release(data);
      for (let i = level.first; i < from; i++) needed = Math.max(needed, cells(level.at(i)));
      data = this.allocate(level, Math.ceil((needed * 1.25) / 64) * 64);
      this.levels.set(level, data);
    }

    gl.bindTexture(gl.TEXTURE_2D, data.texture);
    gl.bindBuffer(gl.ARRAY_BUFFER, data.buffer);
    // The newest column may have been replaced since it was last uploaded.
    for (let i = Math.max(level.first, data.uploaded - 1); i < level.count; i++) {
      const c = level.at(i);
      const line = i % level.capacity;
      // Meet the previous column exactly, or rounding could show the background.
      const previous = i > level.first ? level.at(i - 1) : null;
      const touching = previous !== null && Math.abs(previous.end - c.start) < 1;
      const start = touching ? previous.end : c.start;
      const row = data.originRow;
      const place = [
        start - data.originMs, c.end - data.originMs,
        c.bidFirst - row, c.bidRows, c.askFirst - row, c.askRows,
        line,
      ]; // prettier-ignore
      gl.bufferSubData(gl.ARRAY_BUFFER, line * FLOATS * 4, new Float32Array(place));
      const pixels = packCells(c);
      if (pixels.length > 0) {
        const n = pixels.length / 2;
        gl.texSubImage2D(gl.TEXTURE_2D, 0, 0, line, n, 1, gl.RG, gl.FLOAT, pixels);
      }
    }
    data.uploaded = level.count;
    data.revision = level.revision;
    return data;
  }

  private allocate(level: Level, width: number): LevelData {
    const { gl } = this;
    if (width > this.maxTexture || level.capacity > this.maxTexture) {
      throw new Error("The heat map has more rows or columns than this graphics card allows.");
    }
    const texture = this.texture();
    gl.texStorage2D(gl.TEXTURE_2D, 1, gl.RG32F, Math.max(width, 1), level.capacity);
    const buffer = gl.createBuffer();
    const array = gl.createVertexArray();
    gl.bindVertexArray(array);
    gl.bindBuffer(gl.ARRAY_BUFFER, buffer);
    gl.bufferData(gl.ARRAY_BUFFER, level.capacity * FLOATS * 4, gl.DYNAMIC_DRAW);
    [
      [2, 0],
      [4, 2],
      [1, 6],
    ].forEach(([size, offset], i) => {
      gl.enableVertexAttribArray(i);
      gl.vertexAttribPointer(i, size!, gl.FLOAT, false, FLOATS * 4, offset! * 4);
      gl.vertexAttribDivisor(i, 1);
    });
    gl.bindVertexArray(null);
    const oldest = level.at(level.first);
    return {
      texture, buffer, array, width,
      generation: level.generation, revision: -1, uploaded: 0,
      originMs: oldest.start, originRow: oldest.askFirst || oldest.bidFirst,
    }; // prettier-ignore
  }

  private release(data: LevelData): void {
    this.gl.deleteTexture(data.texture);
    this.gl.deleteBuffer(data.buffer);
    this.gl.deleteVertexArray(data.array);
  }

  private texture(): WebGLTexture {
    const { gl } = this;
    const texture = gl.createTexture();
    gl.bindTexture(gl.TEXTURE_2D, texture);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.NEAREST);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.NEAREST);
    return texture;
  }

  private setPalette(palette: Palette): void {
    const { gl } = this;
    const table = colorTable(palette);
    gl.bindTexture(gl.TEXTURE_2D, this.colors);
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA8, 256, 2, 0, gl.RGBA, gl.UNSIGNED_BYTE, table);
    this.palette = palette;
  }

  private link(): WebGLProgram {
    const { gl } = this;
    const program = gl.createProgram();
    for (const [type, source] of [
      [gl.VERTEX_SHADER, VERTEX],
      [gl.FRAGMENT_SHADER, FRAGMENT],
    ] as const) {
      const shader = gl.createShader(type)!;
      gl.shaderSource(shader, source);
      gl.compileShader(shader);
      gl.attachShader(program, shader);
      if (!gl.getShaderParameter(shader, gl.COMPILE_STATUS) && !gl.isContextLost()) {
        throw new Error(`heat map shader: ${gl.getShaderInfoLog(shader) ?? ""}`);
      }
    }
    gl.linkProgram(program);
    if (!gl.getProgramParameter(program, gl.LINK_STATUS) && !gl.isContextLost()) {
      throw new Error(`heat map program: ${gl.getProgramInfoLog(program) ?? ""}`);
    }
    return program;
  }
}

/** Average and peak of each bid row, then of each ask row. Unknown becomes -1,
 *  because shaders need not support NaN. */
export function packCells(c: Column): Float32Array {
  const { bidRows, askRows, cells } = c;
  const out = new Float32Array(2 * (bidRows + askRows));
  const copy = (rows: number, from: number, to: number) => {
    for (let i = 0; i < rows; i++) {
      const average = cells[from + i]!;
      const known = !Number.isNaN(average);
      out[2 * (to + i)] = known ? average : -1;
      out[2 * (to + i) + 1] = known ? cells[from + rows + i]! : -1;
    }
  };
  copy(bidRows, 0, 0);
  copy(askRows, 2 * bidRows, bidRows);
  return out;
}
