#!/usr/bin/env python3
"""M5 Offline Local GUI — OStimGTA Video Scene Studio (TZ Section 15).

Full no-terminal workflow with interactive WebGL2 3D Anny body-mesh rendering:
  - Real 3D Anny human body models (13,718 verts, 27,420 tris) configured to
    each actor's video-inferred complexion (gender, weight, muscle, height,
    proportions) with real-time GPU Linear Blend Skinning (60+ FPS).
  - Interactive 3D orbit camera: LMB drag to rotate 360 deg, RMB / Shift+LMB to
    pan, mouse wheel to zoom, double-click to reset.
  - Live complexion sliders per actor (auto-detected from video, adjustable in
    real time, persisted to tracks + edits.jsonl + exported `scale`).
  - Pick any video via native Windows file dialog, run analysis in background,
    build staging, and atomically install into OStimGTA.
"""

from __future__ import annotations

import json
import re
import struct
import threading
import traceback
import webbrowser
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple
from urllib.parse import urlparse

import numpy as np

from .body_shape import (
    AnnyBodyMeshBuilder,
    DEFAULT_PHENOTYPE,
    NUM_SKIN_BONES,
    REFERENCE_HEIGHT_M,
    aggregate_body_profile,
    describe_build_ru,
)
from .compiler import build_staging_package
from .contacts import detect_shot_contacts, reconstruct_group_joints
from .installer import install_video_pack
from .project import VideoSceneProject
from .solver import refine_shot_contacts
from .stabilizer import stabilize_shot_motion

REPO_ROOT = Path(__file__).resolve().parents[2]
DEFAULT_WORK_ROOT = REPO_ROOT / "local" / "video_scene_work"
DEFAULT_DIST_DIR = REPO_ROOT / "dist" / "OStimGTA"

# Skeleton bone pairs for optional skeleton overlay (indices into K_CONTACT_JOINTS 0..24)
SKELETON_BONES: List[Tuple[int, int]] = [
    (0, 1), (1, 2), (2, 3), (3, 4), (4, 5), (5, 24),
    (3, 6), (6, 7), (7, 8), (8, 9), (9, 22),
    (3, 10), (10, 11), (11, 12), (12, 13), (13, 23),
    (0, 14), (14, 15), (15, 16), (16, 17),
    (0, 18), (18, 19), (19, 20), (20, 21),
]


def _pick_file_dialog(title: str, filetypes: List[Tuple[str, str]]) -> str:
    import tkinter as tk
    from tkinter import filedialog

    root = tk.Tk()
    root.withdraw()
    root.attributes("-topmost", True)
    try:
        return str(filedialog.askopenfilename(title=title, filetypes=filetypes) or "")
    finally:
        root.destroy()


def _pick_folder_dialog(title: str, initialdir: str = "") -> str:
    import tkinter as tk
    from tkinter import filedialog

    root = tk.Tk()
    root.withdraw()
    root.attributes("-topmost", True)
    try:
        return str(filedialog.askdirectory(title=title, initialdir=initialdir or None) or "")
    finally:
        root.destroy()


def _slugify(name: str) -> str:
    s = re.sub(r"[^a-zA-Z0-9_]+", "_", name.strip().lower()).strip("_")
    return s or "video_project"


REVIEW_HTML = """<!doctype html>
<html lang="ru">
<head>
<meta charset="utf-8"/>
<title>OStimGTA Video-Scene Studio</title>
<style>
  * { box-sizing: border-box; }
  body { margin:0; font-family: 'Segoe UI', system-ui, -apple-system, sans-serif; background:#111318; color:#e5e7eb; display:flex; height:100vh; overflow:hidden; }
  .sidebar { width:380px; background:#181b22; border-right:1px solid #2b303b; padding:12px; overflow-y:auto; display:flex; flex-direction:column; gap:10px; }
  .main { flex:1; display:flex; flex-direction:column; padding:10px; gap:8px; overflow:hidden; }
  .viewport-wrap { flex:1; position:relative; background:#0b0d12; border:1px solid #2b303b; border-radius:8px; overflow:hidden; min-height:0; }
  #glCanvas { width:100%; height:100%; display:block; cursor:grab; }
  #glCanvas:active { cursor:grabbing; }
  .hud-top { position:absolute; top:10px; left:10px; right:10px; display:flex; justify-content:space-between; align-items:center; pointer-events:none; gap:8px; }
  .hud-pill { pointer-events:auto; background:rgba(17,20,28,0.82); border:1px solid #2f3646; border-radius:6px; padding:5px 9px; font-size:11px; color:#cbd5e1; display:flex; gap:6px; align-items:center; backdrop-filter:blur(4px); }
  .hud-bottom { position:absolute; bottom:10px; left:10px; font-size:11px; color:#94a3b8; background:rgba(17,20,28,0.72); padding:4px 8px; border-radius:5px; pointer-events:none; }
  .controls { display:flex; align-items:center; gap:10px; background:#181b22; padding:8px 12px; border-radius:6px; border:1px solid #2b303b; }
  button, select, input[type=text] { background:#232834; color:#f3f4f6; border:1px solid #3a4252; border-radius:5px; padding:5px 9px; font-size:12px; }
  button { cursor:pointer; font-weight:500; }
  button:hover { background:#2e3545; }
  button:disabled { opacity:0.5; cursor:not-allowed; }
  .btn-primary { background:#e93f8f; border-color:#ff58a6; color:#fff; }
  .btn-primary:hover { background:#d62f7f; }
  .btn-blue { background:#2563eb; border-color:#3b82f6; color:#fff; }
  .btn-blue:hover { background:#1d4ed8; }
  .btn-green { background:#16a34a; border-color:#22c55e; color:#fff; }
  .btn-green:hover { background:#15803d; }
  .card { background:#1f242e; border:1px solid #2d3442; border-radius:7px; padding:10px; font-size:12px; }
  .card h3 { margin:0 0 8px 0; font-size:13px; color:#f472b6; display:flex; justify-content:space-between; align-items:center; }
  .row { display:flex; gap:6px; align-items:center; margin-bottom:6px; }
  .diag { padding:5px 7px; border-radius:4px; margin-bottom:5px; font-size:11px; background:#2a2222; border-left:3px solid #f59e0b; }
  .diag.error { border-left-color:#ef4444; }
  .contact-bar { font-size:11px; padding:4px 6px; margin-bottom:4px; border-radius:4px; background:#232834; display:flex; justify-content:space-between; }
  .tag-hold { color:#34d399; } .tag-slide { color:#60a5fa; } .tag-touch { color:#fbbf24; } .tag-support { color:#c084fc; }
  .actor-card { background:#181c24; border:1px solid #2b3140; border-radius:6px; padding:8px; margin-bottom:8px; }
  .actor-head { display:flex; align-items:center; justify-content:space-between; gap:6px; margin-bottom:5px; }
  .slider-row { display:grid; grid-template-columns:82px 1fr 36px; align-items:center; gap:6px; font-size:11px; color:#cbd5e1; margin-top:3px; }
  .slider-row input[type=range] { width:100%; accent-color:#e93f8f; }
  .status-box { font-size:11px; color:#cbd5e1; background:#141720; border:1px solid #2b303b; border-radius:5px; padding:6px 8px; margin-top:6px; white-space:pre-wrap; word-break:break-word; }
  .muted { color:#94a3b8; font-size:11px; }
</style>
</head>
<body>
<div class="sidebar">
  <div class="card">
    <h3>1. Новое видео</h3>
    <div class="row">
      <button id="pickVideoBtn" style="flex:1;">Выбрать видео…</button>
      <select id="strideSel" title="Шаг анализа кадров">
        <option value="1">Макс. качество</option>
        <option value="2" selected>Быстро (1/2)</option>
        <option value="5">Длинное (1/5)</option>
      </select>
    </div>
    <div id="pickedVideoPath" class="muted" style="margin-bottom:6px;overflow:hidden;text-overflow:ellipsis;">Файл не выбран</div>
    <button class="btn-primary" id="analyzeBtn" style="width:100%;" disabled>Запустить анализ видео</button>
    <div id="jobStatus" class="status-box" style="display:none;"></div>
  </div>

  <div class="card">
    <h3>2. Проект и план</h3>
    <div class="row">
      <select id="projectSelect" style="flex:1;"></select>
      <button id="refreshProjectsBtn" title="Обновить список">↻</button>
    </div>
    <div id="projInfo" class="muted" style="margin-bottom:6px;">Загрузка...</div>
    <select id="shotSelect" style="width:100%;"></select>
  </div>

  <div class="card">
    <h3>3. Актёры и комплекция тел</h3>
    <div id="actorList" class="muted">Нет данных</div>
  </div>

  <div class="card">
    <h3>4. Контакты</h3>
    <div id="contactList" style="max-height:120px;overflow-y:auto;" class="muted">Нет контактов</div>
  </div>

  <div class="card">
    <h3>5. Диагностика</h3>
    <div id="diagList" style="max-height:95px;overflow-y:auto;" class="muted">Нет предупреждений</div>
  </div>

  <div class="card">
    <h3>6. Сборка и установка в OStimGTA</h3>
    <div class="row">
      <button class="btn-blue" id="rebuildBtn" style="flex:1;">Собрать сцену</button>
      <button class="btn-green" id="installBtn" style="flex:1;">Установить в мод</button>
    </div>
    <div class="row" style="margin-top:4px;">
      <input type="text" id="targetDirInput" style="flex:1;font-size:11px;" placeholder="Папка OStimGTA (dist/OStimGTA)"/>
      <button id="pickTargetBtn">…</button>
    </div>
    <div id="exportStatus" class="status-box" style="display:none;"></div>
  </div>
</div>

<div class="main">
  <div class="viewport-wrap">
    <canvas id="glCanvas"></canvas>
    <div class="hud-top">
      <div class="hud-pill">
        <strong style="color:#f472b6;">3D Сцена (Anny)</strong>
        <span id="meshLoadInfo" class="muted">Загрузка 3D-моделей...</span>
      </div>
      <div class="hud-pill">
        <button id="toggleVideoBtn" class="btn-blue" style="padding:3px 8px;font-size:11px;">Видео: ВКЛ</button>
        <button id="randFrameBtn" style="padding:3px 8px;font-size:11px;" title="Прыгнуть на случайный кадр для сверки с видео">Случайный кадр</button>
        <button id="stabilizeBtn" class="btn-primary" style="padding:3px 8px;font-size:11px;" title="Убрать плавание по глубине и дрыгание ног">Стабилизировать</button>
        <select id="renderModeSel" style="padding:3px 6px;font-size:11px;">
          <option value="mesh_skel">3D-тела + скелет</option>
          <option value="mesh" selected>Только 3D-тела</option>
          <option value="skel">Только скелет</option>
        </select>
        <button id="camFrontBtn" style="padding:3px 7px;font-size:11px;">Спереди</button>
        <button id="camSideBtn" style="padding:3px 7px;font-size:11px;">Сбоку</button>
        <button id="camTopBtn" style="padding:3px 7px;font-size:11px;">Сверху</button>
        <button id="camResetBtn" style="padding:3px 7px;font-size:11px;">Сброс 3D</button>
      </div>
    </div>
    <div id="videoPip" style="position:absolute;right:12px;bottom:40px;width:320px;background:rgba(15,23,42,.92);border:1px solid #475569;border-radius:8px;overflow:hidden;box-shadow:0 8px 24px rgba(0,0,0,.55);z-index:20;">
      <div style="display:flex;justify-content:space-between;align-items:center;padding:4px 8px;font-size:11px;color:#cbd5e1;background:rgba(30,41,59,.9);">
        <span>Кадр из видео (синхронно)</span>
        <span id="videoPipTime" class="muted">0.00с</span>
      </div>
      <img id="videoPipImg" style="display:block;width:100%;max-height:240px;object-fit:contain;background:#000;" alt="Видеокадр"/>
    </div>
    <div class="hud-bottom">ЛКМ — крутить 360° · ПКМ / Shift+ЛКМ — двигать · Колесо — зум · Двойной клик — сброс</div>
  </div>
  <div class="controls">
    <button id="playBtn">▶ Пуск</button>
    <input type="range" id="frameSlider" min="0" max="0" value="0" style="flex:1;"/>
    <span id="frameLabel" style="font-size:12px;min-width:120px;text-align:right;">0 / 0 (0.00с)</span>
  </div>
</div>

<script>
const BONES = """ + json.dumps(SKELETON_BONES) + """;
const ACTOR_COLORS_RGB = [
  [0.86, 0.70, 0.63], // natural warm skin 1
  [0.77, 0.61, 0.54], // natural warm skin 2
  [0.82, 0.68, 0.58], // natural warm skin 3
  [0.72, 0.56, 0.48], // natural warm skin 4
  [0.65, 0.76, 0.90],
  [0.90, 0.65, 0.78],
  [0.65, 0.88, 0.76],
  [0.92, 0.80, 0.60],
];
const ACTOR_HEX = ['#f4a79d','#d49b87','#e2b699','#bf8c75','#60a5fa','#f472b6','#34d399','#fbbf24'];

let curShot = null, numFrames = 0, fps = 30, curFrame = 0, playing = false, timer = null;
let pickedVideo = '', currentPackId = 'video_pack';
let lastFrameData = null;

// Orbit Camera State (Z-up world)
const cam = { yaw: -0.65, pitch: 0.28, dist: 2.8, target: [0.0, 0.0, 0.85] };
let dragMode = null, lastMX = 0, lastMY = 0;

// WebGL2 Renderer State
const canvas = document.getElementById('glCanvas');
const gl = canvas.getContext('webgl2', { antialias: true, alpha: false });
let progMesh = null, progLine = null;
let topoReady = false, numIndices = 0, numVerts = 0;
let iboTris = null, vboBones = null, vboWeights = null;
let vboGrid = null, gridVertCount = 0;
let vboSkel = null;
let actorMeshes = []; // per actor: { vao, vboPos, vboNorm, restBones: Float32Array(22*3) }

// Minimal 4x4 Column-Major Matrix Math
function mat4Persp(fovy, aspect, near, far) {
  const f = 1.0 / Math.tan(fovy / 2), nf = 1 / (near - far);
  return new Float32Array([f/aspect,0,0,0, 0,f,0,0, 0,0,(far+near)*nf,-1, 0,0,2*far*near*nf,0]);
}
function mat4LookAt(eye, center, up) {
  let zx=eye[0]-center[0], zy=eye[1]-center[1], zz=eye[2]-center[2];
  let rl=Math.hypot(zx,zy,zz)||1; zx/=rl; zy/=rl; zz/=rl;
  let xx=up[1]*zz-up[2]*zy, xy=up[2]*zx-up[0]*zz, xz=up[0]*zy-up[1]*zx;
  rl=Math.hypot(xx,xy,xz)||1; xx/=rl; xy/=rl; xz/=rl;
  let yx=zy*xz-zz*xy, yy=zz*xx-zx*xz, yz=zx*xy-zy*xx;
  return new Float32Array([
    xx,yx,zx,0, xy,yy,zy,0, xz,yz,zz,0,
    -(xx*eye[0]+xy*eye[1]+xz*eye[2]),
    -(yx*eye[0]+yy*eye[1]+yz*eye[2]),
    -(zx*eye[0]+zy*eye[1]+zz*eye[2]), 1
  ]);
}
function mat4Mul(a, b) {
  const o = new Float32Array(16);
  for (let c=0;c<4;c++) for (let r=0;r<4;r++)
    o[c*4+r] = a[0*4+r]*b[c*4+0] + a[1*4+r]*b[c*4+1] + a[2*4+r]*b[c*4+2] + a[3*4+r]*b[c*4+3];
  return o;
}

function compileShader(type, src) {
  const s = gl.createShader(type);
  gl.shaderSource(s, src); gl.compileShader(s);
  if (!gl.getShaderParameter(s, gl.COMPILE_STATUS)) throw new Error(gl.getShaderInfoLog(s));
  return s;
}
function makeProgram(vs, fs) {
  const p = gl.createProgram();
  gl.attachShader(p, compileShader(gl.VERTEX_SHADER, vs));
  gl.attachShader(p, compileShader(gl.FRAGMENT_SHADER, fs));
  gl.linkProgram(p);
  if (!gl.getProgramParameter(p, gl.LINK_STATUS)) throw new Error(gl.getProgramInfoLog(p));
  return p;
}

function initGL() {
  if (!gl) { alert('WebGL2 не поддерживается браузером'); return; }
  const meshVS = `#version 300 es
    precision highp float;
    layout(location=0) in vec3 aPos;
    layout(location=1) in vec3 aNorm;
    layout(location=2) in vec4 aBones;
    layout(location=3) in vec4 aWeights;
    uniform mat4 uVP;
    uniform mat4 uBones[22];
    out vec3 vNorm;
    out vec3 vWorld;
    void main() {
      vec3 p = vec3(0.0);
      vec3 n = vec3(0.0);
      for (int k = 0; k < 4; k++) {
        float w = aWeights[k];
        if (w > 0.0001) {
          mat4 m = uBones[int(aBones[k] + 0.5)];
          p += w * (m * vec4(aPos, 1.0)).xyz;
          n += w * (mat3(m) * aNorm);
        }
      }
      vWorld = p;
      vNorm = normalize(n);
      gl_Position = uVP * vec4(p, 1.0);
    }`;
  const meshFS = `#version 300 es
    precision highp float;
    in vec3 vNorm;
    in vec3 vWorld;
    uniform vec3 uColor;
    uniform vec3 uCamPos;
    out vec4 fragColor;
    void main() {
      vec3 N = normalize(vNorm);
      vec3 V = normalize(uCamPos - vWorld);
      vec3 L1 = normalize(vec3(0.6, -0.8, 1.1));
      vec3 L2 = normalize(vec3(-0.7, 0.5, 0.6));
      float d1 = max(dot(N, L1), 0.0);
      float d2 = max(dot(N, L2), 0.0) * 0.45;
      float hemi = 0.28 + 0.20 * (N.z * 0.5 + 0.5);
      float rim = pow(1.0 - max(dot(N, V), 0.0), 3.0) * 0.25;
      vec3 H = normalize(L1 + V);
      float spec = pow(max(dot(N, H), 0.0), 28.0) * 0.16;
      vec3 col = uColor * (hemi + d1 * 0.72 + d2) + vec3(spec + rim * 0.6);
      fragColor = vec4(col, 1.0);
    }`;
  const lineVS = `#version 300 es
    precision highp float;
    layout(location=0) in vec3 aPos;
    layout(location=1) in vec3 aCol;
    uniform mat4 uVP;
    out vec3 vCol;
    void main() {
      vCol = aCol;
      gl_Position = uVP * vec4(aPos, 1.0);
    }`;
  const lineFS = `#version 300 es
    precision highp float;
    in vec3 vCol;
    out vec4 fragColor;
    void main() { fragColor = vec4(vCol, 1.0); }`;

  progMesh = makeProgram(meshVS, meshFS);
  progLine = makeProgram(lineVS, lineFS);

  // Build floor grid on Z = 0
  const g = [];
  const N = 8, step = 0.5;
  for (let i = -N; i <= N; i++) {
    const v = i * step;
    const c = (i === 0) ? [0.28, 0.34, 0.45] : [0.16, 0.19, 0.26];
    g.push(-N*step, v, 0, ...c,  N*step, v, 0, ...c);
    g.push(v, -N*step, 0, ...c,  v, N*step, 0, ...c);
  }
  // Axes (X=red, Y=green, Z=blue)
  g.push(0,0,0.002, 0.9,0.25,0.25,  0.4,0,0.002, 0.9,0.25,0.25);
  g.push(0,0,0.002, 0.25,0.9,0.35,  0,0.4,0.002, 0.25,0.9,0.35);
  g.push(0,0,0.002, 0.3,0.55,0.95,  0,0,0.402, 0.3,0.55,0.95);
  gridVertCount = g.length / 6;
  vboGrid = gl.createBuffer();
  gl.bindBuffer(gl.ARRAY_BUFFER, vboGrid);
  gl.bufferData(gl.ARRAY_BUFFER, new Float32Array(g), gl.STATIC_DRAW);

  vboSkel = gl.createBuffer();
  gl.enable(gl.DEPTH_TEST);
}

async function ensureTopology() {
  if (topoReady) return;
  document.getElementById('meshLoadInfo').textContent = 'Загрузка 3D-топологии Anny...';
  const resp = await fetch('/api/mesh_topology');
  const buf = await resp.arrayBuffer();
  const dv = new DataView(buf);
  numVerts = dv.getUint32(0, true);
  numIndices = dv.getUint32(4, true);
  let off = 8;
  const tris = new Uint32Array(buf, off, numIndices); off += numIndices * 4;
  const bonesU8 = new Uint8Array(buf, off, numVerts * 4); off += numVerts * 4;
  const weightsF32 = new Float32Array(buf, off, numVerts * 4);

  const bonesF32 = new Float32Array(numVerts * 4);
  for (let i = 0; i < bonesU8.length; i++) bonesF32[i] = bonesU8[i];

  iboTris = gl.createBuffer();
  gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, iboTris);
  gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, tris, gl.STATIC_DRAW);

  vboBones = gl.createBuffer();
  gl.bindBuffer(gl.ARRAY_BUFFER, vboBones);
  gl.bufferData(gl.ARRAY_BUFFER, bonesF32, gl.STATIC_DRAW);

  vboWeights = gl.createBuffer();
  gl.bindBuffer(gl.ARRAY_BUFFER, vboWeights);
  gl.bufferData(gl.ARRAY_BUFFER, weightsF32, gl.STATIC_DRAW);

  topoReady = true;
  document.getElementById('meshLoadInfo').textContent = `${numVerts} вершин · ${(numIndices/3)|0} треуг.`;
}

async function loadActorMesh(shotId, aIdx) {
  await ensureTopology();
  const resp = await fetch(`/api/actor_mesh/${shotId}/${aIdx}?t=${Date.now()}`);
  const buf = await resp.arrayBuffer();
  const f32 = new Float32Array(buf);
  const vCount = numVerts;
  const pos = f32.subarray(0, vCount * 3);
  const nrm = f32.subarray(vCount * 3, vCount * 6);
  const restBones = new Float32Array(f32.subarray(vCount * 6, vCount * 6 + 22 * 3));

  if (!actorMeshes[aIdx]) {
    const vao = gl.createVertexArray();
    const vboPos = gl.createBuffer();
    const vboNorm = gl.createBuffer();
    gl.bindVertexArray(vao);
    gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, iboTris);
    gl.bindBuffer(gl.ARRAY_BUFFER, vboPos);
    gl.enableVertexAttribArray(0); gl.vertexAttribPointer(0, 3, gl.FLOAT, false, 0, 0);
    gl.bindBuffer(gl.ARRAY_BUFFER, vboNorm);
    gl.enableVertexAttribArray(1); gl.vertexAttribPointer(1, 3, gl.FLOAT, false, 0, 0);
    gl.bindBuffer(gl.ARRAY_BUFFER, vboBones);
    gl.enableVertexAttribArray(2); gl.vertexAttribPointer(2, 4, gl.FLOAT, false, 0, 0);
    gl.bindBuffer(gl.ARRAY_BUFFER, vboWeights);
    gl.enableVertexAttribArray(3); gl.vertexAttribPointer(3, 4, gl.FLOAT, false, 0, 0);
    gl.bindVertexArray(null);
    actorMeshes[aIdx] = { vao, vboPos, vboNorm, restBones };
  }
  const m = actorMeshes[aIdx];
  gl.bindBuffer(gl.ARRAY_BUFFER, m.vboPos); gl.bufferData(gl.ARRAY_BUFFER, pos, gl.DYNAMIC_DRAW);
  gl.bindBuffer(gl.ARRAY_BUFFER, m.vboNorm); gl.bufferData(gl.ARRAY_BUFFER, nrm, gl.DYNAMIC_DRAW);
  m.restBones = restBones;
  renderGL();
}

const K_PARENT_22 = [-1, 0, 1, 2, 3, 4,  3, 6, 7, 8,  3, 10, 11, 12,  0, 14, 15, 16,  0, 18, 19, 20];

function buildSkinMatrices(actorJoints, actorR, restBones) {
  // Exact Forward Kinematics using Anny's OWN rest bone offsets (zero joint tearing / twisting!)
  // p_anny[0] = actorJoints[0] (world pelvis);
  // p_anny[b] = p_anny[par] + R[par] * (restBones[b] - restBones[par])
  const pAnny = new Array(22);
  pAnny[0] = [actorJoints[0][0], actorJoints[0][1], actorJoints[0][2]];
  for (let b = 1; b < 22; b++) {
    const par = K_PARENT_22[b];
    const Rp = actorR[par];
    const ox = restBones[b*3]   - restBones[par*3];
    const oy = restBones[b*3+1] - restBones[par*3+1];
    const oz = restBones[b*3+2] - restBones[par*3+2];
    pAnny[b] = [
      pAnny[par][0] + Rp[0][0]*ox + Rp[0][1]*oy + Rp[0][2]*oz,
      pAnny[par][1] + Rp[1][0]*ox + Rp[1][1]*oy + Rp[1][2]*oz,
      pAnny[par][2] + Rp[2][0]*ox + Rp[2][1]*oy + Rp[2][2]*oz,
    ];
  }

  // Returns Float32Array(22 * 16) column-major skinning matrices M_j = [R_j, p_anny[j] - R_j * rest_j]
  const out = new Float32Array(22 * 16);
  for (let b = 0; b < 22; b++) {
    const R = actorR[b];
    const p = pAnny[b];
    const rx = restBones[b*3], ry = restBones[b*3+1], rz = restBones[b*3+2];
    const tx = p[0] - (R[0][0]*rx + R[0][1]*ry + R[0][2]*rz);
    const ty = p[1] - (R[1][0]*rx + R[1][1]*ry + R[1][2]*rz);
    const tz = p[2] - (R[2][0]*rx + R[2][1]*ry + R[2][2]*rz);
    const o = b * 16;
    out[o+0]=R[0][0]; out[o+1]=R[1][0]; out[o+2]=R[2][0]; out[o+3]=0;
    out[o+4]=R[0][1]; out[o+5]=R[1][1]; out[o+6]=R[2][1]; out[o+7]=0;
    out[o+8]=R[0][2]; out[o+9]=R[1][2]; out[o+10]=R[2][2]; out[o+11]=0;
    out[o+12]=tx;     out[o+13]=ty;     out[o+14]=tz;     out[o+15]=1;
  }
  return out;
}

function renderGL() {
  if (!gl || !progMesh) return;
  const dpr = Math.min(window.devicePixelRatio || 1, 2);
  const w = Math.max(1, Math.floor(canvas.clientWidth * dpr));
  const h = Math.max(1, Math.floor(canvas.clientHeight * dpr));
  if (canvas.width !== w || canvas.height !== h) { canvas.width = w; canvas.height = h; }
  gl.viewport(0, 0, w, h);
  gl.clearColor(0.055, 0.065, 0.09, 1.0);
  gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT);

  const cp = Math.cos(cam.pitch), sp = Math.sin(cam.pitch);
  const cy = Math.cos(cam.yaw), sy = Math.sin(cam.yaw);
  const eye = [
    cam.target[0] + cam.dist * cp * sy,
    cam.target[1] - cam.dist * cp * cy,
    cam.target[2] + cam.dist * sp,
  ];
  const view = mat4LookAt(eye, cam.target, [0, 0, 1]);
  const proj = mat4Persp(45 * Math.PI / 180, w / h, 0.05, 50.0);
  const vp = mat4Mul(proj, view);

  // 1. Draw floor grid & axes
  gl.useProgram(progLine);
  gl.uniformMatrix4fv(gl.getUniformLocation(progLine, 'uVP'), false, vp);
  gl.bindVertexArray(null);
  gl.bindBuffer(gl.ARRAY_BUFFER, vboGrid);
  gl.enableVertexAttribArray(0); gl.vertexAttribPointer(0, 3, gl.FLOAT, false, 24, 0);
  gl.enableVertexAttribArray(1); gl.vertexAttribPointer(1, 3, gl.FLOAT, false, 24, 12);
  gl.drawArrays(gl.LINES, 0, gridVertCount);

  if (!lastFrameData || !lastFrameData.joints) return;
  const mode = document.getElementById('renderModeSel').value;

  // 2. Draw 3D Anny Body Meshes (GPU Skinned)
  if ((mode === 'mesh' || mode === 'mesh_skel') && topoReady && lastFrameData.bone_R) {
    gl.useProgram(progMesh);
    gl.uniformMatrix4fv(gl.getUniformLocation(progMesh, 'uVP'), false, vp);
    gl.uniform3fv(gl.getUniformLocation(progMesh, 'uCamPos'), new Float32Array(eye));
    const uBonesLoc = gl.getUniformLocation(progMesh, 'uBones');
    const uColLoc = gl.getUniformLocation(progMesh, 'uColor');

    for (let a = 0; a < lastFrameData.joints.length; a++) {
      const m = actorMeshes[a];
      if (!m) continue;
      const skinMats = buildSkinMatrices(lastFrameData.joints[a], lastFrameData.bone_R[a], m.restBones);
      gl.uniformMatrix4fv(uBonesLoc, false, skinMats);
      gl.uniform3fv(uColLoc, new Float32Array(ACTOR_COLORS_RGB[a % ACTOR_COLORS_RGB.length]));
      gl.bindVertexArray(m.vao);
      gl.drawElements(gl.TRIANGLES, numIndices, gl.UNSIGNED_INT, 0);
    }
    gl.bindVertexArray(null);
  }

  // 3. Optional skeleton overlay
  if (mode === 'skel' || mode === 'mesh_skel') {
    const lines = [];
    for (let a = 0; a < lastFrameData.joints.length; a++) {
      const j = lastFrameData.joints[a];
      const c = a === 0 ? [0.38, 0.78, 1.0] : [1.0, 0.45, 0.75];
      for (const [i, k] of BONES) {
        if (!j[i] || !j[k]) continue;
        lines.push(j[i][0], j[i][1], j[i][2], ...c, j[k][0], j[k][1], j[k][2], ...c);
      }
    }
    if (lines.length) {
      if (mode === 'mesh_skel') gl.disable(gl.DEPTH_TEST);
      gl.useProgram(progLine);
      gl.uniformMatrix4fv(gl.getUniformLocation(progLine, 'uVP'), false, vp);
      gl.bindBuffer(gl.ARRAY_BUFFER, vboSkel);
      gl.bufferData(gl.ARRAY_BUFFER, new Float32Array(lines), gl.DYNAMIC_DRAW);
      gl.enableVertexAttribArray(0); gl.vertexAttribPointer(0, 3, gl.FLOAT, false, 24, 0);
      gl.enableVertexAttribArray(1); gl.vertexAttribPointer(1, 3, gl.FLOAT, false, 24, 12);
      gl.drawArrays(gl.LINES, 0, lines.length / 6);
      gl.enable(gl.DEPTH_TEST);
    }
  }
}

// Mouse Orbit / Pan / Zoom
canvas.addEventListener('contextmenu', e => e.preventDefault());
canvas.addEventListener('mousedown', e => {
  dragMode = (e.button === 2 || e.shiftKey) ? 'pan' : 'orbit';
  lastMX = e.clientX; lastMY = e.clientY;
});
window.addEventListener('mouseup', () => { dragMode = null; });
window.addEventListener('mousemove', e => {
  if (!dragMode) return;
  const dx = e.clientX - lastMX, dy = e.clientY - lastMY;
  lastMX = e.clientX; lastMY = e.clientY;
  if (dragMode === 'orbit') {
    cam.yaw -= dx * 0.008;
    cam.pitch = Math.max(-1.45, Math.min(1.45, cam.pitch + dy * 0.008));
  } else {
    const panScale = cam.dist * 0.0018;
    const rx = Math.cos(cam.yaw), ry = Math.sin(cam.yaw);
    cam.target[0] -= dx * rx * panScale;
    cam.target[1] -= dx * ry * panScale;
    cam.target[2] += dy * panScale;
  }
  renderGL();
});
canvas.addEventListener('wheel', e => {
  e.preventDefault();
  cam.dist = Math.max(0.6, Math.min(12.0, cam.dist * (1 + e.deltaY * 0.0012)));
  renderGL();
}, { passive: false });
canvas.addEventListener('dblclick', () => { cam.yaw=-0.65; cam.pitch=0.28; cam.dist=2.8; cam.target=[0,0,0.85]; renderGL(); });
window.addEventListener('resize', renderGL);

document.getElementById('camFrontBtn').onclick = () => { cam.yaw=0; cam.pitch=0.05; cam.dist=2.6; renderGL(); };
document.getElementById('camSideBtn').onclick  = () => { cam.yaw=Math.PI/2; cam.pitch=0.05; cam.dist=2.6; renderGL(); };
document.getElementById('camTopBtn').onclick   = () => { cam.yaw=0; cam.pitch=1.42; cam.dist=3.0; renderGL(); };
document.getElementById('camResetBtn').onclick = () => { cam.yaw=-0.65; cam.pitch=0.28; cam.dist=2.8; cam.target=[0,0,0.85]; renderGL(); };
document.getElementById('renderModeSel').onchange = renderGL;
document.getElementById('stabilizeBtn').onclick = async () => {
  if (!curShot) return;
  const btn = document.getElementById('stabilizeBtn');
  btn.disabled = true; btn.textContent = 'Стабилизация...';
  try {
    const r = await api('/api/stabilize', {
      method: 'POST', headers: {'Content-Type': 'application/json'},
      body: JSON.stringify({shot_id: curShot})
    });
    document.getElementById('meshLoadInfo').textContent =
      `Стабилизировано: дрейф Y ${r.before_range_y_m}→${r.after_range_y_m}м, конт. ${r.contacts}`;
    await selectShot(curShot);
  } catch (e) { alert('Ошибка стабилизации: ' + e.message); }
  finally { btn.disabled = false; btn.textContent = 'Стабилизировать'; }
};

async function api(path, opts) {
  const r = await fetch(path, opts);
  const data = await r.json();
  if (!r.ok) throw new Error(data.error || ('HTTP ' + r.status));
  return data;
}
function setBox(id, text) {
  const el = document.getElementById(id);
  el.style.display = text ? 'block' : 'none';
  el.textContent = text || '';
}

let showVideoPip = true;
document.getElementById('toggleVideoBtn').onclick = () => {
  showVideoPip = !showVideoPip;
  document.getElementById('videoPip').style.display = showVideoPip ? 'block' : 'none';
  document.getElementById('toggleVideoBtn').textContent = showVideoPip ? 'Видео: ВКЛ' : 'Видео: ВЫКЛ';
  if (showVideoPip && curShot) updateVideoPip(curShot, curFrame);
};
document.getElementById('randFrameBtn').onclick = () => {
  if (numFrames > 2) loadFrame(Math.floor(Math.random() * numFrames));
};
function updateVideoPip(shotId, fIdx) {
  if (!showVideoPip || !shotId) return;
  const img = document.getElementById('videoPipImg');
  img.src = `/api/video_frame/${shotId}/${fIdx}?p=${encodeURIComponent(currentPackId)}`;
  document.getElementById('videoPipTime').textContent = `${(fIdx / fps).toFixed(2)}с`;
}

async function loadFrame(f) {
  if (!curShot || numFrames === 0) return;
  curFrame = Math.max(0, Math.min(numFrames - 1, f));
  document.getElementById('frameSlider').value = curFrame;
  document.getElementById('frameLabel').textContent = `${curFrame} / ${numFrames-1} (${(curFrame/fps).toFixed(2)}с)`;
  lastFrameData = await api(`/api/frame/${curShot}/${curFrame}`);
  renderGL();
  if (!playing || (curFrame % 3 === 0)) updateVideoPip(curShot, curFrame);
}

function makeSlider(label, val, min, max, step, onCommit) {
  const row = document.createElement('div');
  row.className = 'slider-row';
  const sp = document.createElement('span'); sp.textContent = label;
  const inp = document.createElement('input');
  inp.type = 'range'; inp.min = min; inp.max = max; inp.step = step; inp.value = val;
  const out = document.createElement('span'); out.textContent = Number(val).toFixed(2);
  inp.oninput = () => { out.textContent = Number(inp.value).toFixed(2); };
  inp.onchange = () => onCommit(parseFloat(inp.value));
  row.append(sp, inp, out);
  return row;
}

async function selectShot(shotId) {
  curShot = shotId;
  actorMeshes = [];
  const s = await api(`/api/shot/${shotId}`);
  numFrames = s.num_frames || 0;
  document.getElementById('frameSlider').max = Math.max(0, numFrames - 1);

  const al = document.getElementById('actorList');
  al.innerHTML = '';
  const actors = s.active_actors || [];
  actors.forEach((a, idx) => {
    const bp = a.body_profile || { scale: 1.0, summary_ru: '170 см · среднее', phenotype: { gender:0.5, weight:0.45, muscle:0.45, height:0.5 } };
    const ph = bp.phenotype || { gender:0.5, weight:0.45, muscle:0.45, height:0.5 };

    const card = document.createElement('div');
    card.className = 'actor-card';
    const head = document.createElement('div');
    head.className = 'actor-head';
    head.innerHTML = `<span style="color:${ACTOR_HEX[idx%ACTOR_HEX.length]};font-weight:700">${a.actor_id}</span>
      <span class="muted" id="sum_${a.actor_id}">${bp.summary_ru || ''}</span>`;
    const sel = document.createElement('select');
    sel.style.padding = '2px 5px'; sel.style.fontSize = '11px';
    [['', 'пол авто'], ['female', 'Жен (F)'], ['male', 'Муж (M)']].forEach(([v, lbl]) => {
      const opt = document.createElement('option');
      opt.value = v; opt.textContent = lbl;
      if ((a.intendedSex || '') === v) opt.selected = true;
      sel.appendChild(opt);
    });
    sel.onchange = async () => {
      await api('/api/edit', {
        method: 'POST', headers: {'Content-Type': 'application/json'},
        body: JSON.stringify({op: 'set_intended_sex', shot_id: shotId, actor_id: a.actor_id, value: sel.value || null})
      });
    };
    head.appendChild(sel);
    card.appendChild(head);

    const commitPheno = async (patch) => {
      const resp = await api('/api/edit', {
        method: 'POST', headers: {'Content-Type': 'application/json'},
        body: JSON.stringify({op: 'update_body_profile', shot_id: shotId, actor_id: a.actor_id, patch})
      });
      if (resp.summary_ru) document.getElementById(`sum_${a.actor_id}`).textContent = resp.summary_ru;
      await loadActorMesh(shotId, idx);
    };

    card.appendChild(makeSlider('Фигура М↔Ж', ph.gender ?? 0.5, 0, 1, 0.05, v => commitPheno({gender: v})));
    card.appendChild(makeSlider('Вес / полнота', ph.weight ?? 0.45, 0, 1, 0.05, v => commitPheno({weight: v})));
    card.appendChild(makeSlider('Мускулатура', ph.muscle ?? 0.45, 0, 1, 0.05, v => commitPheno({muscle: v})));
    card.appendChild(makeSlider('Рост (scale)', bp.scale ?? 1.0, 0.85, 1.15, 0.01, v => commitPheno({scale: v})));
    al.appendChild(card);
  });
  if (!actors.length) al.textContent = 'Людей в этом плане не найдено.';

  const cl = document.getElementById('contactList');
  cl.innerHTML = '';
  (s.contacts || []).forEach(c => {
    const d = document.createElement('div');
    d.className = 'contact-bar';
    d.innerHTML = `<span>${c.actor_id}.${c.effector} &rarr; ${c.target_id}.${c.region}</span>
      <span class="tag-${c.mode}">${c.mode} (${c.span_s[0].toFixed(1)}–${c.span_s[1].toFixed(1)}с)</span>`;
    cl.appendChild(d);
  });
  if (!(s.contacts || []).length) cl.textContent = 'Контактов не найдено.';

  // Load frame 0 + real 3D Anny meshes for every actor in parallel
  await loadFrame(0);
  await Promise.all(actors.map((_, idx) => loadActorMesh(shotId, idx)));
}

async function loadCurrentProject() {
  try {
    const p = await api('/api/project');
    if (!p.project) {
      document.getElementById('projInfo').textContent = 'Выберите видео выше или готовый проект.';
      return;
    }
    fps = (p.project.timeline && p.project.timeline.target_fps) || 30;
    currentPackId = p.project_name || 'video_pack';
    document.getElementById('projInfo').textContent = `${p.project.input.path} (${p.shots.length} план.)`;
    const ss = document.getElementById('shotSelect');
    ss.innerHTML = '';
    p.shots.forEach(s => {
      const opt = document.createElement('option');
      opt.value = s.shot_id;
      opt.textContent = `${s.shot_id} (${s.start_s.toFixed(1)}с – ${s.end_s.toFixed(1)}с)`;
      ss.appendChild(opt);
    });
    ss.onchange = () => selectShot(ss.value);

    const dl = document.getElementById('diagList');
    dl.innerHTML = '';
    const diags = (p.qa && p.qa.analyze && p.qa.analyze.diagnostics) || [];
    diags.forEach(d => {
      const div = document.createElement('div');
      div.className = 'diag ' + (d.severity || '');
      div.textContent = `[${d.code}] ${d.message || ''}`;
      dl.appendChild(div);
    });
    if (!diags.length) dl.textContent = 'Предупреждений нет.';
    if (p.shots.length) await selectShot(p.shots[0].shot_id);
  } catch (e) {
    document.getElementById('projInfo').textContent = 'Нет открытого проекта.';
  }
}

async function loadProjectsList() {
  const data = await api('/api/projects');
  document.getElementById('targetDirInput').value = data.default_target_dir || '';
  const ps = document.getElementById('projectSelect');
  ps.innerHTML = '';
  data.projects.forEach(pr => {
    const opt = document.createElement('option');
    opt.value = pr.path;
    opt.textContent = pr.name;
    if (pr.active) opt.selected = true;
    ps.appendChild(opt);
  });
  ps.onchange = async () => {
    await api('/api/select_project', {
      method: 'POST', headers: {'Content-Type': 'application/json'},
      body: JSON.stringify({project_dir: ps.value})
    });
    await loadCurrentProject();
  };
}

async function pollJob() {
  const j = await api('/api/job');
  if (j.running) {
    setBox('jobStatus', `Идёт анализ: ${j.message || 'обработка видео на GPU...'}`);
    setTimeout(pollJob, 1500);
  } else if (j.error) {
    setBox('jobStatus', `Ошибка: ${j.error}`);
    document.getElementById('analyzeBtn').disabled = false;
  } else if (j.done) {
    setBox('jobStatus', `Готово! ${j.message || ''}`);
    document.getElementById('analyzeBtn').disabled = false;
    await loadProjectsList();
    await loadCurrentProject();
  }
}

document.getElementById('pickVideoBtn').onclick = async () => {
  const r = await api('/api/pick_video', {method: 'POST'});
  if (r.path) {
    pickedVideo = r.path;
    document.getElementById('pickedVideoPath').textContent = r.path;
    document.getElementById('analyzeBtn').disabled = false;
  }
};
document.getElementById('analyzeBtn').onclick = async () => {
  if (!pickedVideo) return;
  document.getElementById('analyzeBtn').disabled = true;
  setBox('jobStatus', 'Запуск анализа видео на GPU...');
  const stride = parseInt(document.getElementById('strideSel').value, 10) || 2;
  await api('/api/analyze', {
    method: 'POST', headers: {'Content-Type': 'application/json'},
    body: JSON.stringify({video_path: pickedVideo, frame_stride: stride})
  });
  pollJob();
};
document.getElementById('refreshProjectsBtn').onclick = () => loadProjectsList();
document.getElementById('pickTargetBtn').onclick = async () => {
  const r = await api('/api/pick_folder', {
    method: 'POST', headers: {'Content-Type': 'application/json'},
    body: JSON.stringify({initialdir: document.getElementById('targetDirInput').value})
  });
  if (r.path) document.getElementById('targetDirInput').value = r.path;
};
document.getElementById('rebuildBtn').onclick = async () => {
  try {
    setBox('exportStatus', 'Сборка .oanim v2, сцен и contact_tracks.bin...');
    const res = await api('/api/rebuild', {method: 'POST'});
    setBox('exportStatus', `Собрано: узлов ${res.exported_nodes}, клипов ${res.exported_clips}, петель ${res.loop_nodes}, контактов OCTK: ${(res.octk && res.octk.contacts) || 0}`);
  } catch (e) { setBox('exportStatus', 'Ошибка сборки: ' + e.message); }
};
document.getElementById('installBtn').onclick = async () => {
  try {
    const targetDir = document.getElementById('targetDirInput').value.trim();
    if (!targetDir) { setBox('exportStatus', 'Укажите папку OStimGTA.'); return; }
    setBox('exportStatus', 'Сборка и атомарная установка в OStimGTA...');
    const res = await api('/api/install', {
      method: 'POST', headers: {'Content-Type': 'application/json'},
      body: JSON.stringify({target_dir: targetDir, pack_id: currentPackId})
    });
    setBox('exportStatus', `Установлено в ${res.target_dir}!\\nПак: ${res.pack_id}, клипов: ${res.installed_clips}, сцен: ${res.installed_scenes}`);
  } catch (e) { setBox('exportStatus', 'Ошибка установки (выполнен откат): ' + e.message); }
};

document.getElementById('frameSlider').oninput = (e) => loadFrame(parseInt(e.target.value, 10));
document.getElementById('playBtn').onclick = () => {
  playing = !playing;
  document.getElementById('playBtn').textContent = playing ? '⏸ Пауза' : '▶ Пуск';
  if (playing) {
    timer = setInterval(() => loadFrame((curFrame + 1) % Math.max(1, numFrames)), 1000 / 24);
  } else if (timer) { clearInterval(timer); timer = null; }
};

initGL();
(async () => {
  await loadProjectsList();
  await loadCurrentProject();
})();
</script>
</body>
</html>
"""


class ReviewServerState:
    """Thread-safe server state with Anny 3D mesh builder & multi-project switching."""

    def __init__(self, project_dir: Optional[str | Path] = None, work_root: Optional[Path] = None) -> None:
        self.work_root = (work_root or DEFAULT_WORK_ROOT).resolve()
        self.work_root.mkdir(parents=True, exist_ok=True)
        self.project: Optional[VideoSceneProject] = None
        if project_dir is not None and (Path(project_dir) / "project.json").is_file():
            self.project = VideoSceneProject(project_dir)
        else:
            candidates = self.list_projects()
            if candidates:
                self.project = VideoSceneProject(candidates[0]["path"])
        self._pose_cache: Dict[Tuple[str, str], Tuple[np.ndarray, np.ndarray]] = {}
        self._time_cache: Dict[Tuple[str, str], np.ndarray] = {}
        self._vid_cap: Any = None
        self._vid_path: str = ""
        self._vid_lock = threading.Lock()
        self._lock = threading.Lock()
        self.mesh_builder = AnnyBodyMeshBuilder()
        self.job: Dict[str, Any] = {"running": False, "done": False, "error": "", "message": ""}

    def list_projects(self) -> List[Dict[str, Any]]:
        out = []
        if self.work_root.is_dir():
            for d in sorted(self.work_root.iterdir(), key=lambda p: p.stat().st_mtime, reverse=True):
                if d.is_dir() and (d / "project.json").is_file():
                    out.append({
                        "name": d.name,
                        "path": str(d.resolve()),
                        "active": bool(self.project and self.project.root.resolve() == d.resolve()),
                    })
        if self.project and not any(x["active"] for x in out):
            out.insert(0, {
                "name": self.project.root.name,
                "path": str(self.project.root.resolve()),
                "active": True,
            })
        return out

    def select_project(self, project_dir: str | Path) -> None:
        p = Path(project_dir).resolve()
        if not (p / "project.json").is_file():
            raise FileNotFoundError(f"project.json not found in {p}")
        with self._lock:
            self.project = VideoSceneProject(p)

    def get_shot_poses(self, shot_id: str) -> Tuple[np.ndarray, np.ndarray]:
        """Return `(joints [T, A, 26, 3], bone_R [T, A, 22, 3, 3])` cached in memory."""
        if self.project is None:
            return np.zeros((0, 0, 26, 3), dtype=np.float32), np.zeros((0, 0, 22, 3, 3), dtype=np.float32)
        key = (str(self.project.root), shot_id)
        with self._lock:
            if key not in self._pose_cache:
                motion = self.project.load_shot_motion(shot_id)
                rp = motion["oanim_root_pos"]
                s0 = motion["oanim_spine0_off"]
                qd = motion["oanim_q_deltas"]
                if rp.shape[1] == 0:
                    j = np.zeros((rp.shape[0], 0, 26, 3), dtype=np.float32)
                    r = np.zeros((rp.shape[0], 0, 22, 3, 3), dtype=np.float32)
                else:
                    j, r = reconstruct_group_joints(rp, s0, qd)
                    j = j.astype(np.float32)
                    r = r.astype(np.float32)
                self._pose_cache[key] = (j, r)
            return self._pose_cache[key]

    def get_video_frame_jpeg(self, shot_id: str, frame_idx: int, max_width: int = 480) -> Optional[bytes]:
        """Decode and JPEG-encode the exact source video frame matching `(shot_id, frame_idx)`."""
        if self.project is None:
            return None
        import cv2

        key = (str(self.project.root), shot_id)
        with self._lock:
            if key not in self._time_cache:
                motion = self.project.load_shot_motion(shot_id)
                self._time_cache[key] = np.asarray(motion["time_s"], dtype=np.float64)
            times = self._time_cache[key]
            manifest = self.project.load_project()
            vpath = str((manifest.get("input") or {}).get("path") or "")

        if not vpath or not Path(vpath).is_file() or len(times) == 0:
            return None
        f_idx = max(0, min(len(times) - 1, int(frame_idx)))
        t_ms = float(times[f_idx]) * 1000.0

        with self._vid_lock:
            if self._vid_path != vpath or self._vid_cap is None or not self._vid_cap.isOpened():
                if self._vid_cap is not None:
                    self._vid_cap.release()
                self._vid_cap = cv2.VideoCapture(vpath)
                self._vid_path = vpath
            self._vid_cap.set(cv2.CAP_PROP_POS_MSEC, t_ms)
            ok, bgr = self._vid_cap.read()
        if not ok or bgr is None:
            return None
        h, w = bgr.shape[:2]
        if w > max_width:
            scale = max_width / float(w)
            bgr = cv2.resize(bgr, (int(round(w * scale)), int(round(h * scale))), interpolation=cv2.INTER_AREA)
        ok_enc, buf = cv2.imencode(".jpg", bgr, [int(cv2.IMWRITE_JPEG_QUALITY), 82])
        return bytes(buf.tobytes()) if ok_enc else None

    def ensure_shot_body_profiles(self, shot_id: str) -> Dict[str, Any]:
        """Load shot tracks and lazily populate `body_profile` for older projects from saved 3D joints."""
        assert self.project is not None
        tracks = self.project.load_shot_tracks(shot_id)
        actors = tracks.get("active_actors") or []
        need_save = False
        if any("body_profile" not in a or (a["body_profile"].get("phenotype", {}).get("age", 0.0) < 0.60 and a["body_profile"].get("source") == "anthropometry_fallback") for a in actors):
            motion = self.project.load_shot_motion(shot_id)
            joints_w = motion.get("joints_m")
            for idx, a in enumerate(actors):
                bp_cur = a.get("body_profile")
                if bp_cur is None or (bp_cur.get("source") == "anthropometry_fallback" and bp_cur.get("phenotype", {}).get("age", 0.0) < 0.60):
                    jw = joints_w[:, idx, :, :] if (joints_w is not None and idx < joints_w.shape[1]) else None
                    a["body_profile"] = aggregate_body_profile([], [], joints_w=jw)
                    need_save = True
            if need_save:
                self.project.save_shot_tracks(shot_id, tracks)
        return tracks

    def apply_edit(self, edit: Dict[str, Any]) -> Dict[str, Any]:
        if self.project is None:
            raise RuntimeError("No active project")
        self.project.append_edit(edit)
        op = edit.get("op")
        shot_id = edit.get("shot_id")
        if op == "set_intended_sex" and shot_id:
            tracks = self.ensure_shot_body_profiles(shot_id)
            for a in tracks.get("active_actors") or []:
                if a.get("actor_id") == edit.get("actor_id"):
                    val = edit.get("value")
                    a["intendedSex"] = val if val in ("male", "female") else None
            self.project.save_shot_tracks(shot_id, tracks)
            return {"ok": True, "op": op}
        elif op == "update_body_profile" and shot_id:
            tracks = self.ensure_shot_body_profiles(shot_id)
            patch = dict(edit.get("patch") or {})
            summary_ru = ""
            for a in tracks.get("active_actors") or []:
                if a.get("actor_id") == edit.get("actor_id"):
                    bp = a.setdefault("body_profile", aggregate_body_profile([], []))
                    ph = bp.setdefault("phenotype", dict(DEFAULT_PHENOTYPE))
                    for k in ("gender", "age", "muscle", "weight", "height", "proportions"):
                        if k in patch:
                            ph[k] = round(float(np.clip(patch[k], 0.0, 1.0)), 3)
                    if "scale" in patch:
                        sc = round(float(np.clip(patch["scale"], 0.85, 1.15)), 3)
                        bp["scale"] = sc
                        bp["height_m"] = round(sc * REFERENCE_HEIGHT_M, 3)
                    bp["summary_ru"] = describe_build_ru(ph, float(bp.get("height_m", REFERENCE_HEIGHT_M)))
                    summary_ru = bp["summary_ru"]
            self.project.save_shot_tracks(shot_id, tracks)
            return {"ok": True, "op": op, "summary_ru": summary_ru}
        elif op == "add_action" and shot_id:
            tracks = self.project.load_shot_tracks(shot_id)
            acts = list(tracks.get("actions") or [])
            acts.append(edit["action"])
            tracks["actions"] = acts
            self.project.save_shot_tracks(shot_id, tracks)
            return {"ok": True, "op": op}
        return {"ok": True, "op": op}

    def start_analyze_job(self, video_path: str, frame_stride: int = 2) -> None:
        if self.job.get("running"):
            raise RuntimeError("Анализ уже выполняется.")
        vp = Path(video_path)
        if not vp.is_file():
            raise FileNotFoundError(f"Видео не найдено: {vp}")
        proj_dir = self.work_root / _slugify(vp.stem)
        self.job = {"running": True, "done": False, "error": "", "message": f"{vp.name} -> {proj_dir.name}"}

        def _worker() -> None:
            try:
                from .pipeline import analyze_video

                res = analyze_video(
                    video_path=vp,
                    project_dir=proj_dir,
                    profile="local16",
                    frame_stride=max(1, int(frame_stride)),
                    lowres=False,
                    resume=False,
                )
                with self._lock:
                    self.project = VideoSceneProject(proj_dir)
                self.job = {
                    "running": False,
                    "done": True,
                    "error": "",
                    "message": f"Проект {proj_dir.name} готов ({res.get('shots_processed', 0)} план., {res.get('elapsed_s', 0):.1f}с, VRAM {res.get('peak_vram_gb', 0):.2f} ГБ).",
                }
            except Exception as e:
                self.job = {
                    "running": False,
                    "done": False,
                    "error": f"{e}\n{traceback.format_exc(limit=3)}",
                    "message": "",
                }

        threading.Thread(target=_worker, daemon=True).start()


def create_review_server(
    project_dir: Optional[str | Path] = None,
    *,
    host: str = "127.0.0.1",
    port: int = 8765,
) -> ThreadingHTTPServer:
    """Create a configured `ThreadingHTTPServer` for the local Video Scene Studio."""
    state = ReviewServerState(project_dir)

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, format: str, *args: Any) -> None:
            return

        def _send_json(self, obj: Any, status: int = 200) -> None:
            body = json.dumps(obj, ensure_ascii=False).encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", "application/json; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def _send_bin(self, data: bytes) -> None:
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def do_GET(self) -> None:
            path = urlparse(self.path).path
            if path == "/" or path == "/index.html":
                body = REVIEW_HTML.encode("utf-8")
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return

            if path == "/api/projects":
                self._send_json({
                    "projects": state.list_projects(),
                    "default_target_dir": str(DEFAULT_DIST_DIR),
                })
                return

            if path == "/api/job":
                self._send_json(state.job)
                return

            if path == "/api/mesh_topology":
                tris, bones, weights = state.mesh_builder.get_topology()
                header = struct.pack("<II", int(bones.shape[0]), int(tris.size))
                payload = header + tris.tobytes() + bones.tobytes() + weights.tobytes()
                self._send_bin(payload)
                return

            if path.startswith("/api/actor_mesh/"):
                if state.project is None:
                    self._send_json({"error": "no active project"}, 404)
                    return
                parts = path.split("/api/actor_mesh/", 1)[1].strip("/").split("/")
                shot_id, a_idx = parts[0], int(parts[1])
                tracks = state.ensure_shot_body_profiles(shot_id)
                actors = tracks.get("active_actors") or []
                bp = (actors[a_idx].get("body_profile") or {}) if a_idx < len(actors) else {}
                verts, norms, rest_bones = state.mesh_builder.build_rest_mesh(
                    phenotype=bp.get("phenotype"),
                    scale=float(bp.get("scale", 1.0)),
                )
                self._send_bin(verts.tobytes() + norms.tobytes() + rest_bones.tobytes())
                return

            if path == "/api/project":
                if state.project is None:
                    self._send_json({"project": None, "shots": [], "qa": {}})
                    return
                self._send_json({
                    "project_name": state.project.root.name,
                    "project": state.project.load_project(),
                    "shots": state.project.load_shots(),
                    "qa": state.project.load_qa() if state.project.qa_json_path.is_file() else {},
                })
                return

            if path.startswith("/api/shot/"):
                if state.project is None:
                    self._send_json({"error": "no active project"}, 404)
                    return
                shot_id = path.split("/api/shot/", 1)[1].strip("/")
                if not state.project.track_path(shot_id).is_file():
                    self._send_json({"error": "shot not found"}, 404)
                    return
                self._send_json(state.ensure_shot_body_profiles(shot_id))
                return

            if path.startswith("/api/video_frame/"):
                parts = path.split("/api/video_frame/", 1)[1].strip("/").split("/")
                if len(parts) != 2:
                    self._send_json({"error": "bad video_frame path"}, 400)
                    return
                jpg = state.get_video_frame_jpeg(parts[0], int(parts[1]))
                if jpg is None:
                    self._send_json({"error": "video frame unavailable"}, 404)
                    return
                self.send_response(200)
                self.send_header("Content-Type", "image/jpeg")
                self.send_header("Content-Length", str(len(jpg)))
                self.send_header("Cache-Control", "no-store")
                self.end_headers()
                self.wfile.write(jpg)
                return

            if path.startswith("/api/frame/"):
                parts = path.split("/api/frame/", 1)[1].strip("/").split("/")
                if len(parts) != 2:
                    self._send_json({"error": "bad frame path"}, 400)
                    return
                shot_id, f_str = parts[0], parts[1]
                joints, bone_R = state.get_shot_poses(shot_id)
                f_idx = max(0, min(joints.shape[0] - 1, int(f_str))) if joints.shape[0] > 0 else 0
                frame_j = joints[f_idx].tolist() if joints.shape[0] > 0 else []
                frame_r = bone_R[f_idx].tolist() if bone_R.shape[0] > 0 else []
                self._send_json({"shot_id": shot_id, "frame": f_idx, "joints": frame_j, "bone_R": frame_r})
                return

            self._send_json({"error": "not found"}, 404)

        def do_POST(self) -> None:
            path = urlparse(self.path).path
            length = int(self.headers.get("Content-Length") or 0)
            raw = self.rfile.read(length) if length > 0 else b"{}"
            payload = json.loads(raw.decode("utf-8")) if raw else {}

            try:
                if path == "/api/pick_video":
                    p = _pick_file_dialog(
                        "Выберите видео для OStimGTA",
                        [("Видео", "*.mp4 *.mov *.mkv *.webm *.avi"), ("Все файлы", "*.*")],
                    )
                    self._send_json({"path": p})
                    return

                if path == "/api/pick_folder":
                    p = _pick_folder_dialog(
                        "Выберите папку OStimGTA",
                        initialdir=str(payload.get("initialdir") or DEFAULT_DIST_DIR),
                    )
                    self._send_json({"path": p})
                    return

                if path == "/api/select_project":
                    state.select_project(payload["project_dir"])
                    self._send_json({"ok": True})
                    return

                if path == "/api/analyze":
                    state.start_analyze_job(
                        payload["video_path"],
                        frame_stride=int(payload.get("frame_stride", 2)),
                    )
                    self._send_json({"ok": True})
                    return

                if path == "/api/edit":
                    res = state.apply_edit(payload)
                    self._send_json(res)
                    return

                if path == "/api/stabilize":
                    if state.project is None:
                        self._send_json({"error": "Нет открытого проекта"}, 400)
                        return
                    shot_id = str(payload.get("shot_id") or "")
                    motion = state.project.load_shot_motion(shot_id)
                    tracks = state.ensure_shot_body_profiles(shot_id)
                    rp, rr, qd, sm = stabilize_shot_motion(
                        motion["oanim_root_pos"],
                        motion["oanim_spine0_off"],
                        motion["oanim_q_deltas"],
                        fps=float(state.project.load_project()["timeline"]["target_fps"]),
                    )
                    actor_ids = [a["actor_id"] for a in (tracks.get("active_actors") or [])]
                    contacts, p_bounds = detect_shot_contacts(
                        shot_id, motion["time_s"], rp, motion["oanim_spine0_off"], qd, actor_ids
                    )
                    qd, solver_m = refine_shot_contacts(rp, motion["oanim_spine0_off"], qd, contacts)
                    rr = qd[:, :, 0, :].copy()

                    new_motion = dict(motion)
                    new_motion["oanim_root_pos"] = rp.astype(np.float32)
                    new_motion["oanim_root_rot"] = rr.astype(np.float32)
                    new_motion["oanim_q_deltas"] = qd.astype(np.float32)
                    state.project.save_shot_motion(shot_id, new_motion)
                    tracks["contacts"] = contacts
                    tracks["partner_change_boundaries"] = p_bounds
                    tracks["solver_metrics"] = solver_m
                    tracks["stabilizer_metrics"] = sm
                    state.project.save_shot_tracks(shot_id, tracks)
                    with state._lock:
                        state._pose_cache.pop((str(state.project.root), shot_id), None)
                    self._send_json({**sm, "contacts": len(contacts), "solver": solver_m})
                    return

                if path == "/api/rebuild":
                    if state.project is None:
                        self._send_json({"error": "Нет открытого проекта"}, 400)
                        return
                    out_dir = state.project.root / "staging_review"
                    res = build_staging_package(state.project, out_dir, mode="draft")
                    self._send_json(res)
                    return

                if path == "/api/install":
                    if state.project is None:
                        self._send_json({"error": "Нет открытого проекта"}, 400)
                        return
                    out_dir = state.project.root / "staging_review"
                    build_staging_package(state.project, out_dir, mode="draft")
                    res = install_video_pack(
                        out_dir,
                        payload["target_dir"],
                        pack_id=str(payload.get("pack_id") or state.project.root.name),
                        rebake_octk=True,
                        force=True,
                    )
                    self._send_json(res)
                    return

                self._send_json({"error": "not found"}, 404)
            except Exception as e:
                self._send_json({"error": str(e)}, 500)

    return ThreadingHTTPServer((host, port), Handler)


def serve_review_ui(
    project_dir: Optional[str | Path] = None,
    *,
    host: str = "127.0.0.1",
    port: int = 8765,
    open_browser: bool = True,
) -> None:
    srv = create_review_server(project_dir, host=host, port=port)
    url = f"http://{host}:{srv.server_address[1]}/"
    print(f"OStimGTA Video-Scene Studio: {url} (Ctrl+C to stop)")
    if open_browser:
        webbrowser.open(url)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        srv.server_close()
