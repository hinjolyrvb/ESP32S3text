#include <Arduino.h>
#include <Arduino_GFX_Library.h>
#include <math.h>
#include "esp_heap_caps.h"

#define TFT_BL 7
#define SCREEN_W 240
#define SCREEN_H 240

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
// 子类：强制 Canvas 帧缓冲分配到内部 SRAM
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
};

Arduino_GFX *gfx = nullptr;

#define MAX_ROCKETS 5
#define MAX_PARTICLES 900

#define BLACK  0x0000
#define WHITE  0xFFFF
#define GOLD   0xFEA0
#define RED    0xF800
#define PINK   0xF81F
#define CYAN   0x07FF
#define BLUE   0x001F
#define GREEN  0x07E0
#define PURPLE 0x801F
#define ORANGE 0xFD20
#define AQUA   0x05FF

uint16_t fireworkColors[] = {
  GOLD, PINK, CYAN, BLUE,
  GREEN, PURPLE, ORANGE,
  RED, WHITE, AQUA
};

#define COLOR_COUNT 10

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

unsigned long lastFrame = 0;
unsigned long nextLaunch = 0;

uint16_t randomFireworkColor() {
  return fireworkColors[random(0, COLOR_COUNT)];
}

uint16_t dimColor(uint16_t c, float k) {
  int r = ((c >> 11) & 31) * k;
  int g = ((c >> 5) & 63) * k;
  int b = (c & 31) * k;

  return ((r & 31) << 11) |
         ((g & 63) << 5) |
         (b & 31);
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
  p.drag = 0.985;

  p.life = life;
  p.maxLife = life;

  p.size = size;
  p.color = color;
  p.active = true;
  p.sparkle = sparkle;
}

void addCrackle(float x, float y, uint16_t color) {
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

void explode(float x, float y, int type, uint16_t mainColor) {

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

// =====================================
// 发射火箭
// =====================================

void launchRocket() {

  for (int i = 0; i < MAX_ROCKETS; i++) {

    if (!rockets[i].active) {

      Rocket &r = rockets[i];

      r.y = 238;

      // 12%概率在边缘绽放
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

      // 爱心概率4%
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

// =====================================
// 火箭上升
// =====================================

void updateRockets() {
  for (int i = 0; i < MAX_ROCKETS; i++) {

    Rocket &r = rockets[i];
    if (!r.active) continue;

    float oldY = r.y;
    r.y -= r.speed;

    gfx->drawLine(
      (int)r.x, (int)oldY,
      (int)r.x, (int)r.y,
      dimColor(r.color, 0.45)
    );

    gfx->fillCircle(
      (int)r.x, (int)r.y,
      2, WHITE
    );

    gfx->drawPixel(
      (int)r.x, (int)r.y + 3,
      r.color
    );

    if (r.y <= r.targetY) {
      explode(r.x, r.y, r.type, r.color);
      r.active = false;
    }
  }
}

// =====================================
// 粒子运动和拖尾
// =====================================

void updateParticles() {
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

    float brightness =
      (float)p.life / p.maxLife;

    if (brightness > 1.0) {
      brightness = 1.0;
    }

    uint16_t tailColor =
      dimColor(p.color, brightness * 0.65);

    gfx->drawLine(
      (int)p.oldX, (int)p.oldY,
      (int)p.x, (int)p.y,
      tailColor
    );

    if (p.life > 5) {
      gfx->drawPixel(
        (int)p.x, (int)p.y,
        p.color
      );
    }

    if (p.sparkle && random(0, 100) < 42) {
      gfx->drawPixel(
        (int)p.x, (int)p.y,
        WHITE
      );
    }

    if (brightness > 0.65 && p.size > 1) {
      gfx->fillCircle(
        (int)p.x, (int)p.y,
        1, p.color
      );
    }
  }
}

// =====================================
// 初始化
// =====================================

void setup() {
  randomSeed(esp_random());
  Serial.begin(115200);

  pinMode(TFT_BL, OUTPUT);
  digitalWrite(TFT_BL, HIGH);

  gfx = new Arduino_Canvas_InternalSRAM(240, 240, display);

  // 求稳：60MHz
  gfx->begin(60000000);

  // 打印帧缓冲地址，确认是否落到内部 SRAM
  uint16_t *fb = ((Arduino_Canvas *)gfx)->getFramebuffer();
  Serial.printf("Canvas fb = %p\n", fb);

  gfx->fillScreen(BLACK);
  gfx->flush();

  for (int i = 0; i < MAX_ROCKETS; i++) {
    rockets[i].active = false;
  }

  for (int i = 0; i < MAX_PARTICLES; i++) {
    particles[i].active = false;
  }

  nextLaunch = millis() + 300;
}

// =====================================
// 主循环
// =====================================

void loop() {
  unsigned long now = millis();

  // 16ms 闸门，约 60fps 上限
  if (now - lastFrame < 16) {
    return;
  }

  lastFrame = now;

  gfx->fillScreen(BLACK);   // 纯黑背景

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

  gfx->flush();
}