#include <Arduino_GFX_Library.h>
#include <math.h>
#include "esp_heap_caps.h"

#define TFT_BL 7
#define SCREEN_W 240
#define SCREEN_H 240

// 透明盒/棱镜摆件：水平镜像
#define PRISM_MIRROR_H 1
#define PRISM_MIRROR_V 0

// 四周黑边遮罩，防止露出屏幕矩形边
#define EDGE_MASK 10

// 屏幕引脚：DC=9 CS=10 CLK=12 MOSI=11 RST=8
Arduino_DataBus *bus = new Arduino_ESP32SPI(
  9, 10, 12, 11, GFX_NOT_DEFINED
);

Arduino_GFX *display = new Arduino_ST7789(
  bus, 8, 0, true,
  240, 240,
  0, 0, 0, 80
);

// =====================================
// 子类：内部 SRAM DMA 帧缓冲 + 发光叠加
// =====================================
class Arduino_Canvas_InternalSRAM : public Arduino_Canvas {
public:
  Arduino_Canvas_InternalSRAM(int16_t w, int16_t h, Arduino_G *output,
                              int16_t output_x = 0, int16_t output_y = 0,
                              uint8_t rotation = 0)
    : Arduino_Canvas(w, h, output, output_x, output_y, rotation) {}

  bool begin(int32_t speed = GFX_NOT_DEFINED) override {
    size_t size = (size_t)_width * _height * sizeof(uint16_t);

    _framebuffer = (uint16_t *)heap_caps_malloc(
      size,
      MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT | MALLOC_CAP_DMA
    );

    if (!_framebuffer) {
      Serial.println("FATAL: internal SRAM alloc failed");
      return false;
    }

    if (speed != GFX_NOT_DEFINED) {
      _output->begin(speed);
    } else {
      _output->begin();
    }
    return true;
  }

  inline void clearFB() {
    memset(_framebuffer, 0, (size_t)_width * _height * sizeof(uint16_t));
  }

  // 加法混合发光点 + 镜像 + 黑边
  inline void addPix(int x, int y, uint16_t c, uint16_t inten) {
#if PRISM_MIRROR_H
    x = _width - 1 - x;
#endif
#if PRISM_MIRROR_V
    y = _height - 1 - y;
#endif
    if (x < EDGE_MASK || x >= _width - EDGE_MASK ||
        y < EDGE_MASK || y >= _height - EDGE_MASK) return;

    uint16_t d = _framebuffer[y * _width + x];
    int r = ((d >> 11) & 0x1F) + (int)((((c >> 11) & 0x1F) * inten) >> 8);
    int g = ((d >>  5) & 0x3F) + (int)((((c >>  5) & 0x3F) * inten) >> 8);
    int b = ( d        & 0x1F) + (int)((( c        & 0x1F) * inten) >> 8);

    if (r > 31) r = 31;
    if (g > 63) g = 63;
    if (b > 31) b = 31;

    _framebuffer[y * _width + x] =
      (uint16_t)((r << 11) | (g << 5) | b);
  }

  inline void addGlow(int x, int y, uint16_t c, uint16_t inten) {
    addPix(x, y, c, inten);
    uint16_t h = inten >> 2;
    addPix(x - 1, y, c, h);
    addPix(x + 1, y, c, h);
    addPix(x, y - 1, c, h);
    addPix(x, y + 1, c, h);
  }
};

Arduino_Canvas_InternalSRAM *gfx = nullptr;

// =====================================
// 参数
// =====================================
#define MAX_ROCKETS   4
#define MAX_PARTICLES 750
#define MAX_SNOW      70
#define MAX_SPARKS    48
#define TREE_DOTS     560
#define HALO_DOTS     140
#define GROUND_DOTS   90
#define RING_DOTS     64

#define BLACK      0x0000
#define WHITE      0xFFFF
#define GOLD       0xFEA0
#define RED        0xF800
#define PINK       0xF81F
#define CYAN       0x07FF
#define BLUE       0x001F
#define GREEN      0x07E0
#define PURPLE     0x801F
#define ORANGE     0xFD20
#define AQUA       0x05FF
#define ICE_BLUE   0x7DFF
#define DEEP_BLUE  0x10A2

struct Rocket {
  float x, y;
  float targetY;
  float speed;
  uint16_t color;
  int type;
  bool active;
};

struct Particle {
  float x, y;
  float oldX, oldY;
  float vx, vy;
  float gravity;
  float drag;
  int life;
  int maxLife;
  int size;
  uint16_t color;
  bool active;
  bool sparkle;
};

struct TreeDot {
  float x, y, z;
  uint16_t color;
  uint8_t phase;
  uint8_t bright;
};

struct HaloDot {
  float x, y;
  uint16_t color;
};

struct GroundDot {
  float x, y;
  uint16_t color;
  uint8_t phase;
};

struct Snowflake {
  float x, y;
  float vy, drift, phase;
  int size;
  uint16_t color;
  bool active;
};

struct RingDot {
  float ang;
  uint16_t color;
};

Rocket rockets[MAX_ROCKETS];
Particle particles[MAX_PARTICLES];
TreeDot treeDots[TREE_DOTS];
HaloDot haloDots[HALO_DOTS];
GroundDot groundDots[GROUND_DOTS];
Snowflake snows[MAX_SNOW];
RingDot ringDots[RING_DOTS];

unsigned long lastFrame = 0;
unsigned long nextLaunch = 0;
float gTime = 0.0f;
float rotY = 0.0f;

uint16_t fireworkColors[] = {
  GOLD, WHITE, ICE_BLUE, AQUA,
  CYAN, GREEN, PINK, ORANGE
};
#define FW_COLOR_COUNT 8

static inline float rndf(float a, float b) {
  return a + (b - a) * (random(10000) / 10000.0f);
}

static inline uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
  return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

uint16_t randomFireworkColor() {
  return fireworkColors[random(0, FW_COLOR_COUNT)];
}

int findFreeParticle() {
  for (int i = 0; i < MAX_PARTICLES; i++) {
    if (!particles[i].active) return i;
  }
  return -1;
}

void addParticle(
  float x, float y,
  float vx, float vy,
  uint16_t color,
  int life,
  float gravity,
  int size,
  bool sparkle
) {
  int id = findFreeParticle();
  if (id < 0) return;

  Particle &p = particles[id];
  p.x = x;
  p.y = y;
  p.oldX = x;
  p.oldY = y;
  p.vx = vx;
  p.vy = vy;
  p.gravity = gravity;
  p.drag = 0.985f;
  p.life = life;
  p.maxLife = life;
  p.size = size;
  p.color = color;
  p.active = true;
  p.sparkle = sparkle;
}

void addCrackle(float x, float y, uint16_t color) {
  for (int i = 0; i < 8; i++) {
    float a = 6.28318f * i / 8.0f;
    float speed = random(7, 16) / 10.0f;
    addParticle(
      x, y,
      cosf(a) * speed,
      sinf(a) * speed,
      (i % 3 == 0) ? WHITE : color,
      random(16, 28),
      0.045f,
      1,
      true
    );
  }
}

// =====================================
// 初始化树、光晕、地面、光环、雪
// =====================================
void initSceneStatic() {
  const float cx = 120.0f;
  const float yTop = 66.0f;
  const float yBot = 196.0f;
  const float baseR = 48.0f;

  for (int i = 0; i < TREE_DOTS; i++) {
    float t;
    float angle;
    float r;

    if (i < 210) {
      // 螺旋花环
      t = (float)i / 210.0f;
      angle = t * 6.5f * 6.28318f;
      r = (1.0f - t) * baseR * (0.88f + 0.12f * sinf(t * 38.0f));
    } else if (i < 390) {
      // 分层枝叶
      t = (float)(i - 210) / 180.0f;
      int layer = (int)(t * 10.0f);
      float layerT = (layer + 0.5f) / 10.0f;
      angle = rndf(0, 6.28318f);
      r = (1.0f - layerT) * baseR * rndf(0.55f, 1.0f);
      t = layerT + rndf(-0.03f, 0.03f);
    } else {
      // 内部填充粒子
      t = rndf(0.0f, 1.0f);
      angle = rndf(0, 6.28318f);
      r = (1.0f - t) * baseR * rndf(0.12f, 0.92f);
    }

    if (t < 0) t = 0;
    if (t > 1) t = 1;

    float y = yBot - t * (yBot - yTop);
    float x = cosf(angle) * r;
    float z = sinf(angle) * r;

    // 上蓝白 -> 下青绿
    uint8_t cr = (uint8_t)(150 + (70  - 150) * t);
    uint8_t cg = (uint8_t)(225 + (255 - 225) * t);
    uint8_t cb = (uint8_t)(255 + (190 - 255) * t);
    uint16_t c = rgb565(cr, cg, cb);

    // 少量白色/金色高光
    int pick = random(0, 100);
    if (pick < 12) c = WHITE;
    else if (pick < 18) c = GOLD;
    else if (pick < 24) c = PINK;

    treeDots[i].x = x;
    treeDots[i].y = y;
    treeDots[i].z = z;
    treeDots[i].color = c;
    treeDots[i].phase = random(0, 255);
    treeDots[i].bright = 1;
  }

  // 背景暗蓝光晕
  for (int i = 0; i < HALO_DOTS; i++) {
    float a = rndf(0, 6.28318f);
    float rr = sqrtf(rndf(0, 1)) * 78.0f;
    haloDots[i].x = 120.0f + cosf(a) * rr;
    haloDots[i].y = 132.0f + sinf(a) * rr * 0.95f;
    haloDots[i].color = (rr < 42) ? 0x18E3 : 0x0841;
  }

  // 底部雪地光斑
  for (int i = 0; i < GROUND_DOTS; i++) {
    float a = rndf(0, 6.28318f);
    float rr = sqrtf(rndf(0, 1));
    groundDots[i].x = 120.0f + cosf(a) * rr * 64.0f;
    groundDots[i].y = 194.0f + sinf(a) * rr * 10.0f;

    int pick = random(0, 100);
    uint16_t c;
    if (pick < 45) c = ICE_BLUE;
    else if (pick < 75) c = WHITE;
    else if (pick < 92) c = GREEN;
    else c = GOLD;

    groundDots[i].color = c;
    groundDots[i].phase = random(0, 255);
  }

  // 底部环绕光环
  for (int i = 0; i < RING_DOTS; i++) {
    ringDots[i].ang = i * 6.28318f / RING_DOTS;
    ringDots[i].color = (i % 3 == 0) ? WHITE : AQUA;
  }
}

void initSnow() {
  for (int i = 0; i < MAX_SNOW; i++) {
    snows[i].x = rndf(0, SCREEN_W);
    snows[i].y = rndf(0, SCREEN_H);
    snows[i].vy = rndf(12.0f, 36.0f);
    snows[i].drift = rndf(0.6f, 1.4f);
    snows[i].phase = rndf(0, 6.28318f);
    snows[i].size = (i % 6 == 0) ? 2 : 1;
    snows[i].color = (i % 5 == 0) ? WHITE : ICE_BLUE;
    snows[i].active = true;
  }
}

// =====================================
// 绘制静态背景与树
// =====================================
void drawHalo() {
  for (int i = 0; i < HALO_DOTS; i++) {
    gfx->addPix((int)haloDots[i].x, (int)haloDots[i].y, haloDots[i].color, 90);
  }
}

void drawTree(float t) {
  float ca = cosf(rotY);
  float sa = sinf(rotY);
  const float camZ = 300.0f;

  for (int i = 0; i < TREE_DOTS; i++) {
    float x = treeDots[i].x;
    float y = treeDots[i].y;
    float z = treeDots[i].z;

    float rx = x * ca - z * sa;
    float rz = x * sa + z * ca;
    float persp = camZ / (camZ + rz);

    float sx = 120.0f + rx * persp * 1.12f;
    float sy = 126.0f + (y - 131.0f) * persp * 1.12f;

    float bt = (persp - 0.83f) * 2.6f;
    if (bt < 0) bt = 0;
    if (bt > 1) bt = 1;

    float inten = 0.38f + 0.62f * bt;
    inten *= 0.72f + 0.28f * sinf(t * 3.6f + treeDots[i].phase * 0.05f);

    gfx->addGlow((int)sx, (int)sy, treeDots[i].color,
                 (uint16_t)(inten * 255.0f));
  }
}

void drawStar(float t) {
  const int cx = 120;
  const int cy = 50;
  float pulse = 0.72f + 0.28f * sinf(t * 4.6f);
  int len = (int)(20.0f + 8.0f * pulse);
  uint16_t c = rgb565(235, 245, 255);

  for (int i = 1; i <= len; i++) {
    float f = 1.0f - (float)i / (float)len;
    f = f * f;
    uint16_t inten = (uint16_t)(f * 255.0f * pulse);

    gfx->addPix(cx + i, cy, c, inten);
    gfx->addPix(cx - i, cy, c, inten);
    gfx->addPix(cx, cy + i, c, inten);
    gfx->addPix(cx, cy - i, c, inten);

    uint16_t d = (uint16_t)(inten * 0.55f);
    gfx->addPix(cx + i, cy + i, c, d);
    gfx->addPix(cx - i, cy + i, c, d);
    gfx->addPix(cx + i, cy - i, c, d);
    gfx->addPix(cx - i, cy - i, c, d);
  }
  gfx->addGlow(cx, cy, WHITE, 255);
}

void drawGround(float t) {
  for (int i = 0; i < GROUND_DOTS; i++) {
    float k = 0.55f + 0.45f * sinf(t * 2.8f + groundDots[i].phase * 0.06f);
    gfx->addGlow((int)groundDots[i].x, (int)groundDots[i].y,
                 groundDots[i].color, (uint16_t)(k * 160.0f));
  }
}

void drawRing(float t) {
  const float camZ = 300.0f;
  for (int i = 0; i < RING_DOTS; i++) {
    float a = ringDots[i].ang + rotY * 1.5f;
    float x = cosf(a) * 68.0f;
    float z = sinf(a) * 68.0f;
    float persp = camZ / (camZ + z);

    float sx = 120.0f + x * persp * 1.12f;
    float sy = 126.0f + (194.0f - 131.0f) * persp * 1.12f;

    float bt = (persp - 0.80f) * 2.0f;
    if (bt < 0) bt = 0;
    if (bt > 1) bt = 1;

    float inten = 0.28f + 0.72f * bt;
    inten *= 0.75f + 0.25f * sinf(t * 4.0f + i * 0.5f);

    gfx->addGlow((int)sx, (int)sy, ringDots[i].color,
                 (uint16_t)(inten * 220.0f));
  }
}

// =====================================
// 烟花
// =====================================
void spawnRocket() {
  int id = -1;
  for (int i = 0; i < MAX_ROCKETS; i++) {
    if (!rockets[i].active) { id = i; break; }
  }
  if (id < 0) return;

  static int side = 0;
  float x = (side == 0) ? rndf(30.0f, 78.0f) : rndf(162.0f, 210.0f);
  side ^= 1;

  rockets[id].x = x;
  rockets[id].y = 205.0f;
  rockets[id].targetY = rndf(50.0f, 118.0f);
  rockets[id].speed = rndf(95.0f, 140.0f);
  rockets[id].color = randomFireworkColor();
  rockets[id].type = random(0, 3);
  rockets[id].active = true;
}

void explodeRocket(Rocket &r) {
  int count = 26 + random(0, 12);
  float spd = rndf(55.0f, 110.0f);

  for (int i = 0; i < count; i++) {
    float a = rndf(0, 6.28318f);
    float s = spd * rndf(0.35f, 1.0f);
    uint16_t c = (i % 4 == 0) ? WHITE : r.color;
    addParticle(
      r.x, r.y,
      cosf(a) * s,
      sinf(a) * s,
      c,
      random(38, 68),
      0.08f,
      (i % 5 == 0) ? 2 : 1,
      true
    );
  }
  addCrackle(r.x, r.y, r.color);
}

void updateFireworks(float dt) {
  // 自动发射
  if (millis() > nextLaunch) {
    spawnRocket();
    nextLaunch = millis() + random(900, 1600);
  }

  // 火箭上升
  for (int i = 0; i < MAX_ROCKETS; i++) {
    if (!rockets[i].active) continue;

    rockets[i].y -= rockets[i].speed * dt;
    addParticle(
      rockets[i].x + rndf(-1.0f, 1.0f),
      rockets[i].y,
      rndf(-8.0f, 8.0f),
      rndf(8.0f, 22.0f),
      rockets[i].color,
      18,
      0.02f,
      1,
      true
    );

    if (rockets[i].y <= rockets[i].targetY) {
      explodeRocket(rockets[i]);
      rockets[i].active = false;
    }
  }

  // 粒子更新
  for (int i = 0; i < MAX_PARTICLES; i++) {
    Particle &p = particles[i];
    if (!p.active) continue;

    p.oldX = p.x;
    p.oldY = p.y;

    p.x += p.vx * dt;
    p.y += p.vy * dt;
    p.vy += p.gravity * dt;

    p.vx *= p.drag;
    p.vy *= p.drag;

    p.life--;
    if (p.life <= 0) p.active = false;
  }
}

void drawFireworks() {
  for (int i = 0; i < MAX_PARTICLES; i++) {
    Particle &p = particles[i];
    if (!p.active) continue;

    float f = (float)p.life / (float)p.maxLife;
    if (f < 0) f = 0;
    if (f > 1) f = 1;

    float flicker = p.sparkle ? (0.65f + 0.35f * sinf(gTime * 28.0f + i)) : 1.0f;
    uint16_t inten = (uint16_t)(f * flicker * 255.0f);

    // 拖尾
    int steps = 3;
    for (int s = 0; s < steps; s++) {
      float u = (float)s / steps;
      float tx = p.oldX + (p.x - p.oldX) * u;
      float ty = p.oldY + (p.y - p.oldY) * u;
      gfx->addPix((int)tx, (int)ty, p.color, (uint16_t)(inten * 0.55f));
    }

    gfx->addGlow((int)p.x, (int)p.y, p.color, inten);
  }
}

// =====================================
// 雪花
// =====================================
void updateSnow(float dt) {
  for (int i = 0; i < MAX_SNOW; i++) {
    if (!snows[i].active) continue;

    snows[i].y += snows[i].vy * dt;
    snows[i].x += sinf(gTime * 0.9f * snows[i].drift + snows[i].phase)
                  * 12.0f * dt;

    if (snows[i].y > SCREEN_H + 4) {
      snows[i].y = -4;
      snows[i].x = rndf(0, SCREEN_W);
    }
    if (snows[i].x < 0) snows[i].x += SCREEN_W;
    if (snows[i].x > SCREEN_W) snows[i].x -= SCREEN_W;
  }
}

void drawSnow() {
  for (int i = 0; i < MAX_SNOW; i++) {
    if (!snows[i].active) continue;

    float tw = 0.45f + 0.55f * (0.5f + 0.5f * sinf(gTime * 2.0f + snows[i].phase));
    uint16_t inten = (uint16_t)(tw * 190.0f);

    int x = (int)snows[i].x;
    int y = (int)snows[i].y;

    gfx->addPix(x, y, snows[i].color, inten);
    if (snows[i].size >= 2) {
      uint16_t h = inten >> 1;
      gfx->addPix(x - 1, y, snows[i].color, h);
      gfx->addPix(x + 1, y, snows[i].color, h);
      gfx->addPix(x, y - 1, snows[i].color, h);
      gfx->addPix(x, y + 1, snows[i].color, h);
    }
  }
}

// =====================================
// setup / loop
// =====================================
void setup() {
  Serial.begin(115200);
  randomSeed(analogRead(0) + millis());

  pinMode(TFT_BL, OUTPUT);
  digitalWrite(TFT_BL, HIGH);

  gfx = new Arduino_Canvas_InternalSRAM(
    SCREEN_W, SCREEN_H, display, 0, 0, 0
  );

  if (!gfx->begin(80000000)) {
    Serial.println("gfx begin failed");
  }

  gfx->fillScreen(BLACK);

  initSceneStatic();
  initSnow();

  for (int i = 0; i < MAX_ROCKETS; i++) rockets[i].active = false;
  for (int i = 0; i < MAX_PARTICLES; i++) particles[i].active = false;

  nextLaunch = millis() + 500;
}

void loop() {
  unsigned long now = millis();
  if (now - lastFrame < 20) return;  // ~50fps

  float dt = (now - lastFrame) * 0.001f;
  if (dt > 0.08f) dt = 0.08f;
  if (dt <= 0.0f) dt = 0.001f;
  lastFrame = now;
  gTime += dt;

  rotY += dt * 0.55f;
  if (rotY > 6.2831853f) rotY -= 6.2831853f;

  gfx->clearFB();

  drawHalo();
  drawTree(gTime);
  drawRing(gTime);
  drawGround(gTime);
  drawStar(gTime);

  updateFireworks(dt);
  drawFireworks();

  updateSnow(dt);
  drawSnow();

  gfx->flush();
}