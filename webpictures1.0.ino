#include <Arduino.h>
#include <Arduino_GFX_Library.h>
#include <WiFi.h>
#include <WebServer.h>
#include <WebSocketsServer.h>
#include <LittleFS.h>
#include <FS.h>
#include "esp_heap_caps.h"

// =====================================================
// ESP32-S3 N16R8 + ST7789 240x240
// 图片：HTTP 上传（LittleFS 存储）
// 视频：WebSocket 流式推帧（不占存储，时长由手机决定）
// =====================================================

#define TFT_SCK   12
#define TFT_MOSI  11
#define TFT_CS    10
#define TFT_DC     9
#define TFT_RST    8
#define TFT_BL     7

#define SCREEN_W 240
#define SCREEN_H 240
#define COLOR_BLACK 0x0000

const char* AP_SSID = "AnimePet";
const char* AP_PASSWORD = "12345678";

#define VIDEO_HEADER_SIZE 12
#define CHUNK_SIZE 8192           // 每片 8KB（WebSocket 单条消息安全上限）
#define WS_FRAME_BUF_SIZE 28800   // 120*120*2

// =====================================================
// 对象
// =====================================================

Arduino_DataBus *bus = new Arduino_ESP32SPI(
  TFT_DC, TFT_CS, TFT_SCK, TFT_MOSI, GFX_NOT_DEFINED
);

Arduino_GFX *gfx = new Arduino_ST7789(
  bus, TFT_RST, 0, true, SCREEN_W, SCREEN_H,
  0, 0, 0, 0
);

WebServer server(80);
WebSocketsServer webSocket(81);

// =====================================================
// 状态
// =====================================================

// 图片（存 LittleFS）
uint8_t*  imageBuffer     = nullptr;
size_t    imageSize       = 0;
uint16_t  imageW          = 0;
uint16_t  imageH          = 0;
size_t    imageFrameSize  = 0;
bool      imageLoaded     = false;

// 视频（WebSocket 流式）
uint16_t  wsVideoW        = 0;
uint16_t  wsVideoH        = 0;
uint8_t   wsVideoFps      = 0;
size_t    wsFrameSize     = 0;
uint8_t   wsFrameBuffer[WS_FRAME_BUF_SIZE];
bool      wsVideoActive   = false;

// 上传
bool      uploading       = false;
size_t    uploadReceived  = 0;
File      uploadFile;
bool      fsReady         = false;

uint16_t* screenBuffer    = nullptr;

// =====================================================
// 内存
// =====================================================

void* allocateMemory(size_t size) {
  void* p = nullptr;
  if (psramFound()) {
    p = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  }
  if (p == nullptr) p = malloc(size);
  return p;
}

// =====================================================
// 渲染到 240x240
// =====================================================

void renderFrameData(uint8_t* frameData, int srcW, int srcH) {
  if (!screenBuffer || !frameData) return;

  if (srcW == SCREEN_W && srcH == SCREEN_H) {
    for (int i = 0; i < SCREEN_W * SCREEN_H; i++) {
      screenBuffer[i] = frameData[i * 2] | (frameData[i * 2 + 1] << 8);
    }
  } else {
    int scaleX = SCREEN_W / srcW; if (scaleX < 1) scaleX = 1;
    int scaleY = SCREEN_H / srcH; if (scaleY < 1) scaleY = 1;

    for (int sy = 0; sy < srcH; sy++) {
      int dyStart = sy * scaleY;
      int dyEnd   = dyStart + scaleY;
      if (dyEnd > SCREEN_H) dyEnd = SCREEN_H;
      size_t srcRow = (size_t)sy * srcW * 2;

      for (int sx = 0; sx < srcW; sx++) {
        uint16_t c = frameData[srcRow + sx * 2]
                   | (frameData[srcRow + sx * 2 + 1] << 8);
        int dxStart = sx * scaleX;
        int dxEnd   = dxStart + scaleX;
        if (dxEnd > SCREEN_W) dxEnd = SCREEN_W;

        for (int dy = dyStart; dy < dyEnd; dy++) {
          int rowBase = dy * SCREEN_W;
          for (int dx = dxStart; dx < dxEnd; dx++) {
            screenBuffer[rowBase + dx] = c;
          }
        }
      }
    }
  }

  gfx->draw16bitRGBBitmap(0, 0, screenBuffer, SCREEN_W, SCREEN_H);
}

// =====================================================
// WebSocket 回调
// =====================================================

void webSocketEvent(uint8_t num, WStype_t type, uint8_t * payload, size_t length) {
  if (type == WStype_CONNECTED) {
    Serial.printf("[WS] client %u connected\n", num);
    return;
  }

  if (type == WStype_DISCONNECTED) {
    Serial.printf("[WS] client %u disconnected\n", num);
    return;
  }

  if (type != WStype_BIN || length < 2) return;

  uint8_t msgType = payload[0];

  // 视频头：type(1) + w(2) + h(2) + fps(1) + reserved(1) = 7 字节
  if (msgType == 0x01 && length == 7) {
    wsVideoW   = payload[1] | (payload[2] << 8);
    wsVideoH   = payload[3] | (payload[4] << 8);
    wsVideoFps = payload[5];
    wsFrameSize = (size_t)wsVideoW * wsVideoH * 2;

    if (wsFrameSize == 0 || wsFrameSize > WS_FRAME_BUF_SIZE) {
      Serial.printf("[WS] invalid frame size %u\n", (unsigned)wsFrameSize);
      wsVideoActive = false;
      return;
    }

    wsVideoActive = true;
    Serial.printf("[WS] header: %dx%d @ %d fps, frameSize=%u\n",
                  wsVideoW, wsVideoH, wsVideoFps, (unsigned)wsFrameSize);
    return;
  }

  // 帧分片：type(1) + chunkIdx(1) + data(N)
  if (msgType == 0x02 && length >= 3) {
    if (!wsVideoActive || wsFrameSize == 0) return;

    uint8_t chunkIdx = payload[1];
    size_t dataLen = length - 2;
    size_t offset = (size_t)chunkIdx * CHUNK_SIZE;

    if (offset + dataLen > wsFrameSize) {
      Serial.printf("[WS] chunk overflow\n");
      return;
    }

    memcpy(wsFrameBuffer + offset, payload + 2, dataLen);

    // 收到完整帧
    if (offset + dataLen == wsFrameSize) {
      renderFrameData(wsFrameBuffer, wsVideoW, wsVideoH);
    }
    return;
  }

  // 控制命令：type(1) + cmd(1)
  if (msgType == 0x03 && length >= 2) {
    uint8_t cmd = payload[1];
    if (cmd == 0x00) {
      // 停止
      wsVideoActive = false;
      wsFrameSize = 0;
      Serial.println("[WS] stop video");
    } else if (cmd == 0x01) {
      // 清屏
      gfx->fillScreen(COLOR_BLACK);
      Serial.println("[WS] clear screen");
    }
    return;
  }
}

// =====================================================
// 图片加载（LittleFS）
// =====================================================

bool parseVID1Header() {
  if (!imageBuffer || imageSize < VIDEO_HEADER_SIZE) return false;
  if (imageBuffer[0] != 'V' || imageBuffer[1] != 'I' ||
      imageBuffer[2] != 'D' || imageBuffer[3] != '1') return false;

  imageW = imageBuffer[4] | (imageBuffer[5] << 8);
  imageH = imageBuffer[6] | (imageBuffer[7] << 8);
  imageFrameSize = (size_t)imageW * imageH * 2;

  size_t expected = VIDEO_HEADER_SIZE + imageFrameSize;
  return expected == imageSize;
}

bool loadImageFromFS(const char* path) {
  if (imageBuffer) { free(imageBuffer); imageBuffer = nullptr; }

  File f = LittleFS.open(path, "r");
  if (!f) return false;

  size_t sz = f.size();
  if (sz < VIDEO_HEADER_SIZE || sz > 200 * 1024) {
    f.close();
    return false;
  }

  imageBuffer = (uint8_t*)allocateMemory(sz);
  if (!imageBuffer) { f.close(); return false; }

  size_t got = f.read(imageBuffer, sz);
  f.close();

  if (got != sz) {
    free(imageBuffer);
    imageBuffer = nullptr;
    return false;
  }

  imageSize = sz;

  if (!parseVID1Header()) {
    free(imageBuffer);
    imageBuffer = nullptr;
    return false;
  }

  return true;
}

// =====================================================
// 图片 HTTP 上传
// =====================================================

void handleImageUploadData() {
  HTTPUpload& upload = server.upload();

  if (upload.status == UPLOAD_FILE_START) {
    Serial.println("[IMG UP] start");

    uploading = false;
    uploadReceived = 0;

    if (uploadFile) uploadFile.close();

    if (!fsReady) {
      Serial.println("[IMG UP] FS not ready");
      return;
    }

    uploadFile = LittleFS.open("/image.tmp", "w");
    if (!uploadFile) {
      Serial.println("[IMG UP] open failed");
      return;
    }

    uploading = true;
  }
  else if (upload.status == UPLOAD_FILE_WRITE) {
    if (!uploading || !uploadFile) return;

    if (uploadReceived + upload.currentSize > 200 * 1024) {
      uploadFile.close();
      LittleFS.remove("/image.tmp");
      uploading = false;
      return;
    }

    size_t w = uploadFile.write(upload.buf, upload.currentSize);
    if (w != upload.currentSize) {
      uploadFile.close();
      LittleFS.remove("/image.tmp");
      uploading = false;
      return;
    }

    uploadReceived += w;
    yield();
  }
  else if (upload.status == UPLOAD_FILE_END) {
    Serial.printf("[IMG UP] end, received=%u\n", (unsigned)uploadReceived);

    if (uploadFile) uploadFile.close();

    if (!uploading) return;
    uploading = false;

    if (uploadReceived < VIDEO_HEADER_SIZE) {
      LittleFS.remove("/image.tmp");
      return;
    }

    if (loadImageFromFS("/image.tmp")) {
      imageLoaded = true;
      Serial.printf("[IMG UP] OK: %dx%d, %u bytes\n",
                    imageW, imageH, (unsigned)imageSize);

      // 显示图片
      uint8_t* frameData = imageBuffer + VIDEO_HEADER_SIZE;
      renderFrameData(frameData, imageW, imageH);
    } else {
      Serial.println("[IMG UP] parse failed");
      LittleFS.remove("/image.tmp");
    }
  }
}

// =====================================================
// 网页
// =====================================================

const char webpage[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html lang="zh-CN">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>AnimePet 图片/视频</title>
<style>
*{box-sizing:border-box}
body{margin:0;padding:18px;background:#10131b;color:#e9edf5;
     font-family:Arial,"Microsoft YaHei",sans-serif}
.container{max-width:640px;margin:auto}
h2{text-align:center;color:#a8c7ff}
.card{background:#1c2230;border-radius:14px;padding:16px;margin:14px 0}
h3{margin-top:0;color:#a8c7ff}
button{border:0;border-radius:9px;padding:12px 20px;margin:4px 0;
       color:#fff;background:#456fe8;font-size:15px;cursor:pointer;width:100%}
button:active{opacity:.7}
button:disabled{background:#555;cursor:not-allowed}
button.danger{background:#e84a4a}
input[type=file]{width:100%;padding:10px;margin:8px 0;border-radius:8px;
                 border:1px solid #39445b;background:#111722;color:#fff}
input[type=range]{width:100%;margin:8px 0}
.small{color:#aab4c5;font-size:13px;line-height:1.7}
#status{color:#8ee6b0;white-space:pre-wrap;word-break:break-all;
        padding:10px;background:#111722;border-radius:8px;min-height:64px;
        font-family:monospace;font-size:13px;line-height:1.6}
.bar{width:100%;height:18px;background:#111722;border-radius:9px;
     overflow:hidden;margin:10px 0}
.fill{height:100%;background:#456fe8;width:0%;transition:width .25s}
.row{display:flex;gap:8px}
.row button{flex:1}
</style>
</head>
<body>
<div class="container">
  <h2>AnimePet 图片 / 视频</h2>

  <div class="card">
    <h3>上传</h3>
    <p class="small">
      📷 图片：HTTP 上传，重启后保留<br>
      🎬 视频：WebSocket 流式推帧，<b>循环播放需保持页面打开</b><br>
      最长时长：<span id="durVal">30</span> 秒
    </p>
    <label>最长视频时长（秒）：</label>
    <input type="range" id="durInput" min="5" max="60" value="30"
           oninput="document.getElementById('durVal').innerText=this.value">
    <input type="file" id="mediaFile" accept="image/*,video/*">
    <button id="uploadBtn" onclick="handleUpload()">上传</button>
    <button class="danger" onclick="stopVideo()">停止视频</button>
    <div class="bar"><div class="fill" id="fill"></div></div>
    <div id="status">等待选择文件...</div>
  </div>

  <div class="card">
    <h3>说明</h3>
    <p class="small">
      • 图片走 HTTP 上传，会自动保存，重启后仍显示<br>
      • 视频通过 WebSocket 实时传输帧，ESP32 收到即显示<br>
      • 视频播放时手机页面要保持打开<br>
      • 长时间视频预处理需要时间（约 1 秒/秒）<br>
      • 若中途停止，ESP32 保持最后一帧画面
    </p>
  </div>
</div>

<script>
const TARGET      = 120;
const VIDEO_FPS   = 8;
const MAX_FRAMES  = 480;   // 60s * 8fps
const CHUNK       = 8192;

const $ = id => document.getElementById(id);
const setStatus = t => $('status').innerText = t;
const setFill   = p => $('fill').style.width = p + '%';

let currentWs = null;
let currentInterval = null;

// ============== WebSocket ==============
function openWs() {
  return new Promise((resolve, reject) => {
    const ws = new WebSocket('ws://' + location.hostname + ':81/');
    ws.binaryType = 'arraybuffer';

    ws.onopen = () => resolve(ws);
    ws.onerror = () => reject(new Error('WebSocket 连接失败'));
    ws.onclose = () => {
      if (currentInterval) { clearInterval(currentInterval); currentInterval = null; }
      if (currentWs === ws) currentWs = null;
    };
  });
}

// ============== 视频工具 ==============
function createRenderableVideo() {
  const v = document.createElement('video');
  v.muted = true;
  v.playsInline = true;
  v.preload = 'auto';
  v.style.cssText = [
    'position:fixed','left:0','top:0','width:2px','height:2px',
    'opacity:0.01','pointer-events:none','z-index:-9999'
  ].join(';');
  document.body.appendChild(v);
  return v;
}

function waitVideoReady(v) {
  return new Promise((resolve, reject) => {
    if (v.readyState >= 3) { resolve(); return; }
    const to = setTimeout(() => reject(new Error('视频加载超时')), 30000);
    const ok = () => {
      clearTimeout(to);
      v.oncanplaythrough = null; v.oncanplay = null; v.onerror = null;
      resolve();
    };
    v.oncanplaythrough = ok;
    v.oncanplay = () => setTimeout(ok, 300);
    v.onerror = () => {
      clearTimeout(to);
      reject(new Error('浏览器无法解码该视频，请用 H.264 MP4 或 WebM'));
    };
  });
}

async function getDuration(v) {
  if (isFinite(v.duration) && v.duration > 0) return v.duration;
  v.currentTime = 1e7;
  await new Promise(r => setTimeout(r, 300));
  v.currentTime = 0;
  await new Promise(r => setTimeout(r, 300));
  return (isFinite(v.duration) && v.duration > 0) ? v.duration : 10;
}

function seekAndWait(v, t, timeoutMs = 5000) {
  return new Promise(resolve => {
    let done = false;
    const finish = () => {
      if (done) return;
      done = true;
      v.onseeked = null;
      clearTimeout(timer);
      resolve();
    };
    const timer = setTimeout(finish, timeoutMs);
    const applySeek = () => { try { v.currentTime = t; } catch(e) { finish(); } };

    if (typeof v.requestVideoFrameCallback === 'function') {
      const handle = v.requestVideoFrameCallback(finish);
      v.onseeked = () => {
        try { v.cancelVideoFrameCallback(handle); } catch(e) {}
        v.requestVideoFrameCallback(finish);
      };
      applySeek();
    } else {
      v.onseeked = () => requestAnimationFrame(() => requestAnimationFrame(finish));
      applySeek();
    }
  });
}

async function grabFrameToCanvas(v, canvas, sx, sy, sw, sh) {
  const ctx = canvas.getContext('2d', { willReadFrequently: true });
  ctx.clearRect(0, 0, TARGET, TARGET);

  if (typeof createImageBitmap === 'function') {
    try {
      const bmp = await createImageBitmap(
        v, sx, sy, sw, sh,
        { resizeWidth: TARGET, resizeHeight: TARGET, resizeQuality: 'medium' }
      );
      ctx.drawImage(bmp, 0, 0, TARGET, TARGET);
      bmp.close();
      return ctx;
    } catch (e) {
      try {
        const bmp = await createImageBitmap(v, sx, sy, sw, sh);
        ctx.drawImage(bmp, 0, 0, TARGET, TARGET);
        bmp.close();
        return ctx;
      } catch (e2) {}
    }
  }

  ctx.drawImage(v, sx, sy, sw, sh, 0, 0, TARGET, TARGET);
  return ctx;
}

function extractRGB565(ctx) {
  const img = ctx.getImageData(0, 0, TARGET, TARGET);
  const d = img.data;
  const out = new Uint8Array(TARGET * TARGET * 2);
  let o = 0;
  for (let j = 0; j < TARGET * TARGET; j++) {
    const r = d[j*4], g = d[j*4+1], b = d[j*4+2];
    const c = ((r>>3)<<11) | ((g>>2)<<5) | (b>>3);
    out[o++] = c & 0xFF;
    out[o++] = (c >> 8) & 0xFF;
  }
  return out;
}

// ============== WebSocket 发送 ==============
function wsSendHeader(ws, w, h, fps) {
  const msg = new Uint8Array(7);
  msg[0] = 0x01;
  msg[1] = w & 0xFF;
  msg[2] = (w >> 8) & 0xFF;
  msg[3] = h & 0xFF;
  msg[4] = (h >> 8) & 0xFF;
  msg[5] = fps;
  msg[6] = 0;
  ws.send(msg);
}

function wsSendFrame(ws, frameBytes) {
  for (let i = 0; i < frameBytes.length; i += CHUNK) {
    const slice = frameBytes.slice(i, i + CHUNK);
    const msg = new Uint8Array(2 + slice.length);
    msg[0] = 0x02;
    msg[1] = i / CHUNK;
    msg.set(slice, 2);
    ws.send(msg);
  }
}

function wsSendControl(ws, cmd) {
  const msg = new Uint8Array(2);
  msg[0] = 0x03;
  msg[1] = cmd;
  ws.send(msg);
}

// ============== 图片（HTTP 上传） ==============
function convertImage(file) {
  return new Promise((resolve, reject) => {
    const img = new Image();
    const url = URL.createObjectURL(file);

    img.onload = () => {
      try {
        const vw = img.naturalWidth, vh = img.naturalHeight;
        let sx, sy, sw, sh;
        if (vw >= vh) { sh = vh; sw = vh; sx = (vw - sw) / 2; sy = 0; }
        else          { sw = vw; sh = vw; sx = 0; sy = (vh - sh) / 2; }

        const canvas = document.createElement('canvas');
        canvas.width = TARGET;
        canvas.height = TARGET;
        const ctx = canvas.getContext('2d', { willReadFrequently: true });
        ctx.clearRect(0, 0, TARGET, TARGET);
        ctx.drawImage(img, sx, sy, sw, sh, 0, 0, TARGET, TARGET);

        const frame = extractRGB565(ctx);

        // 打包 VID1（1 帧）
        const total = 12 + TARGET * TARGET * 2;
        const buffer = new ArrayBuffer(total);
        const view = new DataView(buffer);
        const bytes = new Uint8Array(buffer);
        bytes[0]=0x56; bytes[1]=0x49; bytes[2]=0x44; bytes[3]=0x31;
        view.setUint16(4, TARGET, true);
        view.setUint16(6, TARGET, true);
        view.setUint16(8, 1, true);
        bytes[10] = 1; bytes[11] = 0;
        bytes.set(frame, 12);

        URL.revokeObjectURL(url);
        resolve(new Blob([buffer], { type: 'application/octet-stream' }));
      } catch (e) {
        URL.revokeObjectURL(url);
        reject(e);
      }
    };
    img.onerror = () => {
      URL.revokeObjectURL(url);
      reject(new Error('浏览器无法解码该图片，请转 JPG/PNG'));
    };
    img.src = url;
  });
}

async function uploadImageHTTP(file) {
  setStatus('转换图片...');
  const blob = await convertImage(file);

  setStatus('上传图片（HTTP）...');
  const fd = new FormData();
  fd.append('file', blob, 'image.dat');
  const r = await fetch('/upload', { method: 'POST', body: fd });
  const t = await r.text();
  if (!r.ok) throw new Error(t || ('HTTP ' + r.status));
  setStatus('✓ 图片上传成功：' + t);
}

// ============== 视频（WebSocket 流式） ==============
async function uploadVideoWS(file) {
  // 停止现有视频
  stopVideo();

  const maxDuration = parseInt($('durInput').value, 10);
  const maxFrames = Math.min(maxDuration * VIDEO_FPS, MAX_FRAMES);

  const video = createRenderableVideo();
  const url = URL.createObjectURL(file);
  video.src = url;

  try {
    setStatus('正在加载视频...');
    await waitVideoReady(video);

    const rawDuration = await getDuration(video);
    const duration = Math.min(rawDuration, maxDuration);
    if (!isFinite(duration) || duration <= 0) throw new Error('无法读取视频时长');

    const frameCount = Math.max(1, Math.min(
      Math.round(duration * VIDEO_FPS), maxFrames
    ));

    setStatus('视频 ' + rawDuration.toFixed(1) + 's，需解码 ' + frameCount + ' 帧（约需 ' + Math.round(frameCount * 0.15) + 's）...');

    const vw = video.videoWidth, vh = video.videoHeight;
    let sx, sy, sw, sh;
    if (vw >= vh) { sh = vh; sw = vh; sx = (vw - sw) / 2; sy = 0; }
    else          { sw = vw; sh = vw; sx = 0; sy = (vh - sh) / 2; }

    const canvas = document.createElement('canvas');
    canvas.width = TARGET;
    canvas.height = TARGET;

    const frames = [];

    for (let i = 0; i < frameCount; i++) {
      const t = Math.min(i / VIDEO_FPS, Math.max(0, rawDuration - 0.05));

      if (i === 0 && Math.abs(video.currentTime) < 0.001 && video.readyState >= 2) {
        await new Promise(r => setTimeout(r, 50));
      } else {
        await seekAndWait(video, t);
      }
      await new Promise(r => setTimeout(r, 40));

      const ctx = await grabFrameToCanvas(video, canvas, sx, sy, sw, sh);
      frames.push(extractRGB565(ctx));

      setFill(Math.round(((i + 1) / frameCount) * 80));
      setStatus('解码 ' + (i + 1) + ' / ' + frameCount + ' 帧');
      await new Promise(r => setTimeout(r, 0));
    }

    // 清理 video
    URL.revokeObjectURL(url);
    try { video.pause(); video.removeAttribute('src'); video.load(); } catch(e) {}
    if (video.parentNode) video.parentNode.removeChild(video);

    setStatus('连接 WebSocket...');
    const ws = await openWs();
    currentWs = ws;

    wsSendHeader(ws, TARGET, TARGET, VIDEO_FPS);

    setStatus('开始循环推流（' + frames.length + ' 帧 @ ' + VIDEO_FPS + 'fps）...');
    setFill(100);

    let idx = 0;
    currentInterval = setInterval(() => {
      if (ws.readyState !== WebSocket.OPEN) {
        clearInterval(currentInterval);
        currentInterval = null;
        setStatus('WebSocket 断开');
        return;
      }
      wsSendFrame(ws, frames[idx]);
      idx = (idx + 1) % frames.length;
    }, 1000 / VIDEO_FPS);
  }
  catch (e) {
    URL.revokeObjectURL(url);
    try { video.pause(); video.removeAttribute('src'); video.load(); } catch(e2) {}
    if (video.parentNode) video.parentNode.removeChild(video);
    throw e;
  }
}

function stopVideo() {
  if (currentInterval) {
    clearInterval(currentInterval);
    currentInterval = null;
  }
  if (currentWs && currentWs.readyState === WebSocket.OPEN) {
    try { wsSendControl(currentWs, 0x00); } catch(e) {}
    currentWs.close();
    currentWs = null;
  }
  setStatus('视频已停止');
}

// ============== 主流程 ==============
async function handleUpload() {
  const file = $('mediaFile').files[0];
  if (!file) { setStatus('请先选择文件'); return; }

  const btn = $('uploadBtn');
  btn.disabled = true;
  setFill(0);

  try {
    const type = (file.type || '').toLowerCase();
    const name = (file.name || '').toLowerCase();
    const isImage = type.startsWith('image/') ||
      /\.(jpg|jpeg|png|webp|bmp|gif|avif)$/i.test(name);
    const isVideo = type.startsWith('video/') ||
      /\.(mp4|webm|m4v|mkv)$/i.test(name);

    if (isImage) {
      await uploadImageHTTP(file);
    } else if (isVideo) {
      await uploadVideoWS(file);
    } else {
      throw new Error('不支持的文件类型');
    }
  }
  catch (e) {
    setStatus('✗ 失败：' + (e.message || e));
    console.error(e);
  }
  finally {
    btn.disabled = false;
  }
}

window.addEventListener('beforeunload', () => {
  stopVideo();
});
</script>
</body>
</html>
)rawliteral";

// =====================================================
// 路由
// =====================================================

void initWebServer() {
  server.on("/", HTTP_GET, []() {
    server.send_P(200, "text/html; charset=utf-8", webpage);
  });

  server.on("/upload", HTTP_POST,
    []() {
      if (imageLoaded) {
        server.send(200, "text/plain", "图片已显示");
      } else {
        server.send(400, "text/plain", "上传失败");
      }
    },
    handleImageUploadData
  );

  server.onNotFound([]() {
    server.send(404, "text/plain", "Not Found");
  });

  server.begin();
  Serial.println("HTTP server started on :80");
}

// =====================================================
// setup
// =====================================================

void setup() {
  Serial.begin(115200);
  delay(1500);

  Serial.println();
  Serial.println("================================");
  Serial.println("   AnimePet 图片/视频播放器");
  Serial.println("================================");

  if (psramFound()) {
    Serial.printf("PSRAM: %u bytes\n", (unsigned)ESP.getPsramSize());
  } else {
    Serial.println("PSRAM: NOT FOUND!");
  }

  pinMode(TFT_BL, OUTPUT);
  digitalWrite(TFT_BL, HIGH);

  gfx->begin();
  gfx->fillScreen(COLOR_BLACK);
  gfx->setTextColor(0xFFFF);
  gfx->setTextSize(2);
  gfx->setCursor(35, 105);
  gfx->println("Media Player");
  gfx->setTextSize(1);
  gfx->setCursor(60, 135);
  gfx->println("Starting...");

  screenBuffer = (uint16_t*)allocateMemory(SCREEN_W * SCREEN_H * sizeof(uint16_t));
  if (!screenBuffer) {
    Serial.println("ERROR: screenBuffer alloc failed!");
    while (true) delay(1000);
  }

  fsReady = LittleFS.begin(true);
  if (fsReady) {
    Serial.printf("LittleFS: %u / %u KB used\n",
                  (unsigned)(LittleFS.usedBytes() / 1024),
                  (unsigned)(LittleFS.totalBytes() / 1024));
    if (LittleFS.exists("/image.tmp")) {
      if (loadImageFromFS("/image.tmp")) {
        imageLoaded = true;
        uint8_t* frameData = imageBuffer + VIDEO_HEADER_SIZE;
        renderFrameData(frameData, imageW, imageH);
        Serial.println("Saved image loaded");
      } else {
        LittleFS.remove("/image.tmp");
      }
    }
  }

  WiFi.persistent(false);
  WiFi.mode(WIFI_AP);
  WiFi.setSleep(false);
  delay(500);

  bool ok = WiFi.softAP(AP_SSID, AP_PASSWORD, 1, 0, 4);
  delay(1000);

  if (ok) {
    Serial.println();
    Serial.print("SSID     : "); Serial.println(AP_SSID);
    Serial.print("Password : "); Serial.println(AP_PASSWORD);
    Serial.print("URL      : http://"); Serial.println(WiFi.softAPIP());
  } else {
    Serial.println("WiFi AP 启动失败！");
  }

  if (ok && fsReady) initWebServer();

  if (ok) {
    webSocket.begin();
    webSocket.onEvent(webSocketEvent);
    Serial.println("WebSocket server started on :81");
  }

  Serial.println();
  Serial.println("Ready.");
  Serial.println("================================");
}

// =====================================================
// loop
// =====================================================

void loop() {
  if (WiFi.getMode() == WIFI_AP) {
    server.handleClient();
    webSocket.loop();
  }
  delay(1);
}