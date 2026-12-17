#!/usr/bin/env python3
"""HERO PingPong VR - overlay de placar/velocidade/RPM aplicado DEPOIS sobre a gravacao do Quest.

O jogo grava um registro de eventos com horario (hpp_events_*.jsonl) em
/sdcard/Android/data/com.heropingpong.vr/files. Este script:
  1. puxa do Quest (adb) as gravacoes de tela e os registros de eventos;
  2. alinha cada video pelo horario (nome do arquivo = inicio da gravacao);
  3. desenha um HUD fixo no topo (placar, km/h e RPM da ultima batida, recordes,
     Hero Time / Slow-mo e avisos como NET BURNED!) mantendo o audio original.

Uso rapido (Quest conectado por USB ou Wi-Fi):
    python scripts/overlay_recording.py                 # ultimo video gravado
    python scripts/overlay_recording.py --latest 3      # ultimos 3 videos
    python scripts/overlay_recording.py --video clip.mp4 --events pasta_logs   # offline
    python scripts/overlay_recording.py --offset 0.3    # HUD atrasado? adianta 0.3 s

Saida: recordings/overlay/<video>_hud.mp4
Requisitos: opencv-python, numpy, pillow, imageio-ffmpeg (pip install --user ...).
"""
from __future__ import annotations

import argparse
import bisect
import datetime as dt
import glob
import json
import os
import re
import shutil
import subprocess
import sys
from dataclasses import dataclass, field

import cv2
import numpy as np
from PIL import Image, ImageDraw, ImageFont

PACKAGE = "com.heropingpong.vr"
REMOTE_LOG_DIR = f"/sdcard/Android/data/{PACKAGE}/files"
REMOTE_VIDEO_DIRS = ["/sdcard/Oculus/VideoShots", "/sdcard/Movies"]
REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_RAW = os.path.join(REPO, "recordings", "raw")
DEFAULT_OUT = os.path.join(REPO, "recordings", "overlay")
NAME_TS = re.compile(r"(\d{8})-(\d{6})")

# Avisos do jogo que merecem destaque no centro do video (o resto e rotina: "READY TO SERVE" etc.)
HIGHLIGHT_WORDS = ("NET BURNED", "HERO", "SMASH", "TIME BREAK", "TIME FROZEN", "REWIND", "RECORDE",
                   "RECORD", "BREAK GLASS", "WAVE", "ACE", "WINS", "GAME", "SET", "MATCH POINT")

# ----------------------------------------------------------------------------------------------
# Eventos -> estado no tempo
# ----------------------------------------------------------------------------------------------


@dataclass
class HudState:
    mode: str = "MATCH"
    ps: int = 0
    as_: int = 0
    pset: int = 0
    aset: int = 0
    rally: int = 0
    best: int = 0
    top: float = 0.0
    wave: int = 1
    hits: int = 0
    att: int = 0
    shot_t: float = -1e9
    kmh: float = 0.0
    rpm: float = 0.0
    spin: str = "FLAT"
    serve: bool = False
    shot_hero: bool = False
    max_rpm: float = 0.0
    shots: int = 0
    hero: bool = False
    slowmo: bool = False
    paused: bool = False
    banner: str = ""
    banner_t: float = -1e9
    point_t: float = -1e9
    point_side: str = ""


@dataclass
class Timeline:
    times: list = field(default_factory=list)  # segundos (epoch)
    events: list = field(default_factory=list)
    tz: int = 0

    def state_at(self, t: float) -> HudState:
        s = HudState()
        idx = bisect.bisect_right(self.times, t)
        for ev in self.events[:idx]:
            apply_event(s, ev)
        return s


def apply_event(s: HudState, ev: dict) -> None:
    kind = ev.get("ev")
    t = ev["t"] / 1000.0
    if kind == "state":
        if (ev.get("ps", 0) > s.ps or ev.get("as", 0) > s.as_) and ev.get("mode") == s.mode:
            s.point_t = t
            s.point_side = "YOU" if ev.get("ps", 0) > s.ps else "AI"
        s.mode = ev.get("mode", s.mode)
        s.ps, s.as_ = int(ev.get("ps", 0)), int(ev.get("as", 0))
        s.pset, s.aset = int(ev.get("pset", 0)), int(ev.get("aset", 0))
        s.rally, s.best = int(ev.get("rally", 0)), int(ev.get("best", 0))
        s.top = max(s.top, float(ev.get("top", 0.0)))
        s.wave, s.hits, s.att = int(ev.get("wave", 1)), int(ev.get("hits", 0)), int(ev.get("att", 0))
    elif kind == "shot":
        s.shot_t = t
        s.kmh, s.rpm = float(ev.get("kmh", 0)), float(ev.get("rpm", 0))
        s.spin = ev.get("spin", "FLAT")
        s.serve = bool(ev.get("serve", 0))
        s.shot_hero = bool(ev.get("hero", 0))
        s.top = max(s.top, float(ev.get("top", s.kmh)))
        s.max_rpm = max(s.max_rpm, float(ev.get("maxrpm", s.rpm)))
        s.shots += 1
    elif kind == "hero":
        s.hero = bool(ev.get("on", 0))
    elif kind == "slowmo":
        s.slowmo = bool(ev.get("on", 0))
    elif kind == "pause":
        s.paused = bool(ev.get("on", 0))
    elif kind == "banner":
        text = str(ev.get("text", "")).strip()
        if text and any(w in text.upper() for w in HIGHLIGHT_WORDS) and text != s.banner:
            s.banner, s.banner_t = text, t
    elif kind == "rewind":
        s.banner, s.banner_t = "<< REWIND <<", t


def load_timeline(paths: list[str]) -> Timeline:
    evs = []
    tz = 0
    for p in paths:
        with open(p, encoding="utf-8", errors="replace") as f:
            for line in f:
                line = line.strip()
                if not line:
                    continue
                try:
                    ev = json.loads(line)
                except json.JSONDecodeError:
                    continue  # ultima linha truncada (app fechado no meio da escrita)
                if "t" not in ev:
                    continue
                if ev.get("ev") == "session":
                    tz = int(ev.get("tz", tz))
                evs.append(ev)
    evs.sort(key=lambda e: e["t"])
    tl = Timeline(times=[e["t"] / 1000.0 for e in evs], events=evs, tz=tz)
    return tl


class StateCursor:
    """Avanca o estado incrementalmente (videos longos sem reprocessar tudo a cada frame)."""

    def __init__(self, tl: Timeline, t0: float):
        self.tl = tl
        self.state = HudState()
        self.i = 0
        self.advance(t0)

    def advance(self, t: float) -> HudState:
        n = len(self.tl.events)
        while self.i < n and self.tl.times[self.i] <= t:
            apply_event(self.state, self.tl.events[self.i])
            self.i += 1
        return self.state


# ----------------------------------------------------------------------------------------------
# Desenho do HUD
# ----------------------------------------------------------------------------------------------


def find_font(names: list[str]) -> str | None:
    dirs = [os.path.join(os.environ.get("WINDIR", "C:/Windows"), "Fonts"), "/usr/share/fonts", "/Library/Fonts"]
    for n in names:
        for d in dirs:
            for p in glob.glob(os.path.join(d, "**", n), recursive=True):
                return p
    return None


class HudPainter:
    def __init__(self, width: int, height: int, layout: str = "auto"):
        self.w, self.h = width, height
        # "stack": tudo junto num bloco so (videos verticais/quadrados); "wide": 3 paineis espalhados (16:9)
        self.layout = layout if layout in ("stack", "wide") else ("stack" if height >= width * 0.9 else "wide")
        self.u = width / (1080.0 if self.layout == "stack" else 1920.0)  # unidade de escala
        bold = find_font(["bahnschrift.ttf", "segoeuib.ttf", "arialbd.ttf", "DejaVuSans-Bold.ttf"])
        heavy = find_font(["impact.ttf", "bahnschrift.ttf", "arialbd.ttf", "DejaVuSans-Bold.ttf"])
        self._font_paths = (bold, heavy)
        self._cache: dict = {}
        self.band_h = int(round((400 if self.layout == "stack" else 210) * self.u))

    def font(self, size: float, heavy: bool = False) -> ImageFont.FreeTypeFont:
        px = max(8, int(round(size * self.u)))
        key = (px, heavy)
        if key not in self._cache:
            path = self._font_paths[1 if heavy else 0]
            self._cache[key] = ImageFont.truetype(path, px) if path else ImageFont.load_default()
        return self._cache[key]

    def _text(self, d: ImageDraw.ImageDraw, xy, text, size, fill, anchor="mm", heavy=False, stroke=0):
        d.text(xy, text, font=self.font(size, heavy), fill=fill, anchor=anchor,
               stroke_width=int(round(stroke * self.u)), stroke_fill=(0, 0, 0, 220))

    def _panel(self, d, box, fill=(8, 12, 22, 190), outline=(60, 210, 255, 200), r=18, width=3):
        x0, y0, x1, y1 = [int(round(v * self.u)) for v in box]
        d.rounded_rectangle((x0, y0, x1, y1), radius=int(r * self.u), fill=fill, outline=outline,
                            width=max(1, int(width * self.u)))

    def draw(self, s: HudState, t: float) -> np.ndarray:
        """Retorna uma faixa RGBA (band_h x w) para compor no topo do frame."""
        if self.layout == "stack":
            return self.draw_stack(s, t)
        img = Image.new("RGBA", (self.w, self.band_h), (0, 0, 0, 0))
        d = ImageDraw.Draw(img)
        U = lambda v: v * self.u  # noqa: E731
        cx = 960

        # --- Placar central (estilo transmissao) ---
        pt_age = t - s.point_t
        flash = max(0.0, 1.0 - pt_age / 0.9) if pt_age >= 0 else 0.0
        self._panel(d, (cx - 250, 18, cx + 250, 128), outline=(60, 210, 255, 210))
        if s.mode == "MACHINE":
            left, right, mid = str(s.hits), str(s.att), "HITS / BALLS"
        elif s.mode == "BREAK GLASS":
            left, right, mid = f"W{s.wave}", str(s.hits), "WAVE / GLASS"
        else:
            left, right, mid = str(s.ps), str(s.as_), s.mode
        you_col = (255, 255, 255, 255)
        ai_col = (255, 90, 90, 255)
        if flash > 0 and s.point_side == "YOU":
            you_col = (255, 215, 60, 255)
        if flash > 0 and s.point_side == "AI":
            ai_col = (255, 40, 40, 255)
        self._text(d, (U(cx - 175), U(58)), "YOU", 30, (180, 225, 255, 255))
        self._text(d, (U(cx + 175), U(58)), "AI", 30, (255, 160, 160, 255))
        pop = 1.0 + 0.35 * flash
        self._text(d, (U(cx - 70), U(72)), left, 64 * pop, you_col, heavy=True, stroke=2)
        self._text(d, (U(cx), U(72)), "-", 48, (200, 210, 230, 255), heavy=True)
        self._text(d, (U(cx + 70), U(72)), right, 64 * pop, ai_col, heavy=True, stroke=2)
        sub = mid
        if s.mode == "MATCH":
            sub = f"SETS {s.pset}-{s.aset}"
        self._text(d, (U(cx - 175), U(100)), f"RALLY {s.rally}", 20, (160, 190, 220, 255))
        self._text(d, (U(cx + 175), U(100)), sub, 20, (160, 190, 220, 255))
        self._text(d, (U(cx), U(146)), mid if s.mode == "MATCH" else "", 18, (150, 170, 200, 230))

        # --- Ultima batida (direita) ---
        age = t - s.shot_t
        if s.shots > 0:
            hot = s.shot_hero
            rec = s.kmh >= s.top - 0.05 and s.kmh > 1.0
            pop = 1.0 + 0.28 * max(0.0, 1.0 - age / 0.35) if age >= 0 else 1.0
            outline = (255, 120, 30, 230) if hot else ((255, 200, 50, 230) if rec else (60, 210, 255, 200))
            self._panel(d, (1460, 18, 1890, 150), outline=outline)
            kmh_col = (255, 170, 60, 255) if hot else ((255, 215, 60, 255) if rec else (255, 255, 255, 255))
            self._text(d, (U(1675), U(66)), f"{int(round(s.kmh))} KM/H", 54 * pop, kmh_col, heavy=True, stroke=2)
            self._text(d, (U(1675), U(112)), f"{int(round(s.rpm))} RPM  {s.spin}", 28,
                       (110, 230, 255, 255))
            tag = "SERVE" if s.serve else ("NEW RECORD!" if rec and age < 2.5 else "LAST SHOT")
            self._text(d, (U(1675), U(138)), tag, 18, (170, 190, 215, 255))

        # --- Recordes + poderes (esquerda) ---
        self._panel(d, (30, 18, 460, 150))
        self._text(d, (U(245), U(52)), f"TOP {int(round(s.top))} KM/H", 34, (255, 215, 60, 255), heavy=True)
        self._text(d, (U(245), U(92)), f"MAX SPIN {int(round(s.max_rpm))} RPM", 24, (220, 230, 245, 255))
        badges = []
        if s.hero:
            badges.append(("HERO TIME", (255, 60, 50, 235)))
        if s.slowmo:
            badges.append(("SLOW-MO", (40, 200, 240, 235)))
        if s.paused:
            badges.append(("PAUSED", (120, 120, 140, 235)))
        bx = 245 - (len(badges) - 1) * 70
        for label, col in badges:
            x0 = bx - 66
            d.rounded_rectangle((U(x0), U(114), U(x0 + 132), U(142)), radius=int(U(10)), fill=col)
            self._text(d, (U(bx), U(128)), label, 17, (255, 255, 255, 255))
            bx += 140
        if not badges:
            self._text(d, (U(245), U(128)), f"BEST RALLY {s.best}", 18, (160, 190, 220, 255))

        # --- Aviso de destaque (centro, abaixo do placar) ---
        b_age = t - s.banner_t
        if s.banner and 0 <= b_age < 1.8:
            a = 1.0 if b_age < 1.3 else max(0.0, 1.0 - (b_age - 1.3) / 0.5)
            grow = 1.0 + 0.25 * max(0.0, 1.0 - b_age / 0.25)
            up = s.banner.upper()
            col = (255, 110, 30) if ("NET" in up or "HERO" in up or "SMASH" in up) else \
                  ((90, 230, 255) if ("REWIND" in up or "TIME" in up) else (255, 225, 80))
            self._text(d, (U(cx), U(178)), s.banner, 40 * grow, col + (int(255 * a),), heavy=True, stroke=3)
        return np.asarray(img)


def _score_texts(s: HudState) -> tuple[str, str, str]:
    if s.mode == "MACHINE":
        return str(s.hits), str(s.att), "HITS / BALLS"
    if s.mode == "BREAK GLASS":
        return f"W{s.wave}", str(s.hits), "WAVE / GLASS"
    return str(s.ps), str(s.as_), s.mode


def _draw_stack(self: "HudPainter", s: HudState, t: float) -> np.ndarray:
    """Layout VERTICAL: placar, ultima batida e recordes juntos num unico bloco no topo."""
    img = Image.new("RGBA", (self.w, self.band_h), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    U = lambda v: v * self.u  # noqa: E731
    cx = 540
    age = t - s.shot_t
    hot = s.shots > 0 and s.shot_hero
    rec = s.shots > 0 and s.kmh >= s.top - 0.05 and s.kmh > 1.0
    outline = (255, 120, 30, 230) if (hot and 0 <= age < 3) else (60, 210, 255, 210)
    self._panel(d, (70, 24, 1010, 318), outline=outline, r=26)
    # Linha 1: placar
    pt_age = t - s.point_t
    flash = max(0.0, 1.0 - pt_age / 0.9) if pt_age >= 0 else 0.0
    left, right, mid = _score_texts(s)
    you_col = (255, 215, 60, 255) if (flash > 0 and s.point_side == "YOU") else (255, 255, 255, 255)
    ai_col = (255, 40, 40, 255) if (flash > 0 and s.point_side == "AI") else (255, 90, 90, 255)
    self._text(d, (U(cx - 300), U(70)), "YOU", 36, (180, 225, 255, 255))
    self._text(d, (U(cx + 300), U(70)), "AI", 36, (255, 160, 160, 255))
    pop = 1.0 + 0.35 * flash
    self._text(d, (U(cx - 95), U(88)), left, 84 * pop, you_col, heavy=True, stroke=2)
    self._text(d, (U(cx), U(88)), "-", 60, (200, 210, 230, 255), heavy=True)
    self._text(d, (U(cx + 95), U(88)), right, 84 * pop, ai_col, heavy=True, stroke=2)
    sub = f"SETS {s.pset}-{s.aset}" if s.mode == "MATCH" else mid
    if s.rally > 0:
        self._text(d, (U(cx - 300), U(112)), f"RALLY {s.rally}", 24, (160, 190, 220, 255))
    self._text(d, (U(cx + 300), U(112)), sub, 24, (160, 190, 220, 255))
    d.line((U(110), U(150), U(970), U(150)), fill=(60, 90, 130, 200), width=max(1, int(U(2))))
    # Linha 2: ultima batida (esquerda) | recordes (direita)
    if s.shots > 0:
        pop = 1.0 + 0.28 * max(0.0, 1.0 - age / 0.35) if age >= 0 else 1.0
        kmh_col = (255, 170, 60, 255) if hot else ((255, 215, 60, 255) if rec else (255, 255, 255, 255))
        self._text(d, (U(310), U(200)), f"{int(round(s.kmh))} KM/H", 64 * pop, kmh_col, heavy=True, stroke=2)
        self._text(d, (U(310), U(250)), f"{int(round(s.rpm))} RPM  {s.spin}", 30, (110, 230, 255, 255))
        tag = "SERVE" if s.serve else ("NEW RECORD!" if rec and age < 2.5 else "LAST SHOT")
        self._text(d, (U(310), U(284)), tag, 21, (170, 190, 215, 255))
    else:
        self._text(d, (U(310), U(220)), "-- KM/H", 56, (150, 160, 180, 255), heavy=True)
    d.line((U(560), U(168), U(560), U(300)), fill=(60, 90, 130, 200), width=max(1, int(U(2))))
    self._text(d, (U(785), U(192)), f"TOP {int(round(s.top))} KM/H", 38, (255, 215, 60, 255), heavy=True)
    self._text(d, (U(785), U(234)), f"MAX {int(round(s.max_rpm))} RPM", 27, (220, 230, 245, 255))
    badges = []
    if s.hero:
        badges.append(("HERO TIME", (255, 60, 50, 235)))
    if s.slowmo:
        badges.append(("SLOW-MO", (40, 200, 240, 235)))
    if s.paused:
        badges.append(("PAUSED", (120, 120, 140, 235)))
    if badges:
        bx = 785 - (len(badges) - 1) * 72
        for label, col in badges:
            d.rounded_rectangle((U(bx - 68), U(264), U(bx + 68), U(296)), radius=int(U(10)), fill=col)
            self._text(d, (U(bx), U(280)), label, 19, (255, 255, 255, 255))
            bx += 144
    elif s.best > 0:
        self._text(d, (U(785), U(280)), f"BEST RALLY {s.best}", 21, (160, 190, 220, 255))
    # Aviso de destaque logo abaixo do bloco
    b_age = t - s.banner_t
    if s.banner and 0 <= b_age < 1.8:
        a = 1.0 if b_age < 1.3 else max(0.0, 1.0 - (b_age - 1.3) / 0.5)
        grow = 1.0 + 0.25 * max(0.0, 1.0 - b_age / 0.25)
        up = s.banner.upper()
        col = (255, 110, 30) if ("NET" in up or "HERO" in up or "SMASH" in up) else \
              ((90, 230, 255) if ("REWIND" in up or "TIME" in up) else (255, 225, 80))
        self._text(d, (U(cx), U(360)), s.banner, 54 * grow, col + (int(255 * a),), heavy=True, stroke=3)
    return np.asarray(img)


HudPainter.draw_stack = _draw_stack


def composite(frame_bgr: np.ndarray, band_rgba: np.ndarray) -> None:
    h = min(band_rgba.shape[0], frame_bgr.shape[0])
    w = min(band_rgba.shape[1], frame_bgr.shape[1])
    band = band_rgba[:h, :w]
    alpha = band[:, :, 3:4].astype(np.float32) / 255.0
    if not alpha.any():
        return
    rgb = band[:, :, 2::-1].astype(np.float32)  # RGBA -> BGR
    roi = frame_bgr[:h, :w].astype(np.float32)
    frame_bgr[:h, :w] = (rgb * alpha + roi * (1.0 - alpha)).astype(np.uint8)


# ----------------------------------------------------------------------------------------------
# Video
# ----------------------------------------------------------------------------------------------


def ffmpeg_exe() -> str | None:
    exe = shutil.which("ffmpeg")
    if exe:
        return exe
    try:
        import imageio_ffmpeg  # type: ignore
        return imageio_ffmpeg.get_ffmpeg_exe()
    except Exception:  # noqa: BLE001
        return None


def video_start_epoch(path: str, tz_offset: int) -> float | None:
    m = NAME_TS.search(os.path.basename(path))
    if not m:
        return None
    local = dt.datetime.strptime(m.group(1) + m.group(2), "%Y%m%d%H%M%S")
    return (local - dt.datetime(1970, 1, 1)).total_seconds() - tz_offset


def render(video: str, tl: Timeline, out_path: str, offset: float, start_override: float | None,
           layout: str = "auto") -> bool:
    start = start_override if start_override is not None else video_start_epoch(video, tl.tz)
    if start is None:
        print(f"  ! sem horario no nome de {os.path.basename(video)} (use --start)")
        return False
    cap = cv2.VideoCapture(video)
    if not cap.isOpened():
        print(f"  ! nao abriu {video}")
        return False
    w = int(cap.get(cv2.CAP_PROP_FRAME_WIDTH))
    h = int(cap.get(cv2.CAP_PROP_FRAME_HEIGHT))
    fps = cap.get(cv2.CAP_PROP_FPS) or 30.0
    nframes = int(cap.get(cv2.CAP_PROP_FRAME_COUNT) or 0)
    dur = nframes / fps if fps > 0 else 0
    t_first, t_last = start + offset, start + offset + dur
    covered = [x for x in tl.times if t_first - 5 <= x <= t_last]
    print(f"  {os.path.basename(video)}: {w}x{h} @ {fps:.1f}fps, {dur:.1f}s, "
          f"{len(covered)} eventos no periodo")
    if not covered and not any(x <= t_first for x in tl.times):
        print("  ! nenhum evento do jogo cobre este video (gravado antes da atualizacao? relogio?)")
        cap.release()
        return False

    painter = HudPainter(w, h, layout)
    print(f"  layout: {'vertical (tudo junto)' if painter.layout == 'stack' else 'horizontal'}")
    cursor = StateCursor(tl, t_first)
    ff = ffmpeg_exe()
    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    proc = None
    writer = None
    if ff:
        cmd = [ff, "-y", "-loglevel", "error",
               "-f", "rawvideo", "-pix_fmt", "bgr24", "-s", f"{w}x{h}", "-r", f"{fps:.5f}", "-i", "-",
               "-i", video, "-map", "0:v:0", "-map", "1:a?",
               "-c:v", "libx264", "-preset", "veryfast", "-crf", "18", "-pix_fmt", "yuv420p",
               "-c:a", "copy", "-shortest", out_path]
        proc = subprocess.Popen(cmd, stdin=subprocess.PIPE)
    else:
        print("  ! ffmpeg nao encontrado: saida sem audio (pip install --user imageio-ffmpeg)")
        writer = cv2.VideoWriter(out_path, cv2.VideoWriter_fourcc(*"mp4v"), fps, (w, h))

    last_key = None
    band = None
    i = 0
    while True:
        ok, frame = cap.read()
        if not ok:
            break
        pos_ms = cap.get(cv2.CAP_PROP_POS_MSEC)
        tv = pos_ms / 1000.0 if pos_ms and pos_ms > 0 else i / fps
        t = start + offset + tv
        s = cursor.advance(t)
        # Re-desenha so quando algo muda ou ha animacao em curso
        animating = (0 <= t - s.shot_t < 0.4) or (0 <= t - s.banner_t < 1.9) or (0 <= t - s.point_t < 1.0)
        key = (s.mode, s.ps, s.as_, s.pset, s.aset, s.rally, s.best, round(s.top), s.wave, s.hits, s.att,
               s.shots, s.hero, s.slowmo, s.paused, s.banner, round(s.max_rpm),
               round(t, 2) if animating else None,
               (t - s.shot_t) < 2.5)
        if key != last_key:
            band = painter.draw(s, t)
            last_key = key
        composite(frame, band)
        if proc:
            proc.stdin.write(frame.tobytes())
        else:
            writer.write(frame)
        i += 1
        if i % 300 == 0:
            print(f"    {i}/{nframes} frames", end="\r")
    cap.release()
    if proc:
        proc.stdin.close()
        proc.wait()
        if proc.returncode != 0:
            print(f"  ! ffmpeg falhou ({proc.returncode})")
            return False
    else:
        writer.release()
    print(f"  -> {out_path}                 ")
    return True


# ----------------------------------------------------------------------------------------------
# ADB
# ----------------------------------------------------------------------------------------------


def adb(args: list[str], serial: str | None, capture=True) -> str:
    cmd = ["adb"] + (["-s", serial] if serial else []) + args
    env = dict(os.environ, MSYS_NO_PATHCONV="1")
    r = subprocess.run(cmd, capture_output=capture, text=True, env=env)
    if r.returncode != 0:
        raise RuntimeError(f"adb {' '.join(args)}: {(r.stderr or r.stdout).strip()}")
    return r.stdout or ""


def pick_device(serial: str | None) -> str | None:
    """Escolhe o Quest automaticamente (o mesmo headset pode aparecer por USB e por Wi-Fi)."""
    if serial:
        return serial
    out = adb(["devices"], None)
    devs = [l.split()[0] for l in out.splitlines()[1:] if l.strip().endswith("device")]
    if not devs:
        raise RuntimeError("nenhum Quest conectado (cabo USB ou Wi-Fi ADB)")
    usb = [d for d in devs if ":" not in d]
    return (usb or devs)[0]


def pull_from_quest(serial: str | None, raw_dir: str, latest: int) -> tuple[list[str], list[str]]:
    serial = pick_device(serial)
    print(f"  Quest: {serial}")
    os.makedirs(raw_dir, exist_ok=True)
    log_dir = os.path.join(raw_dir, "events")
    os.makedirs(log_dir, exist_ok=True)
    logs = [l.strip() for l in adb(["shell", f"ls {REMOTE_LOG_DIR}/hpp_events_*.jsonl 2>/dev/null; true"],
                                    serial).splitlines() if l.strip().endswith(".jsonl")]
    local_logs = []
    for l in logs:
        dst = os.path.join(log_dir, os.path.basename(l))
        adb(["pull", l, dst], serial)
        local_logs.append(dst)
    vids = []
    for d in REMOTE_VIDEO_DIRS:
        out = adb(["shell", f"ls {d}/*.mp4 2>/dev/null; true"], serial)
        vids += [v.strip() for v in out.splitlines() if v.strip().endswith(".mp4")]
    vids = [v for v in vids if NAME_TS.search(os.path.basename(v))]
    vids.sort(key=lambda v: NAME_TS.search(os.path.basename(v)).group(0))
    local_vids = []
    for v in vids[-latest:]:
        dst = os.path.join(raw_dir, os.path.basename(v))
        if not os.path.exists(dst):
            print(f"  baixando {os.path.basename(v)} ...")
            adb(["pull", v, dst], serial)
        local_vids.append(dst)
    return local_vids, local_logs


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--video", nargs="*", help="video(s) locais (pula o download do Quest)")
    ap.add_argument("--events", help="pasta ou arquivo .jsonl de eventos (padrao: recordings/raw/events)")
    ap.add_argument("--latest", type=int, default=1, help="quantos videos mais recentes baixar do Quest")
    ap.add_argument("--offset", type=float, default=0.0,
                    help="ajuste fino em segundos (positivo = HUD mostra eventos mais cedo)")
    ap.add_argument("--start", type=float, help="forca o inicio do video (epoch em segundos)")
    ap.add_argument("--serial", help="serial do adb (se houver mais de um dispositivo)")
    ap.add_argument("--layout", choices=["auto", "stack", "wide"], default="auto",
                    help="stack = tudo junto no topo (padrao p/ video vertical); wide = 3 paineis (16:9)")
    ap.add_argument("--raw-dir", default=DEFAULT_RAW)
    ap.add_argument("--out-dir", default=DEFAULT_OUT)
    a = ap.parse_args()

    if a.video:
        videos = a.video
        logs: list[str] = []
    else:
        print("Baixando do Quest ...")
        try:
            videos, logs = pull_from_quest(a.serial, a.raw_dir, max(1, a.latest))
        except (RuntimeError, FileNotFoundError) as e:
            print(f"Falha no adb: {e}")
            return 2
    ev_src = a.events or os.path.join(a.raw_dir, "events")
    if os.path.isdir(ev_src):
        logs = sorted(set(logs) | set(glob.glob(os.path.join(ev_src, "hpp_events_*.jsonl"))))
    elif os.path.isfile(ev_src):
        logs = [ev_src]
    if not logs:
        print("Nenhum registro de eventos encontrado (hpp_events_*.jsonl).")
        return 3
    if not videos:
        print("Nenhum video encontrado.")
        return 3
    tl = load_timeline(logs)
    print(f"{len(tl.events)} eventos de {len(logs)} sessao(oes)")
    ok_all = True
    for v in videos:
        base = os.path.splitext(os.path.basename(v))[0]
        ok_all &= render(v, tl, os.path.join(a.out_dir, base + "_hud.mp4"), a.offset, a.start, a.layout)
    return 0 if ok_all else 1


if __name__ == "__main__":
    sys.exit(main())
