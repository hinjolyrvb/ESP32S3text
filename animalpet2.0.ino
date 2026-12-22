/*
  =====================================================
  AnimePet 动态桌宠系统
  ESP32-S3 N16R8 + ST7789 240x240
  ESP32 Arduino Core 3.3.10-cn

  功能：
  1. 手机 WiFi 网页控制
  2. JPG / JPEG / PNG / WebP 自动转换
  3. GIF 自动拆帧
  4. Sprite Sheet 自动切帧
  5. PNG 动画播放
  6. 自动呼吸、轻微晃动
  7. 眨眼动作（需要素材闭眼帧）
  8. 人物位置和大小调整
  9. LittleFS 保存动画
  10. Preferences 保存设置

  屏幕引脚：
  SCLK 12
  MOSI 11
  CS   10
  DC    9
  RST   8
  BL    7
  =====================================================
*/

#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <Preferences.h>
#include <LittleFS.h>
#include <FS.h>
#include <Arduino_GFX_Library.h>
#include <PNGdec.h>
#include <math.h>
#include "esp_heap_caps.h"

// =====================================================
// 1. 屏幕配置
// =====================================================

#define SCREEN_W 240
#define SCREEN_H 240

#define TFT_SCLK 12
#define TFT_MOSI 11
#define TFT_CS   10
#define TFT_DC    9
#define TFT_RST   8
#define TFT_BL    7

#define BLACK 0x0000
#define WHITE 0xFFFF

Arduino_DataBus *bus = new Arduino_ESP32SPI(
  TFT_DC, TFT_CS, TFT_SCLK, TFT_MOSI, GFX_NOT_DEFINED
);

Arduino_GFX *gfx = new Arduino_ST7789(
  bus, TFT_RST, 0, true,
  SCREEN_W, SCREEN_H,
  0, 0, 0, 0
);

// =====================================================
// 2. WiFi
// =====================================================

const char *AP_SSID = "AnimePet";
const char *AP_PASS = "12345678";

WebServer server(80);
Preferences prefs;

// =====================================================
// 3. PNG
// =====================================================

PNG png;

// 与 240x240 屏幕一致。同时也避开 PNGdec 1.1.6 在 RGBA 宽度 317~320 时
// 两行行缓冲对齐后越界写入 ucFileBuf 的问题，并大幅减少每帧 PNG 体积。
#define MAX_PNG_W 240
#define MAX_PNG_H 240

#define MAX_FRAMES 24
#define MAX_FRAME_BYTES (300UL * 1024UL)

static uint16_t lineBuffer[MAX_PNG_W];

File uploadFile;
bool uploadOK = false;
bool uploadActive = false;
size_t uploadBytes = 0;
int uploadingIndex = -1;
String uploadError;

// =====================================================
// 4. 动画和人物设置
// =====================================================

int frameCount = 0;
int currentFrame = 0;

int petX = 0;
int petY = 0;
int petScale = 100;

int frameDelay = 140;

bool displayReady = false;
bool storageReady = false;

bool animationEnabled = true;
bool autoMotion = true;

// 上传动画期间暂停屏幕刷新，避免 PNG 解码/逐像素绘制长期占用 CPU
// 导致 WebServer 来不及响应，从而上传超时。
bool uploadSession = false;
unsigned long lastUploadActivity = 0;

unsigned long lastFrameTime = 0;
unsigned long lastMotionTime = 0;

float breathing = 0;
float sway = 0;

int drawX = 0;
int drawY = 0;
int drawScale = 100;

// =====================================================
// 帧缓存（放在 PSRAM 里）
// 解码一次 PNG 后保存为 RGB565，后续帧直接复用，不再每帧读文件 + PNG 解码。
// =====================================================

struct FrameCache {
  uint16_t *pixels = nullptr;
  uint16_t width = 0;
  uint16_t height = 0;
  bool loaded = false;
};

FrameCache frameCache[MAX_FRAMES];
uint16_t *screenBuffer = nullptr;
bool frameCacheEnabled = false;

// PNG 解码器写缓存时使用的临时指针/尺寸
uint16_t *cacheDecodeTarget = nullptr;
int cacheDecodeWidth = 0;
int cacheDecodeHeight = 0;

// =====================================================
// 5. 文件名
// =====================================================

String framePath(int index) {
  char name[24];
  snprintf(name, sizeof(name), "/f%03d.png", index);
  return String(name);
}

String newPath(int index) {
  char name[24];
  snprintf(name, sizeof(name), "/n%03d.png", index);
  return String(name);
}

String backupPath(int index) {
  char name[24];
  snprintf(name, sizeof(name), "/b%03d.png", index);
  return String(name);
}

// =====================================================
// 6. PNG 文件读取回调
// =====================================================

void *pngOpenFile(const char *filename, int32_t *size) {
  File *f = new File(LittleFS.open(filename, "r"));

  if (!(*f)) {
    delete f;
    return nullptr;
  }

  *size = f->size();
  return f;
}

void pngCloseFile(void *handle) {
  if (!handle) return;

  File *f = (File *)handle;

  if (*f) {
    f->close();
  }

  delete f;
}

int32_t pngReadFile(
  PNGFILE *handle,
  uint8_t *buffer,
  int32_t length
) {
  if (!handle || !handle->fHandle) return 0;

  File *f = (File *)handle->fHandle;
  return f->read(buffer, length);
}

int32_t pngSeekFile(
  PNGFILE *handle,
  int32_t position
) {
  if (!handle || !handle->fHandle) return 0;

  File *f = (File *)handle->fHandle;
  return f->seek(position);
}

// =====================================================
// 7. PNG 验证回调
// =====================================================

int pngCheckDraw(PNGDRAW *pDraw) {
  return 1;
}

bool validatePNG(const char *path) {
  int result = png.open(
    path,
    pngOpenFile,
    pngCloseFile,
    pngReadFile,
    pngSeekFile,
    pngCheckDraw
  );

  if (result != PNG_SUCCESS) {
    Serial.printf("PNG open failed: %d\n", result);
    png.close();
    return false;
  }

  int w = png.getWidth();
  int h = png.getHeight();

  bool valid = (
    w > 0 &&
    h > 0 &&
    w <= MAX_PNG_W &&
    h <= MAX_PNG_H
  );

  if (valid) {
    result = png.decode(nullptr, 0);
    valid = (result == PNG_SUCCESS);
  }

  png.close();

  if (!valid) {
    Serial.println("PNG validation failed");
  }

  return valid;
}

// =====================================================
// 8. PNG 绘制回调
// =====================================================

int pngDraw(PNGDRAW *pDraw) {

  if (pDraw->iWidth <= 0 ||
      pDraw->iWidth > MAX_PNG_W) {
    return 1;
  }

  // 透明像素与纯黑背景混合
  png.getLineAsRGB565(
    pDraw,
    lineBuffer,
    PNG_RGB565_LITTLE_ENDIAN,
    0x00000000
  );

  int sourceY = pDraw->y;

  int y0 = (sourceY * drawScale) / 100;
  int y1 = ((sourceY + 1) * drawScale) / 100;

  if (y1 <= y0) return 1;

  for (int sx = 0; sx < pDraw->iWidth; sx++) {

    int x0 = (sx * drawScale) / 100;
    int x1 = ((sx + 1) * drawScale) / 100;

    if (x1 <= x0) continue;

    int px0 = drawX + x0;
    int px1 = drawX + x1;

    int py0 = drawY + y0;
    int py1 = drawY + y1;

    if (px1 <= 0 || px0 >= SCREEN_W) continue;
    if (py1 <= 0 || py0 >= SCREEN_H) continue;

    if (px0 < 0) px0 = 0;
    if (px1 > SCREEN_W) px1 = SCREEN_W;

    if (py0 < 0) py0 = 0;
    if (py1 > SCREEN_H) py1 = SCREEN_H;

    uint16_t color = lineBuffer[sx];

    for (int yy = py0; yy < py1; yy++) {
      gfx->drawFastHLine(
        px0,
        yy,
        px1 - px0,
        color
      );
    }
  }

  return 1;
}

// =====================================================
// 8b. PNG 解码到帧缓存的回调
// =====================================================

int pngCacheDraw(PNGDRAW *pDraw) {
  if (!cacheDecodeTarget) return 0;

  if (pDraw->iWidth <= 0 ||
      pDraw->iWidth > MAX_PNG_W ||
      pDraw->iWidth != cacheDecodeWidth) {
    return 0;
  }

  if (pDraw->y < 0 || pDraw->y >= cacheDecodeHeight) {
    return 0;
  }

  // 与黑色背景混合，得到可以直接覆盖到黑色屏幕缓冲区的 RGB565
  png.getLineAsRGB565(
    pDraw,
    lineBuffer,
    PNG_RGB565_LITTLE_ENDIAN,
    0x00000000
  );

  memcpy(
    cacheDecodeTarget + (size_t)pDraw->y * cacheDecodeWidth,
    lineBuffer,
    (size_t)cacheDecodeWidth * sizeof(uint16_t)
  );

  return 1;
}

// =====================================================
// 8c. 帧缓存管理
// =====================================================

void releaseFrameCache() {
  for (int i = 0; i < MAX_FRAMES; ++i) {
    if (frameCache[i].pixels) {
      heap_caps_free(frameCache[i].pixels);
      frameCache[i].pixels = nullptr;
    }
    frameCache[i].width = 0;
    frameCache[i].height = 0;
    frameCache[i].loaded = false;
  }
}

bool initFrameCache() {
  if (!psramFound()) {
    Serial.println("PSRAM not found. Frame cache disabled.");
    Serial.println("Select Tools > PSRAM > OPI PSRAM, then upload again.");
    return false;
  }

  size_t bytes = (size_t)SCREEN_W * SCREEN_H * sizeof(uint16_t);
  screenBuffer = (uint16_t*)heap_caps_malloc(
    bytes,
    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
  );

  if (!screenBuffer) {
    Serial.println("PSRAM screen buffer allocation failed.");
    return false;
  }

  Serial.printf(
    "Frame cache enabled, PSRAM: %u bytes\n",
    (unsigned int)ESP.getPsramSize()
  );
  return true;
}

bool loadFrameToCache(int index) {
  if (!frameCacheEnabled ||
      index < 0 ||
      index >= MAX_FRAMES) {
    return false;
  }

  FrameCache &cache = frameCache[index];
  if (cache.loaded) return true;

  String path = framePath(index);
  if (!LittleFS.exists(path)) return false;

  int result = png.open(
    path.c_str(),
    pngOpenFile,
    pngCloseFile,
    pngReadFile,
    pngSeekFile,
    pngCacheDraw
  );

  if (result != PNG_SUCCESS) {
    Serial.printf("PNG cache open error %d: %s\n", result, path.c_str());
    png.close();
    return false;
  }

  int w = png.getWidth();
  int h = png.getHeight();

  if (w <= 0 || h <= 0 ||
      w > MAX_PNG_W || h > MAX_PNG_H) {
    Serial.printf("PNG cache size error: %dx%d\n", w, h);
    png.close();
    return false;
  }

  size_t bytes = (size_t)w * h * sizeof(uint16_t);
  uint16_t *buf = (uint16_t*)heap_caps_malloc(
    bytes,
    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
  );

  if (!buf) {
    Serial.printf(
      "PSRAM alloc failed for frame %d (%u bytes)\n",
      index,
      (unsigned int)bytes
    );
    png.close();
    return false;
  }

  cacheDecodeTarget = buf;
  cacheDecodeWidth = w;
  cacheDecodeHeight = h;

  result = png.decode(nullptr, 0);
  png.close();

  cacheDecodeTarget = nullptr;
  cacheDecodeWidth = 0;
  cacheDecodeHeight = 0;

  if (result != PNG_SUCCESS) {
    Serial.printf("PNG cache decode error %d: %s\n", result, path.c_str());
    heap_caps_free(buf);
    return false;
  }

  cache.pixels = buf;
  cache.width = (uint16_t)w;
  cache.height = (uint16_t)h;
  cache.loaded = true;
  return true;
}

void preloadFrames() {
  if (!frameCacheEnabled || !storageReady) return;

  int loaded = 0;
  for (int i = 0; i < frameCount; ++i) {
    if (loadFrameToCache(i)) {
      loaded++;
    } else {
      Serial.printf("Preload frame %d failed.\n", i);
    }
    yield();
  }

  if (frameCount > 0) {
    Serial.printf("Frame cache ready: %d/%d frames\n", loaded, frameCount);
  }
}

// =====================================================
// 9. 播放一帧
// =====================================================

void computePlacement(int imgW, int imgH, int &outW, int &outH) {
  float breathFactor = 1.0f;
  float swayOffset = 0;

  if (autoMotion) {
    unsigned long now = millis();

    breathFactor = 1.0f +
      0.012f * sinf(now / 850.0f);

    swayOffset =
      1.8f * sinf(now / 1250.0f);
  }

  drawScale = (int)(petScale * breathFactor);

  if (drawScale < 30) drawScale = 30;
  if (drawScale > 180) drawScale = 180;

  outW = imgW * drawScale / 100;
  outH = imgH * drawScale / 100;

  drawX = (SCREEN_W - outW) / 2 + petX;
  drawY = (SCREEN_H - outH) / 2 + petY
          + (int)swayOffset;
}

void renderFrameCached(int index) {
  if (!screenBuffer) return;

  FrameCache &cache = frameCache[index];
  if (!cache.loaded) return;

  int outW = 0, outH = 0;
  computePlacement(cache.width, cache.height, outW, outH);

  memset(screenBuffer, 0, (size_t)SCREEN_W * SCREEN_H * sizeof(uint16_t));

  int xStart = drawX;
  int yStart = drawY;
  int xEnd = drawX + outW;
  int yEnd = drawY + outH;

  if (xStart < 0) xStart = 0;
  if (yStart < 0) yStart = 0;
  if (xEnd > SCREEN_W) xEnd = SCREEN_W;
  if (yEnd > SCREEN_H) yEnd = SCREEN_H;

  if (outW > 0 && outH > 0 &&
      xStart < xEnd && yStart < yEnd) {

    static uint16_t xMap[SCREEN_W];

    for (int x = xStart; x < xEnd; ++x) {
      xMap[x] = (uint16_t)((uint32_t)(x - drawX) * cache.width / outW);
    }

    for (int y = yStart; y < yEnd; ++y) {
      int sy = (int)((uint32_t)(y - drawY) * cache.height / outH);
      const uint16_t *srcRow =
        cache.pixels + (size_t)sy * cache.width;
      uint16_t *dstRow =
        screenBuffer + (size_t)y * SCREEN_W;

      for (int x = xStart; x < xEnd; ++x) {
        dstRow[x] = srcRow[xMap[x]];
      }
    }
  }

  gfx->draw16bitRGBBitmap(0, 0, screenBuffer, SCREEN_W, SCREEN_H);
}

void renderFrameDirect(const String &path) {
  // 没有 PSRAM 或帧缓存失败时的兼容路径。
  gfx->fillScreen(BLACK);

  int result = png.open(
    path.c_str(),
    pngOpenFile,
    pngCloseFile,
    pngReadFile,
    pngSeekFile,
    pngDraw
  );

  if (result != PNG_SUCCESS) {
    Serial.printf("PNG render open error: %d\n", result);
    png.close();
    return;
  }

  int w = png.getWidth();
  int h = png.getHeight();

  if (w <= 0 || h <= 0 ||
      w > MAX_PNG_W || h > MAX_PNG_H) {
    png.close();
    return;
  }

  int outW = 0, outH = 0;
  computePlacement(w, h, outW, outH);

  result = png.decode(nullptr, 0);
  png.close();

  if (result != PNG_SUCCESS) {
    Serial.printf("PNG decode error: %d\n", result);
  }
}

void renderFrame() {

  if (!displayReady || !storageReady) return;

  if (frameCount <= 0) {
    gfx->fillScreen(BLACK);
    gfx->setTextColor(WHITE);
    gfx->setTextSize(2);
    gfx->setCursor(48, 92);
    gfx->println("AnimePet");

    gfx->setTextSize(1);
    gfx->setCursor(48, 122);
    gfx->println("Connect WiFi to upload");
    return;
  }

  if (currentFrame < 0 || currentFrame >= frameCount) {
    currentFrame = 0;
  }

  if (frameCacheEnabled &&
      frameCache[currentFrame].loaded) {
    renderFrameCached(currentFrame);
    return;
  }

  String path = framePath(currentFrame);

  if (!LittleFS.exists(path)) {
    currentFrame = 0;
    path = framePath(0);
    if (!LittleFS.exists(path)) return;
  }

  if (frameCacheEnabled &&
      loadFrameToCache(currentFrame)) {
    renderFrameCached(currentFrame);
    return;
  }

  renderFrameDirect(path);
}

// =====================================================
// 10. 动画控制
// =====================================================

void updateAnimation() {

  unsigned long now = millis();

  if (!animationEnabled || frameCount <= 1) {
    return;
  }

  if (now - lastFrameTime >= (unsigned long)frameDelay) {
    lastFrameTime = now;

    currentFrame++;

    if (currentFrame >= frameCount) {
      currentFrame = 0;
    }

    renderFrame();
  }
}

// =====================================================
// 11. 设置保存和恢复
// =====================================================

void saveSettings() {

  prefs.begin("animepet", false);

  prefs.putInt("x", petX);
  prefs.putInt("y", petY);
  prefs.putInt("scale", petScale);
  prefs.putInt("count", frameCount);
  prefs.putInt("delay", frameDelay);

  prefs.end();
}

void loadSettings() {

  prefs.begin("animepet", true);

  petX = prefs.getInt("x", 0);
  petY = prefs.getInt("y", 0);
  petScale = prefs.getInt("scale", 100);
  frameCount = prefs.getInt("count", 0);
  frameDelay = prefs.getInt("delay", 140);

  prefs.end();

  if (petScale < 30 || petScale > 180) petScale = 100;
  if (frameDelay < 40 || frameDelay > 1000) frameDelay = 140;
  if (frameCount < 0 || frameCount > MAX_FRAMES) frameCount = 0;

  // 分区被格式化或文件被删除后，Preferences 里可能还留着旧的帧数。
  // 以 LittleFS 中真实存在的连续帧为准，避免状态显示错误或空转。
  int actualFrames = 0;
  while (actualFrames < frameCount &&
         LittleFS.exists(framePath(actualFrames))) {
    actualFrames++;
  }

  if (actualFrames != frameCount) {
    frameCount = actualFrames;
    currentFrame = 0;
    saveSettings();
  }
}

// =====================================================
// 12. 上传中间文件清理
// =====================================================

void clearNewFiles() {
  for (int i = 0; i < MAX_FRAMES; i++) {
    String p = newPath(i);
    if (LittleFS.exists(p)) LittleFS.remove(p);
  }
  if (LittleFS.exists("/incoming.png")) {
    LittleFS.remove("/incoming.png");
  }
}

// =====================================================
// 13. 上传开始
// =====================================================

void handleBegin() {

  if (!storageReady) {
    server.send(503, "text/plain; charset=utf-8", "LITTLEFS_NOT_READY");
    return;
  }

  clearNewFiles();

  uploadSession = true;
  lastUploadActivity = millis();

  server.send(200, "text/plain", "READY");
}

// =====================================================
// 14. PNG 帧上传处理
// =====================================================

void handleFrameUpload() {

  HTTPUpload &upload = server.upload();

  if (upload.status == UPLOAD_FILE_START) {

    uploadingIndex = server.arg("i").toInt();

    uploadBytes = 0;
    uploadOK = false;
    uploadActive = false;
    uploadError = "";
    lastUploadActivity = millis();

    if (!storageReady) {
      uploadError = "LITTLEFS_NOT_READY";
      return;
    }

    if (uploadingIndex < 0 ||
        uploadingIndex >= MAX_FRAMES) {
      Serial.println("Invalid frame index");
      uploadError = "BAD_INDEX";
      return;
    }

    if (LittleFS.exists("/incoming.png")) {
      LittleFS.remove("/incoming.png");
    }

    uploadFile = LittleFS.open("/incoming.png", "w");

    if (uploadFile) {
      uploadActive = true;
      uploadOK = true;
    } else {
      uploadError = "OPEN_FAILED";
    }
  }

  else if (upload.status == UPLOAD_FILE_WRITE) {

    if (!uploadActive || !uploadFile) return;

    if (uploadBytes + upload.currentSize > MAX_FRAME_BYTES) {
      uploadOK = false;
      uploadError = "TOO_LARGE";
      uploadFile.close();
      uploadActive = false;
      return;
    }

    uploadBytes += upload.currentSize;

    size_t written = uploadFile.write(
      upload.buf,
      upload.currentSize
    );

    if (written != upload.currentSize) {
      uploadOK = false;
      uploadError = "WRITE_FAILED";
    }
  }

  else if (upload.status == UPLOAD_FILE_END) {

    if (uploadActive && uploadFile) {
      uploadFile.close();
    }

    uploadActive = false;
  }

  else if (upload.status == UPLOAD_FILE_ABORTED) {

    if (uploadFile) uploadFile.close();

    uploadActive = false;
    uploadOK = false;
    uploadError = "ABORTED";

    if (storageReady && LittleFS.exists("/incoming.png")) {
      LittleFS.remove("/incoming.png");
    }
  }
}

void handleFrameDone() {

  lastUploadActivity = millis();

  if (!uploadOK ||
      uploadingIndex < 0 ||
      uploadingIndex >= MAX_FRAMES) {

    if (storageReady && LittleFS.exists("/incoming.png")) {
      LittleFS.remove("/incoming.png");
    }

    String reason = uploadError.length() ? uploadError : "UPLOAD_FAILED";
    Serial.printf("Frame upload failed: %s\n", reason.c_str());
    if (storageReady) {
      Serial.printf(
        "LittleFS free: %u bytes\n",
        (unsigned int)(LittleFS.totalBytes() - LittleFS.usedBytes())
      );
    }

    server.send(500, "text/plain; charset=utf-8", reason);
    return;
  }

  if (!LittleFS.exists("/incoming.png")) {
    server.send(400, "text/plain; charset=utf-8", "NO_FILE");
    return;
  }

  if (!validatePNG("/incoming.png")) {
    LittleFS.remove("/incoming.png");
    server.send(400, "text/plain; charset=utf-8", "INVALID_PNG");
    return;
  }

  String target = newPath(uploadingIndex);

  if (LittleFS.exists(target)) {
    LittleFS.remove(target);
  }

  if (!LittleFS.rename("/incoming.png", target)) {
    LittleFS.remove("/incoming.png");
    server.send(500, "text/plain; charset=utf-8", "SAVE_FAILED");
    return;
  }

  Serial.printf(
    "Uploaded frame %d, %u bytes\n",
    uploadingIndex,
    (unsigned int)uploadBytes
  );

  server.send(200, "text/plain", "FRAME_OK");
}

// =====================================================
// 15. 动画提交
// =====================================================

void handleCommit() {

  if (!storageReady) {
    server.send(503, "text/plain; charset=utf-8", "LITTLEFS_NOT_READY");
    return;
  }

  uploadSession = false;
  lastUploadActivity = millis();

  int count = server.arg("n").toInt();

  if (count < 1 || count > MAX_FRAMES) {
    server.send(400, "text/plain", "BAD_COUNT");
    return;
  }

  // 检查新动画是否完整
  for (int i = 0; i < count; i++) {
    if (!LittleFS.exists(newPath(i))) {
      server.send(400, "text/plain", "FRAME_MISSING");
      return;
    }
  }

  // 备份旧动画
  for (int i = 0; i < MAX_FRAMES; i++) {

    String oldFile = framePath(i);
    String bakFile = backupPath(i);

    if (LittleFS.exists(bakFile)) {
      LittleFS.remove(bakFile);
    }

    if (LittleFS.exists(oldFile)) {
      LittleFS.rename(oldFile, bakFile);
    }
  }

  bool commitOK = true;

  // 安装新动画
  for (int i = 0; i < count; i++) {

    if (!LittleFS.rename(newPath(i), framePath(i))) {
      commitOK = false;
      break;
    }
  }

  if (!commitOK) {

    // 清除安装失败的新文件
    for (int i = 0; i < MAX_FRAMES; i++) {
      String p = framePath(i);
      if (LittleFS.exists(p)) LittleFS.remove(p);
    }

    // 恢复备份
    for (int i = 0; i < MAX_FRAMES; i++) {
      String bak = backupPath(i);
      String old = framePath(i);

      if (LittleFS.exists(bak)) {
        LittleFS.rename(bak, old);
      }
    }

    server.send(500, "text/plain", "COMMIT_FAILED");
    return;
  }

  // 删除备份
  for (int i = 0; i < MAX_FRAMES; i++) {
    String bak = backupPath(i);
    if (LittleFS.exists(bak)) LittleFS.remove(bak);
  }

  // 动画已经替换，旧的解码缓存不能再用。
  releaseFrameCache();

  frameCount = count;
  currentFrame = 0;

  saveSettings();

  renderFrame();

  // 先把所有新帧解码进 PSRAM，再回报成功，避免播放第一圈时逐帧卡顿。
  preloadFrames();

  server.send(200, "text/plain", "COMMIT_OK");
}

// =====================================================
// 16. 网页设置接口
// =====================================================

void handleSettings() {

  if (server.hasArg("x")) {
    petX = constrain(server.arg("x").toInt(), -120, 120);
  }

  if (server.hasArg("y")) {
    petY = constrain(server.arg("y").toInt(), -120, 120);
  }

  if (server.hasArg("s")) {
    petScale = constrain(server.arg("s").toInt(), 30, 180);
  }

  if (server.hasArg("d")) {
    frameDelay = constrain(server.arg("d").toInt(), 40, 1000);
  }

  saveSettings();
  renderFrame();

  server.send(200, "text/plain", "OK");
}

void handleStatus() {

  String json = "{";
  json += "\"frames\":" + String(frameCount) + ",";
  json += "\"x\":" + String(petX) + ",";
  json += "\"y\":" + String(petY) + ",";
  json += "\"scale\":" + String(petScale) + ",";
  json += "\"delay\":" + String(frameDelay) + ",";
  json += "\"cache\":" + String(frameCacheEnabled ? "true" : "false");
  json += "}";

  server.send(200, "application/json", json);
}

// =====================================================
// 17. 手机网页
// =====================================================

const char MAIN_PAGE[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html lang="zh-CN">
<head>
<meta charset="UTF-8">
<meta name="viewport"
 content="width=device-width,initial-scale=1,maximum-scale=1">
<title>AnimePet 桌宠</title>

<style>
body {
  margin:0;
  padding:20px;
  background:#10121a;
  color:#fff;
  font-family:Arial,"Microsoft YaHei",sans-serif;
}
.container {
  max-width:520px;
  margin:auto;
}
h2 {
  text-align:center;
  color:#f4a9ce;
}
.panel {
  background:#202330;
  padding:16px;
  border-radius:14px;
  margin:14px 0;
}
button {
  width:100%;
  padding:13px;
  border:0;
  border-radius:9px;
  background:#e58dbb;
  color:#17121a;
  font-size:16px;
  font-weight:bold;
  margin-top:10px;
}
input,select {
  width:100%;
  margin:8px 0 14px;
}
input[type=range] {
  accent-color:#e58dbb;
}
label {
  display:block;
  color:#ddd;
  margin-top:10px;
}
.small {
  font-size:13px;
  color:#aaa;
  line-height:1.6;
}
#status {
  color:#f4a9ce;
  text-align:center;
  min-height:24px;
}
</style>
</head>

<body>
<div class="container">

<h2>AnimePet 动态桌宠</h2>

<div class="panel">
  <b>人物素材上传</b>

  <p class="small">
    支持 PNG、JPG、JPEG、WebP、GIF 和 Sprite Sheet。
    上传时会自动转换成 PNG 动画帧。
  </p>

  <label>素材类型</label>
  <select id="mode">
    <option value="single">普通图片</option>
    <option value="gif">GIF 动图</option>
    <option value="sheet">Sprite Sheet 精灵图</option>
  </select>

  <label>选择图片</label>
  <input id="file" type="file"
   accept="image/*,.png,.jpg,.jpeg,.webp,.gif">

  <div id="sheetOptions" style="display:none">
    <label>精灵图行数</label>
    <input id="rows" type="number" min="1" max="12" value="2">

    <label>精灵图列数</label>
    <input id="cols" type="number" min="1" max="12" value="4">
  </div>

  <label>GIF 采样帧数（最多 24）</label>
  <input id="gifCount" type="number"
   min="2" max="24" value="12">

  <button onclick="startUpload()">转换并上传人物</button>
  <p id="status"></p>
</div>

<div class="panel">
  <b>人物位置和大小</b>

  <label>X 位置：<span id="xv">0</span></label>
  <input id="x" type="range" min="-120" max="120" value="0">

  <label>Y 位置：<span id="yv">0</span></label>
  <input id="y" type="range" min="-120" max="120" value="0">

  <label>人物大小：<span id="sv">100</span>%</label>
  <input id="s" type="range" min="30" max="180" value="100">

  <label>动画速度：<span id="dv">140</span> ms</label>
  <input id="d" type="range" min="40" max="1000" value="140">

  <button onclick="saveSettings()">保存设置</button>
</div>

<div class="panel">
  <b>连接信息</b>
  <p class="small">
    WiFi：AnimePet<br>
    密码：12345678<br>
    网页地址：192.168.4.1
  </p>
  <button onclick="getStatus()">刷新状态</button>
</div>

</div>

<script>
const $ = id => document.getElementById(id);

$("mode").onchange = () => {
  $("sheetOptions").style.display =
    $("mode").value === "sheet" ? "block" : "none";
};

["x","y","s","d"].forEach(id => {
  $(id).oninput = () => {
    let suffix = id === "s" ? "%" : "";
    $(id+"v").textContent = $(id).value + suffix;
  };
});

function status(msg) {
  $("status").textContent = msg;
}

function sleep(ms) {
  return new Promise(resolve => setTimeout(resolve,ms));
}

function loadImage(file) {
  return new Promise((resolve,reject) => {
    let img = new Image();
    let url = URL.createObjectURL(file);

    img.onload = () => resolve({img,url});
    img.onerror = reject;
    img.src = url;
  });
}

function canvasBlob(canvas) {
  return new Promise((resolve,reject) => {
    canvas.toBlob(blob => {
      if(blob) resolve(blob);
      else reject(new Error("PNG转换失败"));
    },"image/png");
  });
}

async function makeFrame(img,sx,sy,sw,sh) {
  let canvas = document.createElement("canvas");

  let scale = Math.min(240/sw,240/sh,1);

  canvas.width = Math.max(1,Math.round(sw*scale));
  canvas.height = Math.max(1,Math.round(sh*scale));

  let ctx = canvas.getContext("2d");
  ctx.clearRect(0,0,canvas.width,canvas.height);

  ctx.drawImage(
    img,
    sx,sy,sw,sh,
    0,0,canvas.width,canvas.height
  );

  return await canvasBlob(canvas);
}

async function uploadBlob(blob,index,total) {
  let fd = new FormData();

  fd.append("file",blob,"frame.png");

  let response = await fetch("/frame?i="+index,{
    method:"POST",
    body:fd
  });

  if(!response.ok) {
    let detail = "";
    try { detail = await response.text(); } catch(_) {}
    throw new Error(
      "第 "+(index+1)+" 帧上传失败" + (detail ? "："+detail : "")
    );
  }

  status("正在上传："+(index+1)+"/"+total);
}

async function startUpload() {

  let file = $("file").files[0];

  if(!file) {
    status("请先选择图片");
    return;
  }

  let mode = $("mode").value;

  try {

    status("正在读取图片……");

    let result = await loadImage(file);
    let img = result.img;

    let frames = [];

    if(mode === "sheet") {

      let rows = Math.max(1,Math.min(12,parseInt($("rows").value)||1));
      let cols = Math.max(1,Math.min(12,parseInt($("cols").value)||1));

      let cellW = Math.floor(img.naturalWidth/cols);
      let cellH = Math.floor(img.naturalHeight/rows);

      if(cellW < 1 || cellH < 1) {
        throw new Error("精灵图尺寸不正确");
      }

      for(let r=0;r<rows;r++) {
        for(let c=0;c<cols;c++) {
          if(frames.length >= 24) break;

          frames.push(await makeFrame(
            img,c*cellW,r*cellH,cellW,cellH
          ));
        }
      }

    } else if(mode === "gif") {

      let count = Math.max(
        2,
        Math.min(24,parseInt($("gifCount").value)||12)
      );

      // 利用浏览器原生 GIF 播放能力定时采样
      let canvas = document.createElement("canvas");
      let scale = Math.min(
        240/img.naturalWidth,
        240/img.naturalHeight,
        1
      );

      canvas.width = Math.max(1,Math.round(img.naturalWidth*scale));
      canvas.height = Math.max(1,Math.round(img.naturalHeight*scale));

      let ctx = canvas.getContext("2d");

      for(let i=0;i<count;i++) {
        ctx.clearRect(0,0,canvas.width,canvas.height);
        ctx.drawImage(img,0,0,canvas.width,canvas.height);
        frames.push(await canvasBlob(canvas));
        await sleep(100);
      }

    } else {

      frames.push(await makeFrame(
        img,0,0,img.naturalWidth,img.naturalHeight
      ));
    }

    URL.revokeObjectURL(result.url);

    if(frames.length < 1 || frames.length > 24) {
      throw new Error("动画帧数超出范围");
    }

    status("准备上传 "+frames.length+" 帧……");

    let begin = await fetch("/begin",{cache:"no-store"});
    if(!begin.ok) throw new Error("初始化上传失败："+await begin.text());

    for(let i=0;i<frames.length;i++) {
      await uploadBlob(frames[i],i,frames.length);
    }

    status("正在安装动画……");

    let commit = await fetch("/commit?n="+frames.length,{cache:"no-store"});

    if(!commit.ok) {
      throw new Error("动画安装失败："+await commit.text());
    }

    status("上传成功！人物动画已经安装。");

    await getStatus();

  } catch(e) {

    status("失败："+e.message);

  }
}

async function saveSettings() {

  let params = new URLSearchParams({
    x:$("x").value,
    y:$("y").value,
    s:$("s").value,
    d:$("d").value
  });

  let r = await fetch("/settings?"+params.toString(),{cache:"no-store"});

  status(r.ok ? "设置已保存" : "设置保存失败");
}

async function getStatus() {

  try {

    let r = await fetch("/status",{cache:"no-store"});
    let data = await r.json();

    $("x").value = data.x;
    $("y").value = data.y;
    $("s").value = data.scale;
    $("d").value = data.delay;

    ["x","y","s","d"].forEach(id => {
      $(id+"v").textContent =
        $(id).value + (id==="s" ? "%" : "");
    });

    status("当前动画帧数："+data.frames +
      (data.cache === true ? "（PSRAM 缓存已启用）" : "（帧缓存未启用，请选择 PSRAM=OPI）"));

  } catch(e) {
    status("读取状态失败");
  }
}

getStatus();
</script>

</body>
</html>
)rawliteral";

// =====================================================
// 18. WiFi 初始化
// =====================================================

void initWiFi() {

  WiFi.mode(WIFI_AP);

  bool ok = WiFi.softAP(AP_SSID, AP_PASS);

  if (ok) {
    Serial.println("WiFi AP started");
    Serial.print("IP: ");
    Serial.println(WiFi.softAPIP());
  } else {
    Serial.println("WiFi AP failed");
  }

  server.on("/", HTTP_GET, []() {
    server.sendHeader("Cache-Control", "no-store, no-cache, must-revalidate");
    server.sendHeader("Pragma", "no-cache");
    server.send_P(200, "text/html; charset=utf-8", MAIN_PAGE);
  });

  server.on("/begin", HTTP_GET, handleBegin);

  server.on(
    "/frame",
    HTTP_POST,
    handleFrameDone,
    handleFrameUpload
  );

  server.on("/commit", HTTP_GET, handleCommit);

  server.on("/settings", HTTP_GET, handleSettings);

  server.on("/status", HTTP_GET, handleStatus);

  server.begin();

  Serial.println("Web server started");
}

// =====================================================
// 19. 文件系统初始化
// =====================================================

void initStorage() {

  // 首次使用、升级或更换 Flash 大小/分区方案后，原来的 LittleFS 分区
  // （起始地址和大小都可能已变化）将无法挂载。此时必须格式化一次。
  // begin(false) 失败后，begin(true) 只会在挂载失败的真实分区上格式化。
  if (!LittleFS.begin(false)) {
    Serial.println("LittleFS mount failed. Formatting the spiffs partition...");
    Serial.println("(This erases old animation files; they were inaccessible anyway.)");
    if (!LittleFS.begin(true)) {
      Serial.println("LittleFS mount failed.");
      Serial.println("Check Arduino partition scheme / Flash size.");
      storageReady = false;
      return;
    }
  }

  storageReady = true;

  Serial.printf(
    "LittleFS total: %u bytes\n",
    (unsigned int)LittleFS.totalBytes()
  );

  Serial.printf(
    "LittleFS used: %u bytes\n",
    (unsigned int)LittleFS.usedBytes()
  );
}

// =====================================================
// 20. Arduino setup
// =====================================================

void setup() {

  Serial.begin(115200);
  delay(500);

  Serial.println();
  Serial.println("================================");
  Serial.println("AnimePet Starting...");
  Serial.println("================================");

  pinMode(TFT_BL, OUTPUT);
  digitalWrite(TFT_BL, HIGH);

  if (gfx->begin()) {
    displayReady = true;
    gfx->fillScreen(BLACK);
    Serial.println("Display OK");
  } else {
    Serial.println("Display initialization failed");
  }

  initStorage();

  if (storageReady) {
    loadSettings();
  }

  frameCacheEnabled = initFrameCache();

  if (displayReady && storageReady) {
    renderFrame();
  } else if (displayReady && !storageReady) {
    gfx->fillScreen(BLACK);
    gfx->setTextColor(WHITE);
    gfx->setTextSize(2);
    gfx->setCursor(28, 92);
    gfx->println("LittleFS");
    gfx->setTextSize(1);
    gfx->setCursor(28, 122);
    gfx->println("mount/format failed");
  }

  initWiFi();

  // 启动 WiFi 后把全部帧一次性读入 PSRAM 缓存，之后播放不再访问 LittleFS。
  preloadFrames();

  Serial.println("AnimePet Ready!");
}

// =====================================================
// 21. Arduino loop
// =====================================================

void loop() {

  server.handleClient();

  // 上传期间暂停屏幕刷新。网页异常中断时，30 秒无上传活动后自动恢复。
  if (uploadSession &&
      millis() - lastUploadActivity > 30000UL) {
    uploadSession = false;
  }

  if (!uploadSession) {

    updateAnimation();

    // 自动呼吸与晃动刷新
    if (autoMotion &&
        millis() - lastMotionTime >= 55) {

      lastMotionTime = millis();

      if (frameCount > 0) {
        renderFrame();
      }
    }
  }

  delay(2);
}