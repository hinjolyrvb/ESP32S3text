/*
 * ============================================================
 * ESP32-S3 N16R8 + 1.54 寸 ST7789 240x240
 * 手机网页切换动画：烟花 / 圣诞树 / 火堆 / 行星
 *
 * 使用方式：
 *   1. 手机连接 WiFi：esp
 *   2. 密码：12345678
 *   3. 浏览器打开：http://192.168.4.1
 *   4. 点击卡片即可切换屏幕效果
 *
 * 开发板：ESP32S3 Dev Module
 * 库：GFX Library for Arduino（Arduino_GFX_Library）
 * ============================================================
 */

#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <Arduino_GFX_Library.h>
#include <math.h>
#include <esp_heap_caps.h>
#include <esp_system.h>

// ============================================================
// 屏幕引脚（按你的接线）
// ============================================================
#define TFT_SCLK 12
#define TFT_MOSI 11
#define TFT_CS   10
#define TFT_DC   9
#define TFT_RST  8
#define TFT_BL   7

#define SCREEN_W 240
#define SCREEN_H 240

// 圣诞树项目的画面设置：水平镜像 + 四周黑边遮罩
#define PRISM_MIRROR_H 1
#define PRISM_MIRROR_V 0
#define EDGE_MASK 10

// ============================================================
// WiFi 热点设置
// ============================================================
static const char *AP_SSID = "esp";
static const char *AP_PASS = "12345678";

// ============================================================
// 公共颜色
// ============================================================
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

// ============================================================
// 屏幕总线与底层屏幕
// ============================================================
Arduino_DataBus *bus = new Arduino_ESP32SPI(
  TFT_DC, TFT_CS, TFT_SCLK, TFT_MOSI, GFX_NOT_DEFINED, FSPI
);

// 1.54 寸 240x240 ST7789 使用 row offset 80
Arduino_GFX *tft = new Arduino_ST7789(
  bus, TFT_RST, 0, true, SCREEN_W, SCREEN_H,
  0, 0, 0, 80
);

// ============================================================
// 内部 SRAM DMA 帧缓冲（烟花、圣诞树使用）
// ============================================================
class InternalCanvas : public Arduino_Canvas
{
public:
  InternalCanvas(int16_t w, int16_t h, Arduino_G *output,
                 int16_t output_x = 0, int16_t output_y = 0,
                 uint8_t rotation = 0)
    : Arduino_Canvas(w, h, output, output_x, output_y, rotation) {}

  bool begin(int32_t speed = GFX_NOT_DEFINED) override
  {
    if (!_framebuffer) {
      size_t bytes = (size_t)_width * _height * sizeof(uint16_t);
      _framebuffer = (uint16_t *)heap_caps_malloc(
        bytes,
        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT | MALLOC_CAP_DMA
      );
      if (!_framebuffer) {
        Serial.println("FATAL: internal SRAM canvas allocation failed");
        return false;
      }
    }

    if (!_output) {
      return false;
    }

    if (speed != GFX_NOT_DEFINED) {
      if (!_output->begin(speed)) {
        return false;
      }
    } else {
      if (!_output->begin()) {
        return false;
      }
    }
    return true;
  }

  inline void clearFB()
  {
    if (_framebuffer) {
      memset(_framebuffer, 0, (size_t)_width * _height * sizeof(uint16_t));
    }
  }

  // 发光叠加（圣诞树使用）
  inline void addPix(int x, int y, uint16_t c, uint16_t inten)
  {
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

  inline void addGlow(int x, int y, uint16_t c, uint16_t inten)
  {
    addPix(x, y, c, inten);
    uint16_t h = inten >> 2;
    addPix(x - 1, y, c, h);
    addPix(x + 1, y, c, h);
    addPix(x, y - 1, c, h);
    addPix(x, y + 1, c, h);
  }
};

InternalCanvas *canvas = new InternalCanvas(SCREEN_W, SCREEN_H, tft);

// ============================================================
// Web 服务器
// ============================================================
WebServer server(80);

const char *const EFFECT_NAMES[4] = {
  "烟花", "圣诞树", "火堆", "行星"
};

int currentEffect = 0;
int activeEffect = -1;

// ============================================================
// 烟花和圣诞树共用的粒子池
// 两个效果不会同时运行，共用一份存储可以节省约 42KB SRAM
// ============================================================
namespace particlePool {

constexpr int MAX_ROCKETS = 5;
constexpr int MAX_PARTICLES = 900;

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

Rocket rockets[MAX_ROCKETS];
Particle particles[MAX_PARTICLES];

} // namespace particlePool

// ============================================================
// 效果 0：烟花
// ============================================================
namespace fireworks {

constexpr int MAX_ROCKETS = particlePool::MAX_ROCKETS;
constexpr int MAX_PARTICLES = particlePool::MAX_PARTICLES;

using particlePool::Rocket;
using particlePool::Particle;
Rocket *const rockets = particlePool::rockets;
Particle *const particles = particlePool::particles;

unsigned long lastFrame = 0;
unsigned long nextLaunch = 0;

const uint16_t fireworkColors[] = {
  GOLD, PINK, CYAN, BLUE,
  GREEN, PURPLE, ORANGE,
  RED, WHITE, AQUA
};
constexpr int COLOR_COUNT = 10;

uint16_t randomFireworkColor()
{
  return fireworkColors[random(0, COLOR_COUNT)];
}

uint16_t dimColor(uint16_t c, float k)
{
  int r = ((c >> 11) & 31) * k;
  int g = ((c >> 5) & 63) * k;
  int b = (c & 31) * k;

  return ((r & 31) << 11) |
         ((g & 63) << 5) |
         (b & 31);
}

int findFreeParticle()
{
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
)
{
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
  p.drag = 0.985;

  p.life = life;
  p.maxLife = life;

  p.size = size;
  p.color = color;
  p.active = true;
  p.sparkle = sparkle;
}

void addCrackle(float x, float y, uint16_t color)
{
  for (int i = 0; i < 10; i++) {
    float a = 6.28318 * i / 10.0;
    float speed = random(8, 18) / 10.0;

    addParticle(
      x, y,
      cos(a) * speed,
      sin(a) * speed,
      (i % 3 == 0) ? WHITE : color,
      random(18, 30),
      0.045,
      1,
      true
    );
  }
}

void explode(float x, float y, int type, uint16_t mainColor)
{
  int count = random(65, 86);
  float rotation = random(0, 628) / 100.0;

  float spreadScale;

  int sizeType = random(0, 100);

  if (sizeType < 30) {
    spreadScale = random(65, 86) / 100.0;
  }
  else if (sizeType < 80) {
    spreadScale = random(90, 116) / 100.0;
  }
  else {
    spreadScale = random(120, 146) / 100.0;
  }

  float edgeDistance = min(
    min(x, SCREEN_W - 1 - x),
    min(y, SCREEN_H - 1 - y)
  );

  if (edgeDistance < 55) {
    float edgeScale = edgeDistance / 55.0 * 1.10;

    if (edgeScale < 0.55) {
      edgeScale = 0.55;
    }

    if (spreadScale > edgeScale) {
      spreadScale = edgeScale;
    }
  }

  for (int i = 0; i < count; i++) {
    float a = 0;
    float speed = 0;
    float vx = 0;
    float vy = 0;
    float gravity = 0.045;

    int life = random(48, 68);
    int size = random(1, 3);

    uint16_t c = mainColor;

    // 0：经典牡丹菊花
    if (type == 0) {
      a = 6.28318 * i / count + rotation;
      speed = random(15, 23) / 10.0;

      vx = cos(a) * speed;
      vy = sin(a) * speed;
    }

    // 1：金色柳树
    else if (type == 1) {
      a = 6.28318 * i / count + rotation;
      speed = random(13, 22) / 10.0;

      vx = cos(a) * speed;
      vy = sin(a) * speed * 0.72;

      gravity = 0.075;
      life = random(75, 95);
      c = GOLD;
      size = 2;
    }

    // 2：双层圆环
    else if (type == 2) {
      a = 6.28318 * i / count + rotation;
      speed = (i % 2 == 0) ? 1.25 : 2.15;

      vx = cos(a) * speed;
      vy = sin(a) * speed;

      c = (i % 2 == 0) ? mainColor : WHITE;
      life = 65;
    }

    // 3：爱心
    else if (type == 3) {
      a = 6.28318 * i / count;

      float sx = 16 * pow(sin(a), 3);

      float sy =
        13 * cos(a)
        - 5 * cos(2 * a)
        - 2 * cos(3 * a)
        - cos(4 * a);

      vx = sx * 0.72;
      vy = -sy * 0.72;

      c = PINK;
      life = 65;
      size = 2;
    }

    // 4：十字星芒
    else if (type == 4) {
      int arm = i % 4;
      a = arm * 1.5708 + random(-12, 13) / 100.0;

      speed = random(15, 23) / 10.0;

      vx = cos(a) * speed;
      vy = sin(a) * speed;

      c = (i % 4 == 0) ? WHITE : mainColor;
    }

    // 5：彩虹牡丹
    else if (type == 5) {
      a = 6.28318 * i / count + rotation;
      speed = random(13, 22) / 10.0;

      vx = cos(a) * speed;
      vy = sin(a) * speed;

      c = fireworkColors[(i / 8) % COLOR_COUNT];
      life = random(50, 72);
    }

    // 6：螺旋烟花
    else if (type == 6) {
      a = 6.28318 * i / count * 3.0 + rotation;

      speed = 1.0 + 0.9 * i / count;

      vx = cos(a) * speed;
      vy = sin(a) * speed;

      life = 65;
      c = (i % 4 == 0) ? WHITE : mainColor;
    }

    // 7：金色星雨
    else {
      a = 6.28318 * i / count + rotation;

      speed = random(13, 21) / 10.0;

      vx = cos(a) * speed;
      vy = sin(a) * speed * 0.8;

      gravity = 0.085;
      c = (i % 3 == 0) ? WHITE : GOLD;
      life = random(65, 88);
    }

    vx *= spreadScale;
    vy *= spreadScale;

    addParticle(
      x, y,
      vx, vy,
      c, life,
      gravity, size,
      random(0, 100) < 50
    );
  }

  // 中心闪光
  for (int i = 0; i < 12; i++) {
    float a = 6.28318 * i / 12.0;

    addParticle(
      x, y,
      cos(a) * 1.3 * spreadScale,
      sin(a) * 1.3 * spreadScale,
      WHITE,
      18,
      0.02,
      2,
      true
    );
  }

  // 二次小星爆
  if (random(0, 100) < 45) {
    for (int i = 0; i < 2; i++) {
      float a = random(0, 628) / 100.0;
      float d = random(8, 18) * spreadScale;

      addCrackle(
        x + cos(a) * d,
        y + sin(a) * d,
        mainColor
      );
    }
  }
}

void launchRocket()
{
  for (int i = 0; i < MAX_ROCKETS; i++) {
    if (!rockets[i].active) {
      Rocket &r = rockets[i];

      r.y = 238;

      // 12% 概率在边缘绽放
      if (random(0, 100) < 12) {
        int edge = random(0, 4);

        if (edge == 0) {
          r.x = random(38, 50);
          r.targetY = random(65, 175);
        }
        else if (edge == 1) {
          r.x = random(190, 202);
          r.targetY = random(65, 175);
        }
        else if (edge == 2) {
          r.x = random(65, 175);
          r.targetY = random(48, 58);
        }
        else {
          r.x = random(65, 175);
          r.targetY = random(182, 192);
        }
      }
      else {
        r.x = random(35, 206);
        r.targetY = random(65, 155);
      }

      r.speed = random(30, 43) / 10.0;
      r.color = randomFireworkColor();

      // 爱心概率 4%
      if (random(0, 100) < 4) {
        r.type = 3;
      }
      else {
        r.type = random(0, 7);
        if (r.type >= 3) r.type++;
      }

      r.active = true;
      return;
    }
  }
}

void updateRockets()
{
  for (int i = 0; i < MAX_ROCKETS; i++) {
    Rocket &r = rockets[i];
    if (!r.active) continue;

    float oldY = r.y;
    r.y -= r.speed;

    canvas->drawLine(
      (int)r.x, (int)oldY,
      (int)r.x, (int)r.y,
      dimColor(r.color, 0.45)
    );

    canvas->fillCircle(
      (int)r.x, (int)r.y,
      2, WHITE
    );

    canvas->drawPixel(
      (int)r.x, (int)r.y + 3,
      r.color
    );

    if (r.y <= r.targetY) {
      explode(r.x, r.y, r.type, r.color);
      r.active = false;
    }
  }
}

void updateParticles()
{
  for (int i = 0; i < MAX_PARTICLES; i++) {
    Particle &p = particles[i];
    if (!p.active) continue;

    p.oldX = p.x;
    p.oldY = p.y;

    p.vx *= p.drag;
    p.vy *= p.drag;

    p.vy += p.gravity;

    p.x += p.vx;
    p.y += p.vy;

    p.life--;

    if (
      p.life <= 0 ||
      p.x < -3 ||
      p.x > SCREEN_W + 3 ||
      p.y < -3 ||
      p.y > SCREEN_H + 3
    ) {
      p.active = false;
      continue;
    }

    float brightness = (float)p.life / p.maxLife;
    if (brightness > 1.0) brightness = 1.0;

    uint16_t tailColor = dimColor(p.color, brightness * 0.65);

    canvas->drawLine(
      (int)p.oldX, (int)p.oldY,
      (int)p.x, (int)p.y,
      tailColor
    );

    if (p.life > 5) {
      canvas->drawPixel(
        (int)p.x, (int)p.y,
        p.color
      );
    }

    if (p.sparkle && random(0, 100) < 42) {
      canvas->drawPixel(
        (int)p.x, (int)p.y,
        WHITE
      );
    }

    if (brightness > 0.65 && p.size > 1) {
      canvas->fillCircle(
        (int)p.x, (int)p.y,
        1, p.color
      );
    }
  }
}

void init()
{
  for (int i = 0; i < MAX_ROCKETS; i++) {
    rockets[i].active = false;
  }
  for (int i = 0; i < MAX_PARTICLES; i++) {
    particles[i].active = false;
  }

  canvas->fillScreen(BLACK);
  nextLaunch = millis() + 300;
  lastFrame = millis();
}

void loop()
{
  unsigned long now = millis();

  // 16ms 闸门，约 60fps 上限
  if (now - lastFrame < 16) {
    return;
  }

  lastFrame = now;

  canvas->fillScreen(BLACK);

  if ((long)(now - nextLaunch) >= 0) {
    launchRocket();

    nextLaunch = now + random(500, 900);

    if (random(0, 100) < 20) {
      launchRocket();
    }

    if (random(0, 100) < 3) {
      launchRocket();
    }
  }

  updateRockets();
  updateParticles();

  canvas->flush();
}

} // namespace fireworks

// ============================================================
// 效果 1：圣诞树
// ============================================================
namespace tree {

constexpr int MAX_ROCKETS = 4;
constexpr int MAX_PARTICLES = 750;
constexpr int MAX_SNOW = 70;
constexpr int MAX_SPARKS = 48;
constexpr int TREE_DOTS = 560;
constexpr int HALO_DOTS = 140;
constexpr int GROUND_DOTS = 90;
constexpr int RING_DOTS = 64;

using particlePool::Rocket;
using particlePool::Particle;
Rocket *const rockets = particlePool::rockets;
Particle *const particles = particlePool::particles;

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

TreeDot treeDots[TREE_DOTS];
HaloDot haloDots[HALO_DOTS];
GroundDot groundDots[GROUND_DOTS];
Snowflake snows[MAX_SNOW];
RingDot ringDots[RING_DOTS];

unsigned long lastFrame = 0;
unsigned long nextLaunch = 0;
float gTime = 0.0f;
float rotY = 0.0f;

const uint16_t fireworkColors[] = {
  GOLD, WHITE, ICE_BLUE, AQUA,
  CYAN, GREEN, PINK, ORANGE
};
constexpr int FW_COLOR_COUNT = 8;

static inline float rndf(float a, float b)
{
  return a + (b - a) * (random(10000) / 10000.0f);
}

static inline uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b)
{
  return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

uint16_t randomFireworkColor()
{
  return fireworkColors[random(0, FW_COLOR_COUNT)];
}

int findFreeParticle()
{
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
)
{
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

void addCrackle(float x, float y, uint16_t color)
{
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

void initSceneStatic()
{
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

void initSnow()
{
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

void drawHalo()
{
  for (int i = 0; i < HALO_DOTS; i++) {
    canvas->addPix((int)haloDots[i].x, (int)haloDots[i].y,
                   haloDots[i].color, 90);
  }
}

void drawTree(float t)
{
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

    canvas->addGlow((int)sx, (int)sy, treeDots[i].color,
                    (uint16_t)(inten * 255.0f));
  }
}

void drawStar(float t)
{
  const int cx = 120;
  const int cy = 50;
  float pulse = 0.72f + 0.28f * sinf(t * 4.6f);
  int len = (int)(20.0f + 8.0f * pulse);
  uint16_t c = rgb565(235, 245, 255);

  for (int i = 1; i <= len; i++) {
    float f = 1.0f - (float)i / (float)len;
    f = f * f;
    uint16_t inten = (uint16_t)(f * 255.0f * pulse);

    canvas->addPix(cx + i, cy, c, inten);
    canvas->addPix(cx - i, cy, c, inten);
    canvas->addPix(cx, cy + i, c, inten);
    canvas->addPix(cx, cy - i, c, inten);

    uint16_t d = (uint16_t)(inten * 0.55f);
    canvas->addPix(cx + i, cy + i, c, d);
    canvas->addPix(cx - i, cy + i, c, d);
    canvas->addPix(cx + i, cy - i, c, d);
    canvas->addPix(cx - i, cy - i, c, d);
  }
  canvas->addGlow(cx, cy, WHITE, 255);
}

void drawGround(float t)
{
  for (int i = 0; i < GROUND_DOTS; i++) {
    float k = 0.55f + 0.45f * sinf(t * 2.8f + groundDots[i].phase * 0.06f);
    canvas->addGlow((int)groundDots[i].x, (int)groundDots[i].y,
                    groundDots[i].color, (uint16_t)(k * 160.0f));
  }
}

void drawRing(float t)
{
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

    canvas->addGlow((int)sx, (int)sy, ringDots[i].color,
                    (uint16_t)(inten * 220.0f));
  }
}

void spawnRocket()
{
  int id = -1;
  for (int i = 0; i < MAX_ROCKETS; i++) {
    if (!rockets[i].active) {
      id = i;
      break;
    }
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

void explodeRocket(Rocket &r)
{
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

void updateFireworks(float dt)
{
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

void drawFireworks()
{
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
      canvas->addPix((int)tx, (int)ty, p.color, (uint16_t)(inten * 0.55f));
    }

    canvas->addGlow((int)p.x, (int)p.y, p.color, inten);
  }
}

void updateSnow(float dt)
{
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

void drawSnow()
{
  for (int i = 0; i < MAX_SNOW; i++) {
    if (!snows[i].active) continue;

    float tw = 0.45f + 0.55f * (0.5f + 0.5f * sinf(gTime * 2.0f + snows[i].phase));
    uint16_t inten = (uint16_t)(tw * 190.0f);

    int x = (int)snows[i].x;
    int y = (int)snows[i].y;

    canvas->addPix(x, y, snows[i].color, inten);
    if (snows[i].size >= 2) {
      uint16_t h = inten >> 1;
      canvas->addPix(x - 1, y, snows[i].color, h);
      canvas->addPix(x + 1, y, snows[i].color, h);
      canvas->addPix(x, y - 1, snows[i].color, h);
      canvas->addPix(x, y + 1, snows[i].color, h);
    }
  }
}

void init()
{
  for (int i = 0; i < particlePool::MAX_ROCKETS; i++) {
    rockets[i].active = false;
  }
  for (int i = 0; i < particlePool::MAX_PARTICLES; i++) {
    particles[i].active = false;
  }

  gTime = 0.0f;
  rotY = 0.0f;

  canvas->fillScreen(BLACK);
  initSceneStatic();
  initSnow();

  nextLaunch = millis() + 500;
  lastFrame = millis();
}

void loop()
{
  unsigned long now = millis();
  if (now - lastFrame < 20) return;  // 约 50fps

  float dt = (now - lastFrame) * 0.001f;
  if (dt > 0.08f) dt = 0.08f;
  if (dt <= 0.0f) dt = 0.001f;
  lastFrame = now;
  gTime += dt;

  rotY += dt * 0.55f;
  if (rotY > 6.2831853f) rotY -= 6.2831853f;

  canvas->clearFB();

  drawHalo();
  drawTree(gTime);
  drawRing(gTime);
  drawGround(gTime);
  drawStar(gTime);

  updateFireworks(dt);
  drawFireworks();

  updateSnow(dt);
  drawSnow();

  canvas->flush();
}

} // namespace tree

// ============================================================
// 效果 2：火堆
// ============================================================
namespace fire {

constexpr int MAX_FIRE = 140;
constexpr int MAX_SMOKE = 25;
constexpr int FIRE_X = 120;
constexpr int FIRE_Y = 218;
constexpr int FIRE_SPREAD = 55;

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

unsigned long lastFrame = 0;

uint16_t color565(uint8_t r, uint8_t g, uint8_t b)
{
  return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}

uint16_t fireColor(float t)
{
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

uint16_t smokeColor(float t)
{
  int v = (int)(90 * (1.0f - t));
  if (v < 12) v = 12;
  return color565(v, v, v);
}

void spawnFire()
{
  for (int i = 0; i < MAX_FIRE; i++) {
    if (!fire[i].active) {
      Particle &p = fire[i];
      int r1 = random(-FIRE_SPREAD, FIRE_SPREAD);
      int r2 = random(-FIRE_SPREAD, FIRE_SPREAD);
      int r3 = random(-FIRE_SPREAD, FIRE_SPREAD);
      p.x = FIRE_X + (r1 + r2 + r3) / 3;
      p.y = FIRE_Y - random(0, 12);
      p.vx = random(-45, 45) / 100.0f;
      p.vy = -random(100, 230) / 100.0f;
      p.life = 0;
      p.maxLife = random(40, 90);
      p.size = random(7, 14);
      p.color = fireColor(0);
      p.active = true;
      p.px = -100; p.py = -100; p.ps = 0;
      return;
    }
  }
}

void spawnSmoke()
{
  for (int i = 0; i < MAX_SMOKE; i++) {
    if (!smoke[i].active) {
      Particle &p = smoke[i];
      p.x = FIRE_X + random(-35, 35);
      p.y = FIRE_Y - 75 + random(-15, 15);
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

void updateParticle(Particle &p, bool isSmoke)
{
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

void drawWood()
{
  uint16_t wood      = color565(130, 80, 40);
  uint16_t woodDark  = color565(85, 52, 25);
  uint16_t woodLight = color565(175, 115, 60);
  uint16_t woodMid   = color565(110, 68, 34);

  // 底部横向基座
  tft->fillRect(40, 232, 160, 10, woodMid);
  tft->fillRect(40, 232, 160,  3, woodLight);
  tft->fillRect(40, 239, 160,  3, woodDark);

  // 后斜木头（暗色）
  tft->fillRect(141, 226, 28, 12, woodDark);
  tft->fillRect(113, 220, 28, 12, woodDark);
  tft->fillRect( 85, 214, 28, 12, woodDark);
  tft->fillRect( 57, 208, 28, 12, woodDark);

  // 前斜木头（亮色）
  tft->fillRect( 71, 226, 28, 12, wood);
  tft->fillRect( 99, 220, 28, 12, wood);
  tft->fillRect(127, 214, 28, 12, wood);
  tft->fillRect(155, 208, 28, 12, wood);

  // 前斜木头高光
  tft->fillRect( 71, 226, 28,  3, woodLight);
  tft->fillRect( 99, 220, 28,  3, woodLight);
  tft->fillRect(127, 214, 28,  3, woodLight);
  tft->fillRect(155, 208, 28,  3, woodLight);
}

void drawParticle(Particle &p)
{
  int x = (int)p.x - p.size / 2;
  int y = (int)p.y - p.size / 2;
  int s = p.size;
  if (x < 0) x = 0;
  if (y < 0) y = 0;
  if (x + s > SCREEN_W) x = SCREEN_W - s;
  if (y + s > SCREEN_H) y = SCREEN_H - s;
  p.px = x; p.py = y; p.ps = s;
  tft->fillRect(x, y, s, s, p.color);
}

void init()
{
  for (int i = 0; i < MAX_FIRE;  i++) fire[i].active  = false;
  for (int i = 0; i < MAX_SMOKE; i++) smoke[i].active = false;

  tft->fillScreen(BLACK);
  drawWood();
  lastFrame = millis();
}

void loop()
{
  unsigned long now = millis();

  // 15ms 闸门，替代原来的 delay(15)，切换网页时响应更快
  if (now - lastFrame < 15) return;
  lastFrame = now;

  // 1) 擦除上一帧
  for (int i = 0; i < MAX_FIRE; i++) {
    if (fire[i].active && fire[i].ps > 0)
      tft->fillRect(fire[i].px, fire[i].py, fire[i].ps, fire[i].ps, BLACK);
  }
  for (int i = 0; i < MAX_SMOKE; i++) {
    if (smoke[i].active && smoke[i].ps > 0)
      tft->fillRect(smoke[i].px, smoke[i].py, smoke[i].ps, smoke[i].ps, BLACK);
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
}

} // namespace fire

// ============================================================
// 效果 3：行星逆时针
// ============================================================
namespace planet {

const uint16_t COLOR_BG = 0x0003;
const float CX = 120.0f;
const float CY = 120.0f;
const float TILT = -0.28f;

struct Planet {
  float orbitA;
  float orbitB;
  float radius;
  float speed;
  float angle;
  int16_t x, y;
  uint16_t color;
  uint16_t glowColor;
  uint16_t hiColor;
  bool hasRing;
};

// 八大行星配置
Planet planets[] = {
  {28.0f,  24.0f, 2.4f, 1.45f, 0.40f, 0, 0, 0xCE79, 0x39E7, 0xFFFF, false},
  {39.5f,  33.7f, 3.4f, 1.05f, 1.90f, 0, 0, 0xFFE0, 0x7B60, 0xFFFF, false},
  {51.0f,  43.4f, 3.6f, 0.80f, 3.40f, 0, 0, 0x3DDF, 0x11A8, 0xBFFF, false},
  {62.5f,  53.1f, 2.8f, 0.62f, 5.00f, 0, 0, 0xFA60, 0x8180, 0xFECA, false},
  {74.0f,  62.8f, 5.4f, 0.44f, 1.00f, 0, 0, 0xFFF0, 0x8410, 0xFFFF, false},
  {85.5f,  72.5f, 4.4f, 0.34f, 2.40f, 0, 0, 0xFFE0, 0x7BC0, 0xFFFF, true},
  {97.0f,  82.2f, 3.8f, 0.26f, 3.80f, 0, 0, 0x7FFF, 0x1A8B, 0xDFFF, false},
  {108.0f, 92.0f, 3.8f, 0.20f, 5.40f, 0, 0, 0x3D9F, 0x1148, 0x9CFF, false}
};
const int NUM_PLANETS = sizeof(planets) / sizeof(planets[0]);

const float START_ANGLES[NUM_PLANETS] = {
  0.40f, 1.90f, 3.40f, 5.00f,
  1.00f, 2.40f, 3.80f, 5.40f
};

struct Star { int16_t x, y; uint16_t color; };
constexpr int NUM_STARS = 70;
Star stars[NUM_STARS];

unsigned long lastTime = 0;

void updatePlanetPos(Planet &p)
{
  float ox = p.orbitA * cosf(p.angle);
  float oy = p.orbitB * sinf(p.angle);
  float cosT = cosf(TILT);
  float sinT = sinf(TILT);
  p.x = (int16_t)roundf(CX + (ox * cosT - oy * sinT));
  p.y = (int16_t)roundf(CY + (ox * sinT + oy * cosT));
}

void drawSun()
{
  tft->fillCircle(CX, CY, 16, 0x1040);
  tft->fillCircle(CX, CY, 14, 0x3980);
  tft->fillCircle(CX, CY, 12, 0x7B40);
  tft->fillCircle(CX, CY, 10, 0xFE60);
  tft->fillCircle(CX, CY, 8,  0xFFE0);
  tft->fillCircle(CX, CY, 6,  0xFFFF);
}

void erasePlanet(const Planet &p)
{
  float eraseR = p.radius + (p.hasRing ? 9.5f : 4.5f);
  int rInt = (int)ceilf(eraseR);

  tft->fillCircle(p.x, p.y, rInt, COLOR_BG);

  float r2 = eraseR * eraseR;
  for (int i = 0; i < NUM_STARS; i++) {
    float dx = stars[i].x - p.x;
    float dy = stars[i].y - p.y;
    if (dx * dx + dy * dy <= r2) {
      tft->drawPixel(stars[i].x, stars[i].y, stars[i].color);
    }
  }
}

void drawSaturn(int16_t x, int16_t y, float r, uint16_t color, uint16_t glow, uint16_t hi)
{
  const int ringSteps = 16;
  float ringA = r + 5.0f, ringB = r * 0.45f;
  float ringTilt = TILT * 0.8f;
  float cosR = cosf(ringTilt), sinR = sinf(ringTilt);

  int prevX = 0, prevY = 0; bool hasPrev = false;

  // 星环后半圈
  for (int i = 0; i <= ringSteps / 2; i++) {
    float theta = PI + (PI * i) / (ringSteps / 2);
    float ox = ringA * cosf(theta), oy = ringB * sinf(theta);
    int px = (int)roundf(x + ox * cosR - oy * sinR);
    int py = (int)roundf(y + ox * sinR + oy * cosR);
    if (hasPrev) tft->drawLine(prevX, prevY, px, py, 0xCE59);
    prevX = px; prevY = py; hasPrev = true;
  }

  // 土星本体
  tft->fillCircle(x, y, (int)ceilf(r + 1.5f), glow);
  tft->fillCircle(x, y, (int)roundf(r), color);
  tft->fillCircle(x - (int)(r * 0.3f), y - (int)(r * 0.3f),
                  max(1, (int)(r * 0.4f)), hi);

  prevX = 0; prevY = 0; hasPrev = false;

  // 星环前半圈
  for (int i = 0; i <= ringSteps / 2; i++) {
    float theta = (PI * i) / (ringSteps / 2);
    float ox = ringA * cosf(theta), oy = ringB * sinf(theta);
    int px = (int)roundf(x + ox * cosR - oy * sinR);
    int py = (int)roundf(y + ox * sinR + oy * cosR);
    if (hasPrev) tft->drawLine(prevX, prevY, px, py, 0xEF5D);
    prevX = px; prevY = py; hasPrev = true;
  }
}

void drawPlanet(const Planet &p)
{
  if (p.hasRing) {
    drawSaturn(p.x, p.y, p.radius, p.color, p.glowColor, p.hiColor);
  } else {
    tft->fillCircle(p.x, p.y, (int)ceilf(p.radius + 1.5f), p.glowColor);
    tft->fillCircle(p.x, p.y, (int)roundf(p.radius), p.color);
    if (p.radius >= 3.0f) {
      int hx = p.x - (int)(p.radius * 0.3f);
      int hy = p.y - (int)(p.radius * 0.3f);
      tft->fillCircle(hx, hy, max(1, (int)(p.radius * 0.35f)), p.hiColor);
    }
  }
}

void initStars()
{
  for (int i = 0; i < NUM_STARS; i++) {
    float angle = random(0, 628) / 100.0f;
    float dist = random(35, 112);
    stars[i].x = constrain((int)(CX + dist * cosf(angle)), 3, 236);
    stars[i].y = constrain((int)(CY + dist * sinf(angle)), 3, 236);
    stars[i].color = (random(0, 3) == 0) ? 0xBDF7 : 0x630C;
  }
}

void init()
{
  tft->fillScreen(COLOR_BG);

  initStars();
  for (int i = 0; i < NUM_STARS; i++) {
    tft->drawPixel(stars[i].x, stars[i].y, stars[i].color);
  }

  drawSun();

  for (int i = 0; i < NUM_PLANETS; i++) {
    planets[i].angle = START_ANGLES[i];
    updatePlanetPos(planets[i]);
    drawPlanet(planets[i]);
  }

  lastTime = millis();
}

void loop()
{
  unsigned long now = millis();
  if (now - lastTime < 25) return; // 约 40FPS

  float dt = (now - lastTime) / 1000.0f;
  lastTime = now;
  if (dt > 0.08f) dt = 0.08f;

  // 1) 擦除旧位置
  for (int i = 0; i < NUM_PLANETS; i++) {
    erasePlanet(planets[i]);
  }

  // 2) 补画太阳
  drawSun();

  // 3) 逆时针旋转：角度递减
  for (int i = 0; i < NUM_PLANETS; i++) {
    planets[i].angle -= planets[i].speed * dt;
    if (planets[i].angle < 0.0f) {
      planets[i].angle += 2.0f * PI;
    }
    updatePlanetPos(planets[i]);
  }

  // 4) 绘制新位置
  for (int i = NUM_PLANETS - 1; i >= 0; i--) {
    drawPlanet(planets[i]);
  }
}

} // namespace planet

// ============================================================
// 屏幕切换
// ============================================================
void clearTargetScreen(int effect)
{
  if (effect == 0 || effect == 1) {
    canvas->fillScreen(BLACK);
  } else {
    tft->fillScreen(BLACK);
  }
}

void activateEffect(int effect)
{
  clearTargetScreen(effect);

  switch (effect) {
    case 0: fireworks::init(); break;
    case 1: tree::init();      break;
    case 2: fire::init();      break;
    case 3: planet::init();    break;
  }

  // 只有使用帧缓冲的效果才需要整帧刷新
  if (effect == 0 || effect == 1) {
    canvas->flush();
  }

  activeEffect = effect;
  Serial.printf("[Effect] %s\n", EFFECT_NAMES[effect]);
}

void runEffect(int effect)
{
  switch (effect) {
    case 0: fireworks::loop(); break;
    case 1: tree::loop();      break;
    case 2: fire::loop();      break;
    case 3: planet::loop();    break;
  }
}

// ============================================================
// 手机网页
// ============================================================
const char INDEX_HTML[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1, viewport-fit=cover">
<title>ESP32 屏幕切换</title>
<style>
:root{color-scheme:dark;--bg:#080b12;--panel:#111827;--line:#233047;--text:#f4f7fb;--muted:#8ea0ba;--accent:#5eead4}
*{box-sizing:border-box}
html,body{min-height:100%}
body{margin:0;padding:26px 16px 36px;font-family:-apple-system,BlinkMacSystemFont,"Segoe UI","PingFang SC","Microsoft YaHei",sans-serif;background:radial-gradient(900px 500px at 50% -20%,rgba(56,189,248,.16),transparent 65%),var(--bg);color:var(--text)}
.wrap{width:min(100%,560px);margin:0 auto}
.top{display:flex;align-items:center;justify-content:space-between;gap:12px}
.brand{display:flex;align-items:center;gap:10px;font-weight:700;font-size:15px;letter-spacing:.02em}
.brand-dot{display:inline-block;width:10px;height:10px;border-radius:50%;background:var(--accent);box-shadow:0 0 18px rgba(94,234,212,.9);flex:0 0 auto}
.online{font-size:12px;color:var(--muted);padding:6px 10px;border:1px solid var(--line);border-radius:999px;background:rgba(17,24,39,.7);white-space:nowrap}
h1{margin:26px 0 8px;font-size:32px;line-height:1.2;letter-spacing:-.03em}
.lead{margin:0;color:var(--muted);font-size:14px;line-height:1.7}
.now{margin-top:18px;display:flex;align-items:center;gap:10px;padding:14px 16px;border:1px solid var(--line);border-radius:16px;background:linear-gradient(135deg,rgba(17,24,39,.92),rgba(17,24,39,.62))}
.now-label{font-size:12px;color:var(--muted)}
.now-name{font-size:18px;font-weight:700}
.grid{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:12px;margin-top:14px}
.card{appearance:none;border:1px solid var(--line);background:linear-gradient(145deg,rgba(17,24,39,.98),rgba(17,24,39,.66));color:var(--text);border-radius:18px;padding:18px 16px 16px;text-align:left;cursor:pointer;min-height:138px;display:flex;flex-direction:column;position:relative;overflow:hidden;transition:transform .12s ease,border-color .2s ease,box-shadow .2s ease;font:inherit}
.card:hover{border-color:#3b4c69}
.card:active{transform:scale(.975)}
.card.active{border-color:rgba(94,234,212,.9);box-shadow:0 0 0 1px rgba(94,234,212,.22),0 16px 34px rgba(0,0,0,.35)}
.card.active::after{content:"正在显示";position:absolute;top:12px;right:10px;font-size:10px;color:#062a27;background:var(--accent);padding:4px 7px;border-radius:999px;font-weight:700}
.icon{font-size:28px;line-height:1;margin-bottom:14px}
.title{font-size:17px;font-weight:700}
.desc{font-size:12px;color:var(--muted);margin-top:4px;line-height:1.5}
.foot{margin-top:18px;padding:14px 16px;border:1px dashed var(--line);border-radius:14px;font-size:12px;color:var(--muted);line-height:1.8}
.foot b{color:#cbd5e1;font-weight:600}
.toast{position:fixed;left:50%;bottom:24px;transform:translate(-50%,16px);opacity:0;pointer-events:none;background:#e8fffb;color:#062a27;padding:11px 16px;border-radius:999px;font-size:13px;font-weight:700;transition:.2s;z-index:10}
.toast.show{opacity:1;transform:translate(-50%,0)}
@media(max-width:360px){.card{padding:14px}.title{font-size:15px}}
</style>
</head>
<body>
<div class="wrap">
  <div class="top">
    <div class="brand"><span class="brand-dot"></span>ESP32-S3 · ST7789</div>
    <div class="online" id="online">连接中…</div>
  </div>
  <h1>屏幕效果切换</h1>
  <p class="lead">手机连上热点后，点一下卡片，屏幕立即切换。</p>

  <div class="now">
    <span class="brand-dot"></span>
    <div>
      <div class="now-label">当前效果</div>
      <div class="now-name" id="currentName">—</div>
    </div>
  </div>

  <div class="grid">
    <button class="card" data-effect="0" type="button">
      <div class="icon">🎆</div>
      <div class="title">烟花</div>
      <div class="desc">彩色烟花，自动发射</div>
    </button>
    <button class="card" data-effect="1" type="button">
      <div class="icon">🎄</div>
      <div class="title">圣诞树</div>
      <div class="desc">旋转发光树，飘雪与烟花</div>
    </button>
    <button class="card" data-effect="2" type="button">
      <div class="icon">🔥</div>
      <div class="title">火堆</div>
      <div class="desc">木柴火焰，升腾烟雾</div>
    </button>
    <button class="card" data-effect="3" type="button">
      <div class="icon">🪐</div>
      <div class="title">行星</div>
      <div class="desc">八大行星逆时针公转</div>
    </button>
  </div>

  <div class="foot">
    WiFi：<b>esp</b>　密码：<b>12345678</b><br>
    控制页：<b>http://192.168.4.1</b><br>
    已连接设备：<b id="clients">0</b> 台
  </div>
</div>
<div class="toast" id="toast"></div>
<script>
(function () {
  var NAMES = ['烟花', '圣诞树', '火堆', '行星'];
  var active = -1;
  var changing = false;
  var cards = Array.prototype.slice.call(document.querySelectorAll('.card'));
  var currentName = document.getElementById('currentName');
  var online = document.getElementById('online');
  var clients = document.getElementById('clients');
  var toast = document.getElementById('toast');
  var toastTimer = null;

  function showToast(message) {
    toast.textContent = message;
    toast.classList.add('show');
    if (toastTimer) clearTimeout(toastTimer);
    toastTimer = setTimeout(function () {
      toast.classList.remove('show');
    }, 1800);
  }

  function paint(n) {
    if (n < 0 || n > 3) return;
    active = n;
    currentName.textContent = NAMES[n];
    cards.forEach(function (card) {
      card.classList.toggle('active', Number(card.getAttribute('data-effect')) === n);
    });
  }

  function loadStatus() {
    fetch('/status', { cache: 'no-store' })
      .then(function (res) {
        if (!res.ok) throw new Error('status');
        return res.json();
      })
      .then(function (s) {
        paint(Number(s.effect));
        clients.textContent = String(s.clients);
        online.textContent = '已连接';
        online.style.color = '#86efac';
      })
      .catch(function () {
        online.textContent = '未连接';
        online.style.color = '#fca5a5';
      });
  }

  function setEffect(n) {
    if (changing) return;
    changing = true;
    fetch('/set?effect=' + n, { cache: 'no-store' })
      .then(function (res) {
        if (!res.ok) throw new Error('set');
        paint(n);
        showToast('已切换到：' + NAMES[n]);
      })
      .catch(function () {
        showToast('切换失败，请检查连接');
        loadStatus();
      })
      .then(function () {
        changing = false;
      });
  }

  cards.forEach(function (card) {
    card.addEventListener('click', function () {
      setEffect(Number(card.getAttribute('data-effect')));
    });
  });

  loadStatus();
  setInterval(loadStatus, 2500);
})();
</script>
</body>
</html>
)rawliteral";

void handleRoot()
{
  server.sendHeader("Cache-Control", "no-store, no-cache, must-revalidate");
  server.send_P(200, "text/html; charset=utf-8", INDEX_HTML);
}

void handleStatus()
{
  int shown = activeEffect;
  if (shown < 0 || shown > 3) shown = 0;

  char json[160];
  snprintf(
    json, sizeof(json),
    "{\"effect\":%d,\"name\":\"%s\",\"clients\":%u}",
    shown,
    EFFECT_NAMES[shown],
    (unsigned)WiFi.softAPgetStationNum()
  );
  server.sendHeader("Cache-Control", "no-store, no-cache, must-revalidate");
  server.send(200, "application/json; charset=utf-8", json);
}

void handleSetEffect()
{
  if (!server.hasArg("effect")) {
    server.send(400, "text/plain; charset=utf-8", "missing effect");
    return;
  }

  String value = server.arg("effect");
  value.trim();

  if (value.length() != 1 || value[0] < '0' || value[0] > '3') {
    server.send(400, "text/plain; charset=utf-8", "bad effect");
    return;
  }

  currentEffect = value[0] - '0';

  server.sendHeader("Cache-Control", "no-store, no-cache, must-revalidate");
  server.send(200, "application/json; charset=utf-8", "{\"ok\":true}");
}

void initWebServer()
{
  server.on("/", HTTP_GET, handleRoot);
  server.on("/status", HTTP_GET, handleStatus);
  server.on("/set", HTTP_GET, handleSetEffect);
  server.on("/favicon.ico", HTTP_GET, []() {
    server.send(204);
  });
  server.onNotFound([]() {
    server.send(404, "text/plain; charset=utf-8", "Not Found");
  });

  server.begin();
  Serial.println("[Web] HTTP server started on port 80");
}

// ============================================================
// 开机画面
// ============================================================
void showStartingScreen()
{
  canvas->fillScreen(BLACK);
  canvas->setTextColor(WHITE);
  canvas->setTextSize(1);
  canvas->setCursor(68, 112);
  canvas->println("Starting Wi-Fi...");
  canvas->flush();
}

void showBootScreen(bool apOk)
{
  canvas->fillScreen(BLACK);

  canvas->setTextColor(WHITE);
  canvas->setTextSize(2);
  canvas->setCursor(30, 48);
  canvas->println("ESP32 Screen");

  canvas->setTextSize(1);

  if (apOk) {
    canvas->setTextColor(0x07FF);
    canvas->setCursor(50, 94);
    canvas->println("WiFi : esp");
    canvas->setCursor(50, 112);
    canvas->println("Pass : 12345678");
    canvas->setTextColor(0xFFFF);
    canvas->setCursor(50, 142);
    canvas->println("http://192.168.4.1");
    canvas->setCursor(50, 174);
    canvas->println("Phone -> WiFi -> Browser");
  } else {
    canvas->setTextColor(0xF800);
    canvas->setCursor(63, 110);
    canvas->println("WiFi AP FAILED");
    canvas->setTextColor(0xFFFF);
    canvas->setCursor(67, 132);
    canvas->println("Check Serial Monitor");
  }

  canvas->flush();
}

// ============================================================
// setup
// ============================================================
void setup()
{
  Serial.begin(115200);
  delay(250);

  randomSeed(esp_random());

  pinMode(TFT_BL, OUTPUT);
  digitalWrite(TFT_BL, HIGH);

  Serial.println();
  Serial.println("==========================================");
  Serial.println(" ESP32-S3 ST7789 Web Screen Switcher");
  Serial.println("==========================================");

  if (!canvas->begin(60000000)) {
    Serial.println("FATAL: canvas/display init failed");
    while (true) {
      delay(1000);
    }
  }

  showStartingScreen();

  // 开启手机热点
  WiFi.persistent(false);
  WiFi.mode(WIFI_AP);
  WiFi.setSleep(false);
  delay(300);

  IPAddress apIp(192, 168, 4, 1);
  WiFi.softAPConfig(apIp, apIp, IPAddress(255, 255, 255, 0));

  bool apOk = WiFi.softAP(AP_SSID, AP_PASS, 1, 0, 4);
  delay(500);

  if (apOk) {
    Serial.print("[WiFi] SSID : "); Serial.println(AP_SSID);
    Serial.print("[WiFi] Pass : "); Serial.println(AP_PASS);
    Serial.print("[WiFi] URL  : http://"); Serial.println(WiFi.softAPIP());
  } else {
    Serial.println("[WiFi] softAP start failed");
  }
  Serial.printf("[MEM] Free heap after Wi-Fi: %u bytes\n",
                (unsigned)ESP.getFreeHeap());

  currentEffect = 0;
  activeEffect = -1;

  initWebServer();
  showBootScreen(apOk);

  delay(1200);

  activateEffect(currentEffect);
}

// ============================================================
// loop
// ============================================================
void loop()
{
  // 处理网页请求
  server.handleClient();

  // 有切换请求时，重新初始化对应动画
  if (currentEffect != activeEffect) {
    activateEffect(currentEffect);
  }

  // 只运行当前动画
  runEffect(activeEffect);

  // 动画间隙再处理一次请求，让手机按钮更跟手
  server.handleClient();
}
