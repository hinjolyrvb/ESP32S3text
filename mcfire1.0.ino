#include <Arduino_GFX_Library.h>

// ========== 引脚定义 (ESP32-S3) ==========
#define TFT_DC    9
#define TFT_CS    10
#define TFT_SCLK  12
#define TFT_MOSI  11
#define TFT_RST   8
#define GFX_BL    7

// ========== 总线与显示对象 ==========
Arduino_DataBus *bus = new Arduino_ESP32SPI(TFT_DC, TFT_CS, TFT_SCLK, TFT_MOSI, GFX_NOT_DEFINED, FSPI);
Arduino_GFX *gfx = new Arduino_ST7789(bus, TFT_RST, 0, true, 240, 240);

// ========== 参数（整体放大 1.25 倍） ==========
#define SCREEN_W 240
#define SCREEN_H 240
#define BLACK    0x0000

#define MAX_FIRE    140     // 120 → 140
#define MAX_SMOKE    25
#define FIRE_X      120
#define FIRE_Y      218     // 不变，交叉点
#define FIRE_SPREAD  55     // 45 → 55

struct Particle {
  float x, y, vx, vy;
  int life, maxLife;
  uint16_t color;
  int size;
  bool active;
  int px, py, ps;
};

Particle fire[MAX_FIRE];
Particle smoke[MAX_SMOKE];

uint16_t color565(uint8_t r, uint8_t g, uint8_t b) {
  return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}

uint16_t fireColor(float t) {
  float r, g, b;
  if (t < 0.2f) {
    float u = t / 0.2f;
    r = 255; g = 255 - 60 * u; b = 235 - 235 * u;
  } else if (t < 0.55f) {
    float u = (t - 0.2f) / 0.35f;
    r = 255; g = 195 - 115 * u; b = 0;
  } else {
    float u = (t - 0.55f) / 0.45f;
    r = 255 - 155 * u; g = 80 - 60 * u; b = 0;
  }
  return color565((uint8_t)r, (uint8_t)g, (uint8_t)b);
}

uint16_t smokeColor(float t) {
  int v = (int)(90 * (1.0f - t));
  if (v < 12) v = 12;
  return color565(v, v, v);
}

// ========== 粒子生成（放大版） ==========
void spawnFire() {
  for (int i = 0; i < MAX_FIRE; i++) {
    if (!fire[i].active) {
      Particle &p = fire[i];
      int r1 = random(-FIRE_SPREAD, FIRE_SPREAD);
      int r2 = random(-FIRE_SPREAD, FIRE_SPREAD);
      int r3 = random(-FIRE_SPREAD, FIRE_SPREAD);
      p.x = FIRE_X + (r1 + r2 + r3) / 3;
      p.y = FIRE_Y - random(0, 12);
      p.vx = random(-45, 45) / 100.0f;         // 横向扰动略增
      p.vy = -random(100, 230) / 100.0f;       // 90~200 → 100~230
      p.life = 0;
      p.maxLife = random(40, 90);              // 略长
      p.size = random(7, 14);                  // 6~12 → 7~14
      p.color = fireColor(0);
      p.active = true;
      p.px = -100; p.py = -100; p.ps = 0;
      return;
    }
  }
}

void spawnSmoke() {
  for (int i = 0; i < MAX_SMOKE; i++) {
    if (!smoke[i].active) {
      Particle &p = smoke[i];
      p.x = FIRE_X + random(-35, 35);          // 30 → 35
      p.y = FIRE_Y - 75 + random(-15, 15);     // 70 → 75
      p.vx = random(-25, 25) / 100.0f;
      p.vy = -random(25, 60) / 100.0f;
      p.life = 0;
      p.maxLife = random(120, 220);
      p.size = random(3, 5);
      p.color = smokeColor(0);
      p.active = true;
      p.px = -100; p.py = -100; p.ps = 0;
      return;
    }
  }
}

void updateParticle(Particle &p, bool isSmoke) {
  p.x += p.vx;
  p.y += p.vy;
  p.life++;

  if (isSmoke) {
    p.vx += (random(-10, 10) / 100.0f) * 0.03f;
    p.vy *= 0.998f;
    if (p.life % 10 == 0 && p.size < 9) p.size++;
  } else {
    p.vx += (random(-40, 40) / 100.0f) * 0.10f;
    p.vx *= 0.95f;
    p.vy *= 0.985f;
  }

  float t = (float)p.life / (float)p.maxLife;
  p.color = isSmoke ? smokeColor(t) : fireColor(t);

  if (p.life >= p.maxLife || p.y < -15 || p.x < -30 || p.x > SCREEN_W + 30) {
    p.active = false;
  }
}

// ========== 木柴：整体放大 1.25 倍，仍然低矮贴底 ==========
void drawWood() {
  uint16_t wood      = color565(130, 80, 40);
  uint16_t woodDark  = color565(85, 52, 25);
  uint16_t woodLight = color565(175, 115, 60);
  uint16_t woodMid   = color565(110, 68, 34);

  // 底部横向基座：宽 160（x=40~200），高度不变贴屏幕底
  gfx->fillRect(40, 232, 160, 10, woodMid);
  gfx->fillRect(40, 232, 160,  3, woodLight);
  gfx->fillRect(40, 239, 160,  3, woodDark);

  // 后斜木头（暗色）：每段宽 28（原 22），阶梯更宽
  gfx->fillRect(141, 226, 28, 12, woodDark);
  gfx->fillRect(113, 220, 28, 12, woodDark);
  gfx->fillRect( 85, 214, 28, 12, woodDark);
  gfx->fillRect( 57, 208, 28, 12, woodDark);

  // 前斜木头（亮色）：与后斜交叉成 X
  gfx->fillRect( 71, 226, 28, 12, wood);
  gfx->fillRect( 99, 220, 28, 12, wood);
  gfx->fillRect(127, 214, 28, 12, wood);
  gfx->fillRect(155, 208, 28, 12, wood);

  // 前斜木头高光（顶部 3px）
  gfx->fillRect( 71, 226, 28,  3, woodLight);
  gfx->fillRect( 99, 220, 28,  3, woodLight);
  gfx->fillRect(127, 214, 28,  3, woodLight);
  gfx->fillRect(155, 208, 28,  3, woodLight);
}

void drawParticle(Particle &p) {
  int x = (int)p.x - p.size / 2;
  int y = (int)p.y - p.size / 2;
  int s = p.size;
  if (x < 0) x = 0;
  if (y < 0) y = 0;
  if (x + s > SCREEN_W) x = SCREEN_W - s;
  if (y + s > SCREEN_H) y = SCREEN_H - s;
  p.px = x; p.py = y; p.ps = s;
  gfx->fillRect(x, y, s, s, p.color);
}

void setup() {
  Serial.begin(115200);

  #ifdef GFX_BL
  pinMode(GFX_BL, OUTPUT);
  digitalWrite(GFX_BL, HIGH);
  #endif

  if (!gfx->begin()) {
    Serial.println("gfx->begin() failed!");
  } else {
    Serial.println("gfx->begin() succeeded.");
  }

  gfx->fillScreen(BLACK);

  for (int i = 0; i < MAX_FIRE;  i++) fire[i].active  = false;
  for (int i = 0; i < MAX_SMOKE; i++) smoke[i].active = false;

  drawWood();
}

void loop() {
  // 1) 擦除上一帧
  for (int i = 0; i < MAX_FIRE; i++) {
    if (fire[i].active && fire[i].ps > 0)
      gfx->fillRect(fire[i].px, fire[i].py, fire[i].ps, fire[i].ps, BLACK);
  }
  for (int i = 0; i < MAX_SMOKE; i++) {
    if (smoke[i].active && smoke[i].ps > 0)
      gfx->fillRect(smoke[i].px, smoke[i].py, smoke[i].ps, smoke[i].ps, BLACK);
  }

  // 2) 更新粒子
  for (int i = 0; i < MAX_FIRE;  i++) if (fire[i].active)  updateParticle(fire[i], false);
  for (int i = 0; i < MAX_SMOKE; i++) if (smoke[i].active) updateParticle(smoke[i], true);

  // 3) 生成新粒子
  for (int k = 0; k < 5; k++) {
    if (random(0, 100) < 65) spawnFire();
  }
  if (random(0, 100) < 18) spawnSmoke();

  // 4) 重画木柴
  drawWood();

  // 5) 绘制新粒子
  for (int i = 0; i < MAX_FIRE;  i++) if (fire[i].active)  drawParticle(fire[i]);
  for (int i = 0; i < MAX_SMOKE; i++) if (smoke[i].active) drawParticle(smoke[i]);

  delay(15);
}