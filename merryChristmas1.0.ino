#include <Arduino.h>
#include <Arduino_GFX_Library.h>
#include <math.h>
#include <esp_system.h>        // esp_random()
#include <esp_heap_caps.h>     // PSRAM 检测

// ========================================
// ESP32-S3 N16R8 + ST7789 240x240
// ========================================

#define TFT_BL 7
#define W 240
#define H 240

Arduino_DataBus *bus = new Arduino_ESP32SPI(
  9, 10, 12, 11, GFX_NOT_DEFINED
);

Arduino_GFX *screen = new Arduino_ST7789(
  bus, 8, 0, true, 240, 240,
  0, 0, 0, 80
);

// 后台画布：先绘制，再一次性刷新
Arduino_GFX *gfx = new Arduino_Canvas(
  240, 240, screen
);

// ========================================
// 颜色
// ========================================

#define BLACK       0x0000
#define WHITE       0xFFFF
#define GREEN       0x07E0
#define LIGHTGREEN  0x5FE0
#define DARKGREEN   0x0320
#define DEEPGREEN   0x0200
#define RED         0xF800
#define DARKRED     0x8000
#define BLUE        0x001F
#define CYAN        0x07FF
#define YELLOW      0xFFE0
#define GOLD        0xFD20
#define PURPLE      0xF81F
#define PINK        0xF92D
#define BROWN       0x8200
#define SILVER      0xC618

// ========================================
// 粒子数量
// ========================================

#define SNOW_COUNT 80          // 加大雪花数量
#define MAGIC_COUNT 18
#define LIGHT_COUNT 25

struct SnowParticle {
  float x, y;
  float speed;
  float drift;
  float phase;
  int size;
};

struct MagicParticle {
  float x, y;
  float phase;
  float speed;
};

SnowParticle snow[SNOW_COUNT];
MagicParticle magic[MAGIC_COUNT];

unsigned long lastFrame = 0;
unsigned long startTime = 0;
uint32_t frameCount = 0;

// FPS 统计
uint32_t fpsCount = 0;
unsigned long fpsTime = 0;

// ========================================
// 彩灯位置
// ========================================

int lightX[LIGHT_COUNT] = {
  111, 91, 132, 78, 107,
  145, 67, 91, 120, 151,
  82, 137, 104, 62, 160,
  96, 127, 146, 75, 113,
  155, 88, 132, 103, 119
};

int lightY[LIGHT_COUNT] = {
  62, 83, 88, 108, 109,
  111, 136, 143, 137, 145,
  161, 163, 178, 179, 181,
  123, 158, 130, 151, 91,
  165, 185, 183, 151, 190
};

uint16_t bulbColors[5] = {
  RED, CYAN, YELLOW, PURPLE, PINK
};

// ========================================
// 初始化粒子
// ========================================

void resetSnow(int i, bool randomY) {
  snow[i].x = random(0, W);
  snow[i].y = randomY ? random(0, H) : -4;
  snow[i].speed = random(12, 35) / 10.0f;
  snow[i].drift = random(5, 20) / 10.0f;
  snow[i].phase = random(0, 628) / 100.0f;

  // 尺寸分层：40% 小(1px)，40% 中(2px)，20% 大(3px 十字)
  int r = random(0, 100);
  if (r < 40)      snow[i].size = 1;
  else if (r < 80) snow[i].size = 2;
  else             snow[i].size = 3;
}

void initParticles() {
  for (int i = 0; i < SNOW_COUNT; i++) {
    resetSnow(i, true);
  }

  for (int i = 0; i < MAGIC_COUNT; i++) {
    magic[i].x = random(35, 205);
    magic[i].y = random(45, 210);
    magic[i].phase = random(0, 628) / 100.0f;
    magic[i].speed = random(5, 20) / 100.0f;
  }
}

// ========================================
// 绘制树冠
// ========================================

void drawTree() {

  // 最深层树冠
  gfx->fillTriangle(
    120, 35, 78, 112, 162, 112, DEEPGREEN
  );

  gfx->fillTriangle(
    120, 68, 57, 163, 183, 163, DEEPGREEN
  );

  gfx->fillTriangle(
    120, 105, 38, 200, 202, 200, DEEPGREEN
  );

  // 第一层枝叶
  gfx->fillTriangle(
    120, 39, 84, 109, 156, 109, DARKGREEN
  );

  gfx->fillTriangle(
    120, 46, 92, 105, 148, 105, GREEN
  );

  // 第二层枝叶
  gfx->fillTriangle(
    120, 72, 65, 157, 175, 157, DARKGREEN
  );

  gfx->fillTriangle(
    120, 80, 77, 149, 163, 149, GREEN
  );

  // 第三层枝叶
  gfx->fillTriangle(
    120, 108, 47, 195, 193, 195, DARKGREEN
  );

  gfx->fillTriangle(
    120, 117, 61, 188, 179, 188, GREEN
  );

  // 树枝高光
  gfx->drawLine(120, 39, 84, 109, LIGHTGREEN);
  gfx->drawLine(120, 39, 156, 109, LIGHTGREEN);

  gfx->drawLine(120, 72, 65, 157, LIGHTGREEN);
  gfx->drawLine(120, 72, 175, 157, LIGHTGREEN);

  gfx->drawLine(120, 108, 47, 195, LIGHTGREEN);
  gfx->drawLine(120, 108, 193, 195, LIGHTGREEN);

  // 树冠枝叶尖端
  gfx->fillTriangle(83, 106, 72, 119, 96, 119, GREEN);
  gfx->fillTriangle(157, 106, 144, 119, 168, 119, GREEN);

  gfx->fillTriangle(65, 154, 51, 168, 80, 168, GREEN);
  gfx->fillTriangle(175, 154, 160, 168, 189, 168, GREEN);

  gfx->fillTriangle(48, 192, 34, 203, 65, 203, GREEN);
  gfx->fillTriangle(192, 192, 175, 203, 206, 203, GREEN);

  // 树干
  gfx->fillRect(106, 184, 28, 30, BROWN);
  gfx->fillRect(112, 184, 5, 30, 0xA145);
}

// ========================================
// 树枝积雪
// ========================================

void drawTreeSnow() {

  gfx->drawLine(89, 100, 102, 104, WHITE);
  gfx->drawLine(102, 104, 112, 106, WHITE);
  gfx->drawLine(130, 105, 142, 101, WHITE);
  gfx->drawLine(142, 101, 151, 97, WHITE);

  gfx->drawLine(75, 143, 91, 148, WHITE);
  gfx->drawLine(91, 148, 106, 151, WHITE);
  gfx->drawLine(137, 151, 151, 147, WHITE);
  gfx->drawLine(151, 147, 165, 142, WHITE);

  gfx->drawLine(61, 182, 80, 187, WHITE);
  gfx->drawLine(80, 187, 101, 190, WHITE);
  gfx->drawLine(139, 190, 161, 185, WHITE);
  gfx->drawLine(161, 185, 181, 180, WHITE);
}

// ========================================
// 五角星（已修正为真正的五角星）
// ========================================

void drawStar(float t) {

  float pulse = (sin(t * 3) + 1) * 0.5f;

  int r = 10 + (int)(pulse * 5);

  // 外部光晕
  gfx->fillCircle(120, 35, r, 0x4200);
  gfx->drawCircle(120, 35, r + 2, GOLD);

  // 五角星顶点：外尖与内凹交替（0/2/4/6/8 外尖，1/3/5/7/9 内凹）
  int sx[10] = {
    120, 124, 138, 127, 131,
    120, 109, 113, 102, 116
  };
  int sy[10] = {
    19, 30, 30, 37, 50,
    44, 50, 37, 30, 30
  };

  // 走遍所有相邻顶点对 → 扇形三角拼出真正的五角星
  for (int i = 0; i < 10; i++) {
    int n = (i + 1) % 10;
    gfx->fillTriangle(
      120, 35,
      sx[i], sy[i],
      sx[n], sy[n],
      GOLD
    );
  }

  gfx->fillCircle(120, 35, 3, WHITE);

  // 星芒
  if (pulse > 0.55f) {
    gfx->drawLine(120, 13, 120, 7, WHITE);
    gfx->drawLine(98, 35, 92, 35, YELLOW);
    gfx->drawLine(142, 35, 148, 35, YELLOW);
    gfx->drawPixel(108, 18, WHITE);
    gfx->drawPixel(133, 18, WHITE);
  }
}

// ========================================
// 螺旋灯串
// ========================================

void drawGarland(float t) {

  int baseY[4] = {82, 119, 155, 185};
  int width[4] = {23, 42, 58, 72};

  for (int b = 0; b < 4; b++) {

    int lastX = 0;
    int lastY = 0;

    for (int i = 0; i <= 30; i++) {

      float p = i / 30.0f;

      int x = 120 - width[b] + (int)(2 * width[b] * p);

      int y = baseY[b]
        + (int)(12 * sin(p * 3.14159f))
        + (int)(2 * sin(t * 2 + p * 6 + b));

      if (i > 0) {
        gfx->drawLine(lastX, lastY, x, y, GOLD);
      }

      lastX = x;
      lastY = y;
    }
  }
}

// ========================================
// 彩色发光灯泡
// ========================================

void drawBulbs(float t) {

  for (int i = 0; i < LIGHT_COUNT; i++) {

    float blink = sin(t * 4 + i * 1.7f);

    uint16_t c = bulbColors[(i + (int)(t * 2)) % 5];

    // 暗色灯光底
    gfx->fillCircle(lightX[i], lightY[i], 6, 0x2104);

    // 灯泡
    gfx->fillCircle(
      lightX[i], lightY[i],
      blink > 0.3f ? 4 : 3,
      c
    );

    // 高光
    gfx->drawPixel(lightX[i] - 1, lightY[i] - 1, WHITE);

    if (blink > 0.88f) {
      gfx->drawFastHLine(
        lightX[i] - 5, lightY[i], 11, c
      );
    }
  }
}

// ========================================
// 装饰球
// ========================================

void drawOrnaments() {

  // 红球
  gfx->drawLine(91, 96, 91, 101, GOLD);
  gfx->fillCircle(91, 106, 5, DARKRED);
  gfx->fillCircle(91, 105, 4, RED);
  gfx->drawPixel(89, 103, WHITE);

  // 蓝球
  gfx->drawLine(151, 112, 151, 117, GOLD);
  gfx->fillCircle(151, 122, 5, BLUE);
  gfx->fillCircle(150, 121, 3, CYAN);
  gfx->drawPixel(149, 120, WHITE);

  // 紫球
  gfx->drawLine(119, 135, 119, 140, GOLD);
  gfx->fillCircle(119, 145, 6, PURPLE);
  gfx->drawPixel(117, 143, WHITE);

  // 金球
  gfx->fillCircle(78, 167, 5, GOLD);
  gfx->drawPixel(76, 165, WHITE);

  // 红球
  gfx->fillCircle(165, 168, 5, RED);
  gfx->drawPixel(163, 166, WHITE);

  // 底部装饰球
  gfx->fillCircle(107, 180, 5, CYAN);
  gfx->drawPixel(105, 178, WHITE);

  gfx->fillCircle(143, 180, 5, PURPLE);
  gfx->drawPixel(141, 178, WHITE);
}

// ========================================
// 礼物盒
// ========================================

void drawGifts() {

  // 左边红色礼物
  gfx->fillRect(42, 198, 34, 20, RED);
  gfx->fillRect(55, 198, 5, 20, GOLD);
  gfx->fillRect(42, 205, 34, 4, GOLD);
  gfx->drawLine(57, 198, 49, 191, YELLOW);
  gfx->drawLine(57, 198, 65, 191, YELLOW);

  // 中间蓝色礼物
  gfx->fillRect(84, 202, 33, 17, BLUE);
  gfx->fillRect(98, 202, 5, 17, WHITE);
  gfx->fillRect(84, 208, 33, 4, WHITE);

  // 右边紫色礼物
  gfx->fillRect(155, 197, 37, 22, PURPLE);
  gfx->fillRect(170, 197, 5, 22, GOLD);
  gfx->fillRect(155, 205, 37, 4, GOLD);
  gfx->drawLine(172, 197, 164, 190, YELLOW);
  gfx->drawLine(172, 197, 180, 190, YELLOW);

  // 地面雪（贴到屏幕底部）
  gfx->fillEllipse(120, 232, 120, 12, WHITE);
  gfx->drawFastHLine(0, 232, W, CYAN);
}

// ========================================
// 魔法星尘
// ========================================

void drawMagic(float t) {

  for (int i = 0; i < MAGIC_COUNT; i++) {

    MagicParticle &p = magic[i];

    int x = (int)(
      p.x + sin(t * 1.5f + p.phase) * 5
    );

    int y = (int)(
      p.y + cos(t * 1.8f + p.phase) * 4
    );

    if (sin(t * 4 + p.phase) > 0.15f) {

      gfx->drawPixel(x, y, GOLD);

      gfx->drawPixel(x - 1, y, YELLOW);
      gfx->drawPixel(x + 1, y, YELLOW);
      gfx->drawPixel(x, y - 1, WHITE);
      gfx->drawPixel(x, y + 1, WHITE);
    }
  }
}

// ========================================
// 更新雪花（使用真实 dt，帧率无关）
// ========================================

void updateSnow(float t, float dt) {

  for (int i = 0; i < SNOW_COUNT; i++) {

    SnowParticle &p = snow[i];

    // 25 是"每秒 25 像素"的基准单位
    p.y += p.speed * dt * 25.0f;

    p.x += sinf(t * 1.8f + p.phase)
           * p.drift * dt * 25.0f;

    if (p.y > H + 4) {
      resetSnow(i, false);
    }

    if (p.x < 0) p.x = W - 1;
    if (p.x >= W) p.x = 0;
  }
}

// ========================================
// 绘制雪花（三档尺寸）
// ========================================

void drawSnow() {

  for (int i = 0; i < SNOW_COUNT; i++) {

    int x = (int)snow[i].x;
    int y = (int)snow[i].y;

    if (snow[i].size >= 3) {
      // 大号：十字 + 银灰点缀
      gfx->drawPixel(x, y, WHITE);
      gfx->drawPixel(x - 1, y, SILVER);
      gfx->drawPixel(x + 1, y, WHITE);
      gfx->drawPixel(x, y - 1, WHITE);
      gfx->drawPixel(x, y + 1, SILVER);

    } else if (snow[i].size == 2) {
      // 中号：2x2 块
      gfx->drawPixel(x, y, WHITE);
      gfx->drawPixel(x + 1, y, WHITE);
      gfx->drawPixel(x, y + 1, SILVER);
      gfx->drawPixel(x + 1, y + 1, WHITE);

    } else {
      // 小号：单像素
      gfx->drawPixel(x, y, WHITE);
    }
  }
}

// ========================================
// 完整绘制一帧
// ========================================

void renderFrame(float t, bool isSnowing, float dt) {

  // 只清空后台画布，不直接清空物理屏幕
  gfx->fillScreen(BLACK);

  drawTree();
  drawTreeSnow();
  drawGarland(t);
  drawOrnaments();
  drawBulbs(t);
  drawStar(t);
  drawGifts();
  drawMagic(t);

  if (isSnowing) {
    updateSnow(t, dt);
    drawSnow();
  }

  // 整帧一次性送到屏幕
  gfx->flush();
}

// ========================================
// 初始化
// ========================================

void setup() {

  Serial.begin(115200);
  delay(100);

  randomSeed(esp_random());

  Serial.printf("[INIT] PSRAM: %s, free=%u\n",
                psramFound() ? "yes" : "no",
                (unsigned)ESP.getFreePsram());

  pinMode(TFT_BL, OUTPUT);
  digitalWrite(TFT_BL, HIGH);

  // 初始化后台画布和物理屏幕
  if (!gfx->begin()) {
    Serial.println("[ERROR] gfx->begin() failed!");
    // 不再死循环：慢闪背光提示错误，方便观察
    while (true) {
      digitalWrite(TFT_BL, LOW);
      delay(300);
      digitalWrite(TFT_BL, HIGH);
      delay(300);
    }
  }

  gfx->fillScreen(BLACK);
  gfx->flush();

  initParticles();

  startTime = millis();
  fpsTime = millis();
  lastFrame = 0;

  Serial.println("[INIT] ready");
}

// ========================================
// 主循环
// ========================================

void loop() {

  static unsigned long prevRender = 0;

  unsigned long now = millis();

  // 控制绘制速度（最低帧间隔 50ms → 最高 20FPS）
  if (now - lastFrame < 50) {
    return;
  }

  // 真实帧间隔，clamp 到 0.15s（防止卡顿后雪花瞬移）
  float dt = (now - prevRender) / 1000.0f;
  prevRender = now;
  if (dt > 0.15f) dt = 0.15f;

  lastFrame = now;
  frameCount++;

  float t = now / 1000.0f;

  // 20 秒一个天气周期
  unsigned long elapsed =
    (now - startTime) % 20000UL;

  // 前 10 秒正常天气，后 10 秒降雪
  bool isSnowing = elapsed >= 10000UL;

  renderFrame(t, isSnowing, dt);

  // FPS 统计（每秒打一次）
  fpsCount++;
  if (now - fpsTime >= 1000UL) {
    Serial.printf("[FPS] %lu  (snow=%s)\n",
                  (unsigned long)fpsCount,
                  isSnowing ? "on" : "off");
    fpsCount = 0;
    fpsTime = now;
  }
}